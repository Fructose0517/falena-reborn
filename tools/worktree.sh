#!/usr/bin/env bash
# Work lanes: a few git worktrees of this repository at fixed paths, so several sessions (people or
# agents) can work at once without sharing a working copy, an index or a build folder
# (DEVLOG "Work lanes", CONTRIBUTING "Working in parallel").
#
# A lane is ../<repo>-lane-<N> (N = 1..3). It keeps its folder and its build folder
# (%LOCALAPPDATA%\Falena-Reborn\build-lane-<N>) between uses: a session claims a free lane, works
# on a new branch there, merges it, and releases the lane. Nothing is deleted after a merge, and the
# next build in that lane is incremental.
#
# In a lane, private/, external/, .venv*, resources/ and CLAUDE.md are links to the main checkout's:
# save states, attempt runs (one shared numbering), the disc image, the generated code and the
# Python environment are shared. Windows cannot follow these links through \\wsl.localhost, so the
# build and probe scripts take those folders from the main checkout (tools/lane.sh, lane.ps1).
# Shared generated code: run `tools/project.py recompile` from one checkout at a time, and only
# from a branch whose translation changes are meant for everyone.
#
#   tools/worktree.sh claim NAME     take a free lane (made on first use), branch work/NAME from main
#   tools/worktree.sh build [N]      first build of a lane's folder (build-windows.ps1 -Dev, ~15 min)
#   tools/worktree.sh release [N]    branch merged into main: back to main, lane free (run in or name it)
#   tools/worktree.sh status         every lane: owner, branch, clean or not, build present
#   tools/worktree.sh remove N       delete a free lane and its build folder (to free disk space)
#   tools/worktree.sh links [N]      re-create a lane's links (after moving the main checkout)
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
main="$(git -C "$here" worktree list --porcelain | awk '/^worktree /{print substr($0, 10); exit}')"
max_lanes="${FALENA_MAX_LANES:-3}"
lane_dir() { echo "$(dirname "$main")/$(basename "$main")-lane-$1"; }
local_app() { wslpath -u "$(powershell.exe -NoProfile -Command '$env:LOCALAPPDATA' | tr -d '\r')"; }
build_dir() { echo "$(local_app)/Falena-Reborn/build-lane-$1"; }
die() { echo "worktree: $*" >&2; exit 1; }

# The lane number of the current directory's checkout, or of argument $1.
which_lane() {
    if [[ -n "${1:-}" ]]; then echo "$1"; return; fi
    local top; top="$(git rev-parse --show-toplevel 2>/dev/null)" || die "not in a checkout; name the lane"
    [[ -f "$top/.falena-lane.json" ]] || die "$top is the main checkout, not a lane; name the lane"
    python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["lane"])' "$top/.falena-lane.json"
}

make_links() {
    local dir="$1" name
    for name in private external .venv .venv-windows resources CLAUDE.md; do
        [[ -e "$main/$name" || -L "$main/$name" ]] || continue
        if [[ -e "$dir/$name" && ! -L "$dir/$name" ]]; then die "$dir/$name is a real file or folder; move it away first"; fi
        ln -sfn "$main/$name" "$dir/$name"
    done
}

create_lane() {
    local n="$1" dir; dir="$(lane_dir "$n")"
    # The links and lane files are ignored in every checkout through the shared info/exclude, so
    # a lane on any branch (whatever its .gitignore) stays clean: "/private/" in .gitignore
    # matches folders only, not links.
    local exclude; exclude="$(git -C "$main" rev-parse --path-format=absolute --git-common-dir)/info/exclude"
    mkdir -p "$(dirname "$exclude")"; touch "$exclude"
    local pattern
    for pattern in /private /external '/.venv*' /resources /CLAUDE.md /.falena-lane.json /.falena-lane-owner; do
        grep -qxF -- "$pattern" "$exclude" || echo "$pattern" >>"$exclude"
    done
    git -C "$main" worktree add --detach "$dir" main >/dev/null
    make_links "$dir"
    python3 - "$dir/.falena-lane.json" "$n" "$main" "$(wslpath -w "$main")" <<'EOF'
import json, sys
path, lane, main, main_windows = sys.argv[1:5]
json.dump({"lane": int(lane), "main": main, "mainWindows": main_windows}, open(path, "w"), indent=2)
EOF
    echo "made lane $n: $dir"
}

is_free() { # a lane that exists, was released (no owner, no branch checked out) and is clean
    local dir; dir="$(lane_dir "$1")"
    [[ -d "$dir" && ! -f "$dir/.falena-lane-owner" ]] || return 1
    ! git -C "$dir" symbolic-ref --quiet HEAD >/dev/null || return 1
    [[ -z "$(git -C "$dir" status --porcelain)" ]]
}

