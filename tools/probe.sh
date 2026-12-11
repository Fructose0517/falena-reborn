#!/usr/bin/env bash
# One-command diagnosis round from WSL: incremental Windows rebuild, a bounded
# interactive run with optional diagnostics, archiving into
# private/attempts/<name>-<NN>/, and a short summary. A run is evidence of what
# happened in that run only; it does not establish playability.
#
#   tools/probe.sh -n title-check -s "wait:68,key:ENTER:300,wait:20,cap:after" --ee --iop
#
# Options:
#   -n NAME          attempt name (default: probe)
#   -s STEPS         interactive steps (default: "wait:30,cap:end"); see
#                    tools/interactive-probe-windows.ps1
#   -B               skip the rebuild
#   -h, --help       print this help
#   --skip-intro     press Start at 20-32 s to skip the intro movie (title at ~37 s);
#                    STEPS then continue from there
#   --debug-room M:S the developers' debug menu (DEVLOG "Debug room"): 1 = the menu, MODE:SUB =
#                    that test directly (8:0 map select, 6:5 movie test, 7:2 battle viewer...);
#                    skips the intro with one Start press, STEPS then run in the test
#   --warp A:M       MAP test warp: area A, map M of private/notes/debugmenu/maps.txt (e.g.
#                    32:0 Lordlake outside, 53:0 headquarters); STEPS then run on that map.
#                    Both need a development build; a run whose debug room never opened exits 3
#   --lang L         European disc: the language picked at boot (en, fr, it, de, es; default en).
#                    On a checkout prepared for the European disc, --skip-intro, --debug-room and
#                    --warp first pass its language, TV mode (NTSC) and "Begin the game?" screens
#   --ee             EE sampler              --iop             IOP sampler
#   --ee-watch A,B   EE words to print       --iop-watch A,B   IOP words to print
#   --trace A,B      call tracer             --vram S,S        VRAM dumps at seconds
#   --raw-vram       dump the full 4 MiB GS VRAM at --vram times
#   --gs S,S         GS event history at seconds
#   --profile S,D    host sampling profiler: start at S seconds for D seconds
#   --io-watch A,B   EE I/O registers printed by the EE sampler (needs --ee)
#   --cd-log         log every disc sector request ([CDLOG] lines)
#   --vu1-stats      per-microprogram VU1 call/cycle/budget statistics ([VU1STAT])
#   --speed N        run emulated time up to N times faster (host pacing / N)
#   --gs-trace S,D   write every GS event from emulated second S for D seconds
#                    to gs-trace.txt (needs a low event rate to be complete)
#   --vif-log        VIF1 UNPACK form statistics ([VIFLOG])
#   --ee-dump S[,S2]  dump the 32 MiB EE RAM to ee-ram-<S.s>.bin at emulated seconds
#   --fast-until S   skip VU1 programs (geometry, XGKICK draws) until emulated
#                    second S, to reach late scenes faster
#   --vu1-corpus S,N record N VU1 calls from second S to vu1-corpus.bin
#                    (replayed by suikoden_vu1_replay)
#   --present-dump S,D  every frame latched for the window from emulated second S
#                    for D seconds, raw RGBA, to present-frames.bin
#   --vu1-snapshot S[,N]  VU1 memory/registers before+after N MSCALs from second S
#   --write-watch A,N  log translated EE stores into [A, A+N) ([EEWATCH])
#   --write-watch-at S  arm --write-watch only from emulated second S
#   --write-watch-show A,B  guest words printed with each --write-watch hit
#   --write-watch-values H,H  report only --write-watch stores of these 32-bit words (hex)
#   --read-watch A,N  report each guest PC loading from [A, A+N) ([EEREAD]); arms at --write-watch-at
#   --gs-record S,D  record raw GIF packets (emulated seconds) to gs-packets.bin
#   --dma-log        log every VIF1/GIF DMA chain walk ([DMALOG])
#   --game [SECS]    run the steps inside the game on emulated time (end with
#                    "quit"); the host waits up to SECS (default 1200) for exit
#   --free           play by hand: no time limit, the run ends when the window is
#                    closed (Esc); -s / --skip-intro steps still run first; also
#                    records audio stats, played-audio.raw and [HDTRACE] lines
#   --load FILE|NAME start from a save state (script step save:NAME writes
#                    <attempt>/NAME.state; F5 in the window writes quick.state, F9
#                    loads it); a bare NAME means private/states/NAME.state
#   --no-sound       without the SPU2 model (the HLE stubs: silent, and the IOP timing
#                    of runs before 2026-11-21). Sound is on by default (DEVLOG "Sound:
#                    SPU2 model"); --sound is accepted and changes nothing
#   --settings user|none|FILE  settings.ini to read: none (player defaults) for
#                    scripted probes, user (the player's file) for --free runs
#   --fullscreen     start in borderless full screen (F11 toggles it in the window)
#   --widescreen     16:9 (the default since 2026-11-23): wider camera, 2D kept at 4:3,
#                    4:3 movies pillarboxed, 16:9 window
#   --4x3            the original 4:3 picture (SUIKODEN_WIDESCREEN=0)
#   --no-hd          no HD replacement textures (SUIKODEN_HD_TEXTURES=0; DEVLOG "HD textures")
#   --hd-log         log every HD replacement used (SUIKODEN_HD_LOG=1)
#   --fps60          experimental 60 fps (frame interval 1, halved walk speed)
#   --framegen       frame generation for high-refresh displays (SUIKODEN_FRAMEGEN=1, F7)
#   --interp         60 fps plus in-between pictures drawn from the game's geometry, for
#                    120 Hz and faster displays (SUIKODEN_FPS60=1 SUIKODEN_FRAMEGEN=geometry, F7;
#                    DEVLOG "Frame interpolation from GS packets")
#   (default)        the game's default renderer: paraLLEl-GS alone (GPU only, 16x
#                    supersampling); with --present-dump, shadow mode instead (both
#                    renderers, frames from each for tools/analysis/pgs_compare.py)
#   --cpu            the CPU rasteriser only (SUIKODEN_PGS=cpu)
#   --gpu [N]        show paraLLEl-GS's picture (Vulkan GPU renderer, DEVLOG "GPU renderer:
#                    paraLLEl-GS"), N = supersampling 1|2|4|8|16 (default 4); the CPU
#                    rasteriser still runs for the game's VRAM readbacks
#   --gpu-only [N]   paraLLEl-GS alone: the CPU rasteriser stops drawing, its VRAM is
#                    copied from the GPU at readbacks, save states and captures
#   --play FILE      replay a pad recording (pad.txt of an earlier attempt), then
#                    hand control to the keyboard
# Every run records the buttons the game sees to <attempt>/pad.txt ("FLIP MASK"
# lines, timed in game frames), replayable at any --speed with --play.
#
# Steps (comma-separated). Host steps, wall-clock: wait:S, cap:NAME,
# key:NAME[:MS]. With --game they run inside the game on emulated time and also
# accept untilf:N (wait for game frame N), waitload (after --load), save:NAME
# (<attempt>/NAME.state), key:NAME:#N (hold for N pad reads) and quit; also closeask (one close
# request: the quit dialog), close (closes like the window, no dialog), dlog (opens the dialogue
# log, writes dialogue-log.png) and toast:TEXT (shows an on-screen message; SUIKODEN_TOAST_SHOT=1
# saves the window with it as toast-N.png).
# Keys: ENTER=Start X=Cross C=Circle V=Triangle Z=Square TAB=Select, UP DOWN
# LEFT RIGHT; combos with + (key:DOWN+LEFT:#300).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
# A work lane (tools/worktree.sh) builds into its own folder; its private/ is a link Windows cannot
# follow, so every path handed to Windows below goes through realpath (DEVLOG "Work lanes").
source "$root/tools/lane.sh"
source "$root/tools/run-lock.sh" # one game run at a time on this PC (DEVLOG "Run lock")
lang=en
name=probe; steps="wait:30,cap:end"; build=1; skip_intro=0; debug_room=0; warp=""; in_game=0; game_timeout=1200
free=0; play=""; steps_given=0; load_state=""; sound=1
args=()
settings=""
# Probes run what players get (DEVLOG "Switch registry, stage C"): they set only debug-tier switches
# (runtime/switches.json) by default, never player or experimental ones; options below that change a
# player setting (--4x3, --fps60, --no-hd...) say so. The development hotkeys come from the build
# (tools/build-windows.ps1 -Dev), quick resume is off unless SUIKODEN_RESUME=1 is given.
while (($#)); do
    case "$1" in
        -h|--help) sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;s/^#$//;p}' "$0"; exit 0 ;;
        -n) name="$2"; shift 2 ;;
        -s) steps="$2"; steps_given=1; shift 2 ;;
        --free) free=1; shift ;;
        --sound) sound=1; shift ;;
        --no-sound) sound=0; shift ;;
        --settings) settings="$2"; shift 2 ;;
        --fullscreen) export SUIKODEN_FULLSCREEN=1; export WSLENV="SUIKODEN_FULLSCREEN:${WSLENV:-}"; shift ;;
        --widescreen) export SUIKODEN_WIDESCREEN=1; export WSLENV="SUIKODEN_WIDESCREEN:${WSLENV:-}"; shift ;;
        --4x3) export SUIKODEN_WIDESCREEN=0; export WSLENV="SUIKODEN_WIDESCREEN:${WSLENV:-}"; shift ;;
        --no-hd) export SUIKODEN_HD_TEXTURES=0; export WSLENV="SUIKODEN_HD_TEXTURES:${WSLENV:-}"; shift ;;
        --hd-log) export SUIKODEN_HD_LOG=1; export WSLENV="SUIKODEN_HD_LOG:${WSLENV:-}"; shift ;;
        --fps60) export SUIKODEN_FPS60=1; export WSLENV="SUIKODEN_FPS60:${WSLENV:-}"; shift ;;
        --framegen) export SUIKODEN_FRAMEGEN=1; export WSLENV="SUIKODEN_FRAMEGEN:${WSLENV:-}"; shift ;;
        --interp) export SUIKODEN_FPS60=1 SUIKODEN_FRAMEGEN=geometry; export WSLENV="SUIKODEN_FPS60:SUIKODEN_FRAMEGEN:${WSLENV:-}"; shift ;;
        --cpu) export SUIKODEN_PGS=cpu; export WSLENV="SUIKODEN_PGS:${WSLENV:-}"; shift ;;
        --gpu-only) export SUIKODEN_PGS=gpu; if [[ "${2:-}" =~ ^[0-9]+$ ]]; then export SUIKODEN_PGS_SS=$2; shift 2; else export SUIKODEN_PGS_SS=4; shift; fi
               export WSLENV="SUIKODEN_PGS:SUIKODEN_PGS_SS:${WSLENV:-}" ;;
        --gpu) export SUIKODEN_PGS=present; if [[ "${2:-}" =~ ^[0-9]+$ ]]; then export SUIKODEN_PGS_SS=$2; shift 2; else export SUIKODEN_PGS_SS=4; shift; fi
               export WSLENV="SUIKODEN_PGS:SUIKODEN_PGS_SS:${WSLENV:-}" ;;
        --play) play="$(realpath "$2")"; shift 2 ;;
        --load) if [[ -f "$2" ]]; then load_state="$(realpath "$2")"; else load_state="$(realpath -m "$root/private/states/$2.state")"; fi
                 [[ -f "$load_state" ]] || { echo "no state $2 (or $load_state)" >&2; exit 2; }
                 shift 2 ;;
        -B) build=0; shift ;;
        --skip-intro) skip_intro=1; shift ;;
        --lang) lang="$2"; shift 2 ;;
        --debug-room) export SUIKODEN_DEBUG_ROOM="$2"; export WSLENV="SUIKODEN_DEBUG_ROOM:${WSLENV:-}"; debug_room=1; in_game=1; shift 2 ;;
        --warp) warp="$2"; export SUIKODEN_DEBUG_ROOM=8:0; export WSLENV="SUIKODEN_DEBUG_ROOM:${WSLENV:-}"; debug_room=1; in_game=1; shift 2 ;;
        --ee) args+=(-SampleEe); shift ;;
        --iop) args+=(-SampleIop); shift ;;
        --ee-watch) args+=(-EeWatch "$2"); shift 2 ;;
        --iop-watch) args+=(-IopWatch "$2"); shift 2 ;;
        --trace) args+=(-TraceCalls "$2"); shift 2 ;;
        --vram) args+=(-VramDumpAt "$2"); shift 2 ;;
        --raw-vram) args+=(-RawVramDump); shift ;;
        --gs) args+=(-GsHistoryAt "$2"); shift 2 ;;
        --profile) args+=(-HostProfile "$2"); shift 2 ;;
        --io-watch) args+=(-EeIoWatch "$2"); shift 2 ;;
        --cd-log) args+=(-CdLog); shift ;;
        --vu1-stats) args+=(-Vu1Stats); shift ;;
        --speed) args+=(-Speed "$2"); shift 2 ;;
        --gs-trace) args+=(-GsTrace "$2"); shift 2 ;;
        --vif-log) args+=(-VifLog); shift ;;
        --write-watch) args+=(-WriteWatch "$2"); shift 2 ;;
        --dma-log) args+=(-DmaLog); shift ;;
        --gs-record) args+=(-GsRecord "$2"); shift 2 ;;
        --present-dump) args+=(-PresentDump "$2"); shift 2 ;;
        --vu1-corpus) args+=(-Vu1Corpus "$2"); shift 2 ;;
        --fast-until) args+=(-FastUntil "$2"); shift 2 ;;
        --ee-dump) args+=(-EeDump "$2"); shift 2 ;;
        --write-watch-at) args+=(-WriteWatchAt "$2"); shift 2 ;;
        --write-watch-show) args+=(-WriteWatchShow "$2"); shift 2 ;;
        --write-watch-values) args+=(-WriteWatchValues "$2"); shift 2 ;;
        --read-watch) args+=(-ReadWatch "$2"); shift 2 ;;
        --vu1-snapshot) args+=(-Vu1Snapshot "$2"); shift 2 ;;
        --game) in_game=1; if [[ "${2:-}" =~ ^[0-9]+$ ]]; then game_timeout=$2; shift 2; else shift; fi ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

