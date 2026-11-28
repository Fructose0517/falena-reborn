#!/usr/bin/env python3
"""Dump the game's text (DEVLOG "Text format").

Dialogue lives in DATA.PAK's event files (*.ROM inside the CVM's ISO 9660 volume). Each is
"\\0mor" + "\\0epb" (byte-pair encoding, Philip Gage's format: per block a pair table and a
16-bit big-endian length) unpacking to a "\\0nib" container: a 0x40-byte header, then a section
count, section offsets and the sections. Event files have 6: the event script, then one message
table per language slot (English, French, Italian, German, Spanish; the US disc fills only the
English one, the others say "Nothing!! F" and so on). A message table is
[size][n][n-1 offsets from the n word][NUL-terminated strings]: speaker ids (pc001), speaker
names, portraits (VOL_COM:face_ec001.rom) and text with '\\n' line breaks and $-codes ($N: the
Prince's name). Encoding: ASCII / Latin-1.

System texts (menus, memory card) are plain strings in the executable, English followed by
French, Italian, German and Spanish sets, reached through small structs of line pointers.

  text_dump.py events [--pak private/game/DATA.PAK] [--out private/text/events.tsv] [--all-langs]
  text_dump.py elf [--elf private/game/SLUS_212.91] [--out private/text/elf.tsv]

Output TSV: file, language slot, index, text (newlines as \\n). Nothing is written outside
--out; the output is derived from the game and must stay in private/.
"""
import argparse
import io
import os
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from jp_voices import Window  # noqa: E402
from overlays import lzss_decode  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
LANGS = ("en", "fr", "it", "de", "es")


def bpe_decode(src: bytes, pos: int, usize: int) -> bytes:
    out = bytearray()
    while len(out) < usize and pos < len(src):
        left = list(range(256))
        right = [0] * 256
        c = 0
        count = src[pos]
        pos += 1
        while True:
            if count > 127:
                c += count - 127
                count = 0
            if c == 256:
                break
            for _ in range(count + 1):
                left[c] = src[pos]
                pos += 1
                if left[c] != c:
                    right[c] = src[pos]
                    pos += 1
                c += 1
            if c == 256:
                break
            count = src[pos]
            pos += 1
        size = src[pos] << 8 | src[pos + 1]
        pos += 2
        end = pos + size
        stack = []
        while pos < end:
            stack.append(src[pos])
            pos += 1
            while stack:
                b = stack.pop()
                if left[b] == b:
                    out.append(b)
                else:
                    stack.append(right[b])
                    stack.append(left[b])
    if len(out) != usize:
        raise ValueError(f"BPE stream produced {len(out):#x} of {usize:#x} bytes")
    return bytes(out)


def unpack_rom(data: bytes) -> bytes | None:
    """The contents of a "\\0mor" file (BPE or LZSS), or None for other files."""
    if data[:4] != b"\0mor":
        return None
    usize = struct.unpack_from("<I", data, 0x0C)[0]
    if data[8:12] == b"\0epb":
        return bpe_decode(data, 0x40, usize)
    if data[8:12] == b"\0szl":
        return lzss_decode(data, 0x40, usize)
    return None


def sections(container: bytes) -> list[bytes]:
    """Sections of a "\\0nib" container ([] when it is not one)."""
    if container[:4] != b"\0nib" or len(container) < 0x48:
        return []
    body = container[0x40:]
    n = struct.unpack_from("<I", body, 0)[0]
    if not 0 < n < 64 or 4 + 4 * n > len(body):
        return []
    offs = list(struct.unpack_from(f"<{n}I", body, 4))
    if any(o > len(body) for o in offs) or offs != sorted(offs):
        return []
    ends = offs[1:] + [len(body)]
    return [body[a:b] for a, b in zip(offs, ends)]


