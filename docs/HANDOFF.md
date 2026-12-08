# Delta PDF - handoff (resume file)

## Status (2026-12-08)

**1.0.1** fixes 1.0.0, which no longer opened on this PC. It is public at github.com/Staexl/delta-pdf; 1.0.0 was released
there the same day.
- **What broke:** since the morning of 2026-12-08 the WebView2 runtime reads `SetVirtualHostNameToFolderMapping` folders
  from a sandboxed network service. That service may not read `%LOCALAPPDATA%\DeltaPDF\ui-...`, so the window showed
  "can't reach this page" and the self-test timed out with no `hello`.
- **The fix:** 1.0.1 answers every `https://pdf.delta/*` request itself (`resource_invoke` in host.c) from the embedded
  files. Nothing is unpacked any more.
- **Test:** the self-test passed again: 21/21 page checks, including the dedicated-worker fetch check, and 9/9 on the
  saved PDF. It took 3.6 s.
- **History:** a Sonnet worker built 1.0.0 for the manager.

- `powershell -File build.ps1` -> `build\DeltaPDF.exe` (6.36 MB: 208 interface files + WebView2Loader.dll embedded). No compiler warnings.
- `powershell -File tests\native\run-selftest.ps1`: one silent window, finishes in about 5 s. 22/22 page checks, 0 console
  errors, then `node tests\verify-output.cjs` 9/9 on the saved PDF.

## Architecture

- `src\host.c`: window (class DeltaPDFWindow, title "Delta PDF", caption `#071426` = page header colour, background `#050d1a`,
  min 800x560, default 1200x780, placement in `window.dat`), WebView2, bridge, save flow, self-test hooks.
  `src\main.c` parses arguments (PDF paths, `--selftest <dir>`, `--save-to <file>`), no single-instance logic.