if ((free)) && ((!steps_given)); then steps=""; fi
# settings.ini: none for scripted probes (the player defaults, reproducible), the player's own file for
# --free runs; --settings user|none|FILE overrides, as does an exported SUIKODEN_SETTINGS.
if [[ -z "${SUIKODEN_SETTINGS:-}" ]]; then
    if [[ -z "$settings" ]]; then ((free)) && settings=user || settings=none; fi
    case "$settings" in
        user) ;;
        none) export SUIKODEN_SETTINGS=0; export WSLENV="SUIKODEN_SETTINGS:${WSLENV:-}" ;;
        *) export SUIKODEN_SETTINGS="$(wslpath -w "$(realpath "$settings")")"; export WSLENV="SUIKODEN_SETTINGS:${WSLENV:-}" ;;
    esac
fi
# The quit dialog (DEVLOG "Quit dialog") is off in scripted probes (Esc quits at once) and on in
# --free runs played by hand, as for players. SUIKODEN_QUIT_CONFIRM overrides both.
if ((free)); then quit_default=1; else quit_default=0; fi
export SUIKODEN_QUIT_CONFIRM="${SUIKODEN_QUIT_CONFIRM:-$quit_default}"; export WSLENV="SUIKODEN_QUIT_CONFIRM:${WSLENV:-}"
# Pause in background (DEVLOG "Pause in background") would stop a scripted run whose window was
# clicked and then left; on only in --free runs. SUIKODEN_PAUSE_IN_BACKGROUND overrides.
if ((free)); then pause_default=; else pause_default=0; fi
export SUIKODEN_PAUSE_IN_BACKGROUND="${SUIKODEN_PAUSE_IN_BACKGROUND-$pause_default}"; export WSLENV="SUIKODEN_PAUSE_IN_BACKGROUND:${WSLENV:-}"
# --present-dump reads the CPU rasteriser's frames: run both renderers unless one was chosen.
if [[ " ${args[*]} " == *" -PresentDump "* && -z "${SUIKODEN_PGS:-}" ]]; then
    export SUIKODEN_PGS=shadow
    export WSLENV="SUIKODEN_PGS:${WSLENV:-}"
