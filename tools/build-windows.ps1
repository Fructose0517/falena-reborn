param(
    [ValidateSet("Tools", "Runtime")]
    [string]$Stage = "Runtime",
    [ValidateRange(1, 256)]
    [int]$Jobs = 2,
    [string]$BuildRoot = "",
    # Development build: hotkeys (F1, F4/Space, F5/F9, F6, F7) and debug switches (FALENA_DEV,
    # DEVLOG "Switch registry, stage C"); player builds (setup.ps1) leave them out. -DebugKeys is
    # its old name.
    [switch]$Dev,
    [switch]$DebugKeys,
    # Link-time optimisation (/GL + /LTCG) of the runtime libraries (ps2_runtime, ps2_iop), not of
    # the translated game code: whole-program LTCG did not finish in 90 minutes (DEVLOG "60 fps:
    # compiler optimisation").
    [switch]$Lto,
    # Profile-guided optimisation with -Lto: "instrument" (then run tools/analysis/bench60.sh),
    # then "optimize" (relinks with the collected counts).
    [ValidateSet("off", "instrument", "optimize")]
    [string]$Pgo = "off",
    # Another translated tree instead of private\generated (a Windows path; its overlays are read from
    # the generated-ovl folder beside it), e.g. the register-locals rewrite of tools/codegen_locals.py
    # (DEVLOG "Game thread: register locals"). Use it with its own -BuildRoot.
    [string]$GeneratedDir = "",
    # Compiler: clang-cl from the same Visual Studio (component
    # Microsoft.VisualStudio.Component.VC.Llvm.Clang) or MSVC's cl. Default: clang-cl for the game
    # (Runtime; DEVLOG "60 fps: clang-cl for every build"), cl for the recompiler tools.
    [ValidateSet("", "msvc", "clang-cl")]
    [string]$Compiler = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
# In a work lane (tools/worktree.sh) private\ and external\ come from the main checkout.
. (Join-Path $PSScriptRoot "lane.ps1")
$lane = Get-FalenaLane $root
$shared = $lane.Shared
$source = Join-Path $shared "external\PS2Recomp"
$revision = (Get-Content (Join-Path $root "ps2recomp-revision.txt") -Raw).Trim()
$gitSource = $source.Replace("\", "/")
$actual = & git -c "safe.directory=$gitSource" -C $source rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actual -ne $revision) {
    throw "Run tools/project.py bootstrap with the pinned revision first."
}
$dirty = & git -c "safe.directory=$gitSource" -C $source status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0) { throw "git status failed in $source." }
if ($Stage -eq "Tools") {
    # The recompiler tools only build the translator: like tools/project.py's
    # TRANSLATOR_PATHS check, other local changes (the runtime's) do not block them.
    $translator = @("CMakeLists.txt", "ps2xAnalyzer/", "ps2xRecomp/", "ps2xRuntime/include/ps2_runtime_calls.h",
                    "ps2xRuntime/include/ps2_call_list.h", "ps2xRuntime/include/runtime/")
    $dirty = @($dirty | Where-Object {
        $path = $_.Substring(3)
        @($translator | Where-Object { $path -eq $_ -or ($_.EndsWith("/") -and $path.StartsWith($_)) }).Count -gt 0
    })
}
# Only what the build uses (Android/Vita/Studio folders are not built; an IDE may edit them).
$dirty = @($dirty | Where-Object { $_.Substring(3) -match '^(CMakeLists\.txt$|ps2xAnalyzer/|ps2xRecomp/|ps2xRuntime/|ps2xIOP/)' })
# Our patch series (patches/ps2recomp, DEVLOG "PS2Recomp patch series") is the one allowed change:
# its files must equal the pinned revision plus the patches, byte for byte.
$patches = @(Get-ChildItem (Join-Path $root "patches\ps2recomp\*.patch") | Sort-Object Name)
$patched = @($patches | ForEach-Object { Select-String -Path $_.FullName -Pattern '^diff --git a/(\S+) b/' |
    ForEach-Object { $_.Matches[0].Groups[1].Value } } | Sort-Object -Unique)
