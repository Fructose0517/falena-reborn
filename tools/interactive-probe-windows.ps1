param(
    [Parameter(Mandatory = $true)][string]$Executable,
    [Parameter(Mandatory = $true)][string]$DiscImage,
    # Steps, comma-separated: "wait:SECONDS", "cap:NAME", "key:NAME[:MS]".
    # Keys: ENTER (Start), X (Cross), C (Circle), V (Triangle), Z (Square), TAB (Select),
    # UP, DOWN, LEFT, RIGHT.
    [Parameter(Mandatory = $true)][string]$Steps,
    [string]$OutputDir = "",
    # Print the EE scheduler snapshot every two seconds (SUIKODEN_EE_SAMPLE=1).
    [switch]$SampleEe,
    # Comma-separated guest addresses to wrap with the call tracer (SUIKODEN_TRACE_CALLS).
    [string]$TraceCalls = "",
    # Seconds after launch at which to dump the display framebuffers to $OutputDir.
    [string]$VramDumpAt = "",
    [switch]$RawVramDump,
    # Seconds after launch at which to print the GS event history (SUIKODEN_GS_HISTORY_AT).
    [string]$GsHistoryAt = "",
    # Print IOP thread state every two emulated seconds (SUIKODEN_IOP_SAMPLE=1).
    [switch]$SampleIop,
    # Comma-separated IOP addresses whose words the IOP sampler prints (SUIKODEN_IOP_WATCH).
    [string]$IopWatch = "",
    # Comma-separated EE addresses; the EE sampler prints four words at each (SUIKODEN_EE_WATCH).
    [string]$EeWatch = "",
    # "START,DURATION" seconds for the host sampling profiler (SUIKODEN_HOST_PROFILE).
    [string]$HostProfile = "",
    # Comma-separated EE I/O register addresses printed by the EE sampler (SUIKODEN_EE_IO_WATCH).
    [string]$EeIoWatch = "",
    # Log every disc sector request from the IOP CD service and EE sceCdRead (SUIKODEN_CD_LOG=1).
    [switch]$CdLog,
    # Print per-microprogram VU1 call/cycle statistics every two seconds (SUIKODEN_VU1_STATS=1).
    [switch]$Vu1Stats,
    # Emulated-speed multiplier 1-16 (SUIKODEN_SPEED); wait steps stay wall-clock.
    [int]$Speed = 0,
    # Steps run inside the game on emulated time (SUIKODEN_INPUT_SCRIPT); captures
    # go to $OutputDir. Use host steps "waitexit:SECONDS" to wait for its quit step.
    [string]$InGameSteps = "",
    # "START,DURATION" emulated seconds: write every GS event to $OutputDir/gs-trace.txt.
    [string]$GsTrace = "",
    # Print VIF1 UNPACK form statistics every two seconds (SUIKODEN_VIF_LOG=1).
    [switch]$VifLog,
    # "SECONDS[,COUNT]": VU1 memory/registers before and after MSCALs, to $OutputDir.
    [string]$Vu1Snapshot = "",
    # "ADDR,SIZE": log translated stores into that EE range (SUIKODEN_EE_WRITE_WATCH).
    [string]$WriteWatch = "",
    # Emulated second at which the write watch is armed (SUIKODEN_EE_WRITE_WATCH_AT).
    [string]$WriteWatchAt = "",
    # Comma-separated guest words printed with each write-watch hit (SUIKODEN_EE_WRITE_WATCH_SHOW).
    [string]$WriteWatchShow = "",
    # Hex 32-bit words; only write-watch hits storing one of them are reported (SUIKODEN_EE_WRITE_WATCH_VALUES).
    [string]$WriteWatchValues = "",
    # "ADDR,SIZE": report each guest PC that loads from this range (SUIKODEN_EE_READ_WATCH).
    [string]$ReadWatch = "",
    # "START,DURATION" emulated seconds: record raw GIF packets to $OutputDir/gs-packets.bin.
    [string]$GsRecord = "",
    # "START,DURATION" emulated seconds: every presented frame to $OutputDir/present-frames.bin.
    [string]$PresentDump = "",
    # "SECONDS,COUNT": record COUNT VU1 calls to $OutputDir/vu1-corpus.bin (tests/vu1-replay.cpp).
    [string]$Vu1Corpus = "",
    # Emulated second until which VU1 programs are skipped (SUIKODEN_FAST_UNTIL).
    [string]$FastUntil = "",
    # Emulated seconds at which the EE RAM is dumped (SUIKODEN_EE_DUMP_AT).
    [string]$EeDump = "",
    # Log every VIF1/GIF DMA chain walk (SUIKODEN_DMA_LOG=1).
    [switch]$DmaLog
)

