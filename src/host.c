/* Application window. Hosts the WebView2 interface of Delta PDF.
 * All WebView2 calls stay on this (STA) thread.
 *
 * Page -> host: chrome.webview.postMessage({ cmd, id, ... }).  cmd: hello, prepareSave, selftestDone, testCdp.
 * Host -> page: { type: "hello", version, selftest }, { type: "open", skipped: [{name, reason}] } (posted WITH
 * additional objects: one read-only FileSystemFileHandle per PDF), { type: "saved", path },
 * { type: "save-cancelled" }, { type: "save-failed", reason }, and { type: "reply", id, ok, ... }. */
#include "app.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define WM_DP_COMMAND (WM_APP + 1)   /* lParam: Command* from the page */
#define WM_DP_SAVE (WM_APP + 2)      /* lParam: SaveRequest* from DownloadStarting */
#define UI_HOST L"pdf.delta"
#define UI_ORIGIN L"https://pdf.delta/"
#define RESOURCE_LOADER 250
#define RESOURCE_UI_MANIFEST 299
#define TIMER_SELFTEST 1
#define SELFTEST_TIMEOUT_MS 40000
#define HANDLES_MAX 64

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define DP_DWMWA_BORDER_COLOR 34
#define DP_DWMWA_CAPTION_COLOR 35
#define DP_DWMWA_TEXT_COLOR 36

typedef HRESULT (STDAPICALLTYPE *CreateEnvironmentFunction)(PCWSTR browser_folder, PCWSTR user_data_folder,
    ICoreWebView2EnvironmentOptions *options, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *handler);

typedef struct { wchar_t *json; } Command;
typedef struct {
    ICoreWebView2DownloadStartingEventArgs *arguments;
    ICoreWebView2Deferral *deferral;
} SaveRequest;

static HWND g_window;
static HINSTANCE g_instance;
static AppConfig *g_config;
static ICoreWebView2Environment *g_environment;
static ICoreWebView2Environment14 *g_environment14;
static ICoreWebView2Controller *g_controller;
static ICoreWebView2 *g_view;
static wchar_t g_ui_dir[DP_PATH];
static HBRUSH g_background;
static COLORREF g_chrome = RGB(0x07, 0x14, 0x26);   /* caption and border: the page header colour */
static COLORREF g_canvas = RGB(0x05, 0x0d, 0x1a);   /* window / WebView background: the page background */
static int g_developer;
static int g_hello_done;
static wchar_t *g_pending_open;
static int g_exit_code;
static int g_selftest_written;
static wchar_t g_first_dir[DP_PATH];       /* folder of the first PDF opened from the command line, or "" */
static wchar_t g_save_name[260];           /* file name the page announced just before it started a download */
static wchar_t g_save_path[DP_PATH];       /* where the current save goes */
static ICoreWebView2DownloadOperation *g_save_operation;
static EventRegistrationToken g_save_state_token;
static JsonOut g_console_errors;           /* self-test only: JSON array of strings */
static int g_console_error_count;

/* ------------------------------------------------------------ small helpers */

void host_join(wchar_t *out, const wchar_t *base, const wchar_t *name) {
    size_t length = wcslen(base);
    swprintf(out, DP_PATH, L"%ls%ls%ls", base,
        length && base[length - 1] != L'\\' && base[length - 1] != L'/' ? L"\\" : L"", name);
}

static int directory_exists(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

void host_make_directories(const wchar_t *path) {
    wchar_t partial[DP_PATH];
    wcsncpy(partial, path, DP_PATH - 1);
    partial[DP_PATH - 1] = 0;
    if (wcslen(partial) < 3) return;
    for (wchar_t *cursor = partial + 3; *cursor; ++cursor) {
        if (*cursor != L'\\' && *cursor != L'/') continue;
        wchar_t saved = *cursor;
        *cursor = 0;
        CreateDirectoryW(partial, NULL);
        *cursor = saved;
    }
    CreateDirectoryW(partial, NULL);
}

static const void *find_resource(int id, DWORD *size) {
    HRSRC found = FindResourceW(g_instance, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    if (!found) return NULL;
    HGLOBAL loaded = LoadResource(g_instance, found);
    if (!loaded) return NULL;
    *size = SizeofResource(g_instance, found);
    return LockResource(loaded);
}

static int write_file(const wchar_t *path, const void *data, DWORD size) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD written = 0;
    int ok = WriteFile(file, data, size, &written, NULL) && written == size;
    CloseHandle(file);
    return ok;
}

/* Writes through a temporary name and renames, so a second window that starts at the same moment never reads
 * a half-written file. */
static int write_file_atomic(const wchar_t *path, const void *data, DWORD size) {
    wchar_t temporary[DP_PATH];
    swprintf(temporary, DP_PATH, L"%ls.%lu.tmp", path, (unsigned long)GetCurrentProcessId());
    if (!write_file(temporary, data, size)) return 0;
    if (!MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(temporary); return 0; }
    return 1;
}

static int write_text_utf8(const wchar_t *path, const wchar_t *text) {
    int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (bytes <= 1) return 0;
    char *utf8 = malloc((size_t)bytes);
    if (!utf8) return 0;
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, bytes, NULL, NULL);
    int ok = write_file(path, utf8, (DWORD)(bytes - 1));
    free(utf8);
    return ok;
}

static int has_pdf_extension(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot && !_wcsicmp(dot, L".pdf");
}

/* ------------------------------------------------------------ embedded files */

/* The build embeds every interface file as RCDATA plus a manifest of "id<TAB>relative/path" lines, and the host
 * answers the page's requests for https://pdf.delta/... itself (resource_invoke), straight from those resources.
 * 1.0.0 unpacked them into %LOCALAPPDATA%\DeltaPDF\ui-...\ and mapped that folder as a virtual host, but since
 * 2026-12-08 WebView2's sandboxed network service may refuse to read such folders (ERR_ACCESS_DENIED: the window
 * showed "can't reach this page"), so nothing is unpacked any more. Development builds without embedded files
 * (-Dev, or DELTA_PDF_UI_DIR) serve ui\ from disk through the same handler. */
static const char *g_manifest;
static DWORD g_manifest_size;

/* The embedded bytes of a relative path such as "lib/pdf.worker.min.mjs", or NULL. */
static const void *embedded_file(const char *relative, DWORD *size) {
    size_t wanted = strlen(relative);
    const char *cursor = g_manifest, *end = g_manifest + g_manifest_size;
    while (cursor < end) {
        const char *line_end = memchr(cursor, '\n', (size_t)(end - cursor));
        if (!line_end) line_end = end;
        const char *tab = memchr(cursor, '\t', (size_t)(line_end - cursor));
        if (tab) {
            size_t length = (size_t)(line_end - tab - 1);
            while (length && (tab[length] == '\r' || tab[length] == ' ')) --length;
            if (length == wanted && !memcmp(tab + 1, relative, wanted)) return find_resource(atoi(cursor), size);
        }
        cursor = line_end + 1;
    }
    return NULL;
}

static void *read_whole_file(const wchar_t *path, DWORD *size) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER length;
    void *data = NULL;
    if (GetFileSizeEx(file, &length) && length.QuadPart >= 0 && length.QuadPart < 256LL * 1024 * 1024) {
        DWORD wanted = (DWORD)length.QuadPart, read = 0;
        data = malloc(wanted ? wanted : 1);
        if (data && ReadFile(file, data, wanted, &read, NULL) && read == wanted) *size = wanted;
        else { free(data); data = NULL; }
    }
    CloseHandle(file);
    return data;
}

