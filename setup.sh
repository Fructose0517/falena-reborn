#!/usr/bin/env bash
# Builds Suikoden V for Linux from your own US disc image (SLUS-21291): the Linux counterpart of
# setup.ps1. Run it again at any time: finished steps are kept, so an interrupted setup carries on.
#
#   ./setup.sh --iso "path/to/Suikoden V (USA).iso"
#   ./play.sh
#
# 1. Checks what the build needs (Git, Python 3.11+, CMake, Ninja, a C++20 compiler, pkg-config,
#    and the FFmpeg and X11/OpenGL development files) and prints the package names for your
#    distribution when something is missing. It installs nothing itself.
# 2. Builds the game: fetches the recompiler (PS2Recomp, pinned, with this project's patches) and the
#    GPU renderer, builds the recompiler, checks the disc is the US release, extracts it, recompiles
#    the game's code from the shipped address lists (address-lists/) and builds FalenaReborn.
# 3. Remembers the disc path in .setup.json for play.sh.
#
# Options:
#   --iso FILE           your disc image (.iso, or a MODE1/2048 .bin); remembered for later runs
#   --import-card FILE   copy the Suikoden V saves of a PCSX2 memory card (.ps2) into the game's card
#   --hd-pack SOURCE     install the PCSX2 HD texture pack (an archive, a URL, or "default")
#   --japanese-iso FILE  build the Japanese voices from your Gensou Suikoden V disc (SLPM-66286)
#   --jobs N             parallel compile jobs (default: CPUs - 2)
#   --check-only         only check the build tools; exit 0 when all are there
#
# Everything made from your disc stays on this PC (private/, build/; both git-ignored). Never share
# or upload them. Your settings, HD textures and voices go to ~/.local/share/Falena-Reborn
# ($XDG_DATA_HOME/Falena-Reborn).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$root"
iso="" card="" hd_pack="" jp_iso="" check_only=0
jobs=$(( $(nproc 2>/dev/null || echo 4) - 2 )); (( jobs >= 1 )) || jobs=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --iso) iso="$2"; shift 2 ;;
        --import-card) card="$2"; shift 2 ;;
        --hd-pack) hd_pack="$2"; shift 2 ;;
        --japanese-iso) jp_iso="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        --check-only) check_only=1; shift ;;
        -h|--help) sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1 (see ./setup.sh --help)" >&2; exit 2 ;;
    esac
done

started=$SECONDS
# FALENA_SETUP_MACHINE=1 (the setup window, launcher/): extra lines it reads, written to stdout, as
# setup.ps1 writes them: "@@STEP <id>" when a step starts (the same ids as setup.ps1),
# "@@MISSING <name>|<size>" per missing tool (no size here: the packages come from the distribution),
# "@@FAIL <text>", and, on Linux only, "@@INSTALL-COMMAND <command>": the package command that
# installs what is missing on this distribution (the window shows it; it cannot run it without root).
machine=0; [[ "${FALENA_SETUP_MACHINE:-}" == 1 ]] && machine=1
# Colors only on a terminal: the window matches the "[mm:ss] " of step lines.
if [[ -t 1 ]]; then cyan=$'\033[36m' red=$'\033[31m' plain=$'\033[0m'; else cyan="" red="" plain=""; fi
step() { # text [id]
    ((machine)) && [[ -n "${2:-}" ]] && echo "@@STEP $2"
    printf '%s[%02d:%02d] %s%s\n' "$cyan" $(( (SECONDS - started) / 60 )) $(( (SECONDS - started) % 60 )) "$1" "$plain"
}
fail() {
    ((machine)) && echo "@@FAIL $1"
    printf '%s%s%s\n' "$red" "$1" "$plain" >&2
    exit 1
}
again="run ./setup.sh again"; ((machine)) && again="try again"
run() { # what, command...
    local what="$1" code=0; shift
    "$@" || code=$?
    ((code == 0)) || fail "$what failed (exit code $code). Fix the problem above, then $again."
}