def message_table(sec: bytes) -> list[bytes] | None:
    """Strings of a message table section, or None if the section is not one."""
    if len(sec) < 12:
        return None
    size, n = struct.unpack_from("<II", sec, 0)
    if size + 4 != len(sec) and size + 4 > len(sec):
        return None
    if not 1 < n < 100000 or 4 + 4 * n > len(sec):
        return None
    offs = struct.unpack_from(f"<{n - 1}I", sec, 8)
    if offs[0] != 4 * n or any(not 4 * n <= o < len(sec) - 4 for o in offs):
        return None
    out = []
    for o in offs:
        a = 4 + o
        b = sec.find(b"\0", a)
        if b < 0:
            return None
        out.append(sec[a:b])
    return out


def open_pak(path: Path):
    f = open(path, "rb")
    import pycdlib
    iso = pycdlib.PyCdlib()
    iso.open_fp(Window(f, 0x1800, os.path.getsize(path) - 0x1800))
    return iso


def cmd_events(args) -> None:
    iso = open_pak(args.pak)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    files = tables = strings = 0
    with open(args.out, "w", encoding="utf-8", newline="\n") as out:
        out.write("file\tlang\tindex\ttext\n")
        for d, _, names in iso.walk(iso_path="/"):
            for name in sorted(names):
                if not name.upper().endswith(".ROM;1"):
                    continue
                path = f"{d.rstrip('/')}/{name}"
                buf = io.BytesIO()
                iso.get_file_from_iso_fp(buf, iso_path=path)
                try:
                    container = unpack_rom(buf.getvalue())
                except (IndexError, ValueError) as e:
                    print(f"{path}: {e}", file=sys.stderr)
                    continue
                if container is None:
                    continue
                secs = sections(container)
                lang_tables = [message_table(s) for s in secs[1:6]] if len(secs) == 6 else []
                if not lang_tables or lang_tables[0] is None:
                    continue
                files += 1
                for slot, table in enumerate(lang_tables):
                    if table is None or (slot > 0 and not args.all_langs):
                        continue
                    tables += 1
                    for i, s in enumerate(table):
                        text = s.decode("latin-1").replace("\\", "\\\\").replace("\n", "\\n").replace("\t", "\\t")
                        out.write(f"{path.split(';')[0]}\t{LANGS[slot]}\t{i}\t{text}\n")
                        strings += 1
    print(f"{files} event files, {tables} message tables, {strings} strings -> {args.out}")


def cmd_elf(args) -> None:
    data = args.elf.read_bytes()
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phnum, = struct.unpack_from("<H", data, 0x2C)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    count = 0
    with open(args.out, "w", encoding="utf-8", newline="\n") as out:
        out.write("address\ttext\n")
        for k in range(phnum):
            ptype, off, vaddr, _, filesz = struct.unpack_from("<5I", data, phoff + 32 * k)
            if ptype != 1:
                continue
            seg = data[off:off + filesz]
            i = 0
            while i < len(seg):
                j = i
                while j < len(seg) and (32 <= seg[j] < 127 or seg[j] in (9, 10) or 0xC0 <= seg[j] <= 0xFF):
                    j += 1
                if j < len(seg) and seg[j] == 0 and j - i >= args.min and any(65 <= c <= 122 for c in seg[i:j]):
                    text = seg[i:j].decode("latin-1").replace("\n", "\\n").replace("\t", "\\t")
                    out.write(f"{vaddr + i:#08x}\t{text}\n")
                    count += 1
                i = j + 1
    print(f"{count} strings -> {args.out}")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("events")
    e.add_argument("--pak", type=Path, default=ROOT / "private/game/DATA.PAK")
    e.add_argument("--out", type=Path, default=ROOT / "private/text/events.tsv")
    e.add_argument("--all-langs", action="store_true", help="also the other language slots (placeholders on the US disc)")
    e.set_defaults(fn=cmd_events)
    s = sub.add_parser("elf")
    s.add_argument("--elf", type=Path, default=ROOT / "private/game/SLUS_212.91")
    s.add_argument("--out", type=Path, default=ROOT / "private/text/elf.tsv")
    s.add_argument("--min", type=int, default=4)
    s.set_defaults(fn=cmd_elf)
    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
