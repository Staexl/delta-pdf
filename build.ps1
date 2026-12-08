param(
    [switch]$Debug,
    [switch]$Dev,        # do not embed the interface: the executable loads ui\ from the folder above it
    [string]$OutputPath = 'build\DeltaPDF.exe'
)
# Builds Delta PDF 1.0: the WebView2 host in C and, unless -Dev is given, the whole interface (ui\) and
# WebView2Loader.dll embedded as resources: one portable executable.
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location -LiteralPath $projectRoot
try {
    $work = 'build'
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    $output = $OutputPath.Replace('\','/')
    $outputFolder = Split-Path -Parent $output
    if($outputFolder) { New-Item -ItemType Directory -Force -Path $outputFolder | Out-Null }
    $compiler = (Get-Command gcc -ErrorAction Stop).Source
    $optimization = if($Debug) { '-O0' } else { '-O2' }
    $flags = @('-std=c11',$optimization,'-g','-Wall','-Wextra','-Wno-unused-parameter','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-municode','-static-libgcc')
    $include = @('-Isrc','-Ithird_party/webview2/include')
    $loader = 'third_party/webview2/x64/WebView2Loader.dll'
    if(-not (Test-Path -LiteralPath $loader)) { throw "Missing $loader" }

    $ascii = New-Object System.Text.ASCIIEncoding
    $resourceLines = New-Object System.Collections.Generic.List[string]
    $resourceLines.Add('#include "src/app.rc"')
    if(-not $Dev) {
        if(-not (Test-Path -LiteralPath 'ui')) { throw 'ui\ does not exist; use -Dev or restore the interface.' }
        $uiRoot = (Resolve-Path -LiteralPath 'ui').Path
        $manifest = New-Object System.Text.StringBuilder
        $id = 300
        Get-ChildItem -LiteralPath $uiRoot -Recurse -File | Sort-Object FullName | ForEach-Object {
            $relative = $_.FullName.Substring($uiRoot.Length + 1).Replace('\','/')
            if($relative -match '[^\x20-\x7e]') { throw "Non-ASCII interface file name: $relative" }
            $resourceLines.Add("$id RCDATA `"ui/$relative`"")
            [void]$manifest.Append("$id`t$relative`n")
            $id++
        }
        [System.IO.File]::WriteAllText((Join-Path $projectRoot "$work/ui-manifest.txt"), $manifest.ToString(), $ascii)
        $resourceLines.Add("299 RCDATA `"$work/ui-manifest.txt`"")
        $resourceLines.Add("250 RCDATA `"$loader`"")
        Write-Host ("Embedding {0} interface files" -f ($id - 300))
    }
    [System.IO.File]::WriteAllLines((Join-Path $projectRoot "$work/app-full.rc"), $resourceLines, $ascii)
    & windres '-I.' '-Isrc' "$work/app-full.rc" '-O' 'coff' '-o' "$work/app.res"
    if($LASTEXITCODE -ne 0) { throw 'Resource compilation failed' }

    & $compiler @flags @include '-mwindows' 'src/main.c' 'src/host.c' 'src/json.c' "$work/app.res" '-o' $output `
        '-lole32' '-luuid' '-lshell32' '-lshlwapi' '-lcomdlg32' '-lcomctl32' '-luxtheme' '-ldwmapi' '-lgdi32' '-ladvapi32' '-lm'
    if($LASTEXITCODE -ne 0) { throw 'Application compilation failed' }
    if($Dev -and $outputFolder) { Copy-Item $loader (Join-Path $outputFolder 'WebView2Loader.dll') -Force }
    $size = (Get-Item -LiteralPath $output).Length
    Write-Host "Built $output ($size bytes)"
} finally { Pop-Location }
