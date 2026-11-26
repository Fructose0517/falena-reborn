"""Compare paraLLEl-GS shadow frames with the CPU rasteriser's, matched by VBlank.

    python tools/analysis/pgs_compare.py ATTEMPT [--png TICK]

Reads ATTEMPT/present-frames.bin (--present-dump) and ATTEMPT/pgs-frames.bin
(SUIKODEN_PGS=shadow, runtime/suikoden5_pgs.cpp); both are {u64 tick, u32 w, u32 h, RGBA}.
Prints per matched frame the mean absolute difference (0-255) and the share of pixels
differing by more than 8 in any channel. Frames of different size are skipped.
--png TICK writes ATTEMPT/pgs-compare-TICK.ppm: CPU | paraLLEl-GS | difference x4.
"""
import struct
import sys
from pathlib import Path

import numpy as np


def frames(path):
    d = path.read_bytes()
    pos = 0
    out = {}
    while pos + 16 <= len(d):
        t, w, h = struct.unpack_from("<QII", d, pos)
        pos += 16
        out[t] = np.frombuffer(d, np.uint8, w * h * 4, pos).reshape(h, w, 4)[:, :, :3]
        pos += w * h * 4
    return out


def main():
    att = Path(sys.argv[1])
    cpu = frames(att / "present-frames.bin")
    gpu = frames(att / "pgs-frames.bin")
    ticks = sorted(set(cpu) & set(gpu))
    rows = []
    for t in ticks:
        a, b = cpu[t].astype(np.int16), gpu[t].astype(np.int16)
        if a.shape != b.shape:
            continue
        d = np.abs(a - b)
        rows.append((t, float(d.mean()), float((d.max(axis=2) > 8).mean() * 100)))
    print(f"{len(cpu)} CPU frames, {len(gpu)} paraLLEl-GS frames, {len(rows)} matched")
    for t, m, p in rows[:: max(1, len(rows) // 20)]:
        print(f"tick {t}: mean |diff| {m:6.2f}  pixels >8: {p:5.1f}%")
    if rows:
        print(f"median mean|diff| {np.median([r[1] for r in rows]):.2f}, median pixels>8 {np.median([r[2] for r in rows]):.1f}%")
    if "--png" in sys.argv:
        t = int(sys.argv[sys.argv.index("--png") + 1])
        a, b = cpu[t], gpu[t]
        diff = np.clip(np.abs(a.astype(np.int16) - b.astype(np.int16)) * 4, 0, 255).astype(np.uint8)
        img = np.concatenate([a, b, diff], axis=1)
        h, w, _ = img.shape
        (att / f"pgs-compare-{t}.ppm").write_bytes(b"P6 %d %d 255\n" % (w, h) + img.tobytes())


if __name__ == "__main__":
    main()
