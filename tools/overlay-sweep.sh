#!/usr/bin/env bash
# Overlay sweep (DEVLOG "Overlay sweep"): open every test of the debug room (development build) and
# check each one: the room opened, no missing translated function, no unhandled RPC, the game still
# drawing pictures, which overlays were loaded. One tools/probe.sh run per test, with three Cross
# presses to get past the first screens; results in private/attempts/overlay-sweep-<NN>/summary.tsv,
# attempts as osweep-M-S-<NN>. The memory card (private/game/mc0) is backed up and restored.
#
#   tools/overlay-sweep.sh [-B] [MODE:SUB]...   (default: every test listed below)
#
# -B skips the first rebuild (later runs never rebuild). A test takes about 80 s.
set -uo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
source "$root/tools/lane.sh"
source "$root/tools/run-lock.sh"
# MODE:SUB and name, from the debug room's tables (DEVLOG "Debug room: the developers' menu",
# private/notes/debugmenu/tables.txt). Left out: 1:0 NEW GAME2 (the story), 8:0 MAP test (tools/map-sweep.sh),
# 9:1 MEMORYCARD (writes the card), 13:2-13:8 (more "Now Loading" screens), 16:1 and 17:1 (menus).
tests=(
    "5:1 WAR 1" "5:2 WAR 2" "5:3 WAR 3" "5:4 WAR 4" "5:5 WAR 5" "5:6 WAR 6" "5:7 WAR 7" "5:8 WAR 8"
    "5:9 WAR 9" "5:10 WAR 10" "5:11 WAR 11" "5:12 WAR 12" "5:13 WAR 13" "5:14 WAR 14" "5:15 WAR 15"
    "5:16 WAR 16" "5:17 WAR 17" "5:18 WAR DEMO0" "5:19 WAR DEMO1" "5:20 WAR CHAR VIEWER"
    "5:21 CUTIN VIEWER" "14:0 WAR PROG DEMO" "14:1 WAR SHIP DEMO" "5:0 DEMO"
    "7:0 BATTLE" "7:1 BATTLE 2" "7:2 BATTLE VIEWER" "7:3 SHINAN TEST" "7:4 EDL_TEST"
    "8:1 EDL & MAP" "8:2 CHARA test" "8:4 Appraiser" "8:5 Blacksmith" "8:6 Trading post" "8:7 Restaurant"
    "6:0 REAL TEST" "6:1 SOUND TEST" "6:3 EDL ENTRY" "6:4 EDL CHECK" "6:5 MOVIE TEST" "6:7 CHECKER" "6:10 SHOP"
    "9:0 CHARA(Hi)" "9:6 IKKIUCH duel select"
    "10:0 2D_TEST" "10:1 2DANIM_TEST" "10:2 2DOBJ_DRAW_TEST" "10:3 108ENDING" "10:4 FEITAS"
    "10:5 MENU_TEST" "10:6 SHOP_TEST" "10:7 MAIN_COMMAND" "10:8 SOUKO" "10:9 HENSEI" "10:10 SEKIBAN"
    "11:0 GAM_TEST" "11:1 EFFECT TEST" "11:2 RYUBA_SOUGI_ENSYUU" "11:3 KEI_RYU" "11:4 TSURI VS SUBARU"
    "11:5 TSURI KAZU" "11:6 TSURI OOMONO" "11:7 TSURI NANDEMO" "11:8 TSURI NORMAL" "11:9 TSURI TALK TEST"
    "11:10 URA NO URA 10" "11:11 URA NO URA 30" "11:12 URA NO URA NORMAL" "11:13 STAFF ROLL"
    "13:0 NEWSPAPER" "13:1 NOWLOAD 0"
    "15:0 FORM TEST" "15:1 STATUS TEST" "15:2 STATUS2 TEST" "15:3 DEMO TEST"
)
build=(); targets=()
for a in "$@"; do
    case "$a" in
        -B) build=(-B) ;;
        [0-9]*:[0-9]*) targets+=("$a") ;;
        *) echo "unknown argument: $a" >&2; exit 2 ;;
    esac
done
selected=()
for row in "${tests[@]}"; do
    code="${row%% *}"
    if ((${#targets[@]} == 0)); then selected+=("$row"); continue; fi
    for t in "${targets[@]}"; do [[ "$t" == "$code" ]] && { selected+=("$row"); break; }; done
done
n=1; while [[ -e "private/attempts/overlay-sweep-$(printf %02d $n)" ]]; do ((n++)); done
out="private/attempts/overlay-sweep-$(printf %02d $n)"; mkdir -p "$out"
summary="$out/summary.tsv"
printf 'code\ttest\tresult\tmissing\tunhandled RPC\tslowest flips/s (last 8 s)\toverlays\tcapture bytes\tattempt\n' >"$summary"
# The memory card: some tests may write to it; put it back afterwards.
card=private/game/mc0
if [[ -e "$card" ]]; then cp -a "$card" "$out/mc0.backup"; fi
restore_card() { if [[ -e "$out/mc0.backup" ]]; then rm -rf "$card"; cp -a "$out/mc0.backup" "$card"; fi; }
trap restore_card EXIT
export SUIKODEN_FPS=1; export WSLENV="SUIKODEN_FPS:${WSLENV:-}"
falena_run_lock "overlay sweep" # held for all the runs: no other game between them
echo "overlay sweep: ${#selected[@]} tests -> $out"
fails=0
for row in "${selected[@]}"; do
    code="${row%% *}"; name="${row#* }"; tag="${code/:/-}"
    tools/probe.sh "${build[@]}" -n "osweep-$tag" --debug-room "$code" --game 150 \
        -s "wait:8,cap:a,key:X:200,wait:6,key:X:200,wait:6,cap:b,key:X:200,wait:10,cap:c,quit" >/dev/null 2>&1
    status=$?
    build=(-B)
    attempt="$(ls -d private/attempts/osweep-"$tag"-* 2>/dev/null | sort -V | tail -1)"
    err="$attempt/stderr.log"
    missing="$(grep -ac 'missing-target' "$err" 2>/dev/null || true)"
    rpc="$(grep -ac 'trace:unhandled' "$err" 2>/dev/null || true)"
    fps="$(grep -aoE 'flips/s=[0-9.]+' "$err" 2>/dev/null | tail -4 | sed 's/flips\/s=//' | sort -n | head -1)"
    ovl="$(grep -aoE 'overlay id 0x[0-9A-F]+' "$err" 2>/dev/null | awk '{print $3}' | sort -u | tr '\n' ' ')"
    bytes="$(stat -c %s "$attempt/c-gpu.png" 2>/dev/null || echo 0)"
    result=ok
    if ((status == 3)); then result="debug room did not open"
    elif ((missing > 0 || rpc > 0)); then result="missing code"
    elif [[ -z "$fps" ]] || awk -v f="$fps" 'BEGIN{exit !(f < 5)}'; then result="no pictures (frozen?)"
    elif ((bytes < 20000)); then result="blank capture"
    fi
    [[ "$result" == ok ]] || ((fails++))
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$code" "$name" "$result" "$missing" "$rpc" "${fps:-none}" \
        "${ovl:-none}" "$bytes" "$(basename "$attempt")" >>"$summary"
    printf '%-6s %-26s %-24s %s\n' "$code" "$name" "$result" "${ovl:-}"
done
echo "overlay sweep: ${#selected[@]} tests, $fails with problems ($summary)"
((fails == 0))
