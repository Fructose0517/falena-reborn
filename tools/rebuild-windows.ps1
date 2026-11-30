param(
    [string[]]$Target = @("ps2EntryRunner", "suikoden_priority_test"),
    [ValidateRange(1, 256)][int]$Jobs = 12,
    [string]$BuildRoot = ""
)

# Incremental rebuild of an already configured Windows runtime build directory
# (see build-windows.ps1). It does not check the upstream checkout or reconfigure
# beyond what CMake decides is needed; use build-windows.ps1 for a fresh build.
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio x64 C++ build tools were not found." }
Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not $BuildRoot) { $BuildRoot = Join-Path $env:LOCALAPPDATA "Falena-Reborn\build" }
$build = Join-Path $BuildRoot "windows-runtime"
if (-not (Test-Path (Join-Path $build "CMakeCache.txt"))) { throw "Configure $build with build-windows.ps1 first." }
Set-Location $build
& $cmake --build $build --target @Target --parallel $Jobs
exit $LASTEXITCODE
