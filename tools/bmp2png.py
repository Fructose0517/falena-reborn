"""Convert 24-bit BMP framebuffer dumps (from SUIKODEN_VRAM_DUMP_DIR) to PNG next to them."""

import struct
import sys
import zlib


def convert(source: str, destination: str) -> None:
    data = open(source, "rb").read()
    offset, = struct.unpack_from("<I", data, 10)
    width, height = struct.unpack_from("<ii", data, 18)
    row = (width * 3 + 3) & ~3
    raw = bytearray()
    for y in range(height):
        start = offset + (height - 1 - y) * row
        line = data[start:start + width * 3]
        raw.append(0)
        for x in range(width):
            b, g, r = line[x * 3:x * 3 + 3]
            raw += bytes((r, g, b))

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (struct.pack(">I", len(payload)) + kind + payload +
                struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))
    open(destination, "wb").write(png)


if __name__ == "__main__":
    for path in sys.argv[1:]:
        convert(path, path[:-4] + ".png")