static int locate_interface(void) {
    wchar_t candidate[DP_PATH];
    DWORD length = GetEnvironmentVariableW(L"DELTA_PDF_UI_DIR", candidate, DP_PATH);
    if (length && length < DP_PATH && directory_exists(candidate)) { wcscpy(g_ui_dir, candidate); return 1; }
    g_manifest = find_resource(RESOURCE_UI_MANIFEST, &g_manifest_size);
    if (g_manifest && g_manifest_size) { wcscpy(g_ui_dir, L"(embedded in the executable)"); return 1; }
    g_manifest = NULL;
    /* Development builds without embedded files (-Dev): ui\ next to the executable or one level up. */
    wchar_t executable[DP_PATH];
    GetModuleFileNameW(NULL, executable, DP_PATH);
    wchar_t *slash = wcsrchr(executable, L'\\');
    if (!slash) return 0;
    *slash = 0;
    host_join(candidate, executable, L"ui");
    if (!directory_exists(candidate)) host_join(candidate, executable, L"..\\ui");
    if (!directory_exists(candidate)) return 0;
    GetFullPathNameW(candidate, DP_PATH, g_ui_dir, NULL);
    return 1;
}

static HMODULE load_webview_loader(void) {
    wchar_t path[DP_PATH], folder[DP_PATH];
    GetModuleFileNameW(NULL, path, DP_PATH);
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash) {
        wcscpy(slash + 1, L"WebView2Loader.dll");
        HMODULE beside = LoadLibraryW(path);
        if (beside) return beside;
    }
    DWORD size = 0;
    const void *data = find_resource(RESOURCE_LOADER, &size);
    if (!data) return NULL;
    host_join(folder, g_config->state_dir, L"runtime");
    host_make_directories(folder);
    host_join(path, folder, L"WebView2Loader.dll");
    WIN32_FILE_ATTRIBUTE_DATA existing;
    int current = GetFileAttributesExW(path, GetFileExInfoStandard, &existing) && existing.nFileSizeLow == size;
    if (!current && !write_file_atomic(path, data, size) && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return NULL;
    return LoadLibraryW(path);
}

/* ------------------------------------------------------------ page messaging */

static void post_now(wchar_t *json) {
    if (json && g_view) ICoreWebView2_PostWebMessageAsJson(g_view, json);
    free(json);
}

static void post_simple(const wchar_t *type, const wchar_t *key, const wchar_t *value) {
    JsonOut o;
    jo_init(&o);
    jo_begin_object(&o);
    jo_kstring(&o, L"type", type);
    if (key) jo_kstring(&o, key, value);
    jo_end_object(&o);
    post_now(jo_take(&o));
}

static void reply_start(JsonOut *o, long long id, int ok) {
    jo_init(o);
    jo_begin_object(o);
    jo_kstring(o, L"type", L"reply");
    jo_kint(o, L"id", id);
    jo_kbool(o, L"ok", ok);
}

static void reply_finish(JsonOut *o) {
    jo_end_object(o);
    post_now(jo_take(o));
}

static void reply_ok(long long id) {
    JsonOut o;
    reply_start(&o, id, 1);
    reply_finish(&o);
}

static void reply_error(long long id, const wchar_t *message) {
    JsonOut o;
    reply_start(&o, id, 0);
    jo_kstring(&o, L"error", message);
    reply_finish(&o);
}

/* ------------------------------------------------------------ opening files from the command line */

static void skip_item(JsonOut *o, const wchar_t *path, const wchar_t *reason) {
    jo_begin_object(o);
    jo_kstring(o, L"name", PathFindFileNameW(path));
    jo_kstring(o, L"reason", reason);
    jo_end_object(o);
}

/* Hands the PDFs in the '\n' separated list to the page as read-only file handles (the page turns them into
 * File objects and adds them exactly like picked files). Everything else is reported in `skipped`. */
static void send_open(const wchar_t *list) {
    wchar_t *copy = _wcsdup(list);
    if (!copy) return;
    IUnknown *items[HANDLES_MAX];
    UINT32 count = 0;
    JsonOut o;
    jo_init(&o);
    jo_begin_object(&o);
    jo_kstring(&o, L"type", L"open");
    jo_key(&o, L"skipped");
    jo_begin_array(&o);
    ICoreWebView2_23 *view23 = NULL;
    int can_hand_over = g_environment14 && g_view
        && SUCCEEDED(ICoreWebView2_QueryInterface(g_view, &IID_ICoreWebView2_23, (void **)&view23)) && view23;
    for (wchar_t *cursor = copy; cursor && *cursor;) {
        wchar_t *next = wcschr(cursor, L'\n');
        if (next) *next++ = 0;
        if (*cursor) {
            DWORD attributes = GetFileAttributesW(cursor);
            if (attributes == INVALID_FILE_ATTRIBUTES) skip_item(&o, cursor, L"the file was not found");
            else if (attributes & FILE_ATTRIBUTE_DIRECTORY) skip_item(&o, cursor, L"it is a folder, not a PDF");
            else if (!has_pdf_extension(cursor)) skip_item(&o, cursor, L"it is not a PDF file");
            else if (!can_hand_over) skip_item(&o, cursor, L"this WebView2 Runtime is too old to hand files over; update the Microsoft Edge WebView2 Runtime");
            else if (count >= HANDLES_MAX) skip_item(&o, cursor, L"too many files were opened at once");
            else {
                ICoreWebView2FileSystemHandle *handle = NULL;
                if (SUCCEEDED(ICoreWebView2Environment14_CreateWebFileSystemFileHandle(g_environment14, cursor,
                        COREWEBVIEW2_FILE_SYSTEM_HANDLE_PERMISSION_READ_ONLY, &handle)) && handle) {
                    items[count++] = (IUnknown *)handle;
                    if (!g_first_dir[0]) {
                        wcsncpy(g_first_dir, cursor, DP_PATH - 1);
                        PathRemoveFileSpecW(g_first_dir);
                    }
                } else skip_item(&o, cursor, L"it could not be opened");
            }
        }
        cursor = next;
    }
    jo_end_array(&o);
    jo_end_object(&o);
    wchar_t *text = jo_take(&o);
    free(copy);
    if (!text) { for (UINT32 i = 0; i < count; ++i) IUnknown_Release(items[i]); if (view23) ICoreWebView2_23_Release(view23); return; }
    ICoreWebView2ObjectCollection *collection = NULL;
    if (count && view23 && SUCCEEDED(ICoreWebView2Environment14_CreateObjectCollection(g_environment14, count, items, &collection)) && collection) {
        ICoreWebView2ObjectCollectionView *view = NULL;
        if (SUCCEEDED(ICoreWebView2ObjectCollection_QueryInterface(collection, &IID_ICoreWebView2ObjectCollectionView, (void **)&view)) && view) {
            HRESULT result = ICoreWebView2_23_PostWebMessageAsJsonWithAdditionalObjects(view23, text, view);
            dp_log("open: %u file(s) handed over, hr=0x%08lx", (unsigned)count, (unsigned long)result);
            ICoreWebView2ObjectCollectionView_Release(view);
        }
        ICoreWebView2ObjectCollection_Release(collection);
    } else {
        dp_log("open: nothing handed over (count=%u)", (unsigned)count);
        post_now(_wcsdup(text));
    }
    for (UINT32 i = 0; i < count; ++i) IUnknown_Release(items[i]);
    if (view23) ICoreWebView2_23_Release(view23);
    free(text);
}

