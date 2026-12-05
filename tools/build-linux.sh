#!/usr/bin/env bash
# Linux and macOS counterpart of tools/build-windows.ps1: builds the recompiler tools (--stage tools)
# or the game (--stage runtime, the default) from external/PS2Recomp with GCC or Clang and Ninja.
#
#   tools/build-linux.sh --stage tools
#   tools/build-linux.sh [--jobs N] [--dev] [--lto] [--build-root DIR]
#
# Options:
#   --stage tools|runtime  what to build (default: runtime)
#   --jobs N               parallel compile jobs (default: number of CPUs)
#   --dev                  development build (FALENA_DEV: hotkeys and debug switches)
#   --lto                  link-time optimisation of the runtime libraries (ps2_runtime, ps2_iop)
#   --build-root DIR       build directory parent (default: build/)
#   --generated-dir DIR    another translated tree instead of private/generated (its overlays are
#                          read from the generated-ovl folder beside it), e.g. an A/B copy made by
#                          tools/codegen_locals.py; use it with its own --build-root
#
# The game is written to <build-root>/<platform>-runtime/ps2xRuntime/FalenaReborn (platform: linux
# or macos).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
case "$(uname -s)" in
    Darwin) platform=macos; platform_name="macOS $(uname -m)" ;;
    *) platform=linux; platform_name="Linux $(uname -m)" ;;
esac
stage=runtime
jobs="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)"
dev=OFF
lto=OFF
build_root="$root/build"
generated="$root/private/generated"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage) stage="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        --dev) dev=ON; shift ;;
        --lto) lto=ON; shift ;;
        --build-root) build_root="$2"; shift 2 ;;
        --generated-dir) generated="$2"; shift 2 ;;
        -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done
case "$stage" in tools|runtime) ;; *) echo "--stage must be tools or runtime" >&2; exit 2 ;; esac

source="$root/external/PS2Recomp"
python="$root/.venv/bin/python"
[[ -x "$python" ]] || python=python3
# The pinned revision plus our patch series (patches/ps2recomp), and nothing else.
verify=(verify-upstream)
[[ "$stage" == tools ]] && verify+=(--translator-only)
"$python" "$root/tools/project.py" "${verify[@]}"
if [[ "$stage" == runtime && ! -f "$generated/provenance.json" ]]; then
    echo "Run tools/project.py recompile before building the runtime." >&2
    exit 1
fi
for tool in cmake ninja; do
    command -v "$tool" >/dev/null || { echo "$tool was not found; install it first." >&2; exit 1; }
done

build="$build_root/$platform-$stage"
options=(
    -S "$source" -B "$build" -G Ninja
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
    # CMake's RelWithDebInfo default is -O2 -g; the Windows build uses /O2 /Ob2 (full inlining).
    "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG"
    "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG"
    -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF
)
if [[ "$stage" == tools ]]; then
    options+=(-DPS2X_BUILD_RUNTIME=OFF)
    targets=(ps2_analyzer ps2_recomp)
else
    revision="$(tr -d '[:space:]' < "$root/ps2recomp-revision.txt")"
    manifest="$root/private/game/disc-manifest.json"
    boot="$("$python" "$root/tools/discs.py" --manifest "$manifest" --field boot)"
    serial="$("$python" "$root/tools/discs.py" --manifest "$manifest" --field serial)"
    options+=(
        -DPS2X_BUILD_RECOMP=OFF -DPS2X_BUILD_ANALYZER=OFF
        "-DCMAKE_PROJECT_PS2RetroX_INCLUDE=$root/tools/cmake/runtime-integration.cmake"
        "-DSUIKODEN_GENERATED_DIR=$generated"
        "-DSUIKODEN_ELF=$root/private/game/$boot"
        "-DSUIKODEN_DISC=$serial"
        "-DSUIKODEN_PYTHON=$python"
        "-DSUIKODEN_REVISION=$revision"
        -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF
        -DPS2X_RUNNER_UNITY_BUILD_BATCH_SIZE=8
        -DPS2X_ENABLE_SCCACHE=OFF
        "-DFALENA_DEV=$dev"
        # PS2Recomp's ImGui "Runtime Debugger" opens over the game and takes F1 (the game's own
        # menu here): development builds only.
        "-DPS2X_ENABLE_DEBUG_UI=$dev"
        -DFALENA_DEBUG_KEYS=OFF
        "-DSUIKODEN_RUNTIME_LTO=$lto"
        "-DSUIKODEN_PGO=${SUIKODEN_PGO:-off}"
        "-DSUIKODEN_PGO_PGD=${SUIKODEN_PGO_PGD:-}"
    )
    targets=(ps2EntryRunner)
fi
cmake "${options[@]}"
cmake --build "$build" --target "${targets[@]}" --parallel "$jobs"
echo "Built $stage for $platform_name. A successful build does not establish game compatibility."
echo "Build directory: $build"
