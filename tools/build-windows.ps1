param(
    [ValidateSet("Tools", "Runtime")]
    [string]$Stage = "Runtime",
    [ValidateRange(1, 16)]
    [int]$Jobs = 2,
    [string]$BuildRoot = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root "external\PS2Recomp"
$revision = (Get-Content (Join-Path $root "ps2recomp-revision.txt") -Raw).Trim()
$gitSource = $source.Replace("\", "/")
$actual = & git -c "safe.directory=$gitSource" -C $source rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actual -ne $revision) {
    throw "Run tools/project.py bootstrap with the pinned revision first."
}
$dirty = & git -c "safe.directory=$gitSource" -C $source status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0 -or $dirty) {
    throw "PS2Recomp tracked source has local changes; review before building."
}
if ($Stage -eq "Runtime" -and -not (Test-Path (Join-Path $root "private\generated\provenance.json"))) {
    throw "Run tools/project.py recompile before building the runtime."
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "Install Visual Studio Build Tools with Desktop development with C++ and CMake tools."
}
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio x64 C++ build tools were not found." }
Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64"
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if (-not (Test-Path $cmake) -or -not (Test-Path $ninja)) {
    throw "Install the Visual Studio C++ CMake tools component."
}

if (-not $BuildRoot) {
    # cmd.exe linker steps cannot use a UNC working directory.
    $BuildRoot = if ($root.StartsWith("\\")) {
        Join-Path $env:LOCALAPPDATA "Suikoden5-PC\build"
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
if ($Stage -eq "Tools") {
    $options += "-DPS2X_BUILD_RUNTIME=OFF"
    $targets = @("ps2_analyzer", "ps2_recomp")
} else {
    $options += @(
        "-DPS2X_BUILD_RECOMP=OFF", "-DPS2X_BUILD_ANALYZER=OFF",
        "-DCMAKE_PROJECT_PS2RetroX_INCLUDE=$(Join-Path $PSScriptRoot 'runtime-integration.cmake')",
        "-DSUIKODEN_GENERATED_DIR=$(Join-Path $root 'private\generated')",
        "-DSUIKODEN_ELF=$(Join-Path $root 'private\game\SLUS_212.91')",
        "-DSUIKODEN_REVISION=$revision",
        "-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF",
        "-DPS2X_RUNNER_UNITY_BUILD_BATCH_SIZE=8",
        "-DPS2X_ENABLE_SCCACHE=OFF"
    )
    $targets = @("ps2EntryRunner")
}
& $cmake @options
if ($LASTEXITCODE -ne 0) { throw "Windows CMake configuration failed." }
& $cmake --build $build --target @targets --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw "Windows compilation failed." }
Write-Host "Built $Stage for Windows x64. A successful build does not establish game compatibility."
Write-Host "Build directory: $build"
