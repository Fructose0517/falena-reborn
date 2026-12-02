#!/usr/bin/env bash
# Map sweep (DEVLOG "Map sweep"): warp to maps through the debug room's MAP test (development build)
# and check each one: the room opened, no missing translated function, no unhandled RPC, the game
# still drawing pictures after the load (flips/s), a capture that is not blank. One tools/probe.sh
# run per map; results in private/attempts/map-sweep-<NN>/summary.tsv, attempts as sweep-A-M-<NN>.
#
#   tools/map-sweep.sh [-B] [AREA[:MAP]]...   (default: every area and map of runtime/debugroom-map-names.tsv)
#
# -B skips the first rebuild (later runs never rebuild). A map takes about a minute.
set -uo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
source "$root/tools/lane.sh"
source "$root/tools/run-lock.sh"
build=(); targets=()
for a in "$@"; do
    case "$a" in
        -B) build=(-B) ;;
        [0-9]*) targets+=("$a") ;;
        *) echo "unknown argument: $a" >&2; exit 2 ;;
    esac
done
# area map name (maps only), from the names table
mapfile -t all < <(awk -F'\t' '!/^#/ && $1 == "M" {print $2 "\t" $3 "\t" $7}' runtime/debugroom-map-names.tsv)
area_name() { awk -F'\t' -v a="$1" '!/^#/ && $1 == "A" && $2 == a {print $7}' runtime/debugroom-map-names.tsv; }
selected=()
for row in "${all[@]}"; do
    IFS=$'\t' read -r area map name <<<"$row"
    if ((${#targets[@]} == 0)); then selected+=("$row"); continue; fi
    for t in "${targets[@]}"; do
        if [[ "$t" == "$area" || "$t" == "$area:$map" ]]; then selected+=("$row"); break; fi
    done
done
n=1; while [[ -e "private/attempts/map-sweep-$(printf %02d $n)" ]]; do ((n++)); done
out="private/attempts/map-sweep-$(printf %02d $n)"; mkdir -p "$out"
summary="$out/summary.tsv"
printf 'area\tmap\tarea name\tmap name\tresult\tmissing\tunhandled RPC\tflips/s after load\tcapture bytes\tattempt\n' >"$summary"
export SUIKODEN_FPS=1; export WSLENV="SUIKODEN_FPS:${WSLENV:-}"
falena_run_lock "map sweep" # held for all the runs: no other game between them
echo "map sweep: ${#selected[@]} maps -> $out"
fails=0
for row in "${selected[@]}"; do
    IFS=$'\t' read -r area map name <<<"$row"
    probe_out="$(tools/probe.sh "${build[@]}" -n "sweep-$area-$map" --warp "$area:$map" --game 150 -s "wait:4,cap:a,wait:4,cap:b,quit" 2>&1)"
    status=$?
    build=(-B)
    attempt="$(ls -d private/attempts/sweep-"$area"-"$map"-* 2>/dev/null | sort -V | tail -1)"
    err="$attempt/stderr.log"
    missing="$(grep -ac 'missing-target' "$err" 2>/dev/null || true)"
    rpc="$(grep -ac 'trace:unhandled' "$err" 2>/dev/null || true)"
    # flips/s samples (every 2 s) of the last 8 s: the map's own frames after the load
    fps="$(grep -aoE 'flips/s=[0-9.]+' "$err" 2>/dev/null | tail -4 | sed 's/flips\/s=//' | sort -n | head -1)"
    bytes="$(stat -c %s "$attempt/b-gpu.png" 2>/dev/null || echo 0)"
    result=ok
    if ((status == 3)); then result="debug room did not open"
    elif ((missing > 0 || rpc > 0)); then result="missing code"
    elif [[ -z "$fps" ]] || awk -v f="$fps" 'BEGIN{exit !(f < 5)}'; then result="no pictures (frozen?)"
    elif ((bytes < 60000)); then result="blank capture"
    fi
    [[ "$result" == ok ]] || ((fails++))
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$area" "$map" "$(area_name "$area")" "$name" "$result" \
        "$missing" "$rpc" "${fps:-none}" "$bytes" "$(basename "$attempt")" >>"$summary"
    printf '%-4s %-26s %-24s %s\n' "$area:$map" "$(area_name "$area")" "$name" "$result"
done
echo "map sweep: ${#selected[@]} maps, $fails with problems ($summary)"
((fails == 0))