# (files the series creates: no pristine copy at the pinned revision)
$created = @($patches | ForEach-Object { $lines = @(Get-Content $_.FullName); for ($i = 0; $i -lt $lines.Count - 1; $i++) {
    if ($lines[$i + 1] -match '^new file mode' -and $lines[$i] -match '^diff --git a/(\S+) b/') { $Matches[1] } } })
function Test-PatchSeries {
    $work = Join-Path ([IO.Path]::GetTempPath()) ("ps2recomp-patched-" + [Guid]::NewGuid())
    New-Item -ItemType Directory $work | Out-Null
    try {
        foreach ($path in $patched) {
            # Pristine file at the pinned revision, byte for byte (cmd's redirect; PowerShell's would
            # re-encode). A file the series creates has none: its empty placeholder is removed.
            $target = Join-Path $work $path
            New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
            # (the safe.directory value quoted: unquoted, a folder with a space, "E:\Games\Recomp
            # Library\...", split the command line, every git show failed and git apply then found no
            # file at all, DEVLOG "Patch check: a folder with a space")
            $errorFile = "$target.err"
            & cmd /c "git -c `"safe.directory=$gitSource`" -C `"$source`" show ${revision}:$path > `"$target`" 2> `"$errorFile`""
            if ($LASTEXITCODE -ne 0) {
                Remove-Item -Force $target
                if ($created -notcontains $path) {
                    Write-Host "git show ${revision}:$path failed in $source`:"
                    Get-Content $errorFile | ForEach-Object { Write-Host "  $_" }
                    return $false
                }
            }
            Remove-Item -Force $errorFile
        }
        foreach ($patch in $patches) {
            # The series has LF line endings, like the pristine files above; a checkout made with
            # core.autocrlf=true has a CRLF copy, which git apply would refuse: apply an LF copy.
            $lf = Join-Path $work (".patch-" + $patch.Name)
            [IO.File]::WriteAllBytes($lf, [byte[]]@([IO.File]::ReadAllBytes($patch.FullName) | Where-Object { $_ -ne 13 }))
            # git -C, not Push-Location: this shell must never stand in $work, or the cleanup below
            # fails "because it is in use" and hides the real error (RecompLauncher report,
            # 2026-12-01). Windows PowerShell turns git's stderr into a terminating error under
            # "Stop": capture it instead and show it.
            $previous = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            # GIT_CEILING_DIRECTORIES: a temp folder inside some other repository must not be read
            # as part of it (git apply would then skip the paths "outside" the subfolder).
            $ceiling = $env:GIT_CEILING_DIRECTORIES
            $env:GIT_CEILING_DIRECTORIES = Split-Path $work
            try {
                $output = & git -C $work apply --whitespace=nowarn $lf 2>&1 | ForEach-Object { "$_" }
                $ok = $LASTEXITCODE -eq 0
            } finally {
                $env:GIT_CEILING_DIRECTORIES = $ceiling
                $ErrorActionPreference = $previous
            }
            Remove-Item -Force $lf
            if (-not $ok) {
                Write-Host "git apply $($patch.Name) failed on the pinned PS2Recomp files:"
                $output | ForEach-Object { Write-Host "  $_" }
                return $false
            }
        }
        foreach ($path in $patched) {
            $mine = Join-Path $source $path
            if (-not (Test-Path $mine)) { return $false }
            # Byte for byte except line endings: git apply writes CRLF with core.autocrlf=true, and a
            # checkout made from WSL has LF.
            $latin1 = [Text.Encoding]::GetEncoding(28591) # one char per byte
            $a = [IO.File]::ReadAllText($mine, $latin1).Replace("`r", "")
            $b = [IO.File]::ReadAllText((Join-Path $work $path), $latin1).Replace("`r", "")
            if ($a -cne $b) { return $false }
        }
        return $true
    } finally {
        # A leftover temp folder must not fail the build (an antivirus scan can hold a file).
        try { Remove-Item -Recurse -Force $work } catch { Write-Warning "Could not remove $work ($_)." }
    }
}
if ($Stage -eq "Runtime" -or @($dirty | Where-Object { $patched -contains $_.Substring(3) }).Count -gt 0) {
    if (-not (Test-PatchSeries)) {
        throw "PS2Recomp does not match patches/ps2recomp; run tools/project.py apply-patches on a clean checkout."
    }
}
$dirty = @($dirty | Where-Object { $patched -notcontains $_.Substring(3) })
if ($dirty) {
    throw "PS2Recomp tracked source has local changes outside patches/ps2recomp; review before building."
}
if (-not $GeneratedDir) { $GeneratedDir = Join-Path $shared "private\generated" }
if ($Stage -eq "Runtime" -and -not (Test-Path (Join-Path $GeneratedDir "provenance.json"))) {
    throw "Run tools/project.py recompile before building the runtime."
}