# Drives a bounded interactive session for diagnosis: posts key messages to the
# game window (no focus change) and captures only its client area. A capture is
# evidence of what was drawn, not proof of correct behavior.
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot "lane.ps1") # in a work lane, private\ is the main checkout's
$shared = (Get-FalenaLane $root).Shared
if (-not $OutputDir) { $OutputDir = Join-Path $shared "private\logs\interactive" }
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
# The prepared disc's boot ELF, as tools/play.ps1 reads it (the European disc boots SLES_540.87;
# preparations before the EU disc have no "boot" and are US).
$boot = "SLUS_212.91"
$manifest = Join-Path $shared "private\game\disc-manifest.json"
if (Test-Path -LiteralPath $manifest) {
    $prepared = (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json)
    if ($prepared.PSObject.Properties["boot"] -and $prepared.boot -in @("SLUS_212.91", "SLES_540.87")) {
        $boot = $prepared.boot
    }
}
$elf = Join-Path $shared "private\game\$boot"
if (-not (Test-Path (Join-Path $shared "private\iop\CDVDFSV.IRX"))) {
    throw "Extract the disc CD service first (tools/project.py extract-iop-cdvdfsv)."
}

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GameWindow {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr w, out Rect r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr w, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w, uint msg, IntPtr wp, IntPtr lp);
}
'@

# Virtual key, scan code, extended flag (GLFW maps keys from the scan code).
$keys = @{
    ENTER = @(0x0D, 0x1C, $false); X = @(0x58, 0x2D, $false); C = @(0x43, 0x2E, $false)
    V = @(0x56, 0x2F, $false); Z = @(0x5A, 0x2C, $false); TAB = @(0x09, 0x0F, $false)
    UP = @(0x26, 0x48, $true); DOWN = @(0x28, 0x50, $true)
    LEFT = @(0x25, 0x4B, $true); RIGHT = @(0x27, 0x4D, $true)
}