static void flush_open(void) {
    if (!g_hello_done || !g_pending_open) return;
    wchar_t *list = g_pending_open;
    g_pending_open = NULL;
    send_open(list);
    free(list);
}

/* ------------------------------------------------------------ theme and window state */

static void apply_view_background(void) {
    ICoreWebView2Controller2 *controller2 = NULL;
    if (g_controller && SUCCEEDED(ICoreWebView2Controller_QueryInterface(g_controller, &IID_ICoreWebView2Controller2, (void **)&controller2)) && controller2) {
        COREWEBVIEW2_COLOR color = { 255, GetRValue(g_canvas), GetGValue(g_canvas), GetBValue(g_canvas) };
        ICoreWebView2Controller2_put_DefaultBackgroundColor(controller2, color);
        ICoreWebView2Controller2_Release(controller2);
    }
}

/* The Delta family look: dark title bar in the header colour, window background in the page background colour. */
static void apply_theme(void) {
    BOOL dark_mode = TRUE;
    COLORREF text = RGB(0xE4, 0xEE, 0xFC);
    DwmSetWindowAttribute(g_window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_mode, sizeof(dark_mode));
    DwmSetWindowAttribute(g_window, DP_DWMWA_CAPTION_COLOR, &g_chrome, sizeof(g_chrome));
    DwmSetWindowAttribute(g_window, DP_DWMWA_TEXT_COLOR, &text, sizeof(text));
    DwmSetWindowAttribute(g_window, DP_DWMWA_BORDER_COLOR, &g_chrome, sizeof(g_chrome));
}

static void resize_view(void) {
    if (!g_controller) return;
    RECT bounds;
    GetClientRect(g_window, &bounds);
    ICoreWebView2Controller_put_Bounds(g_controller, bounds);
}

static void open_external(const wchar_t *uri) {
    if (!_wcsnicmp(uri, L"https://", 8)) ShellExecuteW(g_window, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
}

/* ------------------------------------------------------------ saving */

static const wchar_t *interrupt_reason(COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON reason, wchar_t *buffer, size_t size) {
    switch (reason) {
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_ACCESS_DENIED: return L"Windows did not allow writing to that location. Choose another folder.";
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_NO_SPACE: return L"There is not enough free space on that drive.";
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_NAME_TOO_LONG: return L"The file name or folder path is too long.";
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_BLOCKED_BY_POLICY: return L"A policy on this computer blocked saving the file.";
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_SECURITY_CHECK_FAILED: return L"A security check on this computer blocked saving the file.";
    case COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_USER_CANCELED: return L"The save was cancelled.";
    default:
        swprintf(buffer, size, L"The file could not be written (code %d).", (int)reason);
        return buffer;
    }
}

/* Native Save As. Returns the chosen path in `path` (1), or 0 when the owner cancelled or the dialog failed. */
static int ask_save_path(const wchar_t *name, wchar_t *path) {
    IFileSaveDialog *dialog = NULL;
    int chosen = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileSaveDialog, (void **)&dialog)) || !dialog) return 0;
    COMDLG_FILTERSPEC filters[] = { { L"PDF document (*.pdf)", L"*.pdf" } };
    FILEOPENDIALOGOPTIONS options = 0;
    IFileSaveDialog_GetOptions(dialog, &options);
    IFileSaveDialog_SetOptions(dialog, options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileSaveDialog_SetFileTypes(dialog, 1, filters);
    IFileSaveDialog_SetFileTypeIndex(dialog, 1);
    IFileSaveDialog_SetDefaultExtension(dialog, L"pdf");
    IFileSaveDialog_SetTitle(dialog, L"Save PDF");
    IFileSaveDialog_SetFileName(dialog, name);
    IShellItem *folder = NULL;
    if (g_first_dir[0] && directory_exists(g_first_dir))
        SHCreateItemFromParsingName(g_first_dir, NULL, &IID_IShellItem, (void **)&folder);
    if (!folder) {
        PWSTR documents = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Documents, 0, NULL, &documents)) && documents) {
            SHCreateItemFromParsingName(documents, NULL, &IID_IShellItem, (void **)&folder);
            CoTaskMemFree(documents);
        }
    }
    if (folder) { IFileSaveDialog_SetFolder(dialog, folder); IShellItem_Release(folder); }
    if (SUCCEEDED(IFileSaveDialog_Show(dialog, g_window))) {
        IShellItem *item = NULL;
        PWSTR result = NULL;
        if (SUCCEEDED(IFileSaveDialog_GetResult(dialog, &item)) && item) {
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &result)) && result && wcslen(result) < DP_PATH) {
                wcscpy(path, result);
                chosen = 1;
            }
            if (result) CoTaskMemFree(result);
            IShellItem_Release(item);
        }
    }
    IFileSaveDialog_Release(dialog);
    return chosen;
}

/* ------------------------------------------------------------ COM callbacks
 * Each handler is a static object: reference counting is a no-op because the objects live for the whole process. */

#define DEFINE_HANDLER_BASE(Interface, tag) \
    static HRESULT STDMETHODCALLTYPE tag##_query(Interface *self, REFIID riid, void **object) { \
        if (!object) return E_POINTER; \
        if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_##Interface)) { *object = self; return S_OK; } \
        *object = NULL; \
        return E_NOINTERFACE; \
    } \
    static ULONG STDMETHODCALLTYPE tag##_add_ref(Interface *self) { return 2; } \
    static ULONG STDMETHODCALLTYPE tag##_release(Interface *self) { return 1; }

DEFINE_HANDLER_BASE(ICoreWebView2WebMessageReceivedEventHandler, message)
static HRESULT STDMETHODCALLTYPE message_invoke(ICoreWebView2WebMessageReceivedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2WebMessageReceivedEventArgs *arguments) {
    LPWSTR json = NULL;
    if (FAILED(ICoreWebView2WebMessageReceivedEventArgs_get_WebMessageAsJson(arguments, &json)) || !json) return S_OK;
    Command *command = calloc(1, sizeof(*command));
    if (command) command->json = _wcsdup(json);
    CoTaskMemFree(json);
    /* Commands may run dialogs or end the window; do that after the WebView2 callback returns. */
    if (!command || !command->json || !PostMessageW(g_window, WM_DP_COMMAND, 0, (LPARAM)command)) {
        if (command) { free(command->json); free(command); }
    }
    return S_OK;
}
static ICoreWebView2WebMessageReceivedEventHandlerVtbl message_table = {
    message_query, message_add_ref, message_release, message_invoke };
static ICoreWebView2WebMessageReceivedEventHandler message_handler = { &message_table };