# --- 1. Prerequisites ---------------------------------------------------------------------------------
step "Checking the build tools" "tools-check"
find_python() {
    local candidate
    for candidate in python3.14 python3.13 python3.12 python3.11 python3; do
        if command -v "$candidate" >/dev/null &&
           "$candidate" -c 'import sys, venv; sys.exit(sys.version_info < (3, 11))' 2>/dev/null; then
            command -v "$candidate"; return 0
        fi
    done
    return 1
}
missing=()
for tool in git cmake ninja pkg-config; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
compiler=""
for c in g++ clang++; do command -v "$c" >/dev/null && { compiler="$c"; break; }; done
[[ -n "$compiler" ]] || missing+=("a C++ compiler (g++ or clang++)")
python="$(find_python || true)"
[[ -n "$python" ]] || missing+=("Python 3.11 or newer (with venv)")
if command -v pkg-config >/dev/null; then
    for module in libavcodec libavformat libavutil libswresample libswscale x11 xrandr xinerama xcursor xi gl; do
        pkg-config --exists "$module" || missing+=("$module (development files)")
    done
fi
if ((${#missing[@]})); then
    if ((machine)); then
        for item in "${missing[@]}"; do echo "@@MISSING $item|"; done
    fi
    echo "Missing:"
    printf '  - %s\n' "${missing[@]}"
    # (read in a subshell, so os-release's variables don't leak into this script)
    distro="$(. /etc/os-release 2>/dev/null; echo " ${ID:-} ${ID_LIKE:-} ")"
    install_command="" install_note=""
    case "$distro" in
        *" fedora "*|*" rhel "*)
            install_command="sudo dnf install git cmake ninja-build gcc-c++ pkgconf python3 libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel ffmpeg-free-devel"
            install_note="(or ffmpeg-devel from RPM Fusion instead of ffmpeg-free-devel)"
            echo "On Fedora: sudo dnf install git cmake ninja-build gcc-c++ pkgconf python3 \\"
            echo "    libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel \\"
            echo "    ffmpeg-free-devel   $install_note" ;;
        *" debian "*|*" ubuntu "*)
            install_command="sudo apt install git cmake ninja-build g++ pkg-config python3 python3-venv libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev libavcodec-dev libavformat-dev libavutil-dev libswresample-dev libswscale-dev"
            echo "On Debian/Ubuntu: sudo apt install git cmake ninja-build g++ pkg-config python3 python3-venv \\"
            echo "    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev \\"
            echo "    libavcodec-dev libavformat-dev libavutil-dev libswresample-dev libswscale-dev" ;;
        *" arch "*)
            install_command="sudo pacman -S --needed git cmake ninja gcc pkgconf python libx11 libxrandr libxinerama libxcursor libxi mesa ffmpeg"
            echo "On Arch: sudo pacman -S --needed git cmake ninja gcc pkgconf python \\"
            echo "    libx11 libxrandr libxinerama libxcursor libxi mesa ffmpeg" ;;
        *)
            echo "Install them with your distribution's package manager." ;;
    esac
    ((machine)) && [[ -n "$install_command" ]] && echo "@@INSTALL-COMMAND $install_command"
    ((check_only)) && exit 2
    fail "Install them, then run ./setup.sh again."
fi
((check_only)) && exit 0
echo "Python: $python"
echo "Compiler: $($compiler --version | head -1)"
command -v vulkaninfo >/dev/null && ! vulkaninfo --summary >/dev/null 2>&1 &&
    echo "Warning: vulkaninfo found no working Vulkan driver; the game's renderer needs one."

# --- The disc: given now, or remembered from an earlier run --------------------------------------------
state="$root/.setup.json"
if [[ -n "$iso" ]]; then
    iso="$(realpath -- "$iso")"
elif [[ -f "$state" ]]; then
    iso="$("$python" -c 'import json, sys; print(json.load(open(sys.argv[1])).get("iso", ""))' "$state")"
