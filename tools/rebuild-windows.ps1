param(
    [string[]]$Target = @("ps2EntryRunner", "suikoden_priority_test"),
    # 75% of the logical processors (12 of 16), so the PC stays usable while it builds.
    [ValidateRange(1, 256)][int]$Jobs = [Math]::Max(1, [int][Math]::Floor([Environment]::ProcessorCount * 0.75)),
    [string]$BuildRoot = ""
)

# Incremental rebuild of an already configured Windows runtime build directory
# (see build-windows.ps1). It does not check the upstream checkout or reconfigure
# beyond what CMake decides is needed; use build-windows.ps1 for a fresh build.
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot "toolchain.ps1") # the pinned MSVC toolset (DEVLOG "Pinned toolchain")
$instance = Find-FalenaVisualStudio -AllowOtherToolset
if (-not $instance) { throw "Visual Studio x64 C++ build tools were not found." }
$vs = $instance.Path
Enter-FalenaVsShell $instance
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not $BuildRoot) {
    . (Join-Path $PSScriptRoot "lane.ps1") # a work lane has its own build folder (tools/worktree.sh)
    $lane = Get-FalenaLane (Split-Path $PSScriptRoot -Parent)
    $BuildRoot = if ($lane.Lane -gt 0) { $lane.BuildRoot } else { Join-Path $env:LOCALAPPDATA "Falena-Reborn\build" }
}
$build = Join-Path $BuildRoot "windows-runtime"
if (-not (Test-Path (Join-Path $build "CMakeCache.txt"))) { throw "Configure $build with build-windows.ps1 first." }
Set-Location $build
& $cmake --build $build --target @Target --parallel $Jobs
exit $LASTEXITCODE
