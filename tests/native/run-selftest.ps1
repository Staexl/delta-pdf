# One window run of the real Delta PDF self-test (ui\selftest.js) against the exe with the interface embedded.
#   powershell -File tests\native\run-selftest.ps1 [-Exe build\DeltaPDF.exe]
# Opens ONE Delta PDF window for about 10-15 s (silent, no dialogs, own throwaway WebView profile
# %LOCALAPPDATA%\DeltaPDF\webview-selftest; the owner's profile is never touched). The PDFs are opened through the
# command-line path, the export is saved by the host to tests\out\saved.pdf (a junk file is pre-created there to check
# that saving overwrites). Afterwards node verifies the saved PDF.
param([string]$Exe = 'build\DeltaPDF.exe')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $root
$out = Join-Path $root 'tests\out'
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force -Path $out | Out-Null
node tests\make-pdfs.cjs $out
if ($LASTEXITCODE -ne 0) { throw 'could not generate the test PDFs' }
$saved = Join-Path $out 'saved.pdf'
Set-Content -Path $saved -Value 'junk that must be overwritten'
Remove-Item Env:DELTA_PDF_UI_DIR -ErrorAction SilentlyContinue
$exePath = if ([IO.Path]::IsPathRooted($Exe)) { $Exe } else { Join-Path $root $Exe }
$started = Get-Date
$arguments = @("`"$out\A.pdf`"", "`"$out\B.pdf`"", "`"$out\notes.txt`"", '--selftest', "`"$out\run`"", '--save-to', "`"$saved`"")
$app = Start-Process -FilePath $exePath -ArgumentList $arguments -PassThru
if (-not $app.WaitForExit(60000)) { Write-Host 'still running after 60 s; stopping it'; $app.Kill() }
Write-Host ("exit code {0} after {1:n1} s" -f $app.ExitCode, ((Get-Date) - $started).TotalSeconds)
$json = Join-Path $out 'run\selftest.json'
if (Test-Path $json) { Get-Content -Raw -Encoding UTF8 $json } else { Write-Host 'no selftest.json' }
if (Test-Path (Join-Path $out 'run\host.log')) { Write-Host '--- host.log ---'; Get-Content (Join-Path $out 'run\host.log') -Tail 40 }
if (Test-Path $saved) { Write-Host '--- verify saved.pdf ---'; node tests\verify-output.cjs $saved } else { Write-Host 'saved.pdf missing' }