$previous = @{
    image = $env:SUIKODEN_DISC_IMAGE; cdvd = $env:SUIKODEN_EXPERIMENTAL_CDVD
    sample = $env:SUIKODEN_EE_SAMPLE; trace = $env:SUIKODEN_TRACE_CALLS
}
if ($SampleEe) { $env:SUIKODEN_EE_SAMPLE = "1" }
if ($TraceCalls) { $env:SUIKODEN_TRACE_CALLS = $TraceCalls }
$previous.dumpDir = $env:SUIKODEN_VRAM_DUMP_DIR; $previous.dumpAt = $env:SUIKODEN_VRAM_DUMP_AT
$previous.rawVram = $env:SUIKODEN_RAW_GS_VRAM_DUMP
$previous.gsHistory = $env:SUIKODEN_GS_HISTORY_AT
$previous.iopSample = $env:SUIKODEN_IOP_SAMPLE
if ($SampleIop) { $env:SUIKODEN_IOP_SAMPLE = "1" }
$previous.iopWatch = $env:SUIKODEN_IOP_WATCH
if ($IopWatch) { $env:SUIKODEN_IOP_WATCH = $IopWatch }
$previous.eeWatch = $env:SUIKODEN_EE_WATCH
if ($EeWatch) { $env:SUIKODEN_EE_WATCH = $EeWatch }
$previous.hostProfile = $env:SUIKODEN_HOST_PROFILE
if ($HostProfile) { $env:SUIKODEN_HOST_PROFILE = $HostProfile }
$previous.eeIoWatch = $env:SUIKODEN_EE_IO_WATCH
if ($EeIoWatch) { $env:SUIKODEN_EE_IO_WATCH = $EeIoWatch }
if ($GsHistoryAt) { $env:SUIKODEN_GS_HISTORY_AT = $GsHistoryAt }
if ($VramDumpAt) {
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
    $env:SUIKODEN_VRAM_DUMP_AT = $VramDumpAt
}
if ($RawVramDump) { $env:SUIKODEN_RAW_GS_VRAM_DUMP = "1" }
$previous.cdLog = $env:SUIKODEN_CD_LOG
if ($CdLog) { $env:SUIKODEN_CD_LOG = "1" }
$previous.vu1Stats = $env:SUIKODEN_VU1_STATS
if ($Vu1Stats) { $env:SUIKODEN_VU1_STATS = "1" }
$previous.speed = $env:SUIKODEN_SPEED
if ($Speed -gt 0) { $env:SUIKODEN_SPEED = "$Speed" }
$previous.gsTrace = $env:SUIKODEN_GS_TRACE_AT
if ($GsTrace) {
    $env:SUIKODEN_GS_TRACE_AT = $GsTrace
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$previous.vu1Snapshot = $env:SUIKODEN_VU1_SNAPSHOT_AT
if ($Vu1Snapshot) {
    $env:SUIKODEN_VU1_SNAPSHOT_AT = $Vu1Snapshot
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$previous.dmaLog = $env:SUIKODEN_DMA_LOG
if ($DmaLog) { $env:SUIKODEN_DMA_LOG = "1" }
$previous.writeWatch = $env:SUIKODEN_EE_WRITE_WATCH
if ($WriteWatch) { $env:SUIKODEN_EE_WRITE_WATCH = $WriteWatch }
$previous.writeWatchAt = $env:SUIKODEN_EE_WRITE_WATCH_AT
if ($WriteWatchAt) { $env:SUIKODEN_EE_WRITE_WATCH_AT = $WriteWatchAt }
$previous.writeWatchShow = $env:SUIKODEN_EE_WRITE_WATCH_SHOW
if ($WriteWatchShow) { $env:SUIKODEN_EE_WRITE_WATCH_SHOW = $WriteWatchShow }
if ($WriteWatchValues) { $env:SUIKODEN_EE_WRITE_WATCH_VALUES = $WriteWatchValues }
if ($ReadWatch) { $env:SUIKODEN_EE_READ_WATCH = $ReadWatch }
$previous.gsRecord = $env:SUIKODEN_GS_RECORD_AT
if ($GsRecord) {
    $env:SUIKODEN_GS_RECORD_AT = $GsRecord
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$previous.presentDump = $env:SUIKODEN_PRESENT_DUMP_AT
if ($PresentDump) {
    $env:SUIKODEN_PRESENT_DUMP_AT = $PresentDump
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$previous.eeDump = $env:SUIKODEN_EE_DUMP_AT
if ($EeDump) { $env:SUIKODEN_EE_DUMP_AT = $EeDump }
$previous.fastUntil = $env:SUIKODEN_FAST_UNTIL
if ($FastUntil) { $env:SUIKODEN_FAST_UNTIL = $FastUntil }
$previous.vu1Corpus = $env:SUIKODEN_VU1_CORPUS_AT
if ($Vu1Corpus) {
    $env:SUIKODEN_VU1_CORPUS_AT = $Vu1Corpus
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$previous.vifLog = $env:SUIKODEN_VIF_LOG
if ($VifLog) { $env:SUIKODEN_VIF_LOG = "1" }
$previous.inputScript = $env:SUIKODEN_INPUT_SCRIPT
if ($InGameSteps) {
    $env:SUIKODEN_INPUT_SCRIPT = $InGameSteps
    $env:SUIKODEN_VRAM_DUMP_DIR = (Resolve-Path -LiteralPath $OutputDir).ProviderPath
}
$env:SUIKODEN_DISC_IMAGE = (Resolve-Path -LiteralPath $DiscImage).ProviderPath
$env:SUIKODEN_EXPERIMENTAL_CDVD = "1"
try {
    $process = Start-Process -FilePath $Executable -ArgumentList ('"{0}"' -f $elf) `
        -WorkingDirectory (Split-Path $Executable -Parent) -PassThru `
        -RedirectStandardOutput (Join-Path $OutputDir "stdout.log") `
        -RedirectStandardError (Join-Path $OutputDir "stderr.log")
} finally {
    $env:SUIKODEN_DISC_IMAGE = $previous.image
    $env:SUIKODEN_EXPERIMENTAL_CDVD = $previous.cdvd
    $env:SUIKODEN_EE_SAMPLE = $previous.sample
    $env:SUIKODEN_TRACE_CALLS = $previous.trace
    $env:SUIKODEN_VRAM_DUMP_DIR = $previous.dumpDir
    $env:SUIKODEN_VRAM_DUMP_AT = $previous.dumpAt
    $env:SUIKODEN_RAW_GS_VRAM_DUMP = $previous.rawVram
    $env:SUIKODEN_GS_HISTORY_AT = $previous.gsHistory
    $env:SUIKODEN_IOP_SAMPLE = $previous.iopSample
    $env:SUIKODEN_IOP_WATCH = $previous.iopWatch
    $env:SUIKODEN_EE_WATCH = $previous.eeWatch
    $env:SUIKODEN_HOST_PROFILE = $previous.hostProfile
    $env:SUIKODEN_EE_IO_WATCH = $previous.eeIoWatch
    $env:SUIKODEN_CD_LOG = $previous.cdLog
    $env:SUIKODEN_VU1_STATS = $previous.vu1Stats
    $env:SUIKODEN_SPEED = $previous.speed
    $env:SUIKODEN_INPUT_SCRIPT = $previous.inputScript
    $env:SUIKODEN_GS_TRACE_AT = $previous.gsTrace
    $env:SUIKODEN_VIF_LOG = $previous.vifLog
    $env:SUIKODEN_GS_RECORD_AT = $previous.gsRecord
    $env:SUIKODEN_PRESENT_DUMP_AT = $previous.presentDump
    $env:SUIKODEN_VU1_CORPUS_AT = $previous.vu1Corpus
    $env:SUIKODEN_FAST_UNTIL = $previous.fastUntil
    $env:SUIKODEN_EE_DUMP_AT = $previous.eeDump
    $env:SUIKODEN_VU1_SNAPSHOT_AT = $previous.vu1Snapshot
    $env:SUIKODEN_EE_WRITE_WATCH = $previous.writeWatch
    $env:SUIKODEN_EE_WRITE_WATCH_AT = $previous.writeWatchAt
    $env:SUIKODEN_EE_WRITE_WATCH_SHOW = $previous.writeWatchShow
    $env:SUIKODEN_DMA_LOG = $previous.dmaLog
}
$null = $process.Handle
$clock = [Diagnostics.Stopwatch]::StartNew()

function Get-Window {
    $process.Refresh()
    if ($process.HasExited) { throw "Game exited early with code $($process.ExitCode)." }
    return $process.MainWindowHandle
}

function Send-Key([string]$name, [int]$holdMs) {
    $spec = $keys[$name.ToUpperInvariant()]
    if (-not $spec) { throw "Unknown key '$name'." }
    $window = Get-Window
    $scan = [int64]$spec[1] -shl 16
    if ($spec[2]) { $scan = $scan -bor (1 -shl 24) }
    $down = [IntPtr]($scan -bor 1)
    $up = [IntPtr]($scan -bor 1 -bor (1 -shl 30) -bor (1 -shl 31))
    [void][GameWindow]::PostMessage($window, 0x0100, [IntPtr]$spec[0], $down)
    Start-Sleep -Milliseconds $holdMs
    [void][GameWindow]::PostMessage($window, 0x0101, [IntPtr]$spec[0], $up)
}

function Save-Capture([string]$name) {
    $window = Get-Window
    $rect = New-Object GameWindow+Rect
    if ($window -eq [IntPtr]::Zero -or -not [GameWindow]::GetClientRect($window, [ref]$rect)) {
        Write-Warning "No game window to capture for $name."
        return
    }
    $width = $rect.Right - $rect.Left
    $height = $rect.Bottom - $rect.Top
    if ($width -le 0 -or $height -le 0) {
        Write-Warning ("Invalid game window client size {0}x{1}; skipping capture for {2}." -f $width, $height, $name)
        return
    }
    $bitmap = New-Object System.Drawing.Bitmap $width, $height
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $dc = $graphics.GetHdc()
    try { [void][GameWindow]::PrintWindow($window, $dc, 3) }
    finally { $graphics.ReleaseHdc($dc); $graphics.Dispose() }
    $file = Join-Path $OutputDir ("{0}.png" -f $name)
    $bitmap.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    Write-Host ("{0,7:N1}s capture {1}" -f $clock.Elapsed.TotalSeconds, $file)
}

try {
    foreach ($step in $Steps.Split(",")) {
        $parts = $step.Trim().Split(":")
        switch ($parts[0].ToLowerInvariant()) {
            "wait" { Start-Sleep -Milliseconds ([int]([double]$parts[1] * 1000)) }
            "cap" { Save-Capture $parts[1] }
            "waitexit" {
                $null = $process.WaitForExit([int]([double]$parts[1] * 1000))
                Write-Host ("{0,7:N1}s game exited={1}" -f $clock.Elapsed.TotalSeconds, $process.HasExited)
            }
            "key" {
                $hold = if ($parts.Count -gt 2) { [int]$parts[2] } else { 150 }
                Send-Key $parts[1] $hold
                Write-Host ("{0,7:N1}s key {1}" -f $clock.Elapsed.TotalSeconds, $parts[1])
            }
            default { throw "Unknown step '$step'." }
        }
    }
} finally {
    if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
}
