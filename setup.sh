#!/usr/bin/env bash
# Builds Suikoden V for Linux or macOS (Apple silicon) from your own disc (US SLUS-21291 or EU
# SLES-54087): the counterpart of setup.ps1. Run it again at any time: finished steps are kept, so an
# interrupted setup carries on.
#
#   ./setup.sh --iso "path/to/Suikoden V (USA).iso"
#   ./play.sh
#
# 1. Checks what the build needs (Git, Python 3.11+, CMake, Ninja, a C++20 compiler, pkg-config,
#    and the FFmpeg development files, plus X11/OpenGL on Linux or MoltenVK on macOS) and prints the
#    package names for your system when something is missing. It installs nothing itself.
# 2. Builds the game: fetches the recompiler (PS2Recomp, pinned, with this project's patches) and the
#    GPU renderer, builds the recompiler, checks and extracts your disc, recompiles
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
# ($XDG_DATA_HOME/Falena-Reborn) on Linux, ~/Library/Application Support/Falena-Reborn on macOS.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$root"
iso="" card="" hd_pack="" jp_iso="" check_only=0
ncpu="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
jobs=$(( ncpu - 2 )); (( jobs >= 1 )) || jobs=1
case "$(uname -s)" in Darwin) platform=macos ;; *) platform=linux ;; esac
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
step() { printf '\033[36m[%02d:%02d] %s\033[0m\n' $(( (SECONDS - started) / 60 )) $(( (SECONDS - started) % 60 )) "$1"; }
fail() { printf '\033[31m%s\033[0m\n' "$1" >&2; exit 1; }
run() { # what, command...
    local what="$1"; shift
    "$@" || fail "$what failed (exit code $?). Fix the problem above, then run ./setup.sh again."
}

# --- 1. Prerequisites ---------------------------------------------------------------------------------
step "Checking the build tools"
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
    modules="libavcodec libavformat libavutil libswresample libswscale"
    [[ $platform == linux ]] && modules+=" x11 xrandr xinerama xcursor xi gl"
    for module in $modules; do
        pkg-config --exists "$module" || missing+=("$module (development files)")
    done
fi
if [[ $platform == macos ]]; then
    [[ "$(uname -m)" == arm64 ]] || missing+=("an Apple silicon Mac (this port builds for arm64 only)")
    xcode-select -p >/dev/null 2>&1 || missing+=("the Xcode command line tools (xcode-select --install)")
    brew_lib="$(brew --prefix 2>/dev/null || echo /opt/homebrew)/lib"
    [[ -e "$brew_lib/libvulkan.1.dylib" ]] || missing+=("the Vulkan loader (brew install vulkan-loader)")
    [[ -e "$brew_lib/libMoltenVK.dylib" ]] || missing+=("MoltenVK (brew install molten-vk)")
fi
if ((${#missing[@]})); then
    echo "Missing:"
    printf '  - %s\n' "${missing[@]}"
    if [[ $platform == macos ]]; then
        echo "On macOS (Homebrew): brew install cmake ninja pkgconf python ffmpeg molten-vk vulkan-loader"
    else
    . /etc/os-release 2>/dev/null || true
    case " ${ID:-} ${ID_LIKE:-} " in
        *" fedora "*|*" rhel "*)
            echo "On Fedora: sudo dnf install git cmake ninja-build gcc-c++ pkgconf python3 \\"
            echo "    libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel \\"
            echo "    ffmpeg-free-devel   (or ffmpeg-devel from RPM Fusion)" ;;
        *" debian "*|*" ubuntu "*)
            echo "On Debian/Ubuntu: sudo apt install git cmake ninja-build g++ pkg-config python3 python3-venv \\"
            echo "    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl-dev \\"
            echo "    libavcodec-dev libavformat-dev libavutil-dev libswresample-dev libswscale-dev" ;;
        *" arch "*)
            echo "On Arch: sudo pacman -S --needed git cmake ninja gcc pkgconf python \\"
            echo "    libx11 libxrandr libxinerama libxcursor libxi mesa ffmpeg" ;;
        *)
            echo "Install them with your distribution's package manager." ;;
    esac
    fi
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
    fail "Give your Suikoden V disc image (US SLUS-21291 or EU SLES-54087): ./setup.sh --iso \"path/to/Suikoden V.iso\""

