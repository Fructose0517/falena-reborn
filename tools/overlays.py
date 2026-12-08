"""Unpack Suikoden V's OVL/*.ROM overlays and wrap each in a small ELF.

Each ROM is a 0x40-byte "rom"/"lzs" header (uncompressed and compressed sizes)
followed by Okumura LZSS data (4 KiB window starting at 0xFEE, flag bits LSB
first, 1 = literal; a reference is 12-bit position + 4-bit length + 3). The
unpacked data is a 0x44-byte "bin" header (its last word is the image size) and
the load image. The image starts with a Metrowerks "MWo3" overlay header, which
the game places at the load address itself (guest RAM at the first battle, attempt
battle-walk-552; the loader 0x207AE0 reads bss at +0x14):

    +0x00 "MWo3"       +0x04 overlay id +0x08 load address  +0x0C text size
    +0x10 data size    +0x14 bss size   +0x18/+0x1C ctor table
    +0x20 name ("batle.ovl")

Text follows the 0x40-byte header, then data, then bss. All overlays on a disc
share the address of the main ELF's empty *.ovl sections. The ELF written
here has .ovlhdr, .text (executable), .data and .bss sections at their load
addresses, so Ghidra and PS2Recomp can analyse an overlay like the boot ELF.

    python tools/overlays.py private/game/OVL private/overlays --manifest private/game/disc-manifest.json
"""
import argparse
import json
import struct
from pathlib import Path

if __package__:
    from .discs import Disc, US, read_manifest
else:
    from discs import Disc, US, read_manifest

HEADER_SIZE = 0x40


def lzss_decode(src: bytes, pos: int, size: int) -> bytes:
    window = bytearray(4096)
    r = 0xFEE
    out = bytearray()
    flags = 0
    while len(out) < size:
        flags >>= 1
        if not flags & 0x100:
            flags = src[pos] | 0xFF00
            pos += 1
        if flags & 1:
            c = src[pos]
            pos += 1
            out.append(c)
            window[r] = c
            r = (r + 1) & 0xFFF
        else:
            i = src[pos] | ((src[pos + 1] & 0xF0) << 4)
            n = (src[pos + 1] & 0x0F) + 3
            pos += 2
            for k in range(n):
                c = window[(i + k) & 0xFFF]
                out.append(c)
                window[r] = c
                r = (r + 1) & 0xFFF
    if len(out) != size or pos != len(src):
        raise ValueError(f"LZSS stream mismatch: produced {len(out):#x}/{size:#x}, consumed {pos:#x}/{len(src):#x}")
    return bytes(out)


def unpack_rom(rom: bytes, disc: Disc = US) -> tuple[bytes, dict]:
    if rom[0:4] != b"\0mor" or rom[8:12] != b"\0szl":
        raise ValueError("not an LZSS overlay ROM")
    usize, csize = struct.unpack_from("<II", rom, 0x0C)
    if csize != len(rom):
        raise ValueError(f"compressed size {csize:#x} != file size {len(rom):#x}")
    data = lzss_decode(rom, 0x40, usize)
    if data[0:4] != b"\0nib":
        raise ValueError("missing inner 'bin' header")
    size = struct.unpack_from("<I", data, 0x40)[0]
    image = data[0x44:]
    magic, ident, load, text, dat, bss, ctor0, ctor1 = struct.unpack_from("<4sIIIIIII", image, 0)
    if size != len(image):
        raise ValueError(f"image size {size:#x} != {len(image):#x}")
    if magic != b"MWo3" or load != disc.overlay_load:
        raise ValueError(f"unexpected overlay header {magic!r} at {load:#x}; "
                         f"{disc.serial} expects MWo3 at {disc.overlay_load:#x}")
    if HEADER_SIZE + text + dat > len(image):
        raise ValueError("overlay sections exceed the image")
    name = image[0x20:0x40].split(b"\0", 1)[0].decode("ascii")
    info = dict(name=name, id=ident, load=load, text=text, data=dat, bss=bss,
                text_start=load + HEADER_SIZE, end=load + HEADER_SIZE + text + dat + bss,
                image_size=len(image))
    return image, info


