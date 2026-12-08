<#
.SYNOPSIS
    Builds Suikoden V for Windows from your own disc (US SLUS-21291 or EU SLES-54087). Run it again:
    finished steps are kept, so an interrupted setup carries on.

.DESCRIPTION
    1. Checks what the build needs: Git, Python, and Visual Studio Build Tools 2026 with the C++
       tools, their CMake component, the MSVC toolset every build uses and clang-cl (tools\toolchain.ps1). It
       lists what is missing with its download size; -InstallPrerequisites installs it: Git as a
       portable copy in .tools\mingit when the PC has none, Python always as this project's own
       portable copy in .tools\python (the pinned version; the PC's Python is not used), Visual
       Studio with winget (Build Tools is several GB; an existing 2026 install only gets the missing
       parts added, the Windows SDK included, and an interrupted one is finished first). Without it the script says what to install and stops.
    2. Builds the game: fetches the recompiler (PS2Recomp, pinned, with this project's patches) and
       the GPU renderer, builds the recompiler, checks and extracts your disc,
       recompiles the game's code from the shipped address lists (address-lists\) and builds
       FalenaReborn.exe. The first run takes about 25 minutes on an 8-core PC; later runs only redo what
       changed.
    3. Remembers the disc path in .setup.json for Play.bat.
    -ImportCard <Mcd001.ps2>: copies the Suikoden V saves of a PCSX2 memory card into the game's card
    (saves already there are kept).
    -HdPack <archive|url|default>: installs the PCSX2 HD texture pack into
    %LOCALAPPDATA%\Falena-Reborn\textures (a .7z/.zip you downloaded, a download link, or "default"
    for its author's link in hd-pack.json); skipped when a pack is already there.
    -JapaneseIso <Japanese disc image>: builds the Japanese voices, dialogue and movies (Gensou Suikoden V, SLPM-66286)
    into %LOCALAPPDATA%\Falena-Reborn\voices\ja; PC Settings > Voices switches the language.

    Everything made from your disc stays on this PC (private\, build\; both git-ignored). Never share
    or upload them.

.EXAMPLE
    .\setup.ps1 -Iso "D:\Games\Suikoden V (USA).iso" -InstallPrerequisites
#>
param(
    [string]$Iso = "",
    [switch]$InstallPrerequisites,
    [switch]$CheckOnly,             # only check the build tools (no disc needed); exit 0 when all are there
    [string]$ImportCard = "",       # a PCSX2 / PS2 memory card image (.ps2): its Suikoden V saves go into the game's card
    [string]$HdPack = "",           # the HD texture pack: an archive, a URL, or "default" (hd-pack.json)
    [string]$JapaneseIso = "",      # the Japanese disc image: its voices replace the English ones
    # parallel compile jobs; capped below by the PC's memory (issue #5: 30 on a 32-thread CPU
    # stopped the v0.1.0 build, whose build script took at most 16)
    [ValidateRange(1, 1024)][int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 2)
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

# A compile job of the generated code takes about 0.7 GB on average and up to 2.2 GB (one file),
# the link 2 GB (DEVLOG "Build jobs"): at most one job per GB of memory beyond 4 GB, and 64.
try {
    $memoryGb = [int][Math]::Floor((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
} catch {
    $memoryGb = 0
}
$requestedJobs = $Jobs
if ($memoryGb -gt 0) { $Jobs = [Math]::Min($Jobs, [Math]::Max(1, $memoryGb - 4)) }
$Jobs = [Math]::Min($Jobs, 64)
$root = $PSScriptRoot
Set-Location $root
# (PYTHONHOME/PYTHONPATH left by another program point every Python at the wrong standard library:
# "Could not find platform independent libraries <prefix>"; this process and the build ignore them,
# and the PC's per-user packages of the same Python version: DEVLOG "Portable Python")
foreach ($name in @("PYTHONHOME", "PYTHONPATH")) {
    if (Test-Path "Env:$name") { Write-Host "Ignoring $name for the build."; Remove-Item "Env:$name" }
}
$env:PYTHONNOUSERSITE = "1"
. (Join-Path $root "tools\toolchain.ps1") # the pinned compiler and tool versions
$statePath = Join-Path $root ".setup.json"
$started = Get-Date

# FALENA_SETUP_MACHINE=1 (the setup window, launcher/): extra lines it reads, written to stdout:
# "@@STEP <id>" when a step starts, "@@MISSING <name>|<size>" per missing tool, "@@FAIL <text>".
$machine = $env:FALENA_SETUP_MACHINE -eq "1"
# (The console keeps its OEM code page: under UTF-8, CMake writes MSVC's localized /showIncludes
# prefix with the wrong bytes and Ninja loses header dependencies. The window decodes each line
# as UTF-8 or OEM; DEVLOG "Clean-PC install test".)
function Step([string]$text, [string]$id = "") {
    if ($machine -and $id) { Write-Output "@@STEP $id" }
    Write-Host ("[{0:mm\:ss}] {1}" -f ((Get-Date) - $started), $text) -ForegroundColor Cyan
}
function Fail([string]$text) {
    if ($machine) { Write-Output "@@FAIL $text" }
    Write-Host $text -ForegroundColor Red
    exit 1
}
function Invoke-Checked([scriptblock]$command, [string]$what) {
    & $command
    if ($LASTEXITCODE -ne 0) {
        $again = if ($machine) { "try again" } else { "run setup.ps1 again" }
        Fail "$what failed (exit code $LASTEXITCODE). Fix the problem above, then $again."
    }
}

# --- 1. Prerequisites -------------------------------------------------------------------------------
function Update-Path {
    $machine = [Environment]::GetEnvironmentVariable("Path", "Machine")
    $user = [Environment]::GetEnvironmentVariable("Path", "User")
    # (WindowsApps holds winget's alias; it is in the user Path once App Installer has run)
    $env:Path = "$machine;$user;$env:LOCALAPPDATA\Microsoft\WindowsApps"
    # (the portable Git below, for this script and the build it starts; Windows' Path is not changed)
    $portableCmd = Join-Path $portableGit "cmd"
    if (Test-Path (Join-Path $portableCmd "git.exe")) { $env:Path += ";$portableCmd" }
}
# Git: an installed Git is used when there is one; otherwise MinGit, Git for Windows' portable
# build for applications (about 40 MB, no installer, no administrator rights), is unpacked into
# .tools\mingit next to this script. Pinned release, SHA-256 from its GitHub release page.
$portableGit = Join-Path $root ".tools\mingit"
$minGit = @{
    "x64"   = @("MinGit-2.56.1-64-bit.zip", "4a92850b6e917da4fd010669b614b55dccf5b0ec333a534cc4be4700dfefdafd")
    "arm64" = @("MinGit-2.56.1-arm64.zip", "96571e442e90523a90e5fd8661b4c4e43bc192910f3c6db938816e6955b4cc8c")
}
function Install-PortableGit {
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq "ARM64") { "arm64" } else { "x64" }
    $name, $expected = $minGit[$arch]
    $url = "https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.1/$name"
    $zip = Join-Path ([IO.Path]::GetTempPath()) $name
    $unpacked = "$portableGit.partial"
    $oldProgress = $ProgressPreference
    $ProgressPreference = "SilentlyContinue" # (the progress bar makes Invoke-WebRequest very slow)
    try {
        Write-Host "Downloading $name"
        Invoke-WebRequest $url -OutFile $zip -UseBasicParsing
        if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $expected.ToUpperInvariant()) {
            Fail "The downloaded $name does not match its published checksum. Try again later."
        }
        Remove-Item $unpacked, $portableGit -Recurse -Force -ErrorAction SilentlyContinue
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, $unpacked)
        Move-Item $unpacked $portableGit
    }
    catch {
        Fail "Git could not be downloaded: $($_.Exception.Message) Check the internet connection, or install Git for Windows yourself, then try again."
    }
    finally {
        $ProgressPreference = $oldProgress
        Remove-Item $zip -Force -ErrorAction SilentlyContinue
    }
    Update-Path
}
# winget comes with App Installer on Windows 10 21H2+ and 11, but some PCs lack it (Windows
# Sandbox, LTSC editions, systems where it was removed or never updated). Microsoft publishes it as a
# signed package on GitHub that installs for this user without administrator rights: its
# dependencies (VCLibs, Windows App Runtime) first, then App Installer. SHA-256 checked against the
# release's own hash files; Add-AppxPackage checks Microsoft's signature.
function Install-Winget {
    $base = "https://github.com/microsoft/winget-cli/releases/latest/download"
    $arch = switch ($env:PROCESSOR_ARCHITECTURE) { "ARM64" { "arm64" } "x86" { "x86" } default { "x64" } }
    $dir = Join-Path ([IO.Path]::GetTempPath()) "falena-winget"
    New-Item -ItemType Directory -Force $dir | Out-Null
    $oldProgress = $ProgressPreference
    $ProgressPreference = "SilentlyContinue" # (the progress bar makes Invoke-WebRequest very slow)
    try {
        foreach ($name in "DesktopAppInstaller_Dependencies", "Microsoft.DesktopAppInstaller_8wekyb3d8bbwe") {
            $ext = if ($name -like "DesktopAppInstaller_*") { "zip" } else { "msixbundle" }
            $file = Join-Path $dir "$name.$ext"
            Write-Host "Downloading $name.$ext"
            Invoke-WebRequest "$base/$name.$ext" -OutFile $file -UseBasicParsing
            # (GitHub serves the .txt as application/octet-stream: Windows PowerShell's .Content
            # is then a byte array, so it is read from a file)
            Invoke-WebRequest "$base/$name.txt" -OutFile "$file.sha256" -UseBasicParsing
            $expected = (Get-Content "$file.sha256" -Raw).Trim()
            $actual = (Get-FileHash $file -Algorithm SHA256).Hash
            if ($expected -notmatch '^[0-9A-Fa-f]{64}$' -or $actual -ne $expected.ToUpperInvariant()) {
                Fail "The downloaded $name.$ext does not match its published checksum. Try again later."
            }
        }
        $deps = Join-Path $dir "deps"
        Expand-Archive (Join-Path $dir "DesktopAppInstaller_Dependencies.zip") $deps -Force
        Get-ChildItem $deps -Recurse -Filter *.appx | Where-Object { $_.FullName -match "\\$arch\\" } | ForEach-Object {
            Write-Host "Installing $($_.Name)"
            Add-AppxPackage $_.FullName -ErrorAction SilentlyContinue # (a newer copy already installed is fine)
        }
        Write-Host "Installing App Installer (winget)"
        Add-AppxPackage (Join-Path $dir "Microsoft.DesktopAppInstaller_8wekyb3d8bbwe.msixbundle")
    }
    catch {
        Fail "winget could not be installed: $($_.Exception.Message) Install App Installer from the Microsoft Store, or install Git, Python and Visual Studio Build Tools yourself, then try again."
    }
    finally {
        $ProgressPreference = $oldProgress
        Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
    }
    Update-Path
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        Fail "winget was installed but is not found yet. Sign out of Windows and in again, then try again."
    }
}
# Python: always this project's portable copy, CPython from python-build-standalone (no installer,
# no administrator rights), unpacked into .tools\python; the build's packages go into it (pip), so
# moving the game's folder keeps it working. The PC's own Python is never used: a broken one stopped
# setup (DEVLOG "Setup stopped on a broken Python"). Pinned in tools\toolchain.ps1, SHA-256 checked.
$portablePython = Join-Path $root ".tools\python"
$portablePythonExe = Join-Path $portablePython "python.exe"
$portablePythonTag = "$($FalenaToolchain.PythonVersion)+$($FalenaToolchain.PythonRelease)"
function Test-PortablePython {
    # Unpacked, the pinned release (its marker file), and it starts.
    $marker = Join-Path $portablePython "falena-python.txt"
    if (-not (Test-Path $portablePythonExe) -or -not (Test-Path $marker)) { return $false }
    if ((Get-Content $marker -Raw).Trim() -ne $portablePythonTag) { return $false }
    $oldPreference = $ErrorActionPreference
    $ErrorActionPreference = "Continue" # (a native stderr line must not stop the check)
    try {
        $out = @(& $portablePythonExe -I -c "print('ok')" 2>$null)
        return ($LASTEXITCODE -eq 0 -and $out -contains "ok")
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $oldPreference
    }
}
function Install-PortablePython {
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq "ARM64") { "arm64" } else { "x64" }
    $triple = if ($arch -eq "arm64") { "aarch64-pc-windows-msvc" } else { "x86_64-pc-windows-msvc" }
    $expected = $FalenaToolchain.PythonSha256[$arch]
    $name = "cpython-$portablePythonTag-$triple-install_only_stripped.tar.gz"
    $url = "https://github.com/astral-sh/python-build-standalone/releases/download/$($FalenaToolchain.PythonRelease)/" + [uri]::EscapeDataString($name)
    $archive = Join-Path ([IO.Path]::GetTempPath()) $name
    $unpacked = "$portablePython.partial"
    $oldProgress = $ProgressPreference
    $ProgressPreference = "SilentlyContinue" # (the progress bar makes Invoke-WebRequest very slow)
    try {
        Write-Host "Downloading $name"
        Invoke-WebRequest $url -OutFile $archive -UseBasicParsing
        if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $expected.ToUpperInvariant()) {
            Fail "The downloaded $name does not match its published checksum. Try again later."
        }
        Remove-Item $unpacked, $portablePython -Recurse -Force -ErrorAction SilentlyContinue
        New-Item -ItemType Directory -Force $unpacked | Out-Null
        # (Windows' own tar, in Windows 10 1803 and later; the archive holds one folder, python\)
        & (Join-Path $env:SystemRoot "System32\tar.exe") -xzf $archive -C $unpacked
        if ($LASTEXITCODE -ne 0) { throw "tar could not unpack it (exit code $LASTEXITCODE)." }
        Move-Item (Join-Path $unpacked "python") $portablePython
        Set-Content (Join-Path $portablePython "falena-python.txt") $portablePythonTag -Encoding ASCII
    }
    catch {
        Fail "Python could not be downloaded: $($_.Exception.Message) Check the internet connection, then try again."
    }
    finally {
        $ProgressPreference = $oldProgress
        Remove-Item $archive -Force -ErrorAction SilentlyContinue
        Remove-Item $unpacked -Recurse -Force -ErrorAction SilentlyContinue
    }
}
function Find-VisualStudio {
    # An instance with the C++ tools, CMake tools and the pinned MSVC toolset (tools\toolchain.ps1).
    $instance = Find-FalenaVisualStudio
    if ($instance) { return $instance.Path } else { return $null }
}
function Get-VisualStudio2026 {
    # Every Visual Studio 2026 (18) instance, finished or not (vswhere -all also lists installs that
    # failed or wait for a restart), with what the installer needs to know to repair it.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return @() }
    $json = & $vswhere -all -products * -version "[18.0,19.0)" -format json
    if (-not $json) { return @() }
    # (piped from a variable so that the JSON array is enumerated: DEVLOG "Setup stopped on two
    # Visual Studio installs")
    $parsed = $json | Out-String | ConvertFrom-Json
    $parsed | ForEach-Object {
        $p = $_.PSObject.Properties
        [pscustomobject]@{
            Path           = $_.installationPath
            Name           = if ($p['displayName']) { $_.displayName } else { "Visual Studio 2026" }
            ProductId      = if ($p['productId']) { $_.productId } else { "" }
            Version        = if ($p['installationVersion']) { $_.installationVersion } else { "" }
            Complete       = -not ($p['isComplete'] -and $_.isComplete -eq $false)
            RebootRequired = [bool]($p['isRebootRequired'] -and $_.isRebootRequired)
            Exists         = [bool]($_.installationPath -and (Test-Path -LiteralPath $_.installationPath))
        }
    }
}
function Find-VisualStudioToRepair([string]$path = "") {
    # The Visual Studio 2026 install the installer can complete (as transformers-armada-recomp does),
    # instead of a second Build Tools install that would collide with it, or $null:
    #   - a finished one ("modify": add the parts; first, it needs nothing else);
    #   - an unfinished one, after a failed or interrupted install ("resume" finishes it, then
    #     "modify"). The installer refuses "modify" on it (DEVLOG "Setup: Visual Studio Installer
    #     exit code 87").
    # One waiting for a restart, or whose folder is gone, is left to Assert-NoUnfinishedVisualStudio.
    # With -path: that install only (the one with the toolset that lacks the Windows SDK).
    $all = @(Get-VisualStudio2026 | Where-Object { $_.Exists -and -not $_.RebootRequired -and (-not $path -or $_.Path -eq $path) })
    $pick = @($all | Where-Object { $_.Complete } | Select-Object -First 1)
    $action = "modify"
    if (-not $pick) {
        $pick = @($all | Where-Object { -not $_.Complete } | Select-Object -First 1)
        $action = "resume"
    }
    if (-not $pick) { return $null }
    $vs = $pick[0]
    return [pscustomobject]@{ Path = $vs.Path; Name = $vs.Name; ProductId = $vs.ProductId; Action = $action }
}
function Assert-NoUnfinishedVisualStudio {
    # A Visual Studio 2026 install that neither "modify" nor "resume" can complete: a second Build
    # Tools install (same folder) cannot go on either, so say what the player has to do.
    $unfinished = @(Get-VisualStudio2026 | Where-Object { $_.RebootRequired -or -not $_.Exists } | Select-Object -First 1)
    if (-not $unfinished) { return }
    $vs = $unfinished[0]
    if ($vs.RebootRequired) {
        Fail "$($vs.Name) is waiting for a restart of the PC to finish installing. Restart the PC, then run setup again."
    }
    Fail ("$($vs.Name) is listed by the Visual Studio Installer but its folder ($($vs.Path)) is gone. Open the " +
        "Visual Studio Installer, choose More > Uninstall on it, then run setup again.")
}
function Write-VisualStudioFindings {
    # Every Visual Studio 2026 install and the Windows SDK, into setup's log.
    $all = @(Get-VisualStudio2026)
    if (-not $all) { Write-Host "Visual Studio 2026: none found" }
    foreach ($vs in $all) {
        Write-Host ("Visual Studio 2026: {0} {1} ({2}) at {3}: complete {4}, restart needed {5}, folder exists {6}" -f
            $vs.Name, $vs.Version, $vs.ProductId, $vs.Path, $vs.Complete, $vs.RebootRequired, $vs.Exists)
    }
    Write-Host "Windows SDK: $(if (Test-FalenaWindowsSdk) { 'found' } else { 'none usable' })"
}
function Show-VisualStudioInstallerErrors([datetime]$since) {
    # The installer's own reason, from its logs in %TEMP% into setup's log: dd_installer_*.log (the
    # command line) and dd_installer_elevated_*.log (the install itself, e.g. its pre-check
    # "AnotherInstallationRunning").
    $logs = @(Get-ChildItem $env:TEMP -Filter "dd_installer*.log" -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -ge $since.AddSeconds(-5) } | Sort-Object LastWriteTime)
    if (-not $logs) {
        Write-Host "The Visual Studio Installer's logs (dd_installer*.log in the TEMP folder) were not found."
        return
    }
    foreach ($log in $logs) {
        Write-Host "From the Visual Studio Installer's log $($log.FullName):"
        $keep = $false
        Get-Content -LiteralPath $log.FullName -Encoding UTF8 | ForEach-Object {
            # (a "Command line errors:" warning goes on over lines that do not start with "["; the
            # usage list after "Failed to parse the command line" is left out)
            if ($_ -match '^\[') {
                $keep = $_ -match 'Command line errors'
                if ($_ -match 'Warning:|Error|Failed pre-checks') { $_ }
            } elseif ($keep -and $_.Trim()) { $_ }
        } | Select-Object -Last 15 | ForEach-Object { Write-Host "  $_" }
    }
}
function Test-WindowsInstallerBusy {
    # Whether Windows Installer (msiexec) is in the middle of an install: it holds the global mutex
    # _MSIExecute for as long. (Access denied means it exists, so busy too.)
    $mutex = $null
    try {
        if ([System.Threading.Mutex]::TryOpenExisting("Global\_MSIExecute", [ref]$mutex)) { $mutex.Dispose(); return $true }
        return $false
    } catch [System.UnauthorizedAccessException] {
        return $true
    }
}
function Wait-WindowsInstaller([int]$minutes = 15) {
    # Visual Studio's packages are MSIs: while another install runs (one interrupted a moment ago that
    # Windows is still finishing, Windows Update, another program), its installer stops at once with
    # exit code 1618 (sandbox-vs-repair-run17).
    if (-not (Test-WindowsInstallerBusy)) { return }
    Write-Host "Windows Installer is busy with another installation: waiting for it to finish (up to $minutes minutes)."
    $deadline = (Get-Date).AddMinutes($minutes)
    while ((Test-WindowsInstallerBusy) -and (Get-Date) -lt $deadline) { Start-Sleep 5 }
}
function Invoke-VisualStudioInstaller([string[]]$arguments, [string]$what) {
    $installer = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\setup.exe"
    for ($attempt = 1; ; $attempt++) {
        Wait-WindowsInstaller
        Write-Host "Visual Studio Installer: $($arguments -join ' ')"
        $since = Get-Date
        # (the installer needs administrator rights: Windows asks, as for winget's install)
        try {
            $process = Start-Process $installer -ArgumentList $arguments -Verb RunAs -Wait -PassThru
        } catch {
            # (1223: Windows' question was declined or closed, "The operation was canceled by the user")
            Fail ("The Visual Studio Installer did not start: $($_.Exception.Message) It needs administrator " +
                "rights to $what. Run setup again and answer Yes when Windows asks.")
        }
        # (3010: done, a restart is recommended)
        if ($process.ExitCode -eq 0 -or $process.ExitCode -eq 3010) { return }
        # (1618: another installation is in progress, Windows' own ERROR_INSTALL_ALREADY_RUNNING)
        if ($process.ExitCode -eq 1618 -and $attempt -lt 3) {
            Write-Host "Another installation was in progress (exit code 1618): trying again when it is done."
            Start-Sleep 10
            continue
        }
        Show-VisualStudioInstallerErrors $since
        if ($process.ExitCode -eq 1618) {
            Fail ("The Visual Studio Installer could not $what because another installation kept running " +
                "(exit code 1618). Wait for it to finish (or restart the PC), then run setup again.")
        }
        Fail "The Visual Studio Installer could not $what (exit code $($process.ExitCode))."
    }
}
function Add-VisualStudioParts($vs) {
    # (no --wait: that is an option of the downloaded bootstrapper, vs_BuildTools.exe; this setup.exe
    # refuses it, "Failed to parse the command line arguments: unknown option 'wait'", exit code 87,
    # DEVLOG "Setup: Visual Studio Installer exit code 87". Start-Process -Wait waits for it.)
    # (--includeRecommended as the winget install: in the IDE editions the x64 compiler itself is a
    # recommended part of the C++ workload)
    if ($vs.Action -eq "resume") {
        Invoke-VisualStudioInstaller @("resume", "--installPath", "`"$($vs.Path)`"", "--passive", "--norestart") "finish installing $($vs.Name)"
    }
    $arguments = @("modify", "--installPath", "`"$($vs.Path)`"", "--passive", "--norestart")
    foreach ($component in Get-FalenaVsComponents $vs.ProductId) { $arguments += @("--add", $component) }
    $arguments += "--includeRecommended"
    Invoke-VisualStudioInstaller $arguments "add the C++ parts"
}

Step "Checking the build tools" "tools-check"
$missing = @()
Update-Path
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    $missing += [pscustomobject]@{ Name = "Git (portable, for the build only)"; Size = "about 40 MB"; Id = "portable-git"; Override = "" }
}
if (-not (Test-PortablePython)) {
    $missing += [pscustomobject]@{ Name = "Python $($FalenaToolchain.PythonVersion) (portable, for the build only)"; Size = "about 22 MB"; Id = "portable-python"; Override = "" }
}
$repair = $null
$found = Find-VisualStudio
if (-not $found -or -not (Test-FalenaWindowsSdk)) {
    Write-VisualStudioFindings
    # (with the toolset but no Windows SDK: that install gets the SDK added)
    $repair = if ($found) { Find-VisualStudioToRepair $found } else { Find-VisualStudioToRepair }
    if (-not $repair) { Assert-NoUnfinishedVisualStudio }
    if ($found -and -not $repair) {
        Fail ("No usable Windows SDK is installed. Open the Visual Studio Installer, choose Modify on the Visual " +
            "Studio in $found, tick the Windows 11 SDK (10.0.26100) under Individual components, then run setup again.")
    }
    $parts = "C++ $($FalenaToolchain.MsvcToolset), Clang, CMake tools and Windows SDK"
    $missing += [pscustomobject]@{
        Name = if (-not $repair) { "$($FalenaToolchain.BuildToolsName) ($parts)" }
               elseif ($repair.Action -eq "resume") { "Visual Studio: finish installing $($repair.Name), add $parts" }
               else { "Visual Studio: $parts (added to $($repair.Name))" }
        # (the Clang compiler adds a 1.8 GB download, ~5 GB installed: DEVLOG "60 fps: clang-cl for every build")
        Size = if ($repair) { "up to 6 GB" } else { "about 9 GB" }
        Id = if ($repair) { "vs-modify" } else { $FalenaToolchain.BuildToolsId }
        Repair = $repair
        Override = "--wait --passive " + ((Get-FalenaVsComponents | ForEach-Object { "--add $_" }) -join " ") + " --includeRecommended"
    }
}
# (winget installs Visual Studio; listed only when it needs it)
if (($missing | Where-Object { $_.Id -ne "portable-git" -and $_.Id -ne "portable-python" -and $_.Id -ne "vs-modify" }) -and -not (Get-Command winget -ErrorAction SilentlyContinue)) {
    $missing = @([pscustomobject]@{ Name = "Windows Package Manager (winget)"; Size = "about 320 MB"; Id = ""; Override = "" }) + $missing
}
if ($machine) { $missing | ForEach-Object { Write-Output ("@@MISSING {0}|{1}" -f $_.Name, $_.Size) } }
if ($CheckOnly) {
    if ($missing) { exit 2 } else { exit 0 }
}
if ($missing) {
    Write-Host "Missing:"
    $missing | ForEach-Object { Write-Host ("  - {0} ({1})" -f $_.Name, $_.Size) }
    if (-not $InstallPrerequisites) {
        Fail "Install them, or run setup.ps1 again with -InstallPrerequisites to install them."
    }
    foreach ($item in $missing) {
        if (-not $item.Id) {
            Step "Installing $($item.Name)" "install"
            Install-Winget
            continue
        }
        if ($item.Id -eq "vs-modify") {
            Step "Installing $($item.Name)" "install"
            Add-VisualStudioParts $item.Repair
            continue
        }
        if ($item.Id -eq "portable-git") {
            Step "Installing Git (portable)" "install"
            Install-PortableGit
            continue
        }
        if ($item.Id -eq "portable-python") {
            Step "Installing Python (portable)" "install"
            Install-PortablePython
            continue
        }
        Step "Installing $($item.Name)" "install"
        $wingetArgs = @("install", "--id", $item.Id, "--exact", "--source", "winget",
                        "--accept-package-agreements", "--accept-source-agreements")
        if ($item.Override) { $wingetArgs += @("--override", $item.Override) }
        if ($item.PSObject.Properties["Version"]) { $wingetArgs += @("--version", $item.Version) }
        & winget @wingetArgs
        if ($LASTEXITCODE -ne 0) { Fail "winget could not install $($item.Name) (exit code $LASTEXITCODE)." }
    }
    Update-Path
    if (-not (Test-PortablePython)) {
        Fail "Python was unpacked into $portablePython but does not start. Delete that folder and try again."
    }
    if (-not (Get-Command git -ErrorAction SilentlyContinue) -or -not (Find-VisualStudio) -or -not (Test-FalenaWindowsSdk)) {
        Write-VisualStudioFindings
        Fail "The tools were installed but are not found yet. Open a new PowerShell window and run setup.ps1 again."
    }
}
$python = $portablePythonExe
Write-Host "Python: $python ($portablePythonTag)"
Write-Host "Visual Studio: $(Find-VisualStudio) (MSVC $((Find-FalenaVisualStudio).Toolset))"
Write-Host ("Build jobs: $Jobs" + $(if ($Jobs -ne $requestedJobs) { " (of $requestedJobs asked, $memoryGb GB of memory)" } else { "" }))

# --- The disc: given now, or remembered from an earlier run ---------------------------------------
$state = if (Test-Path $statePath) { Get-Content $statePath -Raw | ConvertFrom-Json } else { [pscustomobject]@{ iso = "" } }
if ($Iso) { $state.iso = (Resolve-Path -LiteralPath $Iso).ProviderPath }
if (-not $state.iso -or -not (Test-Path -LiteralPath $state.iso)) {
    Fail "Give your Suikoden V disc image (US SLUS-21291 or EU SLES-54087): .\setup.ps1 -Iso `"path\to\Suikoden V.iso`""
}

# Disk space: the extracted disc (4.2 GB), generated code and the build (about 10 GB).
$drive = (Get-Item $root).PSDrive
if ($drive.Free -lt 16GB) {
    Fail ("Not enough free space on {0}: (about 16 GB needed, {1:N1} GB free)." -f $drive.Name, ($drive.Free / 1GB))
}

# --- 2. Build -----------------------------------------------------------------------------------------
# (the packages go into the portable Python itself; a .venv from earlier versions is no longer used)
Step "Preparing Python for the build scripts" "venv"
Invoke-Checked { & $python -m pip install --quiet --disable-pip-version-check --no-warn-script-location -r requirements.txt } "Installing the Python packages"

# The recompiler's address lists (function ranges recovered from the game; no game code).
$discManifest = Join-Path $root "private\game\disc-manifest.json"
$serial = & $python tools\discs.py --image $state.iso --prepared $discManifest --field serial
if ($LASTEXITCODE -ne 0 -or -not $serial) { Fail "Could not use this disc image." }
Write-Host "Disc: $serial"
if ($serial -eq "SLES-54087") { Write-Host "For the EU release, choose 60 Hz at the game's startup prompt." }
$listDir = & $python tools\discs.py --image $state.iso --prepared $discManifest --field address_lists
if ($LASTEXITCODE -ne 0 -or -not $listDir) { Fail "Could not find the address lists for $serial." }
$lists = Join-Path $root $listDir
if (-not (Test-Path (Join-Path $lists "instruction-ranges.csv"))) {
    Fail "The instruction ranges for $serial are missing from $lists."
}
$state | ConvertTo-Json | Set-Content $statePath -Encoding UTF8
New-Item -ItemType Directory -Force private\config, private\overlays\ranges | Out-Null
Copy-Item (Join-Path $lists "instruction-ranges.csv") private\config\ -Force
Copy-Item (Join-Path $lists "overlays\*.csv") private\overlays\ranges\ -Force

Step "Fetching the recompiler and the GPU renderer" "fetch"
Invoke-Checked { & $python tools\project.py bootstrap } "Fetching the sources"

$tools = Join-Path $root "build\windows-tools"
# A folder set up by a version pinned to another PS2Recomp revision (ps2recomp-revision.txt; bootstrap
# has just moved the checkout): its recompiler and recompiled code are from the old revision, and
# the game build refuses that code. Rebuild the recompiler, then recompile below.
$pin = (Get-Content ps2recomp-revision.txt -Raw).Trim()
$oldCode = $false
if (Test-Path private\generated\provenance.json) {
    $oldCode = (Get-Content private\generated\provenance.json -Raw | ConvertFrom-Json).upstream -ne $pin
}
if ($oldCode -or -not (Test-Path (Join-Path $tools "ps2xRecomp\ps2_recomp.exe"))) {
    Step "Building the recompiler" "recompiler"
    Invoke-Checked { powershell -NoProfile -ExecutionPolicy Bypass -File tools\build-windows.ps1 -Stage Tools -Jobs $Jobs } "Building the recompiler"
}
if ($oldCode) {
    Remove-Item -Recurse -Force private\generated, private\generated-ovl -ErrorAction SilentlyContinue
}

if (-not (Test-Path $discManifest)) {
    Step "Checking and extracting your disc" "disc"
    Invoke-Checked { & $python tools\project.py prepare $state.iso | Where-Object { $_ -notmatch "^Extracting" } } "Reading the disc"
}
if ($ImportCard) {
    # Saves already on the game's card are kept (tools/ps2_memcard.py; DEVLOG "PCSX2 save import").
    Step "Importing your PCSX2 saves" "saves"
    Invoke-Checked { & $python tools\ps2_memcard.py import $ImportCard private\game\mc0 } "Importing the saves"
}
# The rewrites applied to the recompiled code, the address lists and the overlay unpacker (tools/project.py
# fixes-id) are recorded with it: when a new version changes them, the code is refreshed in place and only
# the changed files rebuild (DEVLOG "Generated code follows rewrite changes", "Updates missed
# address-list changes").
$fixes = (& $python tools\project.py fixes-id | Select-Object -Last 1)
if ($LASTEXITCODE -ne 0 -or -not $fixes) { Fail "Could not read the recompiler's rewrite list (tools\project.py fixes-id)." }
function Get-Fixes([string]$provenance) {
    if (-not (Test-Path $provenance)) { return $null }
    return (Get-Content $provenance -Raw | ConvertFrom-Json).fixes
}
# Overlays are unpacked again with the code they feed (tools/overlays.py marks which data is code).
$overlayLists = @(Get-ChildItem private\overlays\ranges\*.csv | Where-Object {
    Select-String -LiteralPath $_.FullName -Pattern '^code_' -Quiet })
$staleOverlays = @($overlayLists | Where-Object {
    (Get-Fixes (Join-Path (Join-Path private\generated-ovl $_.BaseName) provenance.json)) -ne $fixes })
if (-not (Test-Path private\overlays\batle.elf) -or $staleOverlays.Count -gt 0) {
    Step "Unpacking the game's code overlays" "overlays"
    Invoke-Checked { & $python tools\overlays.py private\game\OVL private\overlays --manifest $discManifest } "Unpacking the overlays"
}
if (-not (Test-Path private\generated\provenance.json)) {
    if (Test-Path private\generated) { Remove-Item -Recurse -Force private\generated } # (an interrupted run)
    Step "Recompiling the game's code" "recompile"
    Invoke-Checked { & $python tools\project.py recompile --tools $tools --ghidra-csv private\config\instruction-ranges.csv } "Recompiling"
} elseif ((Get-Fixes private\generated\provenance.json) -ne $fixes) {
    Remove-Item -Recurse -Force private\generated.staging -ErrorAction SilentlyContinue # (an interrupted run)
    Step "Updating the recompiled game code" "recompile"
    Invoke-Checked { & $python tools\project.py recompile --update --tools $tools --ghidra-csv private\config\instruction-ranges.csv } "Updating the recompiled code"
}
foreach ($csv in $overlayLists) {
    $ovl = Join-Path private\generated-ovl $csv.BaseName
    if (-not (Test-Path $ovl) -or (Get-Fixes (Join-Path $ovl provenance.json)) -ne $fixes) {
        Step "Recompiling overlay $($csv.BaseName)" "overlay"
        Invoke-Checked { & $python tools\project.py recompile-overlay $csv.BaseName --tools $tools } "Recompiling $($csv.BaseName)"
    }
}
if (-not (Test-Path private\iop\CDVDFSV.IRX)) {
    Step "Extracting the disc's CD driver" "cddriver"
    Invoke-Checked { & $python tools\project.py extract-iop-cdvdfsv } "Extracting the CD driver"
}
if ($serial -ne "SLUS-21291" -and $HdPack) {
    Write-Host "HD texture pack setup is only supported for SLUS-21291. Skipping the pack."
    $HdPack = ""
}
if ($serial -ne "SLUS-21291" -and $JapaneseIso) {
    Write-Host "Japanese voices are only supported for SLUS-21291. Skipping them."
    $JapaneseIso = ""
}
if ($HdPack) {
    # The player's data folder (runtime/suikoden5_paths.h); FALENA_SETUP_DATA_DIR overrides it (tests).
    $dataDir = if ($env:FALENA_SETUP_DATA_DIR) { $env:FALENA_SETUP_DATA_DIR } else { Join-Path $env:LOCALAPPDATA "Falena-Reborn" }
    $packDir = Join-Path $dataDir "textures\SLUS-21291\replacements"
    if (-not ((Test-Path $packDir) -and (Get-ChildItem $packDir -File | Select-Object -First 1))) {
        Step "Installing the HD texture pack" "hdpack"
        Invoke-Checked { & $python tools\hd_pack.py install $HdPack --dest $packDir } "Installing the HD texture pack"
    }
}
if ($JapaneseIso) {
    # Japanese voices (tools/jp_voices.py, DEVLOG "Japanese voices"): built from the player's own disc.
    $dataDir = if ($env:FALENA_SETUP_DATA_DIR) { $env:FALENA_SETUP_DATA_DIR } else { Join-Path $env:LOCALAPPDATA "Falena-Reborn" }
    $voices = Join-Path $dataDir "voices\ja\GEN5_ADX.AFS"
    if (-not (Test-Path ([IO.Path]::ChangeExtension($voices, ".json")))) {
        Step "Building the Japanese voices" "voices"
        Invoke-Checked { & $python tools\jp_voices.py build --jp-iso $JapaneseIso --out $voices } "Building the Japanese voices"
    }
}
Step "Building the game (first time: about 15 minutes)" "build"
Invoke-Checked { powershell -NoProfile -ExecutionPolicy Bypass -File tools\build-windows.ps1 -Stage Runtime -Jobs $Jobs } "Building the game"

Step "Done. Start the game with Play.bat." "done"