. (Join-Path $PSScriptRoot "toolchain.ps1") # the pinned MSVC toolset (DEVLOG "Pinned toolchain")
$instance = Find-FalenaVisualStudio -AllowOtherToolset
if (-not $instance) {
    throw "Install $($FalenaToolchain.BuildToolsName) with the C++ workload, the CMake tools and MSVC $($FalenaToolchain.MsvcToolset) (setup.ps1 -InstallPrerequisites does it)."
}
$vs = $instance.Path
Enter-FalenaVsShell $instance
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if (-not (Test-Path $cmake) -or -not (Test-Path $ninja)) {
    throw "Install the Visual Studio C++ CMake tools component."
}

if (-not $BuildRoot -and $lane.Lane -gt 0) { $BuildRoot = $lane.BuildRoot }
if (-not $BuildRoot) {
    # cmd.exe linker steps cannot use a UNC working directory.
    $BuildRoot = if ($root.StartsWith("\\")) {
        Join-Path $env:LOCALAPPDATA "Falena-Reborn\build"
    } else {
        Join-Path $root "build"
    }
}
$build = Join-Path $BuildRoot ("windows-" + $Stage.ToLowerInvariant())
$options = @(
    "-S", $source, "-B", $build, "-G", "Ninja",
    "-DCMAKE_MAKE_PROGRAM=$ninja",
    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
    # MSVC's default RelWithDebInfo uses /Ob1, which inlines only functions marked
    # inline; the translated code relies on many small helpers, so allow /Ob2.
    "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=/Zi /O2 /Ob2 /DNDEBUG",
    "-DCMAKE_C_FLAGS_RELWITHDEBINFO=/Zi /O2 /Ob2 /DNDEBUG",
    "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF"
)
if (-not $Compiler) { $Compiler = if ($Stage -eq "Runtime") { "clang-cl" } else { "msvc" } }
if ($Compiler -eq "clang-cl" -and ($Lto -or $Pgo -ne "off")) {
    throw "-Lto and -Pgo are MSVC options (/GL, /LTCG, /GENPROFILE): add -Compiler msvc."
}
# The compiler is always named, so a build folder is never left on the one it was configured with.
# (forward slashes, as CMake caches it: the same path then changes nothing)
$compilerPath = if ($Compiler -eq "clang-cl") {
    if (-not $instance.HasClang) {
        throw "Install the Visual Studio component $($FalenaToolchain.ClangComponent) (C++ Clang Compiler for Windows; setup.ps1 adds it)."
    }
    $instance.Clang
} else {
    (Get-Command cl.exe -ErrorAction Stop).Source
}
$compilerPath = $compilerPath.Replace("\", "/")
$options += @("-DCMAKE_C_COMPILER=$compilerPath", "-DCMAKE_CXX_COMPILER=$compilerPath")
# A folder configured with another compiler (a v0.4 player build: MSVC) starts a new configuration
# here. Left to CMake ("You have changed variables that require your cache to be deleted"), its
# re-run dropped the other -D options of the same command: it built the bare ps2EntryRunner.exe,
# without the game, reported success and left the old FalenaReborn.exe in place (DEVLOG "60 fps:
# clang-cl for every build"). The object files stay; Ninja recompiles them for the new compiler.
$cache = Join-Path $build "CMakeCache.txt"
if (Test-Path $cache) {
    $cached = Select-String -Path $cache -Pattern '^CMAKE_CXX_COMPILER:[A-Z]+=(.*)$' | Select-Object -First 1
    if ($cached -and $cached.Matches[0].Groups[1].Value.Trim() -ne $compilerPath) { # (-ne ignores case)
        Write-Host "Compiler changed ($($cached.Matches[0].Groups[1].Value.Trim()) -> $compilerPath): configuring $build again."
        Remove-Item -Force $cache
        Remove-Item -Recurse -Force (Join-Path $build "CMakeFiles") -ErrorAction SilentlyContinue
    }
}
if ($Stage -eq "Tools") {
    $options += "-DPS2X_BUILD_RUNTIME=OFF"
    $targets = @("ps2_analyzer", "ps2_recomp")
} else {
    $python = Join-Path $shared ".tools\python\python.exe"
    if (-not (Test-Path $python)) { $python = "python" }
    # The prepared disc (tools/discs.py). Read here, not through Python: the WSL workflow prepares
    # with Linux Python and builds on a Windows host that may have no Python packages. Preparations
    # before the EU disc have no "boot" and store the US boot name as the serial.
    $manifest = Join-Path $shared "private\game\disc-manifest.json"
    if (-not (Test-Path -LiteralPath $manifest)) { throw "No prepared disc: run tools\project.py prepare first." }
    $prepared = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
    $known = @{ "SLUS_212.91" = "SLUS-21291"; "SLES_540.87" = "SLES-54087" }
    $boot = if ($prepared.PSObject.Properties["boot"]) { $prepared.boot } else { "SLUS_212.91" }
    if (-not $known.ContainsKey($boot)) { throw "Unsupported prepared disc: $boot" }
    $serial = $known[$boot]
    $options += @(
        "-DPS2X_BUILD_RECOMP=OFF", "-DPS2X_BUILD_ANALYZER=OFF",
        "-DCMAKE_PROJECT_PS2RetroX_INCLUDE=$(Join-Path $PSScriptRoot 'cmake\runtime-integration.cmake')",
        "-DSUIKODEN_GENERATED_DIR=$GeneratedDir",
        "-DSUIKODEN_ELF=$(Join-Path $shared "private\game\$boot")",
        "-DSUIKODEN_DISC=$serial",
        "-DSUIKODEN_PYTHON=$python",
        "-DSUIKODEN_REVISION=$revision",
        "-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF",
        "-DPS2X_RUNNER_UNITY_BUILD_BATCH_SIZE=8",
        "-DPS2X_ENABLE_SCCACHE=OFF",
        "-DFALENA_DEV=$(if ($Dev -or $DebugKeys) { 'ON' } else { 'OFF' })",
        "-DFALENA_DEBUG_KEYS=OFF", # (the old option name would otherwise keep a configured build in development mode)
        # PS2Recomp's ImGui "Runtime Debugger" window (on by default upstream, shown at start, F1):
        # development builds only (DEVLOG "Runtime Debugger window in player builds").
        "-DPS2X_ENABLE_DEBUG_UI=$(if ($Dev -or $DebugKeys) { 'ON' } else { 'OFF' })",
        "-DSUIKODEN_RUNTIME_LTO=$(if ($Lto) { 'ON' } else { 'OFF' })",
        "-DSUIKODEN_PGO=$Pgo"
    )
    $targets = @("ps2EntryRunner")
    # A lane's external\ is a link Windows cannot follow: use the main checkout's. The main
    # checkout leaves it unset (tools/cmake/parallel-gs.cmake defaults to its own external/).
    if ($lane.Lane -gt 0) { $options += "-DSUIKODEN_EXTERNAL_DIR=$(Join-Path $shared 'external')" }
}
& $cmake @options
if ($LASTEXITCODE -ne 0) { throw "Windows CMake configuration failed." }
& $cmake --build $build --target @targets --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw "Windows compilation failed." }
Write-Host "Built $Stage for Windows x64. A successful build does not establish game compatibility."
Write-Host "Build directory: $build"