# Disk space: the extracted disc (4.2 GB), generated code and the build (about 10 GB).
free_kb=$(df -Pk "$root" | awk 'NR == 2 {print $4}')
if [[ ! -f private/generated/provenance.json ]] && (( free_kb < 16 * 1024 * 1024 )); then
    fail "Not enough free space for $root (about 16 GB needed, $(( free_kb / 1024 / 1024 )) GB free)."
fi

# --- 2. Build -------------------------------------------------------------------------------------------
venv_python="$root/.venv/bin/python"
if [[ ! -x "$venv_python" ]]; then
    step "Preparing a Python environment for the build scripts"
    run "Creating the Python environment" "$python" -m venv "$root/.venv"
fi
# py7zr unpacks the HD pack's .7z archive (--hd-pack); tools/hd_pack.py uses the 7z command when it
# is missing. It builds C extensions where no wheel exists for this Python yet (Python.h from
# python3-devel), so it is tried only when neither is there, its pip output kept in
# logs/pip-py7zr.log rather than on screen.
run "Installing the Python packages" "$venv_python" -m pip install --quiet --disable-pip-version-check \
    $(grep -v '^py7zr' requirements.txt)
manifest="$root/private/game/disc-manifest.json"
disc_info() { "$venv_python" tools/discs.py --image "$iso" --prepared "$manifest" --field "$1"; }
serial="$(disc_info serial)" || fail "Could not use this disc image."
echo "Disc: $serial"
[[ "$serial" != SLES-54087 ]] || echo "For the EU release, choose 60 Hz at the game's startup prompt."
if [[ "$serial" != SLUS-21291 && -n "$hd_pack" ]]; then
    echo "HD texture pack setup is only supported for SLUS-21291. Skipping the pack."
    hd_pack=""
fi
if [[ "$serial" != SLUS-21291 && -n "$jp_iso" ]]; then
    echo "Japanese voices are only supported for SLUS-21291. Skipping them."
    jp_iso=""
fi
if [[ -n "$hd_pack" ]] && ! "$venv_python" -c 'import py7zr' 2>/dev/null &&
        ! command -v 7z >/dev/null && ! command -v 7zz >/dev/null && ! command -v 7za >/dev/null; then
    mkdir -p logs
    if ! "$venv_python" -m pip install --disable-pip-version-check "$(grep '^py7zr' requirements.txt)" \
            > logs/pip-py7zr.log 2>&1; then
        echo "Note: a .7z HD pack needs the 7z command (package 7zip, or p7zip on Debian/Ubuntu) or py7zr,"
        echo "which could not be installed (logs/pip-py7zr.log); a .zip pack still works."
    fi
fi

