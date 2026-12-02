# Sourced by WSL scripts after they set $root (tools/worktree.sh, DEVLOG "Work lanes").
# Sets falena_lane (0 = the main checkout) and falena_shared (the checkout whose private/ and
# external/ are the real folders). In a lane those two are links that Windows cannot follow, so
# paths handed to Windows must come from falena_shared (or realpath), and the build folder is
# build-lane-<N> instead of build.
falena_lane=0
falena_shared="$root"
if [[ -f "$root/.falena-lane.json" ]]; then
    falena_lane="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["lane"])' "$root/.falena-lane.json")"
    falena_shared="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["main"])' "$root/.falena-lane.json")"
fi
if [[ "$falena_lane" == 0 ]]; then falena_build_name="build"; else falena_build_name="build-lane-$falena_lane"; fi