DEFINE_HANDLER_BASE(ICoreWebView2NavigationStartingEventHandler, navigation)
static HRESULT STDMETHODCALLTYPE navigation_invoke(ICoreWebView2NavigationStartingEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2NavigationStartingEventArgs *arguments) {
    LPWSTR uri = NULL;
    if (FAILED(ICoreWebView2NavigationStartingEventArgs_get_Uri(arguments, &uri)) || !uri) return S_OK;
    /* The window only ever shows its own interface. A blob: URL is the page's own download link. */
    if (_wcsnicmp(uri, UI_ORIGIN, wcslen(UI_ORIGIN)) && _wcsnicmp(uri, L"blob:" UI_ORIGIN, wcslen(L"blob:" UI_ORIGIN))) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(arguments, TRUE);
        open_external(uri);
    }
    CoTaskMemFree(uri);
    return S_OK;
}
static ICoreWebView2NavigationStartingEventHandlerVtbl navigation_table = {
    navigation_query, navigation_add_ref, navigation_release, navigation_invoke };
static ICoreWebView2NavigationStartingEventHandler navigation_handler = { &navigation_table };

DEFINE_HANDLER_BASE(ICoreWebView2NewWindowRequestedEventHandler, popup)
static HRESULT STDMETHODCALLTYPE popup_invoke(ICoreWebView2NewWindowRequestedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *arguments) {
    LPWSTR uri = NULL;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(arguments, TRUE);
    if (SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(arguments, &uri)) && uri) {
        open_external(uri);
        CoTaskMemFree(uri);
    }
    return S_OK;
}
static ICoreWebView2NewWindowRequestedEventHandlerVtbl popup_table = {
    popup_query, popup_add_ref, popup_release, popup_invoke };
static ICoreWebView2NewWindowRequestedEventHandler popup_handler = { &popup_table };

/* A second save can count as "multiple automatic downloads" when the click's user activation expired while the PDF
 * was being built. Without an answer the download would be blocked, no DownloadStarting would follow and the page
 * would keep waiting for a save result. Allow exactly that permission, only for Delta PDF's own page; every other
 * request keeps WebView2's default behaviour. */
DEFINE_HANDLER_BASE(ICoreWebView2PermissionRequestedEventHandler, permission)
static HRESULT STDMETHODCALLTYPE permission_invoke(ICoreWebView2PermissionRequestedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2PermissionRequestedEventArgs *arguments) {
    COREWEBVIEW2_PERMISSION_KIND kind = COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
    LPWSTR uri = NULL;
    if (SUCCEEDED(ICoreWebView2PermissionRequestedEventArgs_get_PermissionKind(arguments, &kind)) &&
            kind == COREWEBVIEW2_PERMISSION_KIND_MULTIPLE_AUTOMATIC_DOWNLOADS &&
            SUCCEEDED(ICoreWebView2PermissionRequestedEventArgs_get_Uri(arguments, &uri)) && uri &&
            !_wcsnicmp(uri, UI_ORIGIN, wcslen(UI_ORIGIN))) {
        ICoreWebView2PermissionRequestedEventArgs_put_State(arguments, COREWEBVIEW2_PERMISSION_STATE_ALLOW);
        dp_log("allowed another save download");
    }
    if (uri) CoTaskMemFree(uri);
    return S_OK;
}
static ICoreWebView2PermissionRequestedEventHandlerVtbl permission_table = {
    permission_query, permission_add_ref, permission_release, permission_invoke };
static ICoreWebView2PermissionRequestedEventHandler permission_handler = { &permission_table };

/* Answers every request for https://pdf.delta/<path> from the embedded files (or ui\ on disk in development builds).
 * The filter covers all request source kinds, so pdf.js's dedicated worker (cmaps, fonts, wasm) is served too. */
static const wchar_t *content_type(const char *relative) {
    const char *name = strrchr(relative, '/');
    const char *dot = strrchr(name ? name : relative, '.');
    if (!dot) return L"application/octet-stream";
    if (!_stricmp(dot, ".html")) return L"text/html; charset=utf-8";
    if (!_stricmp(dot, ".js") || !_stricmp(dot, ".mjs")) return L"text/javascript; charset=utf-8";
    if (!_stricmp(dot, ".css")) return L"text/css; charset=utf-8";
    if (!_stricmp(dot, ".wasm")) return L"application/wasm";
    if (!_stricmp(dot, ".json")) return L"application/json";
    if (!_stricmp(dot, ".png")) return L"image/png";
    if (!_stricmp(dot, ".svg")) return L"image/svg+xml";
    if (!_stricmp(dot, ".ttf")) return L"font/ttf";
    if (!_stricmp(dot, ".txt") || !_stricmp(dot, ".md")) return L"text/plain; charset=utf-8";
    return L"application/octet-stream";   /* .bcmap, .pfb and the license files are read as bytes */
}

static int hex_digit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

/* "https://pdf.delta/lib/x.mjs?v=1" -> "lib/x.mjs"; "" -> "index.html". 0 for anything outside the interface. */
static int request_path(const wchar_t *uri, char *relative, size_t capacity) {
    size_t origin = wcslen(UI_ORIGIN), out = 0;
    if (_wcsnicmp(uri, UI_ORIGIN, origin)) return 0;
    for (const wchar_t *c = uri + origin; *c && *c != L'?' && *c != L'#'; ++c) {
        int ch = *c;
        if (ch == L'%' && hex_digit(c[1]) >= 0 && hex_digit(c[2]) >= 0) { ch = hex_digit(c[1]) * 16 + hex_digit(c[2]); c += 2; }
        if (ch < 0x20 || ch > 0x7e || out + 1 >= capacity) return 0;
        relative[out++] = (char)ch;
    }
    relative[out] = 0;
    if (!out || relative[out - 1] == '/') {
        if (out + sizeof("index.html") > capacity) return 0;
        strcat(relative, "index.html");
    }
    return !strstr(relative, "..") && !strchr(relative, ':') && !strchr(relative, '\\') && relative[0] != '/';
}

DEFINE_HANDLER_BASE(ICoreWebView2WebResourceRequestedEventHandler, resource)
static HRESULT STDMETHODCALLTYPE resource_invoke(ICoreWebView2WebResourceRequestedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2WebResourceRequestedEventArgs *arguments) {
    ICoreWebView2WebResourceRequest *request = NULL;
    LPWSTR uri = NULL;
    char relative[300] = "";
    int valid = 0;
    if (SUCCEEDED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(arguments, &request)) && request) {
        if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Uri(request, &uri)) && uri) {
            valid = request_path(uri, relative, sizeof(relative));
            CoTaskMemFree(uri);
        }
        ICoreWebView2WebResourceRequest_Release(request);
    }
    const void *data = NULL;
    void *owned = NULL;
    DWORD size = 0;
    if (valid && g_manifest) data = embedded_file(relative, &size);
    else if (valid) {
        wchar_t wide[300], path[DP_PATH];
        MultiByteToWideChar(CP_UTF8, 0, relative, -1, wide, 300);
        for (wchar_t *c = wide; *c; ++c) if (*c == L'/') *c = L'\\';
        host_join(path, g_ui_dir, wide);
        data = owned = read_whole_file(path, &size);
    }
    IStream *stream = NULL;
    ICoreWebView2WebResourceResponse *response = NULL;
    if (data && (stream = SHCreateMemStream((const BYTE *)data, size)) != NULL) {
        wchar_t headers[160];
        swprintf(headers, 160, L"Content-Type: %ls\r\nCache-Control: no-store", content_type(relative));
        ICoreWebView2Environment_CreateWebResourceResponse(g_environment, stream, 200, L"OK", headers, &response);
    } else {
        ICoreWebView2Environment_CreateWebResourceResponse(g_environment, NULL, 404, L"Not Found", L"Content-Type: text/plain", &response);
        dp_log("not found: %s", valid ? relative : "(outside the interface)");
    }
    if (response) {
        ICoreWebView2WebResourceRequestedEventArgs_put_Response(arguments, response);
        ICoreWebView2WebResourceResponse_Release(response);
    }
    if (stream) IStream_Release(stream);
    free(owned);
    return S_OK;
}
static ICoreWebView2WebResourceRequestedEventHandlerVtbl resource_table = {
    resource_query, resource_add_ref, resource_release, resource_invoke };
