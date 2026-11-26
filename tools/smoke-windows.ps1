param(
    [string]$Executable = "",
    [string]$DiscImage = "",
    [switch]$ExperimentalCdService,
    [ValidateRange(1, 120)]
    [int]$Seconds = 20,
    [switch]$CaptureWindow
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
if (-not $Executable) {
    $buildRoot = if ($root.StartsWith("\\")) {
        Join-Path $env:LOCALAPPDATA "Suikoden5-PC\build"
    } else {
        Join-Path $root "build"
    }
    $Executable = Join-Path $buildRoot "windows-runtime\ps2xRuntime\FalenaReborn.exe"
}
$elf = Join-Path $root "private\game\SLUS_212.91"
if (-not (Test-Path $Executable) -or -not (Test-Path $elf)) {
    throw "The Windows executable and prepared game ELF must both exist."
}
$logs = Join-Path $root "private\logs"
New-Item -ItemType Directory -Force -Path $logs | Out-Null
$stdout = Join-Path $logs "boot-stdout.log"
$stderr = Join-Path $logs "boot-stderr.log"
$previousImage = [Environment]::GetEnvironmentVariable("SUIKODEN_DISC_IMAGE", "Process")
$previousService = [Environment]::GetEnvironmentVariable("SUIKODEN_EXPERIMENTAL_CDVD", "Process")
if ($DiscImage) {
    $env:SUIKODEN_DISC_IMAGE = (Resolve-Path -LiteralPath $DiscImage).ProviderPath
}
if ($ExperimentalCdService) { $env:SUIKODEN_EXPERIMENTAL_CDVD = "1" }
try {
    $process = Start-Process -FilePath $Executable -ArgumentList ('"{0}"' -f $elf) `
        -WorkingDirectory (Split-Path $Executable -Parent) -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
} finally {
    [Environment]::SetEnvironmentVariable("SUIKODEN_DISC_IMAGE", $previousImage, "Process")
    [Environment]::SetEnvironmentVariable("SUIKODEN_EXPERIMENTAL_CDVD", $previousService, "Process")
}
$null = $process.Handle
$timedOut = $false
try {
    if (-not $process.WaitForExit($Seconds * 1000)) {
        $timedOut = $true
        if ($CaptureWindow) {
            Add-Type -AssemblyName System.Drawing
            Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GameWindowCapture {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")]
    public static extern bool GetClientRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr window, IntPtr device, uint flags);
}
'@
            $process.Refresh()
            $window = $process.MainWindowHandle
            $rect = New-Object GameWindowCapture+Rect
            if ($window -eq [IntPtr]::Zero -or -not $process.Responding -or
                -not [GameWindowCapture]::GetClientRect($window, [ref]$rect)) {
                Write-Warning "No responsive game window available for capture."
            } else {
                $bitmap = New-Object System.Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
                try {
                    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
                    $device = $graphics.GetHdc()
                    try {
                        if (-not [GameWindowCapture]::PrintWindow($window, $device, 3)) {
                            throw "Game-window capture failed."
                        }
                    } finally {
                        $graphics.ReleaseHdc($device)
                        $graphics.Dispose()
                    }
                    $bitmap.Save((Join-Path $logs "boot-window.png"), [System.Drawing.Imaging.ImageFormat]::Png)
                } finally {
                    $bitmap.Dispose()
                }
            }
        }
        Stop-Process -Id $process.Id
        $process.WaitForExit()
    }
    $result = [ordered]@{
        pid = $process.Id
        executable = $Executable
        timeoutSeconds = $Seconds
        timedOut = $timedOut
        exitCode = $process.ExitCode
        note = "Bounded boot probe only. A live process or zero exit code does not prove playability."
    }
    $result | ConvertTo-Json | Set-Content (Join-Path $logs "boot-result.json") -Encoding UTF8
    $result | ConvertTo-Json | Write-Host
} finally {
    if (-not $process.HasExited) { Stop-Process -Id $process.Id }
    $process.Dispose()
}
if ($timedOut) { throw "Boot probe reached its time limit; inspect the logs and verify the display." }
if ($result.exitCode -ne 0) { throw "Runtime exited unsuccessfully; inspect the boot logs." }
