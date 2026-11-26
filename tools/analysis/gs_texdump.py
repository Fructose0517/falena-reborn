"""Decode a texture from a raw GS VRAM dump (4 MiB) to PNG, for checking uploads.

Usage: gs_texdump.py VRAM.bin TBP TBW PSM W H [CBP CPSM CSA] OUT.png
Supports PSMCT32 (0), PSMT8 (19) and PSMT4 (20) with a PSMCT32 CSM1 palette.
Swizzle tables follow the GS user's manual (as used by GSdx/PCSX2).
"""
import struct
import sys
import zlib

BLOCK32 = [[0, 1, 4, 5, 16, 17, 20, 21], [2, 3, 6, 7, 18, 19, 22, 23],
           [8, 9, 12, 13, 24, 25, 28, 29], [10, 11, 14, 15, 26, 27, 30, 31]]
COL32 = [[0, 1, 4, 5, 8, 9, 12, 13], [2, 3, 6, 7, 10, 11, 14, 15], [16, 17, 20, 21, 24, 25, 28, 29],
         [18, 19, 22, 23, 26, 27, 30, 31], [32, 33, 36, 37, 40, 41, 44, 45], [34, 35, 38, 39, 42, 43, 46, 47],
         [48, 49, 52, 53, 56, 57, 60, 61], [50, 51, 54, 55, 58, 59, 62, 63]]
BLOCK8 = BLOCK32
COL8 = [
    [0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54],
    [8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62],
    [33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23],
    [41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31],
    [96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86],
    [104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94],
    [65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119],
    [73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127],
    [128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182],
    [136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190],
    [161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151],
    [169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159],
    [224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214],
    [232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222],
    [193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247],
    [201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255]]
BLOCK4 = [[0, 2, 8, 10], [1, 3, 9, 11], [4, 6, 12, 14], [5, 7, 13, 15],
          [16, 18, 24, 26], [17, 19, 25, 27], [20, 22, 28, 30], [21, 23, 29, 31]]


def addr32(bp, bw, x, y):
    page = (x // 64) + (y // 32) * max(bw, 1)
    block = BLOCK32[(y % 32) // 8][(x % 64) // 8]
    return ((bp + page * 32 + block) * 64 + COL32[y % 8][x % 8]) * 4


def addr8(bp, bw, x, y):
    page = (x // 128) + (y // 64) * max(bw // 2, 1)
    block = BLOCK8[(y % 64) // 16][(x % 128) // 16]
    return (bp + page * 32 + block) * 256 + COL8[y % 16][x % 16]


def main():
    a = sys.argv[1:]
    vram = open(a[0], "rb").read()
    tbp, tbw, psm, w, h = int(a[1], 0), int(a[2], 0), int(a[3], 0), int(a[4], 0), int(a[5], 0)
    out = a[-1]
    clut = None
    if psm in (19, 20):
        cbp, csa = int(a[6], 0), int(a[8], 0)
        clut = []
        for i in range(256 if psm == 19 else 16):
            j = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1) if psm == 19 else i + csa * 16
            clut.append(struct.unpack_from("<I", vram, addr32(cbp, 1, j % 16, j // 16) % len(vram))[0])
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            if psm == 0:
                c = struct.unpack_from("<I", vram, addr32(tbp, tbw, x, y) % len(vram))[0]
            elif psm == 19:
                c = clut[vram[addr8(tbp, tbw, x, y) % len(vram)]]
            else:
                raise SystemExit("PSMT4 not implemented")
            row += bytes((c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF))
        rows.append(bytes(row))
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")
    open(out, "wb").write(png)


if __name__ == "__main__":
    main()
