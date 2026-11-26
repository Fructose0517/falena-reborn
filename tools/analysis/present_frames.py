"""Write every Nth frame of a --present-dump file (present-frames.bin) as PPM.

    python tools/analysis/present_frames.py ATTEMPT/present-frames.bin OUTDIR [STEP]
"""
import struct
import sys
from pathlib import Path


def main() -> None:
    data = Path(sys.argv[1]).read_bytes()
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    step = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    pos = index = 0
    while pos < len(data):
        tick, w, h = struct.unpack_from("<QII", data, pos)
        pos += 16
        if index % step == 0:
            rgba = data[pos:pos + w * h * 4]
            rgb = bytearray(w * h * 3)
            rgb[0::3], rgb[1::3], rgb[2::3] = rgba[0::4], rgba[1::4], rgba[2::4]
            (out / f"f{index // step:04d}.ppm").write_bytes(b"P6 %d %d 255\n" % (w, h) + bytes(rgb))
        pos += w * h * 4
        index += 1
    print(index, "frames")


if __name__ == "__main__":
    main()
