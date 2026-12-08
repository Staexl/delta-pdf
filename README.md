# Delta PDF

A small Windows program for working with PDFs: merge several files, put pages in order, delete pages, and erase
image areas from a page. It is one portable executable, `DeltaPDF.exe`: a native C window around the Delta PDF web
interface (Microsoft Edge WebView2), with the interface and the loader DLL embedded. It is the same architecture as
Delta Player.

## Download

Get `DeltaPDF.exe` from the [latest release](https://github.com/Staexl/delta-pdf/releases/latest) and run it; nothing is installed. It needs Windows 10 or 11 (64-bit) with the Microsoft Edge WebView2 Runtime, which Windows 11 already has. The program is not code-signed, so SmartScreen may warn on first start. To check the download, compare `Get-FileHash DeltaPDF.exe` with the release's `SHA256SUMS.txt`.

## Features

- Open one or more PDFs: Choose PDFs, drag and drop onto the window, "Open with" / drop onto the exe icon, or pass
  paths on the command line (`DeltaPDF.exe a.pdf b.pdf`). Anything that is not a PDF is skipped with a message.
- Merge documents, drag pages (or use the move buttons) into order, delete pages, undo and redo.
- Erase an image area: draw rectangles over the part of a page to remove; the page is then rebuilt as an image.
- Save PDF: a normal Windows Save As dialog (PDF filter, overwrite prompt). The window then says
  "Saved to <file name>", "Save cancelled", or why saving failed. It never claims success before Windows confirms.
- Several windows can be open at once; each launch is its own window.

## Privacy

Files never leave your device. The program does no network requests of its own; PDFs are read locally, edited in
memory and written only where you choose in the Save As dialog. There is no telemetry, no installer and no registry
use. The only folder it writes to is its own data folder, `%LOCALAPPDATA%\DeltaPDF`: the WebView2 profile (`webview\`), a
copy of `WebView2Loader.dll` (`runtime\`) and the window position (`window.dat`). The interface is served from inside
the executable. Delete that folder to remove every trace; version 1.0.0 also left a `ui-1.0.0-<hash>\` folder there
that nothing uses any more.

## Portable use

Copy `DeltaPDF.exe` anywhere and run it. It needs the Microsoft Edge WebView2 Runtime, which is part of Windows 11 and
of current Windows 10 updates; if it is missing the program says so and points to Microsoft's download page.

## Build

Requirements: gcc (MinGW-w64, for example WinLibs) and `windres` on PATH, PowerShell.

```
powershell -File build.ps1            # build\DeltaPDF.exe, interface + WebView2Loader.dll embedded
powershell -File build.ps1 -Dev       # no embedding; the exe loads ui\ from the folder above build\
```

Environment variables for development: `DELTA_PDF_UI_DIR=<folder>` serves that folder instead of the embedded
interface, `DELTA_PDF_DEVTOOLS=1` turns on DevTools and browser keys, `DELTA_PDF_LOG=1` writes
`%LOCALAPPDATA%\DeltaPDF\host.log`.

## Test

```
node --check ui\app.js                                # (as a module: node --input-type=module --check < ui\app.js)
powershell -File tests\native\run-selftest.ps1        # opens ONE window for ~5-15 s, silent, own throwaway profile
```

The self-test generates test PDFs (A1-A3, B1-B2) with the bundled pdf-lib, opens them through the command-line path,
checks that thumbnails render, merges, moves, deletes, erases an area with a real mouse drag, saves through the host
(no dialog; the host writes to a temp path), collects console errors, and finishes by verifying the saved PDF's page
count and order with `tests\verify-output.cjs`. `ui\selftest.js` only loads when the host is started with `--selftest`.

## Layout

```
src\        host (main.c, host.c), json.c/h (UTF-16 JSON), wv2.h, app.rc, manifest
ui\         the web interface (index.html, app.js, style.css, icons\, lib\ = pdf.js + pdf-lib), selftest.js
assets\     delta-pdf.ico and make_icon.py (draws it from vector geometry at every size)
third_party\webview2\   Microsoft WebView2 SDK headers + x64 loader (license and notice inside)
tests\      self-test runner, PDF generator, output verifier
docs\       HANDOFF.md
```

## Third-party software

- pdf.js 5.6.205 (Mozilla), Apache-2.0: `ui\lib\LICENSE-pdfjs.txt`, wasm decoders carry their own licenses in `ui\lib\wasm\`,
  fonts in `ui\lib\standard_fonts\` (Foxit, Liberation).
- pdf-lib 1.17.1, MIT: `ui\lib\LICENSE-pdf-lib.md`.
- Microsoft Edge WebView2 SDK 1.0.4314.35 (BSD-style license): `third_party\webview2\LICENSE.txt` and `NOTICE.txt`.

## License

The license for Delta's own code has not been chosen yet; that is the owner's decision. Until then, all rights to
the Delta code are reserved.