lists="$(disc_info address_lists)" || fail "Could not find the address lists for $serial."
[[ -f "$lists/instruction-ranges.csv" ]] || fail "$lists/instruction-ranges.csv is missing from this copy of the project."
"$python" - "$state" "$iso" <<'EOF'
import json, sys, pathlib
path = pathlib.Path(sys.argv[1])
state = json.loads(path.read_text()) if path.exists() else {}
state["iso"] = sys.argv[2]
path.write_text(json.dumps(state, indent=2) + "\n")
EOF
mkdir -p private/config private/overlays/ranges
cp -f "$lists/instruction-ranges.csv" private/config/
cp -f "$lists"/overlays/*.csv private/overlays/ranges/

step "Fetching the recompiler and the GPU renderer"
run "Fetching the sources" "$venv_python" tools/project.py bootstrap

tools="$root/build/$platform-tools"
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
    step "Building the recompiler"
    run "Building the recompiler" tools/build-linux.sh --stage tools --jobs "$jobs"
fi
if ((old_code)); then
    rm -rf private/generated private/generated-ovl
fi
if [[ ! -f "$manifest" ]]; then
    step "Checking and extracting your disc"
    prepare_disc() { "$venv_python" tools/project.py prepare "$iso" | { grep -v '^Extracting' || true; }; }
    run "Reading the disc" prepare_disc
fi
if [[ -n "$card" ]]; then
    step "Importing your PCSX2 saves"
    run "Importing the saves" "$venv_python" tools/ps2_memcard.py import "$card" private/game/mc0
fi
# The rewrites applied to the recompiled code, the address lists and the overlay unpacker
# (tools/project.py fixes-id) are recorded with it: when a new version changes them, the code is
# refreshed in place and only the changed files rebuild (as setup.ps1; DEVLOG "Generated code follows
# rewrite changes", "Updates missed address-list changes").
fixes="$("$venv_python" tools/project.py fixes-id | tail -n 1)" || fixes=""
[[ -n "$fixes" ]] || fail "Could not read the recompiler's rewrite list (tools/project.py fixes-id)."
code_fixes() { # the fingerprint recorded in a provenance.json, or nothing
    [[ -f "$1" ]] && "$venv_python" -c 'import json, sys; print(json.load(open(sys.argv[1])).get("fixes") or "")' "$1"
}
# Overlays are unpacked again with the code they feed (tools/overlays.py marks which data is code).
stale_overlays=0
for csv in private/overlays/ranges/*.csv; do
    grep -q '^code_' "$csv" || continue
    stem="$(basename "$csv" .csv)"
    [[ "$(code_fixes "private/generated-ovl/$stem/provenance.json")" == "$fixes" ]] || stale_overlays=1
done
if [[ ! -f private/overlays/batle.elf || $stale_overlays == 1 ]]; then
    step "Unpacking the game's code overlays"
    run "Unpacking the overlays" "$venv_python" tools/overlays.py private/game/OVL private/overlays --manifest "$manifest"
fi
if [[ ! -f private/generated/provenance.json ]]; then
    rm -rf private/generated # (an interrupted run)
    step "Recompiling the game's code"
    run "Recompiling" "$venv_python" tools/project.py recompile --tools "$tools" --ghidra-csv private/config/instruction-ranges.csv
elif [[ "$(code_fixes private/generated/provenance.json)" != "$fixes" ]]; then
    rm -rf private/generated.staging # (an interrupted run)
    step "Updating the recompiled game code"
    run "Updating the recompiled code" "$venv_python" tools/project.py recompile --update --tools "$tools" \
        --ghidra-csv private/config/instruction-ranges.csv
fi
for csv in private/overlays/ranges/*.csv; do
    grep -q '^code_' "$csv" || continue
    stem="$(basename "$csv" .csv)"
    if [[ ! -d "private/generated-ovl/$stem" || "$(code_fixes "private/generated-ovl/$stem/provenance.json")" != "$fixes" ]]; then
        step "Recompiling overlay $stem"
        run "Recompiling $stem" "$venv_python" tools/project.py recompile-overlay "$stem" --tools "$tools"
    fi
done
if [[ ! -f private/iop/CDVDFSV.IRX ]]; then
    step "Extracting the disc's CD driver"
    run "Extracting the CD driver" "$venv_python" tools/project.py extract-iop-cdvdfsv
fi
# The player's data folder (runtime/suikoden5_paths.h); FALENA_SETUP_DATA_DIR overrides it (tests).
if [[ $platform == macos ]]; then
    data_dir="${FALENA_SETUP_DATA_DIR:-$HOME/Library/Application Support/Falena-Reborn}"
else
    data_dir="${FALENA_SETUP_DATA_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/Falena-Reborn}"
fi
if [[ -n "$hd_pack" ]]; then
    pack_dir="$data_dir/textures/SLUS-21291/replacements"
    if [[ -z "$(find "$pack_dir" -maxdepth 1 -type f -print -quit 2>/dev/null)" ]]; then
        step "Installing the HD texture pack"
        run "Installing the HD texture pack" "$venv_python" tools/hd_pack.py install "$hd_pack" --dest "$pack_dir"
    fi
fi
if [[ -n "$jp_iso" ]]; then
    voices="$data_dir/voices/ja/GEN5_ADX.AFS"
    if [[ ! -f "${voices%.AFS}.json" ]]; then
        step "Building the Japanese voices"
        run "Building the Japanese voices" "$venv_python" tools/jp_voices.py build --jp-iso "$jp_iso" --out "$voices"
    fi
fi
step "Building the game (first time: about 10-15 minutes)"
run "Building the game" tools/build-linux.sh --jobs "$jobs"

step "Done. Start the game with ./play.sh"