fi
[[ -n "$iso" && -f "$iso" ]] ||
    fail "Give your Suikoden V (USA, SLUS-21291) disc image: ./setup.sh --iso \"path/to/Suikoden V.iso\""
"$python" - "$state" "$iso" <<'EOF'
import json, sys, pathlib
path = pathlib.Path(sys.argv[1])
state = json.loads(path.read_text()) if path.exists() else {}
state["iso"] = sys.argv[2]
path.write_text(json.dumps(state, indent=2) + "\n")
EOF

# Disk space: the extracted disc (4.2 GB), generated code and the build (about 10 GB).
free_kb=$(df -Pk "$root" | awk 'NR == 2 {print $4}')
if [[ ! -f private/generated/provenance.json ]] && (( free_kb < 16 * 1024 * 1024 )); then
    fail "Not enough free space for $root (about 16 GB needed, $(( free_kb / 1024 / 1024 )) GB free)."
fi

# --- 2. Build -------------------------------------------------------------------------------------------
venv_python="$root/.venv/bin/python"
step "Preparing Python for the build scripts" "venv"
if [[ ! -x "$venv_python" ]]; then
    run "Creating the Python environment" "$python" -m venv "$root/.venv"
fi
# py7zr unpacks the HD pack's .7z archive (--hd-pack); tools/hd_pack.py uses the 7z command when it
# is missing. It builds C extensions where no wheel exists for this Python yet (Python.h from
# python3-devel), so it is tried only when neither is there, its pip output kept in
# logs/pip-py7zr.log rather than on screen.
run "Installing the Python packages" "$venv_python" -m pip install --quiet --disable-pip-version-check \
    $(grep -v '^py7zr' requirements.txt)
if [[ -n "$hd_pack" ]] && ! "$venv_python" -c 'import py7zr' 2>/dev/null &&
        ! command -v 7z >/dev/null && ! command -v 7zz >/dev/null && ! command -v 7za >/dev/null; then
    mkdir -p logs
    if ! "$venv_python" -m pip install --disable-pip-version-check "$(grep '^py7zr' requirements.txt)" \
            > logs/pip-py7zr.log 2>&1; then
        echo "Note: a .7z HD pack needs the 7z command (package 7zip, or p7zip on Debian/Ubuntu) or py7zr,"
        echo "which could not be installed (logs/pip-py7zr.log); a .zip pack still works."
    fi
fi