fi
# The European disc (SLES-54087) asks for a language, a TV mode and "Begin the game?" before its
# intro (DEVLOG "Debug room on the European disc"); the boot ELF Windows runs is the one this
# checkout's disc-manifest.json names, so its serial decides. Start then goes 16 s after "Begin the
# game?": inside the opening movie both on emulated time and on the flip clock (smoke.sh), which
# counts the Konami logo's 60 pictures/s as two seconds each (8 s landed on the logo there).
eu_boot=""; intro_at=20
if grep -q '"serial": *"SLES-54087"' "$root/private/game/disc-manifest.json" 2>/dev/null; then
    case "$lang" in en) down=0 ;; fr) down=1 ;; it) down=2 ;; de) down=3 ;; es) down=4 ;;
        *) echo "--lang: en, fr, it, de or es" >&2; exit 2 ;; esac
    # Timed in game frames (untilf), not seconds: on a busy host the boot draws fewer frames per
    # second, and a DOWN sent before the TV mode screen was up left PAL chosen (eu-menu-es-50).
    # The language screen is up by frame ~290, the TV mode screen ~130 frames after the language
    # is chosen (frame 460 at most), "Begin the game?" after NTSC.
    eu_boot="untilf:300"
    for ((i = 0; i < down; i++)); do eu_boot="$eu_boot,key:DOWN:120,wait:0.5"; done
    eu_boot="$eu_boot,key:X:120,untilf:640,key:DOWN:120,untilf:700,key:X:120,untilf:820,key:X:120,"
    intro_at=16
