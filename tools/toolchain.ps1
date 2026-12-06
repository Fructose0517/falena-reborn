# The pinned build toolchain (ROADMAP section 5, item 8; DEVLOG "Pinned toolchain"), shared by
# setup.ps1, build-windows.ps1, rebuild-windows.ps1 and check-upstream.ps1 (dot-source this file).
#
# The game is compiled on each player's PC, so the compiler is part of what we ship. The game
# (build-windows.ps1 -Stage Runtime) is compiled with clang-cl, Visual Studio's own Clang (DEVLOG
# "60 fps: clang-cl for every build"), against the MSVC toolset's headers and libraries below; the
# recompiler tools with MSVC's cl. Every build uses the MSVC toolset below, the one the development PC builds and tests with, through
# Visual Studio's side-by-side toolset component: a Visual Studio update installs a newer default
# compiler but keeps this one. To move to a newer toolset: install its component here, rebuild,
# run tools/smoke.sh and the regression tests, then change the values below in the same commit.

$FalenaToolchain = [pscustomobject]@{
    # MSVC toolset major.minor (cl 19.51); Enter-VsDevShell -vcvars_ver picks it.
    MsvcToolset   = "14.51"
    MsvcComponent = "Microsoft.VisualStudio.Component.VC.14.51.x86.x64"
    # The Windows SDK the development PC builds with (10.0.26100). Without any SDK CMake's compiler
    # test fails ("No CMAKE_C_COMPILER could be found"): setup adds it with the parts above.
    SdkComponent  = "Microsoft.VisualStudio.Component.Windows11SDK.26100"
    # clang-cl ("C++ Clang Compiler for Windows"; a 1.8 GB download, ~5 GB installed). It has no
    # side-by-side versions: its version follows the Visual Studio release (clang 20 in 18.x).
    ClangComponent = "Microsoft.VisualStudio.Component.VC.Llvm.Clang"
    # Visual Studio Build Tools 2026 (18.x) through winget; the bootstrapper always installs the
    # channel's current release, so the toolset component above is what pins the compiler.
    BuildToolsId  = "Microsoft.VisualStudio.BuildTools"
    BuildToolsName = "Visual Studio Build Tools 2026"
    # Python for the build scripts: a portable CPython from python-build-standalone (the build
    # astral-sh publishes for uv), unpacked into .tools\python by setup.ps1; the PC's own Python is
    # never used. To move: change the version, release and both SHA-256 (the release page lists them
    # per file), run setup on a clean PC.
    PythonVersion = "3.12.16"
    PythonRelease = "20261124"
    PythonSha256  = @{
        "x64"   = "96694b50dcfde13d56e40346ddaa552a9cd650290e9b933cecf83c1d82226960"
        "arm64" = "005f88ec67b0821df5e90406b561c7698a9fba8387c1e5298a862b6639ad65b9"
    }
}

function Get-FalenaVsComponents([string]$ProductId = "Microsoft.VisualStudio.Product.BuildTools") {
    # What setup installs or adds: the C++ workload, CMake tools, the pinned toolset, clang-cl and the
    # Windows SDK.
    # The C++ workload has another name in each edition: VCTools exists only in the Build Tools,
    # NativeDesktop ("Desktop development with C++") in Community, Professional and Enterprise
    # (DEVLOG "Setup: Visual Studio Installer exit code 87").
    $workload = if ($ProductId -eq "Microsoft.VisualStudio.Product.BuildTools") { "Microsoft.VisualStudio.Workload.VCTools" }
                else { "Microsoft.VisualStudio.Workload.NativeDesktop" }
    @($workload, "Microsoft.VisualStudio.Component.VC.CMake.Project", $FalenaToolchain.MsvcComponent,
      $FalenaToolchain.ClangComponent, $FalenaToolchain.SdkComponent)
}

