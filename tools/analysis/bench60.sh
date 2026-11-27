#!/usr/bin/env bash
# 60 fps benchmark (DEVLOG "60 fps: compiler optimisation"): three scenes from save states at
# SUIKODEN_FPS60=1 (no interpolation, sound on), mean game frames (flips) per second after the
# first 6 seconds and the worst one-second window, from SUIKODEN_FPS lines.
#   street: Lordlake street, walking (lordlake-street-spu2)
#   hall:   palace hall cutscene (p100), presses on the frame clock
#   throne: throne-room audience (p150), presses on the frame clock
#   harbour: Sol-Falena harbour arrival (harbour60), presses on the frame clock
# usage: tools/analysis/bench60.sh LABEL [REPEATS] [-B]
set -euo pipefail
cd "$(dirname "$0")/../.."
label=${1:?label}; repeats=${2:-1}; build=${3:-}
win_tmp="$(wslpath -u "$(powershell.exe -NoProfile -Command '$env:TEMP' | tr -d '\r')")"
printf 'SUIKODEN_FPS60=1\n' > "$win_tmp/bench60-settings.ini"
export SUIKODEN_SETTINGS="$(wslpath -w "$win_tmp/bench60-settings.ini")" SUIKODEN_FPS=1 SUIKODEN_SCRIPT_CLOCK=flips
export WSLENV="SUIKODEN_SETTINGS:SUIKODEN_FPS:SUIKODEN_SCRIPT_CLOCK:${WSLENV:-}"
presses() { # START COUNT STEP
    local s="waitload" f=$1
    for ((i = 0; i < $2; i++)); do f=$((f + $3)); s="$s,untilf:$f,key:X:200"; done
    echo "$s,quit"
}
mean() { # attempt dir -> mean flips/s after 6 s
    grep -a '\[FPS\]' "$1/stderr.log" | grep -o 'flips/s=[0-9.]*' | cut -d= -f2 |
        awk 'NR > 6 { s += $1; n++; if (min == "" || $1 < min) min = $1 } END { if (n) printf "%.1f (min %.1f)", s / n, min; else printf "n/a" }'
}
run() { # scene state steps
    tools/probe.sh $build -n "bench-$label-$1" --load "$2" --game 300 -s "$3" > /dev/null 2>&1 || true
    build=-B
    local d; d=$(ls -td private/attempts/bench-"$label"-"$1"-* | head -1)
    printf '%-7s %16s  %s\n' "$1" "$(mean "$d")" "$d"
}
for ((r = 0; r < repeats; r++)); do
    run street lordlake-street-spu2 "waitload,key:LEFT:#700,key:DOWN:#700,key:RIGHT:#700,quit"
    run hall private/states/p100.state "$(presses 16320 20 150)"
    run throne private/states/p150.state "$(presses 25700 20 150)"
    run harbour private/states/harbour60.state "$(presses 12186 20 150)"
done
