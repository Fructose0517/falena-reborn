# Work lanes (tools/worktree.sh, DEVLOG "Work lanes"): extra git worktrees of this repository at
# fixed paths, each with its own build folder. A lane's private/, external/ and .venv are Linux
# links to the main checkout's, which Windows cannot follow through \\wsl.localhost, so Windows
# scripts take those folders from the main checkout (.falena-lane.json, written by worktree.sh).
# The main checkout has no such file: everything stays as before.

function Get-FalenaLane([string]$Root) {
    $file = Join-Path $Root ".falena-lane.json"
    if (Test-Path -LiteralPath $file) {
        $lane = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
        return [pscustomobject]@{
            Lane      = [int]$lane.lane
            Shared    = [string]$lane.mainWindows # holds private\ and external\
            BuildRoot = Join-Path $env:LOCALAPPDATA ("Falena-Reborn\build-lane-" + $lane.lane)
        }
    }
    return [pscustomobject]@{ Lane = 0; Shared = $Root; BuildRoot = "" }
}