lists="$root/address-lists"
[[ -f "$lists/instruction-ranges.csv" ]] || fail "address-lists/instruction-ranges.csv is missing from this copy of the project."
mkdir -p private/config private/overlays/ranges
cp -f "$lists/instruction-ranges.csv" private/config/
cp -f "$lists"/overlays/*.csv private/overlays/ranges/

step "Fetching the recompiler and the GPU renderer" "fetch"
run "Fetching the sources" "$venv_python" tools/project.py bootstrap

tools="$root/build/linux-tools"
# Recompiled code from another PS2Recomp revision (ps2recomp-revision.txt moved; bootstrap has just
# moved the checkout): its recompiler and code are from the old revision, and the game build refuses
# that code. Rebuild the recompiler, then recompile below (as setup.ps1 does).
old_code=0
if [[ -f private/generated/provenance.json ]]; then
    pin="$(tr -d '[:space:]' < ps2recomp-revision.txt)"
    built="$("$venv_python" -c 'import json, sys; print(json.load(open(sys.argv[1])).get("upstream", ""))' \
        private/generated/provenance.json)"
    [[ "$built" == "$pin" ]] || old_code=1
fi
if ((old_code)) || [[ ! -x "$tools/ps2xRecomp/ps2_recomp" ]]; then
    step "Building the recompiler" "recompiler"
    run "Building the recompiler" tools/build-linux.sh --stage tools --jobs "$jobs"
fi
if ((old_code)); then
    rm -rf private/generated private/generated-ovl
fi
if [[ ! -f private/game/disc-manifest.json ]]; then
    step "Checking and extracting your disc" "disc"
    prepare_disc() { "$venv_python" tools/project.py prepare "$iso" | { grep -v '^Extracting' || true; }; }
    run "Reading the disc" prepare_disc
fi
if [[ -n "$card" ]]; then
    step "Importing your PCSX2 saves" "saves"
    run "Importing the saves" "$venv_python" tools/ps2_memcard.py import "$card" private/game/mc0
fi
if [[ ! -f private/overlays/batle.elf ]]; then
    step "Unpacking the game's code overlays" "overlays"
    run "Unpacking the overlays" "$venv_python" tools/overlays.py private/game/OVL private/overlays
fi
# The rewrites applied to the recompiled code (tools/project.py fixes-id) are recorded with it: when
# a new version changes them, the code is refreshed in place and only the changed files rebuild
# (as setup.ps1; DEVLOG "Generated code follows rewrite changes").
fixes="$("$venv_python" tools/project.py fixes-id | tail -n 1)" || fixes=""
[[ -n "$fixes" ]] || fail "Could not read the recompiler's rewrite list (tools/project.py fixes-id)."
code_fixes() { # the fingerprint recorded in a provenance.json, or nothing
    [[ -f "$1" ]] && "$venv_python" -c 'import json, sys; print(json.load(open(sys.argv[1])).get("fixes") or "")' "$1"
}
if [[ ! -f private/generated/provenance.json ]]; then
    rm -rf private/generated # (an interrupted run)
    step "Recompiling the game's code" "recompile"
    run "Recompiling" "$venv_python" tools/project.py recompile --tools "$tools" --ghidra-csv private/config/instruction-ranges.csv
elif [[ "$(code_fixes private/generated/provenance.json)" != "$fixes" ]]; then
    rm -rf private/generated.staging # (an interrupted run)
    step "Updating the recompiled game code" "recompile"
    run "Updating the recompiled code" "$venv_python" tools/project.py recompile --update --tools "$tools" \
        --ghidra-csv private/config/instruction-ranges.csv
fi
for csv in private/overlays/ranges/*.csv; do
    stem="$(basename "$csv" .csv)"
    if [[ ! -d "private/generated-ovl/$stem" || "$(code_fixes "private/generated-ovl/$stem/provenance.json")" != "$fixes" ]]; then
        step "Recompiling overlay $stem" "overlay"
        run "Recompiling $stem" "$venv_python" tools/project.py recompile-overlay "$stem" --tools "$tools"
    fi
done
if [[ ! -f private/iop/CDVDFSV.IRX ]]; then
    step "Extracting the disc's CD driver" "cddriver"
    run "Extracting the CD driver" "$venv_python" tools/project.py extract-iop-cdvdfsv
fi
# The player's data folder (runtime/suikoden5_paths.h); FALENA_SETUP_DATA_DIR overrides it (tests).
data_dir="${FALENA_SETUP_DATA_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/Falena-Reborn}"
if [[ -n "$hd_pack" ]]; then
    pack_dir="$data_dir/textures/SLUS-21291/replacements"
    if [[ -z "$(find "$pack_dir" -maxdepth 1 -type f -print -quit 2>/dev/null)" ]]; then
        step "Installing the HD texture pack" "hdpack"
        run "Installing the HD texture pack" "$venv_python" tools/hd_pack.py install "$hd_pack" --dest "$pack_dir"
    fi
fi
if [[ -n "$jp_iso" ]]; then
    voices="$data_dir/voices/ja/GEN5_ADX.AFS"
    if [[ ! -f "${voices%.AFS}.json" ]]; then
        step "Building the Japanese voices" "voices"
        run "Building the Japanese voices" "$venv_python" tools/jp_voices.py build --jp-iso "$jp_iso" --out "$voices"
    fi
fi
step "Building the game (first time: about 10-15 minutes)" "build"
run "Building the game" tools/build-linux.sh --jobs "$jobs"

step "Done. Start the game with ./play.sh" "done"
