# Sourced by tools/probe.sh and tools/smoke.sh after tools/lane.sh (DEVLOG "Run lock"). One game run
# at a time on this PC, across the main checkout and every work lane: two games at once spoil timing
# runs, and a rebuild cannot link while a game runs from that build folder.
#
# falena_run_lock LABEL takes the lock (private/run.lock of the main checkout, so lanes share it)
# and holds it until the calling script exits; it then also waits for any FalenaReborn.exe already
# running (played by hand, tools/play.ps1, setup). It waits up to FALENA_RUN_LOCK_WAIT seconds
# (default 7200; 0 = fail at once if busy). Scripts that call probe.sh while holding the lock
# (smoke.sh) export FALENA_RUN_LOCK_HELD=1, so the inner calls do not wait for themselves.
# FALENA_RUN_LOCK=off skips it (a run that must overlap on purpose).
falena_game_running() {
    /mnt/c/Windows/System32/tasklist.exe /FI "IMAGENAME eq FalenaReborn.exe" /NH /FO CSV 2>/dev/null \
        | grep -qi '"FalenaReborn.exe"'
}

falena_run_lock() {
    local label="$1"
    [[ "${FALENA_RUN_LOCK:-}" == off || -n "${FALENA_RUN_LOCK_HELD:-}" ]] && return 0
    local wait="${FALENA_RUN_LOCK_WAIT:-7200}" lock="$falena_shared/private/run.lock"
    local info="$lock.owner" start; start=$(date +%s)
    exec 9>>"$lock"
    if ! flock -n 9; then
        echo "run lock: busy, held by: $(cat "$info" 2>/dev/null || echo unknown); waiting up to ${wait}s" >&2
        flock -w "$wait" 9 || { echo "run lock: still busy after ${wait}s; giving up" >&2; exit 3; }
    fi
    if falena_game_running; then
        echo "run lock: a FalenaReborn.exe is already running (played by hand?); waiting for it to close" >&2
        while falena_game_running; do
            (( $(date +%s) - start < wait )) || { echo "run lock: the game still runs after ${wait}s; giving up" >&2; exit 3; }
            sleep 5
        done
    fi
    local waited=$(( $(date +%s) - start ))
    ((waited < 2)) || echo "run lock: taken after ${waited}s" >&2
    printf '%s (lane %s, pid %s, since %s)\n' "$label" "$falena_lane" "$$" "$(date +%H:%M:%S)" >"$info"
    export FALENA_RUN_LOCK_HELD=1
}
