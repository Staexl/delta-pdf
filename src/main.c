/* Entry point: arguments, state folder, log. Every launch is its own window (no single-instance logic). */
#include "app.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static wchar_t g_log_path[DP_PATH];

void dp_set_log(const wchar_t *path) { wcsncpy(g_log_path, path, DP_PATH - 1); }

void dp_log(const char *format, ...) {
    if (!g_log_path[0]) return;
    char line[1536];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line) - 2, format, arguments);
    va_end(arguments);
    if (length < 0) return;
    if (length > (int)sizeof(line) - 3) length = (int)sizeof(line) - 3;
    line[length++] = '\r';
    line[length++] = '\n';
    HANDLE file = CreateFileW(g_log_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(file, line, (DWORD)length, &written, NULL);
    CloseHandle(file);
}

static void append_path(wchar_t **list, const wchar_t *path) {
    size_t used = *list ? wcslen(*list) : 0, length = wcslen(path);
    wchar_t *grown = realloc(*list, (used + length + 2) * sizeof(wchar_t));
    if (!grown) return;
    if (used) grown[used++] = L'\n';
    wmemcpy(grown + used, path, length + 1);
    *list = grown;
}

int wmain(int argc, wchar_t **argv) {
    AppConfig config;
    memset(&config, 0, sizeof(config));
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--selftest") && i + 1 < argc) {
            config.selftest = 1;
            GetFullPathNameW(argv[++i], DP_PATH, config.selftest_out, NULL);
        } else if (!wcscmp(argv[i], L"--save-to") && i + 1 < argc) {
            GetFullPathNameW(argv[++i], DP_PATH, config.selftest_save, NULL);
        } else if (!wcsncmp(argv[i], L"--", 2)) {
            continue;
        } else {
            /* Made absolute here; the host decides later what is a PDF and what gets skipped with a message. */
            wchar_t absolute[DP_PATH];
            DWORD length = GetFullPathNameW(argv[i], DP_PATH, absolute, NULL);
            if (length && length < DP_PATH) append_path(&config.open_paths, absolute);
        }
    }
    if (!config.selftest) config.selftest_save[0] = 0;   /* the no-dialog save exists only in self-test mode */

    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", config.state_dir, DP_PATH);
    if (!length || length + 16 >= DP_PATH) return 1;
    wcscat(config.state_dir, L"\\DeltaPDF");
    host_make_directories(config.state_dir);
    wchar_t flag[8];
    if (config.selftest) {
        host_make_directories(config.selftest_out);
        wchar_t log[DP_PATH];
        host_join(log, config.selftest_out, L"host.log");
        dp_set_log(log);
    } else if (GetEnvironmentVariableW(L"DELTA_PDF_LOG", flag, 8) > 0 && flag[0] != L'0') {
        wchar_t log[DP_PATH];
        host_join(log, config.state_dir, L"host.log");
        dp_set_log(log);
    }
    dp_log("start selftest=%d state=%ls", config.selftest, config.state_dir);
    int result = host_run(GetModuleHandleW(NULL), SW_SHOWDEFAULT, &config);
    free(config.open_paths);
    return result;
}
