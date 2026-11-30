# Dry run of our PS2Recomp changes against another upstream revision (ROADMAP section 5, item 5;
# DEVLOG "Upstream patch dry run"). Nothing in external/ or the build directory changes:
#
#   1. a temporary checkout of PS2Recomp at -Ref (default: upstream main),
#   2. the committed patch series (patches/ps2recomp/*.patch) applied with git apply,
#   3. a CMake configure (no compile) with SUIKODEN_PATCH_CHECK=ON, so every build-copy patch
#      (suikoden_replace_once in tools/cmake/*.cmake) whose text no longer matches is listed as a
#      [PATCHCHECK] line instead of stopping at the first.
#
#   powershell -ExecutionPolicy Bypass -File tools\check-upstream.ps1 [-Ref main|<commit>] [-Keep]
#   powershell ... -File tools\check-upstream.ps1 -Compile   (also compile the runtime and IOP
#       libraries and link suikoden_priority_test: finds clashes no text check sees, such as an
#       upstream file or class with the same name as one we add; about 15 minutes)
#   powershell ... -File tools\check-upstream.ps1 -Checkout DIR   (an existing, already patched
#       checkout, e.g. one being re-anchored: steps 1 and 2 are skipped)
#   powershell ... -File tools\check-upstream.ps1 -Private DIR   (the generated code and game files
#       from another checkout's private/ folder, e.g. when this one is a git worktree)
#
# Exit code 0 when everything applies. Run it monthly or before moving ps2recomp-revision.txt.
param(
    [string]$Ref = "main",
    [switch]$Keep, # keep the temporary checkout and build directory
    [string]$Checkout = "", # use this checkout as it is (no clone, no patch series)
    [switch]$Compile, # 4. compile and link after the configure
    [string]$Private = "" # private/ folder with generated/ and game/ (default: this checkout's)
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$local = Join-Path $root "external\PS2Recomp"
if (-not $Private) { $Private = Join-Path $root "private" }
$work = Join-Path ([IO.Path]::GetTempPath()) "falena-upstream-check"
$build = Join-Path $work "build"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory $work | Out-Null
$failed = @()
$pinned = (Get-Content (Join-Path $root "ps2recomp-revision.txt") -Raw).Trim()
if ($Checkout) {
    $checkout = (Resolve-Path $Checkout).ProviderPath
    $ErrorActionPreference = "Continue" # (a checkout on another file system: git may refuse it)
    $commit = "$(& git -C $checkout rev-parse HEAD 2>$null)".Trim()
    $ErrorActionPreference = "Stop"
    if (-not $commit) { $commit = "(unknown commit)" }
    Write-Host "Checkout $checkout at $commit (pinned: $pinned)"
} else {
$checkout = Join-Path $work "PS2Recomp"

# 1. The checkout (objects borrowed from external/PS2Recomp when it exists: a small download).
$clone = @("clone", "--quiet", "--no-checkout")
if (Test-Path (Join-Path $local ".git")) { $clone += @("--reference-if-able", $local) }
$ErrorActionPreference = "Continue" # (git's progress and notes on stderr)
& git -c core.longpaths=true @clone "https://github.com/ran-j/PS2Recomp.git" $checkout 2>&1 | Out-Null
$ErrorActionPreference = "Stop"
if ($LASTEXITCODE -ne 0) { throw "git clone failed" }
& git -c core.longpaths=true -C $checkout checkout --quiet $Ref
if ($LASTEXITCODE -ne 0) { throw "git checkout $Ref failed" }
$commit = (& git -C $checkout rev-parse HEAD).Trim()
Write-Host "PS2Recomp $Ref = $commit (pinned: $pinned)"

# 2. The patch series.
$ErrorActionPreference = "Continue" # (git's messages on stderr)
foreach ($patch in Get-ChildItem (Join-Path $root "patches\ps2recomp\*.patch") | Sort-Object Name) {
    $why = & git -C $checkout apply --whitespace=nowarn $patch.FullName 2>&1 | ForEach-Object { "$_" } |
        Where-Object { $_ -match '^error:' } | Select-Object -First 1
    if ($LASTEXITCODE -ne 0) { $failed += "patch series: $($patch.Name) does not apply ($why)" }
}
$ErrorActionPreference = "Stop"
}

# 3. The build-copy patches, through a configure with the build's own options.
. (Join-Path $PSScriptRoot "toolchain.ps1")
$instance = Find-FalenaVisualStudio -AllowOtherToolset
if (-not $instance) { throw "Visual Studio x64 C++ build tools were not found." }
$vs = $instance.Path
Enter-FalenaVsShell $instance
$cmake = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$options = @(
    "-S", $checkout, "-B", $build, "-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=$ninja",
    "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF", "-DPS2X_BUILD_RECOMP=OFF", "-DPS2X_BUILD_ANALYZER=OFF",
    "-DCMAKE_PROJECT_PS2RetroX_INCLUDE=$(Join-Path $PSScriptRoot 'cmake\runtime-integration.cmake')",
    "-DSUIKODEN_GENERATED_DIR=$(Join-Path $Private 'generated')",
    "-DSUIKODEN_ELF=$(Join-Path $Private 'game\SLUS_212.91')",
    "-DPS2X_ENABLE_SCCACHE=OFF", "-DSUIKODEN_PATCH_CHECK=ON",
    # (the generated code was made with the pinned revision; this run only tests the patches)
    "-DSUIKODEN_REVISION=$pinned"
)
# (Windows PowerShell turns a native program's stderr lines into errors under "Stop": CMake's
# warnings would end the script)
$ErrorActionPreference = "Continue"
$output = & $cmake @options 2>&1 | ForEach-Object { "$_" }
$ErrorActionPreference = "Stop"
$output | Set-Content (Join-Path $work "configure.log")
$checks = @($output | Select-String -Pattern '\[PATCHCHECK\] (patching .*)$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
$failed += $checks | ForEach-Object { "build-copy patch: $_" }
$errors = @($output | Select-String -Pattern 'CMake Error' | Where-Object { $_ -notmatch 'PATCHCHECK' })
$applied = @($output | Select-String -Pattern 'every build-copy patch applies').Count -gt 0
# (the deferred summary also prints when the configure stopped at another error first, so that
# run checked only the patches reached before it: count the error as a failure)
# (the summary of the [PATCHCHECK] lines is itself a CMake error: not another failure)
if (-not ($output | Select-String -Pattern 'no longer apply to this PS2Recomp' -Quiet)) {
    $failed += $errors | Select-Object -First 3 | ForEach-Object { "configure error: $("$_".Trim())" }
}

# 4. Compile and link (only when the configure finished: a stale patch already explains errors).
if ($Compile -and $failed.Count -eq 0 -and $applied) {
    Write-Host "Compiling the runtime and IOP libraries..."
    $ErrorActionPreference = "Continue"
    $compileLog = & $cmake --build $build --target suikoden_priority_test 2>&1 | ForEach-Object { "$_" }
    $compileOk = $LASTEXITCODE -eq 0
    $ErrorActionPreference = "Stop"
    $compileLog | Set-Content (Join-Path $work "build.log")
    if (-not $compileOk) {
        $first = @($compileLog | Select-String -Pattern ': (fatal )?error |LNK[0-9]+' | Select-Object -First 5 | ForEach-Object { "$_".Trim() })
        $failed += "compile/link failed: $($first -join ' / ') (full log: $work\build.log)"
    }
}

Write-Host ""
if ($failed.Count -eq 0 -and $applied) {
    Write-Host "Everything applies to PS2Recomp $commit." -ForegroundColor Green
} else {
    foreach ($line in $failed) { Write-Host "  $line" -ForegroundColor Yellow }
    if ($errors.Count -gt 0 -and $checks.Count -eq 0) {
        Write-Host "  The configure stopped before the summary (another check failed): see $work\configure.log" -ForegroundColor Yellow
    }
    Write-Host "$($failed.Count) change(s) need updating for PS2Recomp $commit. Full log: $work\configure.log"
}
if (-not $Keep -and $failed.Count -eq 0 -and $applied) { Remove-Item -Recurse -Force $work }
if ($failed.Count -eq 0 -and $applied) { exit 0 } else { exit 1 }
