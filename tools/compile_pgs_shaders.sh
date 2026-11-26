#!/usr/bin/env bash
# Compile the Suikoden5-PC paraLLEl-GS shader variants (tools/pgs-shaders/*.frag) to SPIR-V
# headers next to their sources, tools/pgs-shaders/*.spv.inc (tracked: our own shaders, no game
# data, so a fresh checkout builds the 4x scanout without this compiler; README "4x output"). Needs glslangValidator: GLSLANG, or
# the copy the Android SDK emulator ships on this machine.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
if [[ -z "${GLSLANG:-}" ]]; then
    local_app="$(wslpath "$(powershell.exe -NoProfile -Command '$env:LOCALAPPDATA' | tr -d '\r')")"
    GLSLANG="$local_app/Android/Sdk/emulator/lib64/vulkan/glslangValidator.exe"
fi
glslang="$GLSLANG"
out="$root/private/generated/pgs"
mkdir -p "$out"
win() { if [[ "$glslang" == *.exe ]]; then wslpath -w "$1"; else echo "$1"; fi; }
for src in "$root"/tools/pgs-shaders/*.frag; do
    name="$(basename "$src" .frag)"
    "$glslang" -V --target-env vulkan1.1 \
        -I"$(win "$root/external/parallel-gs/gs/shaders")" \
        -I"$(win "$root/external/parallel-gs/Granite/assets/shaders/inc")" \
        -o "$(win "$out/$name.spv")" "$(win "$src")" >/dev/null
    python3 - "$out/$name.spv" "$root/tools/pgs-shaders/$name.spv.inc" <<'PY'
import struct, sys
data = open(sys.argv[1], 'rb').read()
words = struct.unpack('<%dI' % (len(data) // 4), data)
with open(sys.argv[2], 'w') as f:
    for i in range(0, len(words), 8):
        f.write(', '.join('0x%08xu' % w for w in words[i:i + 8]) + ',\n')
PY
    echo "$name: $(stat -c %s "$out/$name.spv") bytes -> tools/pgs-shaders/$name.spv.inc"
done