case "${1:-}" in
claim)
    name="${2:-}"; [[ "$name" =~ ^[A-Za-z0-9._-]+$ ]] || die "claim NAME (letters, digits, . _ -)"
    git -C "$main" rev-parse --verify --quiet "refs/heads/work/$name" >/dev/null && die "branch work/$name exists already"
    n=""
    for ((i = 1; i <= max_lanes; i++)); do if is_free "$i"; then n="$i"; break; fi; done
    if [[ -z "$n" ]]; then
        for ((i = 1; i <= max_lanes; i++)); do [[ -d "$(lane_dir "$i")" ]] || { n="$i"; create_lane "$n"; break; }; done
    fi
    [[ -n "$n" ]] || die "all $max_lanes lanes are taken (tools/worktree.sh status); release one first"
    dir="$(lane_dir "$n")"
    git -C "$dir" switch --quiet -c "work/$name" main
    printf '%s\nclaimed %s\n' "$name" "$(date -Iseconds)" >"$dir/.falena-lane-owner"
    echo "lane $n: $dir (branch work/$name from main)"
    [[ -f "$(build_dir "$n")/windows-runtime/CMakeCache.txt" ]] \
        && echo "build folder ready: probe.sh rebuilds it incrementally" \
        || echo "no build yet: tools/worktree.sh build $n (about 15 minutes)"
    ;;
build)
    n="$(which_lane "${2:-}")"; dir="$(lane_dir "$n")"; [[ -d "$dir" ]] || die "no lane $n"
    cd "$(local_app)" # cmd.exe and the linker cannot run from a UNC working directory
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w "$dir/tools/build-windows.ps1")" \
        -Stage Runtime -Dev -Jobs "$(( $(nproc) * 3 / 4 > 0 ? $(nproc) * 3 / 4 : 1 ))" # 75% of the threads
    ;;
release)
    n="$(which_lane "${2:-}")"; dir="$(lane_dir "$n")"; [[ -d "$dir" ]] || die "no lane $n"
    [[ -z "$(git -C "$dir" status --porcelain)" ]] || die "lane $n has uncommitted changes; commit or discard them first"
    branch="$(git -C "$dir" symbolic-ref --quiet --short HEAD || true)"
    if [[ -n "$branch" ]]; then
        if git -C "$main" merge-base --is-ancestor "$branch" main; then
            git -C "$dir" switch --quiet --detach main
            git -C "$main" branch --quiet -d "$branch"
            echo "lane $n: $branch was merged into main and is deleted"
        else
            die "$branch is not merged into main; merge it (or delete it on purpose) before releasing"
        fi
    else
        git -C "$dir" switch --quiet --detach main
    fi
    rm -f "$dir/.falena-lane-owner"
    echo "lane $n is free"
    ;;
status)
    for ((i = 1; i <= max_lanes; i++)); do
        dir="$(lane_dir "$i")"
        if [[ ! -d "$dir" ]]; then echo "lane $i: not made yet"; continue; fi
        owner="free"; [[ -f "$dir/.falena-lane-owner" ]] && owner="taken by $(head -1 "$dir/.falena-lane-owner")"
        branch="$(git -C "$dir" symbolic-ref --quiet --short HEAD || echo "detached at $(git -C "$dir" rev-parse --short HEAD)")"
        dirty=""; [[ -n "$(git -C "$dir" status --porcelain)" ]] && dirty=", uncommitted changes"
        built="no build"; [[ -f "$(build_dir "$i")/windows-runtime/CMakeCache.txt" ]] && built="built"
        echo "lane $i: $owner, $branch$dirty, $built ($dir)"
    done
    ;;
remove)
    n="${2:-}"; [[ "$n" =~ ^[0-9]+$ ]] || die "remove N"
    dir="$(lane_dir "$n")"; [[ -d "$dir" ]] || die "no lane $n"
    is_free "$n" || die "lane $n is taken or has uncommitted changes; release it first"
    # The links are removed with the folder; what they point to (the main checkout's) is not.
    for name in private external .venv .venv-windows resources CLAUDE.md; do [[ -L "$dir/$name" ]] && rm "$dir/$name"; done
    git -C "$main" worktree remove "$dir"
    bd="$(build_dir "$n")"
    if [[ -d "$bd" ]]; then
        (cd "$(local_app)" && powershell.exe -NoProfile -Command "Remove-Item -LiteralPath '$(wslpath -w "$bd")' -Recurse -Force")
    fi
    echo "lane $n and its build folder are deleted"
    ;;
links)
    n="$(which_lane "${2:-}")"; make_links "$(lane_dir "$n")"; echo "links of lane $n re-made"
    ;;
*)
    sed -n '2,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
