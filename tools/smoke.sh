#!/usr/bin/env bash
# Player smoke test (ROADMAP section 5, item 2; DEVLOG "Player smoke test"): one command before each
# release. Five short runs with what players get (tools/probe.sh sets only debug switches and reads
# no settings.ini), each checked automatically:
#
#   title    boot, skip the intro, reach the title screen
#   street   a field at a save point from a state: walk, sound
#   battle   a battle from its command menu: auto battle, sound; replayed exactly (below)
#   movie    a short movie through the game's movie code to its end (MOV1_05E in place of the boat movie)
#   memcard  save at that save point (the card is backed up first and restored after)
#
# Checks per run: no missing translated function, no unhandled RPC, the median frame rate, sound
# level where there is sound, a non-blank capture, and, when references exist, the capture's PSNR
# against private/reference/smoke/<scene>.png (tools/smoke.sh --update stores the current captures
# as references). Scene results and the attempt folders are printed; exit 1 if any check fails.
#
#   tools/smoke.sh [-B] [--update] [--states DIR] [--refs DIR] [SCENE...]
#
# --states DIR and --refs DIR take another set of states and references, for another build
# (SUIKODEN_PROBE_EXE): states made by one PS2Recomp revision do not load in another (DEVLOG "Upstream
# move: smoke states"). The field state is DIR/field-savepoint.state when present, else
# DIR/user-lordlake-savepoint.state.
#
# On a checkout prepared for the European disc (its own private/: states, references, test card),
# the same scenes run in English (tools/probe.sh passes the disc's boot screens); only the battle's
# capture frame differs, as its recorded battle does (DEVLOG "European disc: smoke test").
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
source "$root/tools/lane.sh" # a work lane's build folder; paths for Windows go through realpath
source "$root/tools/run-lock.sh"
build=(); update=0; scenes=(); states="$root/private/states"; refdir="$root/private/reference/smoke"
while (($#)); do
    a="$1"; shift
    case "$a" in
        -B) build=(-B) ;;
        --update) update=1 ;;
        --states) states="$(realpath "$1")"; shift ;;
        --refs) refdir="$(realpath -m "$1")"; shift ;;
        title|street|battle|movie|memcard) scenes+=("$a") ;;
        *) echo "unknown argument: $a" >&2; exit 2 ;;
    esac
