# Starts the game built by setup.ps1 with the disc image it remembered (.setup.json). Play.bat runs it.
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$statePath = Join-Path $root ".setup.json"
$exe = Join-Path $root "build\windows-runtime\ps2xRuntime\FalenaReborn.exe"
$elf = Join-Path $root "private\game\SLUS_212.91"
if (-not (Test-Path $statePath) -or -not (Test-Path $exe) -or -not (Test-Path $elf)) {
    Write-Host "The game is not built yet: run setup.ps1 first." -ForegroundColor Red
    exit 1
}
$iso = (Get-Content $statePath -Raw | ConvertFrom-Json).iso
if (-not (Test-Path -LiteralPath $iso)) {
    Write-Host "Your disc image is no longer at $iso. Run setup.ps1 -Iso with its new path." -ForegroundColor Red
    exit 1
}
# The runtime reads the disc through the image, and the disc's own CD service (private\iop).
$env:SUIKODEN_DISC_IMAGE = $iso
$env:SUIKODEN_EXPERIMENTAL_CDVD = "1"
# The game's output goes to logs\play-<date>.out / .err (the setup window's "Collect logs" zips them
# for bug reports); the 10 newest runs are kept.
$logs = Join-Path $root "logs"
New-Item -ItemType Directory -Force $logs | Out-Null
$stamp = Get-Date -Format "yyyy-MM-dd_HH-mm-ss"
$process = Start-Process -FilePath $exe -ArgumentList ('"{0}"' -f $elf) -WorkingDirectory (Split-Path $exe) -PassThru -Wait `
    -RedirectStandardOutput (Join-Path $logs "play-$stamp.out") -RedirectStandardError (Join-Path $logs "play-$stamp.err")
Get-ChildItem $logs -Filter "play-*.out" | Sort-Object Name -Descending | Select-Object -Skip 10 | ForEach-Object {
    Remove-Item $_.FullName, ($_.FullName -replace '\.out$', '.err') -ErrorAction SilentlyContinue
}
exit $process.ExitCode