function Test-FalenaWindowsSdk {
    # Whether a Windows 10/11 SDK the build can use is installed: its headers and x64 libraries.
    $roots = @(${env:ProgramFiles(x86)}, $env:ProgramFiles) | Where-Object { $_ } | ForEach-Object { Join-Path $_ "Windows Kits\10" }
    foreach ($root in $roots) {
        $include = Join-Path $root "Include"
        if (-not (Test-Path -LiteralPath $include)) { continue }
        foreach ($version in @(Get-ChildItem -LiteralPath $include -Directory -Filter "10.*" -ErrorAction SilentlyContinue)) {
            $lib = Join-Path $root "Lib\$($version.Name)"
            if ((Test-Path -LiteralPath (Join-Path $version.FullName "um\windows.h")) -and
                (Test-Path -LiteralPath (Join-Path $lib "um\x64\kernel32.lib")) -and
                (Test-Path -LiteralPath (Join-Path $lib "ucrt\x64\ucrt.lib"))) { return $true }
        }
    }
    return $false
}

function Get-FalenaVsInstances {
    # Every Visual Studio instance with x64 C++ tools, newest first, with its MSVC toolset folders.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return @() }
    $json = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
    if (-not $json) { return @() }
    # (Windows PowerShell 5.1's ConvertFrom-Json writes a JSON array as ONE object, and @() keeps it
    # whole: with two or more instances $_ was the array and [version] failed, "Cannot convert the
    # System.Object[] value ... to type System.Version". A variable piped on enumerates it.)
    $parsed = $json | Out-String | ConvertFrom-Json
    $parsed | Sort-Object { [version]$_.installationVersion } -Descending | ForEach-Object {
        $msvc = Join-Path $_.installationPath "VC\Tools\MSVC"
        $toolsets = @(if (Test-Path $msvc) { Get-ChildItem $msvc -Directory | ForEach-Object Name })
        $cmake = Join-Path $_.installationPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
        # (no [0] on the result: under Set-StrictMode -Version Latest, as setup.ps1 and the build
        # scripts run, indexing an empty array throws "Index was outside the bounds of the array"
        # on every PC whose Visual Studio lacks the pinned toolset; Select-Object gives $null)
        $pinnedToolset = $toolsets | Where-Object { $_ -like "$($FalenaToolchain.MsvcToolset).*" } |
            Sort-Object -Descending | Select-Object -First 1
        [pscustomobject]@{
            Path     = $_.installationPath
            Version  = $_.installationVersion
            Major    = ([version]$_.installationVersion).Major
            Toolset  = $pinnedToolset
            Toolsets = $toolsets
            HasCMake = Test-Path $cmake
            Clang    = Join-Path $_.installationPath "VC\Tools\Llvm\x64\bin\clang-cl.exe"
            HasClang = Test-Path (Join-Path $_.installationPath "VC\Tools\Llvm\x64\bin\clang-cl.exe")
        }
    }
}

function Find-FalenaVisualStudio([switch]$AllowOtherToolset) {
    # The instance with the pinned toolset, the CMake tools and clang-cl. With -AllowOtherToolset
    # (developer builds only), the newest instance with CMake tools when none has all of them
    # (build-windows.ps1 then says what is missing).
    $instances = @(Get-FalenaVsInstances)
    $pinned = @($instances | Where-Object { $_.Toolset -and $_.HasCMake -and $_.HasClang } | Select-Object -First 1)
    if ($pinned) { return $pinned[0] }
    if ($AllowOtherToolset) {
        $any = @($instances | Where-Object { $_.HasCMake } | Select-Object -First 1)
        if ($any) { return $any[0] }
    }
    return $null
}

function Enter-FalenaVsShell($instance) {
    # The compiler environment of $instance with the pinned toolset when it has it.
    Import-Module (Join-Path $instance.Path "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
    # (vsdevcmd calls vswhere by name: without its folder on PATH it prints "'vswhere.exe' is not
    # recognized" into every build log)
    $installer = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer"
    if (($env:Path -split ';') -notcontains $installer) { $env:Path = "$installer;$env:Path" }
    $arguments = "-arch=x64 -host_arch=x64"
    if ($instance.Toolset) {
        $arguments += " -vcvars_ver=$($FalenaToolchain.MsvcToolset)"
    } else {
        Write-Warning ("MSVC $($FalenaToolchain.MsvcToolset) is not installed in $($instance.Path) " +
            "(found: $($instance.Toolsets -join ', ')). This build uses another compiler than players get: " +
            "add the component $($FalenaToolchain.MsvcComponent) in the Visual Studio Installer.")
    }
    Enter-VsDevShell -VsInstallPath $instance.Path -SkipAutomaticLocation -DevCmdArguments $arguments | Out-Null
}