done
((${#scenes[@]})) || scenes=(title street battle movie memcard)
falena_run_lock "smoke ${scenes[*]}" # held for all the runs: no other game between them
mkdir -p "$refdir"
# The battle scene's capture frame: the results screen of the recorded battle of each disc.
# The title capture's wait: on the European disc the title appears sooner after the Start press,
# and left alone ~1,250-1,370 frames it replays the opening movie (attract mode, eu-smoke-title-59).
battle_frame=3821; title_wait=45
if grep -q '"serial": *"SLES-54087"' "$root/private/game/disc-manifest.json" 2>/dev/null; then
    battle_frame=4200; title_wait=25
fi
field="$states/field-savepoint.state"; [[ -f "$field" ]] || field="$states/user-lordlake-savepoint.state"
ffmpeg="$(ls /mnt/c/Users/*/AppData/Local/Falena-Reborn/$falena_build_name/windows-runtime/ThirdParty/ffmpeg-prefix/src/ffmpeg_external/bin/ffmpeg.exe 2>/dev/null | head -1 || true)"
export SUIKODEN_FPS=1 SUIKODEN_SPU2_STATS=1 SUIKODEN_AV_LOG=1
# Script time from the game's own frames (DEVLOG "Deterministic routes: the flip clock"): presses and
# captures land on the same game frame every run, so captures can be compared with references.
export SUIKODEN_SCRIPT_CLOCK=flips SUIKODEN_SCRIPT_READS_PER_SEC=30
export WSLENV="SUIKODEN_FPS:SUIKODEN_SPU2_STATS:SUIKODEN_AV_LOG:SUIKODEN_SCRIPT_CLOCK:SUIKODEN_SCRIPT_READS_PER_SEC:SUIKODEN_HOST_PACE:${WSLENV:-}"
failures=0
report=()

run_scene() { # scene -> attempt folder in $attempt, probe output in $output
    local scene="$1"; shift
    output="$(tools/probe.sh -n "smoke-$scene" "${build[@]}" "$@" 2>&1)" || true
    attempt="$(ls -dt private/attempts/smoke-"$scene"-* | head -1)"
    build=(-B) # build once
}

check() { # scene, min flips/s, need sound (1/0), capture name
    local scene="$1" min_fps="$2" sound="$3" cap="$4" problems=()
    grep -q 'missing targets: 0  unhandled RPC: 0' <<<"$output" || problems+=("missing targets or unhandled RPC")
    local fps
    # Median of the 2-second samples: loads, movie starts and scene changes dip on the PS2 too.
    fps="$(grep -aoE 'flips/s=[0-9.]+' "$attempt/stderr.log" | sed 's/flips\/s=//' | sort -n |
        awk '{v[NR]=$1} END{if (NR) print (NR%2 ? v[(NR+1)/2] : (v[NR/2]+v[NR/2+1])/2)}')"
    if [[ -z "$fps" ]]; then problems+=("no frame-rate lines")
    elif awk -v f="$fps" -v m="$min_fps" 'BEGIN{exit !(f < m)}'; then problems+=("median frame rate $fps flips/s (< $min_fps)"); fi
    if ((sound)); then
        local rms
        rms="$(grep -aoE 'rms [0-9]+' "$attempt/stderr.log" | awk '{print $2}' | sort -n | tail -1)"
        [[ -n "$rms" && "$rms" -gt 100 ]] || problems+=("no sound (SPU2 rms ${rms:-none})")
    fi
    local png="$attempt/$cap-gpu.png"
    if [[ ! -f "$png" ]]; then problems+=("no capture $cap")
    elif (($(stat -c %s "$png") < 60000)); then problems+=("capture $cap looks blank ($(stat -c %s "$png") bytes)")
    elif ((update)); then cp "$png" "$refdir/$scene.png"
    elif [[ -f "$refdir/$scene.png" && -n "$ffmpeg" ]]; then
        local psnr
        psnr="$("$ffmpeg" -hide_banner -i "$(wslpath -w "$(realpath "$png")")" -i "$(wslpath -w "$(realpath "$refdir/$scene.png")")" -lavfi psnr -f null - 2>&1 |
            grep -oE 'average:[0-9.inf]+' | cut -d: -f2)"
        if [[ "$psnr" != inf ]] && awk -v p="${psnr:-0}" 'BEGIN{exit !(p < 18)}'; then problems+=("capture differs from the reference (PSNR ${psnr:-?} dB)"); fi
    fi
    for extra in "${@:5}"; do
        grep -aq "$extra" "$attempt/stderr.log" || problems+=("log lacks \"$extra\"")
    done
    if ((${#problems[@]})); then
        failures=$((failures + 1))
        report+=("FAIL $scene ($attempt): $(IFS=';'; echo "${problems[*]}")")
    else
        report+=("ok   $scene: median ${fps} flips/s ($attempt)")
    fi
}

for scene in "${scenes[@]}"; do
    echo "== $scene" >&2
    case "$scene" in
        title)
            run_scene title --skip-intro --game 240 -s "wait:$title_wait,cap:title,wait:2,quit"
            check title 25 1 title ;;
        street)
            # (the Lordlake field at the save point; lordlake-street-spu2 runs into a cutscene whose
            # camera and mouths move: a few frames of timing drift already change the picture)
            run_scene street --game 120 --load "$field" -s "waitload,wait:2,key:DOWN:#60,wait:3,cap:street,wait:2,quit"
            check street 25 1 street ;;
        battle)
            # The battle's victory camera depends on how fast the host runs it, even with the flip
            # clock: pacing to real time and the script thread's 1 ms polls let presses land a frame
            # early or late, and a faster or slower build (clang-cl, another PC, a CPU cap) saw
            # another camera (DEVLOG "60 fps: clang-cl instead of MSVC"). So this scene replays a
            # recorded pad file on the game thread (--play) with host pacing off: the same frames
            # in every build (byte-identical captures with MSVC and clang-cl). The pad file is
            # private/reference/smoke/battle-pad.txt (smoke-battle-3346: Up, Cross for auto battle).
            pad="$refdir/battle-pad.txt"
            [[ -f "$pad" ]] || pad="$root/private/reference/smoke/battle-pad.txt"
            SUIKODEN_HOST_PACE=0 run_scene battle --game 120 --load "$states/user-battle.state" --play "$pad" \
                -s "waitload,capf:$battle_frame:battle,wait:2,quit"
            # (unpaced, its frame rate is the host's speed, not the game's: 25.9 flips/s with MSVC,
            # 29.8-30 with clang-cl on the development PC, 14-20 at a 60% CPU cap with the same
            # capture; the paced scenes check the frame rate, this one only that it runs)
            check battle 10 1 battle ;;
        movie)
            export SUIKODEN_MOVIE_SWAP=MOV1_05E; export WSLENV="SUIKODEN_MOVIE_SWAP:$WSLENV"
            run_scene movie --game 180 --load "$states/pre-boat.state" -s "waitload,wait:1,key:X:200,wait:30,cap:movie,wait:2,quit"
            unset SUIKODEN_MOVIE_SWAP
            check movie 25 1 movie "program end code" ;;
        memcard)
            card="$root/private/game/mc0"; backup="$root/private/game/mc0.smoke-backup"
            rm -rf "$backup"; mkdir -p "$backup"; cp -a "$card/." "$backup/"
            # Put the card back even if the run is interrupted.
            trap 'rm -rf "${card:?}"/*; cp -a "$backup/." "$card/" && rm -rf "$backup"' EXIT
            # The scene saves into the second save slot, so the card must be the one the references
            # were made with (the forest save only): private/reference/smoke-card when it exists (a
            # player save in slot 02 made the game ask to overwrite, answered No: no write).
            if [[ -d "$root/private/reference/smoke-card" ]]; then
                rm -rf "${card:?}"/*; cp -a "$root/private/reference/smoke-card/." "$card/"
            fi
            export SUIKODEN_MC_LOG=1; export WSLENV="SUIKODEN_MC_LOG:$WSLENV"
            run_scene memcard --game 120 --load "$field" \
                -s "waitload,key:X:#8,wait:3,key:X:#8,wait:4,key:DOWN:#4,wait:1,key:X:#8,wait:3,key:X:#8,wait:8,cap:memcard,key:X:#8,wait:4,quit"
            unset SUIKODEN_MC_LOG
            writes="$(grep -ac '\[MC\] Write' "$attempt/stderr.log" || true)"
            # The card back as it was: the test save removed, the player's saves untouched.
            rm -rf "${card:?}"/*; cp -a "$backup/." "$card/"; rm -rf "$backup"
            trap - EXIT
            check memcard 25 0 memcard
            if ((writes < 4)); then
                failures=$((failures + 1)); report+=("FAIL memcard: $writes memory card writes (a save writes 4)")
            fi ;;
    esac
done

printf '%s\n' "${report[@]}"
((failures == 0)) && echo "smoke test passed" || echo "smoke test: $failures failure(s)"
((failures == 0))