elif [[ "$lang" != en ]]; then
    echo "--lang needs a checkout prepared for the European disc" >&2; exit 2
fi
if ((debug_room)); then
    # One Start press skips the intro; the debug room opens at the title (more presses would quit it).
    pre="${eu_boot}wait:$intro_at,key:ENTER:200,wait:8"
    if [[ -n "$warp" ]]; then
        area=${warp%%:*}; map=${warp##*:}
        for ((i = 0; i < area / 5; i++)); do pre="$pre,key:RIGHT:120,wait:0.3"; done
        for ((i = 0; i < area % 5; i++)); do pre="$pre,key:DOWN:120,wait:0.3"; done
        pre="$pre,wait:0.5,key:C:200,wait:1.5"
        for ((i = 0; i < map / 10; i++)); do pre="$pre,key:RIGHT:120,wait:0.3"; done
        for ((i = 0; i < map % 10; i++)); do pre="$pre,key:DOWN:120,wait:0.3"; done
        pre="$pre,wait:0.5,key:C:200,wait:15"
    fi
    steps="$pre${steps:+,$steps}"
    skip_intro=0
fi
if ((skip_intro)); then
    # The US intro (Konami logo, opening movie, logos) takes five Start presses; after the European
    # disc's boot screens one press reaches the title, and a later one would start a new game.
    if [[ -n "$eu_boot" ]]; then
        steps="${eu_boot}wait:$intro_at,key:ENTER:200,wait:5,$steps"
    else
        steps="wait:20,key:ENTER:200,wait:3,key:ENTER:200,wait:3,key:ENTER:200,wait:3,key:ENTER:200,wait:3,key:ENTER:200,wait:5,$steps"
    fi
fi
# The disc image: SUIKODEN_PROBE_ISO, else the path in private/config/probe-iso (one line, a WSL
# path such as /mnt/d/.../Suikoden V.iso: a copy on a Windows disk, read as a player's PC reads it),
# else private/disc/*.iso. Reads over \\wsl.localhost cost the game thread ~17% at 50% CPU clock
# (DEVLOG "Lowest tier: probe overhead").
iso="${SUIKODEN_PROBE_ISO:-}"
if [[ -z "$iso" && -f "$root/private/config/probe-iso" ]]; then
    iso="$(head -1 "$root/private/config/probe-iso" | tr -d '\r')"
    [[ -f "$iso" ]] || { echo "probe: private/config/probe-iso names a missing file ($iso); using private/disc" >&2; iso=""; }
fi
[[ -n "$iso" ]] || iso="$(ls "$root"/private/disc/*.iso | head -1)"
iso="$(realpath "$iso")"
# Scripted runs open the window on the second screen without taking the focus (user request
# 2026-12-03: windows on the main screen interrupted their work); SUIKODEN_WINDOW_POS= (empty)
# or X,Y overrides. --free runs (played by hand) open where the system puts them.
if ((free == 0)) && [[ -z "${SUIKODEN_WINDOW_POS+set}" ]]; then
    export SUIKODEN_WINDOW_POS=second; export WSLENV="SUIKODEN_WINDOW_POS:${WSLENV:-}"
fi
local_app="$(powershell.exe -NoProfile -Command '$env:LOCALAPPDATA' | tr -d '\r')"
# SUIKODEN_PROBE_EXE: another build's FalenaReborn.exe (a Windows path; e.g. a test build of an
# upstream PS2Recomp, DEVLOG "Upstream move: IOP kernel and RPC"); use it with -B
exe="${SUIKODEN_PROBE_EXE:-$local_app\\Falena-Reborn\\$falena_build_name\\windows-runtime\\ps2xRuntime\\FalenaReborn.exe}"
win_tmp="$(wslpath -u "$(powershell.exe -NoProfile -Command '$env:TEMP' | tr -d '\r')")"
cd "$win_tmp" # cmd.exe and the linker cannot run from a UNC working directory

# Taken before the rebuild: a build cannot link while a game runs from its folder.
falena_run_lock "probe $name"

if ((build)); then
    start=$(date +%s)
    if ! powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w "$root/tools/rebuild-windows.ps1")" \
        -Target ps2EntryRunner >"$win_tmp/s5-probe-build.log" 2>&1; then
        grep -i " error\|CMake Error\|Unexpected" "$win_tmp/s5-probe-build.log" | head -20 >&2 || true
        echo "build failed; log: $win_tmp/s5-probe-build.log" >&2
        exit 1
    fi
    echo "build: $(( $(date +%s) - start ))s"