- Interface is `ui\` copied from `E:\Ai\delta-browser\extensions\pdf\` (minus manifest.json), served at `https://pdf.delta/`.
- **Serving (1.0.1):** the host answers every request for `https://pdf.delta/*` itself (`resource_invoke`). The filter
  is registered with `ICoreWebView2_22::AddWebResourceRequestedFilterWithRequestSourceKinds` for ALL source kinds, so
  pdf.js's dedicated worker is covered (verified by the self-test).
  - **Responses:** the bytes come straight from the RCDATA resources (`embedded_file` looks up the path in the ui
    manifest), or from `ui\` on disk in `-Dev` builds and with `DELTA_PDF_UI_DIR`. Each response gets a Content-Type by
    extension (`.mjs` is text/javascript, `.wasm` is application/wasm) and `Cache-Control: no-store`. Unknown paths get a
    404, which is logged.
  - **Failed navigations:** they are logged with their web error status (`completed_invoke`).
- **1.0.0 (replaced) worker-fetch decision:** the embedded files were unpacked once to `%LOCALAPPDATA%\DeltaPDF\ui-<version>-<hash>\`
  (atomic temp+rename writes, `.complete` marker, so two windows starting together are safe) and served with
  `SetVirtualHostNameToFolderMapping` (DENY_CORS). That mapping lives in the network stack, so it answers dedicated-worker
  requests too. Verified: a Blob worker in the self-test fetched html/js/mjs/css/wasm/png/txt, a .bcmap, .pfb and .ttf with
  status 200 and these types: text/html, text/javascript (js and mjs), text/css, application/wasm, image/png, text/plain;
  .bcmap/.pfb/.ttf come back as application/octet-stream (the page reads them as bytes, so that is harmless; `font/ttf` is
  not produced by the mapping). `useWorkerFetch` is left at pdf.js defaults. Old `ui-*` folders are never deleted
  (about 5 MB each, only for different builds); delete them by hand if they pile up during development.
- **Opening:** command-line PDFs are made absolute; after the page's `hello` the host classifies them, creates read-only
  `FileSystemFileHandle`s (`ICoreWebView2Environment14::CreateWebFileSystemFileHandle`) and posts
  `{type:'open', skipped:[{name,reason}]}` with `PostWebMessageAsJsonWithAdditionalObjects`. The page calls `getFile()` and
  feeds the Files into `addFiles` as if picked. Non-PDFs, folders and missing files are listed in `skipped` and shown in the
  status line. Picker and drag-drop are plain page behaviour (`AllowExternalDrop` is the WebView2 default).
- **Saving:** the page posts `{cmd:'prepareSave', name}` and clicks its blob link. `DownloadStarting` takes a deferral, the
  window procedure shows `IFileSaveDialog` (filter "PDF document (*.pdf)", `FOS_OVERWRITEPROMPT`, name = the announced name,
  folder = folder of the first command-line PDF, else Documents), sets `ResultFilePath` and `Handled = TRUE` (no Edge flyout),
  or `Cancel = TRUE`. The operation's `StateChanged` posts `{type:'saved', path}` / `{type:'save-failed', reason}`; a cancel posts
  `{type:'save-cancelled'}`. The page keeps its busy overlay until one of these arrives.
- **Interface changes** (desktop mode = `window.chrome?.webview`): "Save PDF" button, "then save." help text, Save wording in
  the 150 MB limit and "Page edits applied" messages, "Please keep this window open.", host messages handled in `app.js`;
  `addFiles(files, skipped)` appends skip messages to the status line. Plain browser behaviour is unchanged.
- **Self-test** (`--selftest <dir> [--save-to <file>]`): own profile `webview-selftest`, window on top and not activated,
  40 s backstop timer, `ui\selftest.js` (loaded only on that flag) drives the real UI, uses a self-test-only `testCdp` bridge
  command for real mouse input, and the host collects console errors/exceptions through DevTools (`Runtime`, `Log`) into
  `selftest.json`. Without `--selftest` the `--save-to` argument is ignored.
- Icon: `assets\make_icon.py` draws `assets\delta-pdf.ico` (16, 20, 24, 32, 40, 48, 64, 128, 256) from vector geometry; three
  geometry tiers (16-20, 24-32, 40+) so small sizes stay legible. `assets\preview\` (git-ignored) has PNGs and a contact sheet.

## Verified

Clean build; node syntax checks; file paths via a local HTTP server; the whole flow in the real window once (see above), including
overwriting an existing target file and the worker-fetch probe.

## Not verified

Visual look of the window and caption on screen (manager reviews), the real Save As dialog (the self-test saves without it),
the cancel path and the failure path (code reviewed, never executed), drag-drop of real files from Explorer, the picker, Explorer
"Open with" and dropping PDFs on the exe icon (the command-line path is what they use and is tested), the no-WebView2 message
box, running on Windows 10, huge PDFs, several windows at once, password/form PDFs (unchanged page behaviour).

## Next

1. Manager: visual review, git/GitHub, decide the license of Delta's code.
2. Optional: a "Delta PDF" entry in the Delta family; ask before registering "Open with" anywhere (the app writes nothing outside its data folder).

## Manager review (2026-12-08)

- Reviewed:
  - **Save As flow:** a deferral plus the dialog shown from the window procedure, with an overwrite prompt and a .pdf filter.
  - **Navigation guard:** only `https://` links leave the app, and dropped files can't navigate the page.
  - **Self-test-only switches:** `--save-to` is cleared unless `--selftest` is set, and `testCdp`/`selftestDone` refuse outside the self-test.
  - **Also checked:** the interface diff against the browser extension, and the icon at every size.
- **Added after the self-test:** a `PermissionRequested` handler that allows "multiple automatic downloads" for Delta PDF's own page only. Without it, a second save could be blocked and the page would keep waiting for a save result. It builds clean but no window run has exercised it yet.
- **Not verified on screen yet:**
  - the real Save As dialog: saving, cancelling, and a failed save;
  - saving twice in one session;
  - dropping files from Explorer;
  - the file picker.