static ICoreWebView2WebResourceRequestedEventHandler resource_handler = { &resource_table };

/* Logs a failed navigation with its error status: the 1.0.0 folder-mapping failure only showed up as a timeout. */
DEFINE_HANDLER_BASE(ICoreWebView2NavigationCompletedEventHandler, completed)
static HRESULT STDMETHODCALLTYPE completed_invoke(ICoreWebView2NavigationCompletedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2NavigationCompletedEventArgs *arguments) {
    BOOL success = TRUE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    if (SUCCEEDED(ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(arguments, &success)) && !success) {
        ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(arguments, &status);
        dp_log("navigation failed: web error status %d", (int)status);
    }
    return S_OK;
}
static ICoreWebView2NavigationCompletedEventHandlerVtbl completed_table = {
    completed_query, completed_add_ref, completed_release, completed_invoke };
static ICoreWebView2NavigationCompletedEventHandler completed_handler = { &completed_table };

/* The download operation ends: tell the page what really happened. */
DEFINE_HANDLER_BASE(ICoreWebView2StateChangedEventHandler, savestate)
static HRESULT STDMETHODCALLTYPE savestate_invoke(ICoreWebView2StateChangedEventHandler *self, ICoreWebView2DownloadOperation *sender, IUnknown *arguments) {
    COREWEBVIEW2_DOWNLOAD_STATE state = COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
    if (FAILED(ICoreWebView2DownloadOperation_get_State(sender, &state)) || state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) return S_OK;
    if (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
        dp_log("save completed: %ls", g_save_path);
        post_simple(L"saved", L"path", g_save_path);
    } else {
        COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON reason = COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NONE;
        wchar_t text[160];
        ICoreWebView2DownloadOperation_get_InterruptReason(sender, &reason);
        dp_log("save interrupted: reason %d", (int)reason);
        post_simple(L"save-failed", L"reason", interrupt_reason(reason, text, 160));
    }
    ICoreWebView2DownloadOperation_remove_StateChanged(sender, g_save_state_token);
    if (g_save_operation) { ICoreWebView2DownloadOperation_Release(g_save_operation); g_save_operation = NULL; }
    return S_OK;
}
static ICoreWebView2StateChangedEventHandlerVtbl savestate_table = {
    savestate_query, savestate_add_ref, savestate_release, savestate_invoke };
static ICoreWebView2StateChangedEventHandler savestate_handler = { &savestate_table };

/* The page started a download (its "Save PDF" link): take it over, ask where to save, and no Edge flyout appears.
 * The dialog is shown from the window procedure; the deferral keeps the download waiting meanwhile. */
DEFINE_HANDLER_BASE(ICoreWebView2DownloadStartingEventHandler, download)
static HRESULT STDMETHODCALLTYPE download_invoke(ICoreWebView2DownloadStartingEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2DownloadStartingEventArgs *arguments) {
    SaveRequest *request = calloc(1, sizeof(*request));
    if (!request) return S_OK;
    if (FAILED(ICoreWebView2DownloadStartingEventArgs_GetDeferral(arguments, &request->deferral)) || !request->deferral) { free(request); return S_OK; }
    request->arguments = arguments;
    ICoreWebView2DownloadStartingEventArgs_AddRef(arguments);
    if (!PostMessageW(g_window, WM_DP_SAVE, 0, (LPARAM)request)) {
        ICoreWebView2DownloadStartingEventArgs_put_Cancel(arguments, TRUE);
        ICoreWebView2Deferral_Complete(request->deferral);
        ICoreWebView2Deferral_Release(request->deferral);
        ICoreWebView2DownloadStartingEventArgs_Release(arguments);
        free(request);
    }
    return S_OK;
}
static ICoreWebView2DownloadStartingEventHandlerVtbl download_table = {
    download_query, download_add_ref, download_release, download_invoke };
static ICoreWebView2DownloadStartingEventHandler download_handler = { &download_table };

static void handle_save(SaveRequest *request) {
    ICoreWebView2DownloadStartingEventArgs *arguments = request->arguments;
    wchar_t name[260] = L"", path[DP_PATH] = L"";
    LPWSTR suggested = NULL;
    if (g_save_name[0]) wcscpy(name, g_save_name);
    else if (SUCCEEDED(ICoreWebView2DownloadStartingEventArgs_get_ResultFilePath(arguments, &suggested)) && suggested) {
        wcsncpy(name, PathFindFileNameW(suggested), 259);
        CoTaskMemFree(suggested);
    }
    if (!name[0]) wcscpy(name, L"edited-report.pdf");
    g_save_name[0] = 0;
    int chosen;
    if (g_config->selftest_save[0]) { wcscpy(path, g_config->selftest_save); chosen = 1; }   /* self-test: no dialog */
    else chosen = ask_save_path(name, path);
    if (chosen) {
        wcscpy(g_save_path, path);
        ICoreWebView2DownloadStartingEventArgs_put_ResultFilePath(arguments, path);
        ICoreWebView2DownloadStartingEventArgs_put_Handled(arguments, TRUE);
        ICoreWebView2DownloadOperation *operation = NULL;
        if (SUCCEEDED(ICoreWebView2DownloadStartingEventArgs_get_DownloadOperation(arguments, &operation)) && operation) {
            if (g_save_operation) ICoreWebView2DownloadOperation_Release(g_save_operation);
            g_save_operation = operation;
            ICoreWebView2DownloadOperation_add_StateChanged(operation, &savestate_handler, &g_save_state_token);
        }
        dp_log("save to %ls", path);
    } else {
        ICoreWebView2DownloadStartingEventArgs_put_Cancel(arguments, TRUE);
    }
    ICoreWebView2Deferral_Complete(request->deferral);
    ICoreWebView2Deferral_Release(request->deferral);
    ICoreWebView2DownloadStartingEventArgs_Release(arguments);
    free(request);
    if (!chosen) { dp_log("save cancelled"); post_simple(L"save-cancelled", NULL, NULL); }
}

