# Prints the user guide (guide_en.html, guide_ru.html, guide_ja.html) to PDF with Microsoft Edge in headless mode.
#   powershell -ExecutionPolicy Bypass -File build_guide.ps1 [-Out <folder>] [-Language en|ru|ja|all]
# The PDFs go to ..\..\package by default, beside README.txt, so that the release package carries them.
param(
    [string]$Out = (Join-Path $PSScriptRoot '..\..\package'),
    [ValidateSet('all', 'en', 'ru', 'ja')]
    [string]$Language = 'all'
)

$ErrorActionPreference = 'Stop'
$edge = @(
    "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe",
    "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe"
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $edge) {
    throw 'Microsoft Edge was not found.'
}

$Out = (New-Item -ItemType Directory -Force -Path $Out).FullName
$profile = Join-Path $env:TEMP 'atavachron-guide-edge'
$editions = @{ 'en' = 'Atavachron-User-Guide-EN.pdf'; 'ru' = 'Atavachron-User-Guide-RU.pdf'; 'ja' = 'Atavachron-User-Guide-JA.pdf' }

$selected = if ($Language -eq 'all') { $editions.Keys } else { $Language.ToLowerInvariant() }
foreach ($edition in $selected) {
    $page = Join-Path $PSScriptRoot "guide_$edition.html"
    $pdf = Join-Path $Out $editions[$edition]
    $url = 'file:///' + ($page -replace '\\', '/')
    if (Test-Path $pdf) {
        Remove-Item $pdf
    }
    $arguments = @(
        '--headless=new',
        '--disable-gpu',
        '--no-first-run',
        "--user-data-dir=`"$profile`"",
        '--no-pdf-header-footer',
        '--virtual-time-budget=5000',
        "--print-to-pdf=`"$pdf`"",
        "`"$url`""
    )
    $process = Start-Process -FilePath $edge -ArgumentList $arguments -Wait -PassThru -WindowStyle Hidden
    if (-not (Test-Path $pdf)) {
        throw "Edge did not write $pdf (exit code $($process.ExitCode))."
    }
    $size = [math]::Round((Get-Item $pdf).Length / 1MB, 2)
    Write-Output "$pdf  ($size MB)"
}