fi

steps="${steps%,}"
if ((free)); then
    step_args=(-Steps "waitexit:86400")
    [[ -n "$steps" ]] && step_args+=(-InGameSteps "$steps")
elif ((in_game)); then
    [[ "$steps" == *quit* ]] || steps="$steps,quit"
    step_args=(-Steps "waitexit:$game_timeout" -InGameSteps "$steps")
else
    step_args=(-Steps "$steps")
fi
last=$(ls "$root/private/attempts" | sed -n 's/.*-\([0-9][0-9]*\)$/\1/p' | sort -n | tail -1)
out="$root/private/attempts/$name-$(( ${last:-0} + 1 ))"
# SUIKODEN_PROBE_DIR: put this attempt folder there instead (e.g. under /mnt/c: large --present-dump
# files written over \\wsl.localhost slow the game down enough to change what is measured)
[[ -n "${SUIKODEN_PROBE_DIR:-}" ]] && out="$SUIKODEN_PROBE_DIR/$(basename "$out")"
mkdir -p "$out"
out="$(realpath "$out")"
printf '%s\n' "$steps" >"$out/steps.txt"
printf '%s\n' "$iso" >"$out/disc.txt" # which disc image this run read (private/config/probe-iso)
export SUIKODEN_PAD_RECORD="$out/pad.txt"
export WSLENV="SUIKODEN_PAD_RECORD/p:${WSLENV:-}"
if ((free)); then
    # Play sessions keep what is needed to explain a glitch reported afterwards: the audio
    # queue each second, what the speakers played (played-audio.raw, 48 kHz stereo s16le,
    # ~12 MB a minute) and every change of HD texture per address (DEVLOG "Queen's face").
    export SUIKODEN_AUDIO_STATS="${SUIKODEN_AUDIO_STATS:-1}" SUIKODEN_HD_TRACE="${SUIKODEN_HD_TRACE:-1}"
    export SUIKODEN_AUDIO_OUT_DUMP="${SUIKODEN_AUDIO_OUT_DUMP:-$out/played-audio.raw}"
    export WSLENV="SUIKODEN_AUDIO_STATS:SUIKODEN_HD_TRACE:SUIKODEN_AUDIO_OUT_DUMP/p:$WSLENV"
