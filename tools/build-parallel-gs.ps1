param(
    [string[]]$Target = @("pgs_replay"),
    [ValidateRange(1, 32)][int]$Jobs = 12,
    [string]$BuildRoot = ""
)

# Standalone MSVC build of external/parallel-gs (ROADMAP "GPU renderer plan"), to check
# that the library compiles on its own before it is linked into the game build.
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio x64 C++ build tools were not found." }
Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if (-not $BuildRoot) { $BuildRoot = Join-Path $env:LOCALAPPDATA "Suikoden5-PC\build" }
$build = Join-Path $BuildRoot "pgs"
$source = Join-Path $PSScriptRoot "pgs"
if (-not (Test-Path (Join-Path $build "CMakeCache.txt"))) {
    & $cmake -S $source -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" -DCMAKE_BUILD_TYPE=RelWithDebInfo `
        -DPARALLEL_GS_STANDALONE=ON
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
& $cmake --build $build --target @Target --parallel $Jobs
exit $LASTEXITCODE
