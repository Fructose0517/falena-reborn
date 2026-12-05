#!/usr/bin/env bash
# Starts Suikoden V (built by setup.sh) with the disc image it remembered (.setup.json): the Linux
# counterpart of Play.bat. Settings: the PC Settings page (R1 on the Options screen).
set -uo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
case "$(uname -s)" in Darwin) platform=macos ;; *) platform=linux ;; esac
exe="$root/build/$platform-runtime/ps2xRuntime/FalenaReborn"
state="$root/.setup.json"
manifest="$root/private/game/disc-manifest.json"
if [[ ! -f "$state" || ! -x "$exe" ]]; then
    echo "The game is not built yet: run ./setup.sh first." >&2
    exit 1
fi
iso="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1])).get("iso", ""))' "$state")"
if [[ ! -f "$iso" ]]; then
    echo "Your disc image is no longer at $iso. Run ./setup.sh --iso with its new path." >&2
    exit 1
fi
# The prepared disc's boot ELF (tools/discs.py; preparations before the EU disc have no "boot" and
# are US). setup.sh already checked that the image is that disc, so no Python is needed here.
boot="$(sed -n 's/^ *"boot": *"\([A-Z0-9_.]*\)".*/\1/p' "$manifest" 2>/dev/null | head -n 1)"
case "$boot" in
    SLUS_212.91|SLES_540.87) ;;
    *) boot=SLUS_212.91 ;;
esac
elf="$root/private/game/$boot"
if [[ ! -f "$elf" ]]; then
    echo "The game is not built yet: run ./setup.sh first." >&2
    exit 1
fi
# The runtime reads the disc through the image, and the disc's own CD service (private/iop).
export SUIKODEN_DISC_IMAGE="$iso"
export SUIKODEN_EXPERIMENTAL_CDVD=1
if [[ $platform == macos ]]; then
    # The GPU renderer (paraLLEl-GS) loads the Vulkan loader by name; Homebrew's is outside dyld's
    # default search path. The loader finds MoltenVK through Homebrew's icd.d folder.
    brew_lib="$(brew --prefix 2>/dev/null || echo /opt/homebrew)/lib"
    export GRANITE_VULKAN_LIBRARY="${GRANITE_VULKAN_LIBRARY:-$brew_lib/libvulkan.1.dylib}"
    export DYLD_FALLBACK_LIBRARY_PATH="$brew_lib${DYLD_FALLBACK_LIBRARY_PATH:+:$DYLD_FALLBACK_LIBRARY_PATH}"
fi
if [[ "${FALENA_PGO:-}" == 1 ]]; then
    # Profile run for SUIKODEN_PGO=instrument builds (tools/cmake/vu1-jit.cmake): counts are written on exit.
    mkdir -p "$root/build/pgo"
    export LLVM_PROFILE_FILE="$root/build/pgo/vu-%p.profraw"
fi
# The game's output goes to logs/play-<date>.out / .err; the 10 newest runs are kept.
logs="$root/logs"
mkdir -p "$logs"
stamp="$(date +%Y-%m-%d_%H-%M-%S)"
cd "$(dirname "$exe")"
"$exe" "$elf" > "$logs/play-$stamp.out" 2> "$logs/play-$stamp.err"
status=$?
ls -1 "$logs"/play-*.out 2>/dev/null | sort -r | tail -n +11 | while read -r old; do
    rm -f "$old" "${old%.out}.err"
done
exit $status