fi
# The game has sound by default (SUIKODEN_SPU2=0 turns the model off, a debug switch).
if ((!sound)); then export SUIKODEN_SPU2=0; export WSLENV="SUIKODEN_SPU2:$WSLENV"; fi
if [[ -n "$load_state" ]]; then
    export SUIKODEN_LOAD_STATE="$load_state"
    export WSLENV="SUIKODEN_LOAD_STATE/p:$WSLENV"
fi
if [[ -n "$play" ]]; then
    cp "$play" "$out/played.txt"
    export SUIKODEN_PAD_PLAY="$(realpath "$play")"
    export WSLENV="SUIKODEN_PAD_PLAY/p:$WSLENV"
fi
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w "$root/tools/interactive-probe-windows.ps1")" \
    -Executable "$exe" -DiscImage "$(wslpath -w "$iso")" -OutputDir "$(wslpath -w "$out")" \
    "${step_args[@]}" "${args[@]}" 2>&1 | tr -d '\r' | grep -v '^\s*$' | sed 's/\\\\wsl[^ ]*\\//' || true
shopt -s nullglob
bmps=("$out"/*.bmp)
if ((${#bmps[@]})); then python3 -I "$root/tools/bmp2png.py" "${bmps[@]}" && rm -f "${bmps[@]}"; fi

err="$out/stderr.log"
echo "== $out"
echo "missing targets: $(grep -c 'missing-target' "$err" || true)  unhandled RPC: $(grep -c 'trace:unhandled' "$err" || true)"
# --warp / --debug-room work only in a development build; without it the steps ran on the title
# screen's menu (refl-warp9-ws1-2442: CONTINUE selected, no warp).
debug_room_missed=0
if ((debug_room)) && ! grep -aq '\[DEBUGROOM\]' "$err"; then
    debug_room_missed=1
    echo "probe: the debug room did not open (no [DEBUGROOM] line): the steps ran on the title screen. Is the build a development build (FALENA_DEV, build-windows.ps1 -Dev)?" >&2
fi
grep -h 'warning\|Error' "$err" | cut -c1-160 | sort | uniq -c | sort -rn | head -5 || true
grep 'EESAMPLE\] n=' "$err" | tail -1 | cut -c1-200 || true
grep '\[PROFILE\]' "$err" | head -50 || true
grep 'watch\|EESAMPLE\]   io' "$err" | sed 's/\[[A-Z]*SAMPLE\]   //' | tail -4 || true
ls "$out" | grep -E '\.png$' | tr '\n' ' ' || true
echo
# A debug-room run whose room never opened is a failed run (sweeps check the exit status).
if ((debug_room_missed)); then exit 3; fi