def build_elf(image: bytes, info: dict, disc: Disc = US) -> bytes:
    load, text, dat, bss = info["load"], info["text"], info["data"], info["bss"]
    data_start = load + HEADER_SIZE + text
    # PS2Recomp ignores functions outside executable sections (DEVLOG
    # "Duel overlay: its entry function sits in data").
    spans = sorted((start, end) for name, start, end in disc.code_in_data if name == info["name"])
    for start, end in spans:
        if not (data_start <= start < end <= data_start + dat) or start % 4 or end % 4:
            raise ValueError(f"{info['name']}: code span {start:#x}-{end:#x} not inside .data")
    names = [".ovlhdr", ".text", ".data", ".bss", ".shstrtab"] + [f".text.d{i}" for i in range(len(spans))]
    shstr = b"\0" + b"".join(n.encode() + b"\0" for n in names)
    name_off = {n: shstr.index(b"\0" + n.encode() + b"\0") + 1 for n in names}
    payload_off = 0x1000
    body = image[:HEADER_SIZE + text + dat]
    shstr_off = payload_off + len(body)
    sh_off = (shstr_off + len(shstr) + 3) & ~3
    SHT_PROGBITS, SHT_NOBITS, SHT_STRTAB = 1, 8, 3
    W, A, X = 1, 2, 4
    off = lambda addr: payload_off + (addr - load)
    # .data, cut around the code spans (each piece keeps the name .data)
    data_parts, cursor = [], data_start
    for i, (start, end) in enumerate(spans):
        if start > cursor:
            data_parts.append((name_off[".data"], SHT_PROGBITS, W | A, cursor, off(cursor), start - cursor, 4))
        data_parts.append((name_off[f".text.d{i}"], SHT_PROGBITS, A | X, start, off(start), end - start, 4))
        cursor = end
    if data_start + dat > cursor or not spans:
        data_parts.append((name_off[".data"], SHT_PROGBITS, W | A, cursor, off(cursor), data_start + dat - cursor, 16 if not spans else 4))
    sections = [
        (0, 0, 0, 0, 0, 0, 0),
        (name_off[".ovlhdr"], SHT_PROGBITS, W | A, load, payload_off, HEADER_SIZE, 16),
        (name_off[".text"], SHT_PROGBITS, A | X, load + HEADER_SIZE, payload_off + HEADER_SIZE, text, 64),
        *data_parts,
        (name_off[".bss"], SHT_NOBITS, W | A, load + HEADER_SIZE + text + dat, payload_off + len(body), bss, 16),
        (name_off[".shstrtab"], SHT_STRTAB, 0, 0, shstr_off, len(shstr), 1),
    ]
    ehdr = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + b"\0" * 9, 2, 8, 1,
                       info["text_start"], 52, sh_off, 0x20924000, 52, 32, 1, 40, len(sections), len(sections) - 1)
    phdr = struct.pack("<IIIIIIII", 1, payload_off, load, load, len(body),
                       info["end"] - load, 7, 0x1000)
    out = bytearray(ehdr + phdr)
    out += b"\0" * (payload_off - len(out))
    out += body + shstr
    out += b"\0" * (sh_off - len(out))
    for name, kind, flags, addr, off_, size, align in sections:
        out += struct.pack("<IIIIIIIIII", name, kind, flags, addr, off_, size, 0, 0, align, 0)
    return bytes(out)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--manifest", type=Path)
    args = parser.parse_args()
    source, dest = args.source, args.dest
    disc = read_manifest(args.manifest)[0] if args.manifest else US
    dest.mkdir(parents=True, exist_ok=True)
    manifest = []
    for rom_path in sorted(source.glob("*.ROM")):
        image, info = unpack_rom(rom_path.read_bytes(), disc)
        stem = rom_path.stem.lower()
        (dest / f"{stem}.bin").write_bytes(image)
        (dest / f"{stem}.elf").write_bytes(build_elf(image, info, disc))
        info["file"] = rom_path.name
        info["stem"] = stem
        manifest.append(info)
        print(f"{rom_path.name:13} id={info['id']:#04x} text={info['text']:#08x} data={info['data']:#08x} "
              f"bss={info['bss']:#06x} end={info['end']:#010x} {info['name']}")
    (dest / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