/* Self-test only: console errors and exceptions of the page, collected through the DevTools protocol. */
typedef struct { ICoreWebView2DevToolsProtocolEventReceivedEventHandler iface; const char *kind; } ProtocolListener;
DEFINE_HANDLER_BASE(ICoreWebView2DevToolsProtocolEventReceivedEventHandler, listener)
static HRESULT STDMETHODCALLTYPE listener_invoke(ICoreWebView2DevToolsProtocolEventReceivedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2DevToolsProtocolEventReceivedEventArgs *arguments) {
    const char *kind = ((ProtocolListener *)self)->kind;
    LPWSTR parameters = NULL;
    if (FAILED(ICoreWebView2DevToolsProtocolEventReceivedEventArgs_get_ParameterObjectAsJson(arguments, &parameters)) || !parameters) return S_OK;
    int is_error = 1;
    if (!strcmp(kind, "console") || !strcmp(kind, "log")) {
        JsonValue *value = json_parse(parameters);
        const wchar_t *level = L"";
        if (value && !strcmp(kind, "log")) {
            const JsonValue *entry = json_member(value, L"entry");
            level = entry ? json_text(entry, L"level", L"") : L"";
        } else if (value) level = json_text(value, L"type", L"");
        is_error = !wcscmp(level, L"error");
        json_free(value);
    }
    if (is_error) {
        wchar_t clipped[420];
        wcsncpy(clipped, parameters, 419);
        clipped[419] = 0;
        wchar_t entry[480];
        swprintf(entry, 480, L"[%hs] %ls", kind, clipped);
        jo_string(&g_console_errors, entry);
        ++g_console_error_count;
        dp_log("console error [%s]: %ls", kind, clipped);
    }
    CoTaskMemFree(parameters);
    return S_OK;
}
static ICoreWebView2DevToolsProtocolEventReceivedEventHandlerVtbl listener_table = {
    listener_query, listener_add_ref, listener_release, listener_invoke };
static ProtocolListener listener_console = { { &listener_table }, "console" };
static ProtocolListener listener_exception = { { &listener_table }, "exception" };
static ProtocolListener listener_log = { { &listener_table }, "log" };

static void listen_to(const wchar_t *event_name, ProtocolListener *listener) {
    ICoreWebView2DevToolsProtocolEventReceiver *receiver = NULL;
    EventRegistrationToken token;
    if (SUCCEEDED(ICoreWebView2_GetDevToolsProtocolEventReceiver(g_view, event_name, &receiver)) && receiver) {
        ICoreWebView2DevToolsProtocolEventReceiver_add_DevToolsProtocolEventReceived(receiver, &listener->iface, &token);
        ICoreWebView2DevToolsProtocolEventReceiver_Release(receiver);
    }
}

/* Self-test only: the page asks the host to run a DevTools protocol call (used for real mouse input). */
typedef struct { ICoreWebView2CallDevToolsProtocolMethodCompletedHandler iface; long long id; } CdpReply;
DEFINE_HANDLER_BASE(ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, cdp)
static HRESULT STDMETHODCALLTYPE cdp_invoke(ICoreWebView2CallDevToolsProtocolMethodCompletedHandler *self, HRESULT error, LPCWSTR result) {
    CdpReply *reply = (CdpReply *)self;
    long long id = reply->id;
    if (FAILED(error)) {
        wchar_t text[96];
        swprintf(text, 96, L"DevTools call failed 0x%08lx", (unsigned long)error);
        reply_error(id, text);
    } else {
        JsonOut o;
        reply_start(&o, id, 1);
        jo_kstring(&o, L"result", result ? result : L"{}");
        reply_finish(&o);
    }
    free(reply);
    return S_OK;
}
static ICoreWebView2CallDevToolsProtocolMethodCompletedHandlerVtbl cdp_table = {
    cdp_query, cdp_add_ref, cdp_release, cdp_invoke };

