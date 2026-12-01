<#
.SYNOPSIS
    Builds Suikoden V for Windows from your own US disc image (SLUS-21291). Run it again at any time:
    finished steps are kept, so an interrupted setup carries on.

.DESCRIPTION
    1. Checks what the build needs: Git, Python, and Visual Studio Build Tools 2026 with the C++
       tools, their CMake component and the MSVC toolset every build uses (tools\toolchain.ps1). It
       lists what is missing with its download size; -InstallPrerequisites installs it: Git as a
       portable copy in .tools\mingit when the PC has none, Python always as this project's own
       portable copy in .tools\python (the pinned version; the PC's Python is not used), Visual
       Studio with winget (Build Tools is several GB; an existing 2026 install only gets the missing
       parts added). Without it the script says what to install and stops.
    2. Builds the game: fetches the recompiler (PS2Recomp, pinned, with this project's patches) and
       the GPU renderer, builds the recompiler, checks the disc is the US release, extracts it,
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
function Find-ModifiableVisualStudio {
    # A Visual Studio 2026 (18) install that only lacks some of the parts: the installer adds them
    # instead of a second install.
    # (any 2026 instance, with or without C++ tools: a second Build Tools install would collide)
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return $null }
    $path = @(& $vswhere -all -products * -version "[18.0,19.0)" -property installationPath | Select-Object -First 1)
    if ($path -and $path[0]) { return $path[0] } else { return $null }
}
function Add-VisualStudioParts([string]$path) {
    $installer = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\setup.exe"
    $arguments = @("modify", "--installPath", "`"$path`"", "--passive", "--wait", "--norestart")
    foreach ($component in Get-FalenaVsComponents) { $arguments += @("--add", $component) }
    # (the installer needs administrator rights: Windows asks, as for winget's install)
    $process = Start-Process $installer -ArgumentList $arguments -Verb RunAs -Wait -PassThru
    # (3010: done, a restart is recommended)
    if ($process.ExitCode -ne 0 -and $process.ExitCode -ne 3010) {
        Fail "The Visual Studio Installer could not add the C++ parts (exit code $($process.ExitCode))."
    }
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
if (-not (Find-VisualStudio)) {
    $partsOnly = Find-ModifiableVisualStudio
    $missing += [pscustomobject]@{
        Name = if ($partsOnly) { "Visual Studio: C++ $($FalenaToolchain.MsvcToolset) and CMake tools (added to $($FalenaToolchain.BuildToolsName))" }
               else { "$($FalenaToolchain.BuildToolsName) (C++ $($FalenaToolchain.MsvcToolset) and CMake tools)" }
        Size = if ($partsOnly) { "up to 3 GB" } else { "about 7 GB" }
        Id = if ($partsOnly) { "vs-modify" } else { $FalenaToolchain.BuildToolsId }
        ModifyPath = $partsOnly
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
            Add-VisualStudioParts $item.ModifyPath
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
    if (-not (Get-Command git -ErrorAction SilentlyContinue) -or -not (Find-VisualStudio)) {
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
    Fail "Give your Suikoden V (USA, SLUS-21291) disc image: .\setup.ps1 -Iso `"path\to\Suikoden V.iso`""
}
$state | ConvertTo-Json | Set-Content $statePath -Encoding UTF8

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
$lists = Join-Path $root "address-lists"
if (-not (Test-Path (Join-Path $lists "instruction-ranges.csv"))) {
    Fail "address-lists\instruction-ranges.csv is missing from this copy of the project."
}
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

if (-not (Test-Path private\game\disc-manifest.json)) {
    Step "Checking and extracting your disc" "disc"
    Invoke-Checked { & $python tools\project.py prepare $state.iso | Where-Object { $_ -notmatch "^Extracting" } } "Reading the disc"
}
if ($ImportCard) {
    # Saves already on the game's card are kept (tools/ps2_memcard.py; DEVLOG "PCSX2 save import").
    Step "Importing your PCSX2 saves" "saves"
    Invoke-Checked { & $python tools\ps2_memcard.py import $ImportCard private\game\mc0 } "Importing the saves"
}
if (-not (Test-Path private\overlays\batle.elf)) {
    Step "Unpacking the game's code overlays" "overlays"
    Invoke-Checked { & $python tools\overlays.py private\game\OVL private\overlays } "Unpacking the overlays"
}
if (-not (Test-Path private\generated\provenance.json)) {
    if (Test-Path private\generated) { Remove-Item -Recurse -Force private\generated } # (an interrupted run)
    Step "Recompiling the game's code" "recompile"
    Invoke-Checked { & $python tools\project.py recompile --tools $tools --ghidra-csv private\config\instruction-ranges.csv } "Recompiling"
}
foreach ($csv in Get-ChildItem private\overlays\ranges\*.csv) {
    if (-not (Test-Path (Join-Path private\generated-ovl $csv.BaseName))) {
        Step "Recompiling overlay $($csv.BaseName)" "overlay"
        Invoke-Checked { & $python tools\project.py recompile-overlay $csv.BaseName --tools $tools } "Recompiling $($csv.BaseName)"
    }
}
if (-not (Test-Path private\iop\CDVDFSV.IRX)) {
    Step "Extracting the disc's CD driver" "cddriver"
    Invoke-Checked { & $python tools\project.py extract-iop-cdvdfsv } "Extracting the CD driver"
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