static void configure_view(void) {
    ICoreWebView2Settings *settings = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Settings(g_view, &settings)) && settings) {
        ICoreWebView2Settings_put_AreDevToolsEnabled(settings, g_developer);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(settings, g_developer);
        ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(settings, FALSE);
        ICoreWebView2Settings3 *settings3 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings3, (void **)&settings3)) && settings3) {
            ICoreWebView2Settings3_put_AreBrowserAcceleratorKeysEnabled(settings3, g_developer);
            ICoreWebView2Settings3_Release(settings3);
        }
        ICoreWebView2Settings4 *settings4 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings4, (void **)&settings4)) && settings4) {
            ICoreWebView2Settings4_put_IsGeneralAutofillEnabled(settings4, FALSE);
            ICoreWebView2Settings4_Release(settings4);
        }
        ICoreWebView2Settings5 *settings5 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings5, (void **)&settings5)) && settings5) {
            ICoreWebView2Settings5_put_IsPinchZoomEnabled(settings5, FALSE);
            ICoreWebView2Settings5_Release(settings5);
        }
        ICoreWebView2Settings6 *settings6 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings6, (void **)&settings6)) && settings6) {
            ICoreWebView2Settings6_put_IsSwipeNavigationEnabled(settings6, FALSE);
            ICoreWebView2Settings6_Release(settings6);
        }
        ICoreWebView2Settings_Release(settings);
    }
    EventRegistrationToken token;
    ICoreWebView2_add_WebMessageReceived(g_view, &message_handler, &token);
    ICoreWebView2_add_NavigationStarting(g_view, &navigation_handler, &token);
    ICoreWebView2_add_NavigationCompleted(g_view, &completed_handler, &token);
    ICoreWebView2_add_NewWindowRequested(g_view, &popup_handler, &token);
    ICoreWebView2_add_PermissionRequested(g_view, &permission_handler, &token);
    ICoreWebView2_4 *view4 = NULL;
    if (SUCCEEDED(ICoreWebView2_QueryInterface(g_view, &IID_ICoreWebView2_4, (void **)&view4)) && view4) {
        ICoreWebView2_4_add_DownloadStarting(view4, &download_handler, &token);
        ICoreWebView2_4_Release(view4);
    } else dp_log("ICoreWebView2_4 missing: saving falls back to the default download behaviour");
    ICoreWebView2_22 *view22 = NULL;
    if (SUCCEEDED(ICoreWebView2_QueryInterface(g_view, &IID_ICoreWebView2_22, (void **)&view22)) && view22) {
        ICoreWebView2_22_AddWebResourceRequestedFilterWithRequestSourceKinds(view22, UI_ORIGIN L"*",
            COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
        ICoreWebView2_22_Release(view22);
    } else ICoreWebView2_AddWebResourceRequestedFilter(g_view, UI_ORIGIN L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    ICoreWebView2_add_WebResourceRequested(g_view, &resource_handler, &token);
    if (g_config->selftest) {
        ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Runtime.enable", L"{}", NULL);
        ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Log.enable", L"{}", NULL);
        listen_to(L"Runtime.consoleAPICalled", &listener_console);
        listen_to(L"Runtime.exceptionThrown", &listener_exception);
        listen_to(L"Log.entryAdded", &listener_log);
    }
}

DEFINE_HANDLER_BASE(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, controller)
static HRESULT STDMETHODCALLTYPE controller_invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self,
        HRESULT result, ICoreWebView2Controller *created) {
    if (FAILED(result) || !created) {
        dp_log("controller creation failed 0x%08lx", (unsigned long)result);
        MessageBoxW(g_window, L"The interface could not be created. Restart Delta PDF; if the problem "
            L"continues, repair the Microsoft Edge WebView2 Runtime from Windows Settings > Apps.",
            L"Delta PDF", MB_OK | MB_ICONERROR);
        g_exit_code = 1;
        DestroyWindow(g_window);
        return S_OK;
    }
    g_controller = created;
    ICoreWebView2Controller_AddRef(g_controller);
    if (FAILED(ICoreWebView2Controller_get_CoreWebView2(g_controller, &g_view)) || !g_view) {
        g_exit_code = 1;
        DestroyWindow(g_window);
        return S_OK;
    }
    apply_view_background();
    configure_view();
    /* A dev build can reuse a version number; never let a cached copy of an older interface answer. */
    ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Network.enable", L"{}", NULL);
    ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Network.setCacheDisabled", L"{\"cacheDisabled\":true}", NULL);
    resize_view();
    ICoreWebView2Controller_put_IsVisible(g_controller, TRUE);
    ICoreWebView2_Navigate(g_view, UI_ORIGIN L"index.html");
    dp_log("navigating to %ls (ui dir %ls)", UI_ORIGIN, g_ui_dir);
    if (GetForegroundWindow() == g_window) ICoreWebView2Controller_MoveFocus(g_controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl controller_table = {
    controller_query, controller_add_ref, controller_release, controller_invoke };
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler controller_handler = { &controller_table };

DEFINE_HANDLER_BASE(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, environment)
static HRESULT STDMETHODCALLTYPE environment_invoke(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self,
        HRESULT result, ICoreWebView2Environment *created) {
    if (FAILED(result) || !created) {
        dp_log("environment creation failed 0x%08lx", (unsigned long)result);
        MessageBoxW(g_window, L"Delta PDF needs the Microsoft Edge WebView2 Runtime to draw its interface.\n\n"
            L"It is part of Windows 11. On Windows 10, install the \"Evergreen WebView2 Runtime\" from "
            L"https://developer.microsoft.com/microsoft-edge/webview2/ and start Delta PDF again.",
            L"Delta PDF", MB_OK | MB_ICONERROR);
        g_exit_code = 1;
        DestroyWindow(g_window);
        return S_OK;
    }
    g_environment = created;
    ICoreWebView2Environment_AddRef(g_environment);
    if (FAILED(ICoreWebView2Environment_QueryInterface(g_environment, &IID_ICoreWebView2Environment14, (void **)&g_environment14)))
        g_environment14 = NULL;
    dp_log("environment ready, env14=%d", g_environment14 != NULL);
    ICoreWebView2Environment_CreateCoreWebView2Controller(g_environment, g_window, &controller_handler);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl environment_table = {
    environment_query, environment_add_ref, environment_release, environment_invoke };
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler environment_handler = { &environment_table };

static int start_webview(void) {
    HMODULE loader = load_webview_loader();
    if (!loader) return 0;
    CreateEnvironmentFunction create = (CreateEnvironmentFunction)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (!create) return 0;
    wchar_t user_data[DP_PATH];
    /* The self-test gets its own throwaway profile; the owner's profile is never touched by it. */
    host_join(user_data, g_config->state_dir, g_config->selftest ? L"webview-selftest" : L"webview");
    return SUCCEEDED(create(NULL, user_data, NULL, &environment_handler));
}

/* ------------------------------------------------------------ bridge commands */

static void dump_value(JsonOut *o, const JsonValue *value) {
    switch (value->type) {
    case JSON_NULL: jo_null(o); break;
    case JSON_BOOL: jo_bool(o, value->number != 0); break;
    case JSON_NUMBER:
        if (value->number < 1e15 && value->number > -1e15 && value->number == (double)(long long)value->number) jo_int(o, (long long)value->number);
        else jo_number(o, value->number);
        break;
    case JSON_STRING: jo_string(o, value->string ? value->string : L""); break;
    case JSON_ARRAY:
        jo_begin_array(o);
        for (const JsonValue *c = value->child; c; c = c->next) dump_value(o, c);
        jo_end_array(o);
        break;
    case JSON_OBJECT:
        jo_begin_object(o);
        for (const JsonValue *c = value->child; c; c = c->next) { jo_key(o, c->key ? c->key : L""); dump_value(o, c); }
        jo_end_object(o);
        break;
    }
}

static void write_selftest(const wchar_t *text) {
    wchar_t path[DP_PATH];
    host_make_directories(g_config->selftest_out);
    host_join(path, g_config->selftest_out, L"selftest.json");
    write_text_utf8(path, text);
    g_selftest_written = 1;
    dp_log("selftest.json written");
}

static void handle_command(HWND window, Command *command) {
    JsonValue *message = json_parse(command->json);
    if (!message || message->type != JSON_OBJECT) { json_free(message); return; }
    const wchar_t *name = json_text(message, L"cmd", L"");
    long long id = (long long)json_number(message, L"id", 0);
    dp_log("cmd %ls", name);
    JsonOut o;

    if (!wcscmp(name, L"hello")) {
        jo_init(&o);
        jo_begin_object(&o);
        jo_kstring(&o, L"type", L"hello");
        jo_kstring(&o, L"version", L"" DP_VERSION_TEXT);
        jo_key(&o, L"selftest");
        if (g_config->selftest) {
            jo_begin_object(&o);
            jo_kstring(&o, L"saveTo", g_config->selftest_save);
            jo_end_object(&o);
        } else jo_null(&o);
        jo_end_object(&o);
        post_now(jo_take(&o));
        g_hello_done = 1;
        flush_open();
    } else if (!wcscmp(name, L"prepareSave")) {
        const wchar_t *file = json_text(message, L"name", L"");
        wcsncpy(g_save_name, file, 259);
        g_save_name[259] = 0;
    } else if (!wcscmp(name, L"testCdp")) {
        const JsonValue *parameters = json_member(message, L"params");
        const wchar_t *method = json_text(message, L"method", L"");
        if (!g_config->selftest) reply_error(id, L"testCdp is only available in self-test mode.");
        else if (!*method) reply_error(id, L"testCdp needs a method.");
        else {
            JsonOut text;
            jo_init(&text);
            if (parameters) dump_value(&text, parameters); else { jo_begin_object(&text); jo_end_object(&text); }
            wchar_t *json = jo_take(&text);
            CdpReply *reply = calloc(1, sizeof(*reply));
            if (json && reply) {
                reply->iface.lpVtbl = &cdp_table;
                reply->id = id;
                if (FAILED(ICoreWebView2_CallDevToolsProtocolMethod(g_view, method, json, &reply->iface))) { free(reply); reply_error(id, L"The DevTools call was refused."); }
            } else { free(reply); reply_error(id, L"Out of memory."); }
            free(json);
        }
    } else if (!wcscmp(name, L"selftestDone")) {
        const JsonValue *result = json_member(message, L"result");
        if (!g_config->selftest) reply_error(id, L"Delta PDF was not started in self-test mode.");
        else if (!result || result->type != JSON_OBJECT) reply_error(id, L"selftestDone needs a result object.");
        else {
            int passed = json_flag(result, L"passed", 0) && g_console_error_count == 0;
            JsonOut text;
            jo_init(&text);
            jo_begin_object(&text);
            jo_kbool(&text, L"passed", passed);
            jo_kint(&text, L"consoleErrorCount", g_console_error_count);
            jo_key(&text, L"consoleErrors");
            jo_end_array(&g_console_errors);
            wchar_t *errors = jo_take(&g_console_errors);
            JsonValue *parsed = errors ? json_parse(errors) : NULL;
            if (parsed) dump_value(&text, parsed); else { jo_begin_array(&text); jo_end_array(&text); }
            json_free(parsed);
            free(errors);
            jo_key(&text, L"page");
            dump_value(&text, result);
            jo_end_object(&text);
            wchar_t *json = jo_take(&text);
            if (json) { write_selftest(json); free(json); }
            g_exit_code = passed ? 0 : 1;
            reply_ok(id);
            DestroyWindow(window);
        }
    } else if (id) {
        reply_error(id, L"Unknown command.");
    }
    json_free(message);
}

/* ------------------------------------------------------------ window */

static void save_placement(void) {
    if (g_config->selftest) return;
    WINDOWPLACEMENT placement = { .length = sizeof(placement) };
    if (!GetWindowPlacement(g_window, &placement)) return;
    wchar_t path[DP_PATH];
    host_join(path, g_config->state_dir, L"window.dat");
    write_file(path, &placement, sizeof(placement));
}

static int load_placement(WINDOWPLACEMENT *placement) {
    if (g_config->selftest) return 0;
    wchar_t path[DP_PATH];
    host_join(path, g_config->state_dir, L"window.dat");
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD received = 0;
    int ok = ReadFile(file, placement, sizeof(*placement), &received, NULL) && received == sizeof(*placement)
        && placement->length == sizeof(*placement);
    CloseHandle(file);
    if (!ok) return 0;
    if (!MonitorFromRect(&placement->rcNormalPosition, MONITOR_DEFAULTTONULL)) return 0;
    if (placement->showCmd == SW_SHOWMINIMIZED) placement->showCmd = SW_SHOWNORMAL;
    return 1;
}

static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_SIZE:
        if (g_controller) {
            ICoreWebView2Controller_put_IsVisible(g_controller, wparam != SIZE_MINIMIZED);
            if (wparam != SIZE_MINIMIZED) resize_view();
        }
        return 0;
    case WM_MOVE:
    case WM_MOVING:
        if (g_controller) ICoreWebView2Controller_NotifyParentWindowPositionChanged(g_controller);
        break;
    case WM_SETFOCUS:
        if (g_controller) ICoreWebView2Controller_MoveFocus(g_controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *limits = (MINMAXINFO *)lparam;
        UINT dpi = GetDpiForWindow(window);
        limits->ptMinTrackSize.x = MulDiv(800, (int)dpi, 96);
        limits->ptMinTrackSize.y = MulDiv(560, (int)dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *suggested = (const RECT *)lparam;
        SetWindowPos(window, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
            suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DP_COMMAND: {
        Command *command = (Command *)lparam;
        handle_command(window, command);
        free(command->json);
        free(command);
        return 0;
    }
    case WM_DP_SAVE:
        handle_save((SaveRequest *)lparam);
        return 0;
    case WM_TIMER:
        if (wparam == TIMER_SELFTEST) {
            KillTimer(window, TIMER_SELFTEST);
            if (!g_selftest_written) write_selftest(L"{\"passed\":false,\"error\":\"timeout\"}");
            g_exit_code = 2;
            DestroyWindow(window);
        }
        return 0;
    case WM_CLOSE:
        save_placement();
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, TIMER_SELFTEST);
        if (g_config->selftest && !g_selftest_written) {
            write_selftest(L"{\"passed\":false,\"error\":\"window closed before the self-test finished\"}");
            g_exit_code = 2;
        }
        if (g_save_operation) { ICoreWebView2DownloadOperation_Release(g_save_operation); g_save_operation = NULL; }
        if (g_controller) {
            ICoreWebView2Controller_Close(g_controller);
            if (g_view) { ICoreWebView2_Release(g_view); g_view = NULL; }
            ICoreWebView2Controller_Release(g_controller);
            g_controller = NULL;
        }
        if (g_environment14) { ICoreWebView2Environment14_Release(g_environment14); g_environment14 = NULL; }
        if (g_environment) { ICoreWebView2Environment_Release(g_environment); g_environment = NULL; }
        g_window = NULL;
        PostQuitMessage(g_exit_code);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int host_run(HINSTANCE instance, int show, AppConfig *config) {
    g_instance = instance;
    g_config = config;
    wchar_t flag[8];
    g_developer = GetEnvironmentVariableW(L"DELTA_PDF_DEVTOOLS", flag, 8) > 0 && flag[0] != L'0';
    if (config->open_paths) g_pending_open = _wcsdup(config->open_paths);
    if (config->selftest) { jo_init(&g_console_errors); jo_begin_array(&g_console_errors); }
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 1;
    if (!locate_interface()) {
        MessageBoxW(NULL, L"The interface files are missing from this build.", L"Delta PDF", MB_OK | MB_ICONERROR);
        CoUninitialize();
        return 1;
    }
    g_background = CreateSolidBrush(g_canvas);
    WNDCLASSEXW window_class = { .cbSize = sizeof(window_class), .lpfnWndProc = window_procedure, .hInstance = instance,
        .hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1)), .hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(1)),
        .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .hbrBackground = g_background,
        .lpszClassName = DP_WINDOW_CLASS };
    if (!RegisterClassExW(&window_class)) { CoUninitialize(); return 1; }
    g_window = CreateWindowExW(0, DP_WINDOW_CLASS, L"Delta PDF", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1200, 780, NULL, NULL, instance, NULL);
    if (!g_window) { CoUninitialize(); return 1; }
    apply_theme();
    WINDOWPLACEMENT placement;
    if (load_placement(&placement)) { SetWindowPlacement(g_window, &placement); ShowWindow(g_window, placement.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : show); }
    else {
        UINT dpi = GetDpiForWindow(g_window);
        MONITORINFO monitor = { .cbSize = sizeof(monitor) };
        GetMonitorInfoW(MonitorFromWindow(g_window, MONITOR_DEFAULTTOPRIMARY), &monitor);
        int width = MulDiv(1200, (int)dpi, 96), height = MulDiv(780, (int)dpi, 96);
        int work_width = monitor.rcWork.right - monitor.rcWork.left, work_height = monitor.rcWork.bottom - monitor.rcWork.top;
        if (width > work_width) width = work_width;
        if (height > work_height) height = work_height;
        SetWindowPos(g_window, NULL, monitor.rcWork.left + (work_width - width) / 2,
            monitor.rcWork.top + (work_height - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(g_window, config->selftest ? SW_SHOWNA : show);
    }
    UpdateWindow(g_window);
    if (config->selftest) {
        /* A covered window may be treated as occluded and stop painting canvases; stay on top for the run. */
        SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetTimer(g_window, TIMER_SELFTEST, SELFTEST_TIMEOUT_MS, NULL);
    }
    if (!start_webview()) {
        MessageBoxW(g_window, L"Delta PDF could not load its interface runtime (WebView2Loader.dll). "
            L"It needs the Microsoft Edge WebView2 Runtime, which is part of Windows 11. On Windows 10, install the "
            L"\"Evergreen WebView2 Runtime\" from https://developer.microsoft.com/microsoft-edge/webview2/ and start Delta PDF again.",
            L"Delta PDF", MB_OK | MB_ICONERROR);
        g_exit_code = 1;
        DestroyWindow(g_window);
    }
    MSG msg = {0};
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_background) DeleteObject(g_background);
    free(g_pending_open);
    CoUninitialize();
    return (int)msg.wParam;
}
