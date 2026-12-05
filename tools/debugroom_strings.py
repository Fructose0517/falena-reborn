#!/usr/bin/env python3
"""English labels and help for the debug room's test screens (DEVLOG "Debug room: English labels").

The developers' test screens (development builds only) print Japanese labels and help lines
(Shift-JIS) from the executable and from overlays (batle, sndtest, tbltest, war, ikki). The
runtime overwrites each listed string in place with its English text when the debug room is open:
the executable's at once, an overlay's when that overlay is loaded. English must fit the original
string's bytes (terminator included); nothing moves, no pointer changes.

runtime/debugroom-strings.tsv holds per string: source (elf or the overlay stem), address, size
in bytes with the terminator, FNV-1a hash of the original bytes (the runtime checks it before
writing, so a different disc or overlay is left alone) and the English text. The Japanese
originals stay out of the repository (private/notes/debugmenu/strings/).

    tools/debugroom_strings.py scan       list candidate strings -> private/notes/debugmenu/strings/all.tsv
    tools/debugroom_strings.py merge      private/notes/debugmenu/strings/en-*.py + all.tsv -> the .tsv
                                          (checks each fits and keeps the original's % specifiers)
    tools/debugroom_strings.py            write runtime/suikoden5_debugroom_strings.inc
    tools/debugroom_strings.py --check    exit 1 if the .inc is not up to date
"""
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TSV = ROOT / "runtime" / "debugroom-strings.tsv"
INC = ROOT / "runtime" / "suikoden5_debugroom_strings.inc"
ELF = ROOT / "private" / "game" / "SLUS_212.91"
OVERLAYS = ROOT / "private" / "overlays"
SCAN = ROOT / "private" / "notes" / "debugmenu" / "strings" / "all.tsv"

# Areas of the executable used by the debug room's screens (DEVLOG "Debug room").
ELF_AREAS = [(0x48D900, 0x48E100), (0x491C00, 0x491D80), (0x4A5200, 0x4B2000), (0x507A00, 0x510000),
             (0x519E00, 0x51A200), (0x53F700, 0x540000)]
# The MAP test's area and map names in that range are rewritten by tools/debugroom_names.py instead.
MAP_NAMES = ROOT / "runtime" / "debugroom-map-names.tsv"
# Single strings outside those areas, or that the Japanese filter misses (one kanji): the battle
# test's encounter name "test" and the duel select's "+L1 voice B".
ELF_EXTRA = [0x519F40, 0x6E8908]
OVERLAY_STEMS = ["batle", "sndtest", "tbltest", "war", "ikki"]
OVERLAY_IDS = {"batle": 0x11, "sndtest": 0x0B, "tbltest": 0x0D, "war": 0x0E, "ikki": 0x0C}


def fnv1a(data: bytes) -> int:
    h = 0x811C9DC5
    for c in data:
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def strings_in(buf: bytes, base: int, lo: int, hi: int):
    """Null-terminated strings in [lo, hi) with non-ASCII bytes that decode as Shift-JIS."""
    out, a = [], lo
    while a < hi:
        i = a - base
        if buf[i] == 0:
            a += 1
            continue
        j = buf.find(b"\0", i, hi - base)
        if j < 0:
            break
        raw = buf[i:j]
        if any(c >= 0x80 for c in raw):
            try:
                text = raw.decode("cp932")
                japanese = sum(1 for ch in text if "\u3000" <= ch <= "\u30ff" or "\u4e00" <= ch <= "\u9fff"
                               or "\uff01" <= ch <= "\uff5e")
                halfwidth = sum(1 for ch in text if "\uff61" <= ch <= "\uff9f")
                latin = sum(1 for ch in text if ch.isascii() and ch.isalpha())
                if (japanese >= 2 and latin < 2 * japanese and not halfwidth
                        and all(ch.isprintable() or ch in "\n\t\u3000" for ch in text)):
                    out.append((a, len(raw) + 1, text, raw))
            except UnicodeDecodeError:
                pass
        a = base + j + 1
    return out


def elf_segments(data: bytes):
    phoff = struct.unpack_from("<I", data, 28)[0]
    count = struct.unpack_from("<H", data, 44)[0]
    return [struct.unpack_from("<8I", data, phoff + 32 * i) for i in range(count)]


def original_bytes(source: str, addr: int, size: int) -> bytes:
    if source == "elf":
        data = ELF.read_bytes()
        for kind, off, va, _pa, fs, _ms, _fl, _al in elf_segments(data):
            if kind == 1 and va <= addr and addr + size <= va + fs:
                return data[off + addr - va:off + addr - va + size]
        raise ValueError(f"{addr:#x} not in the executable")
    image = (OVERLAYS / f"{source}.bin").read_bytes()
    return image[addr - 0xA51600:addr - 0xA51600 + size]


def map_name_spaces():
    """(start, end) of each original string space the MAP test's English names reuse."""
    spaces = []
    for line in MAP_NAMES.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        f = line.split("\t")
        if int(f[5]):
            spaces.append((int(f[4], 16), int(f[4], 16) + int(f[5])))
    return spaces


def scan() -> None:
    rows = []
    data = ELF.read_bytes()
    taken = map_name_spaces()
    for lo, hi in ELF_AREAS:
        for kind, off, va, _pa, fs, _ms, _fl, _al in elf_segments(data):
            if kind == 1 and va <= lo and hi <= va + fs:
                rows += [("elf",) + r for r in strings_in(data[off:off + fs], va, lo, hi)
                         if not any(a < r[0] + r[1] and r[0] < b for a, b in taken)]
    for addr in ELF_EXTRA:
        for kind, off, va, _pa, fs, _ms, _fl, _al in elf_segments(data):
            if kind == 1 and va <= addr < va + fs:
                i = addr - va + off
                end = data.index(b"\0", i)
                raw = data[i:end]
                rows.append(("elf", addr, len(raw) + 1, raw.decode("cp932"), raw))
    manifest = {o["stem"]: o for o in json.loads((OVERLAYS / "manifest.json").read_text())}
    for stem in OVERLAY_STEMS:
        o = manifest[stem]
        image = (OVERLAYS / f"{stem}.bin").read_bytes()
        lo = o["load"] + 0x40 + o["text"]
        rows += [(stem,) + r for r in strings_in(image, o["load"], lo, lo + o["data"])]
    SCAN.parent.mkdir(parents=True, exist_ok=True)
    with SCAN.open("w", encoding="utf-8") as f:
        f.write("# source\taddress\tsize\tfnv1a\tjapanese\n")
        for source, addr, size, text, raw in rows:
            digest = fnv1a(raw + bytes(1))
            f.write(f"{source}\t{addr:06x}\t{size}\t{digest:08x}\t{text!r}\n")
    counts = {}
    for r in rows:
        counts[r[0]] = counts.get(r[0], 0) + 1
    print(f"{len(rows)} strings -> {SCAN.relative_to(ROOT)}: {counts}")


def merge() -> None:
    import ast
    import re
    scanned = {}
    for line in SCAN.read_text(encoding="utf-8").splitlines():
        if line.startswith("#"):
            continue
        source, addr, size, digest, japanese = line.split("\t")
        scanned[(source, int(addr, 16))] = (int(size), digest, ast.literal_eval(japanese))
    english = {}
    for path in sorted(SCAN.parent.glob("en-*.py")):
        scope = {}
        exec(compile(path.read_text(encoding="utf-8"), str(path), "exec"), scope)
        english.update(scope["EN"])
    spec = re.compile(r"%[-+ #0]*[0-9]*(?:\.[0-9]+)?[a-zA-Z]")
    problems, rows = [], []
    for key, text in sorted(english.items(), key=lambda kv: (OVERLAY_STEMS.index(kv[0][0]) + 1 if kv[0][0] != "elf" else 0, kv[0][1])):
        if key not in scanned:
            problems.append(f"{key[0]} {key[1]:#x}: not in the scan")
            continue
        size, digest, japanese = scanned[key]
        if not text.isascii():
            problems.append(f"{key[0]} {key[1]:#x}: not ASCII: {text!r}")
        if len(text) + 1 > size:
            problems.append(f"{key[0]} {key[1]:#x}: {text!r} is {len(text) + 1} bytes, the original has {size}")
        if spec.findall(text) != spec.findall(japanese):
            problems.append(f"{key[0]} {key[1]:#x}: specifiers {spec.findall(text)} != {spec.findall(japanese)}")
        rows.append(f"{key[0]}\t{key[1]:06x}\t{size}\t{digest}\t{text.encode('unicode_escape').decode('ascii')}")
    if problems:
        print("\n".join(problems), file=sys.stderr)
        sys.exit(1)
    header = ("# Debug room labels and help in English (DEVLOG \"Debug room: English labels\").\n"
              "# source (elf or overlay stem), address, bytes with terminator, FNV-1a of the original bytes, English\n"
              "# (\\n escapes). Made by tools/debugroom_strings.py merge; runtime table: tools/debugroom_strings.py.\n")
    TSV.write_text(header + "\n".join(rows) + "\n", encoding="utf-8")
    print(f"wrote {TSV.relative_to(ROOT)} ({len(rows)} strings)")


def read_rows(path=TSV):
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        source, addr, size, digest, english = line.split("\t")
        rows.append({"source": source, "addr": int(addr, 16), "size": int(size),
                     "hash": int(digest, 16), "english": english.encode("ascii").decode("unicode_escape")})
    return rows


def c_string(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t") + '"'


def render(rows) -> str:
    lines = ["// Generated by tools/debugroom_strings.py from runtime/debugroom-strings.tsv; do not edit.",
             "// source overlay id (0 = executable), address, size with terminator, FNV-1a of the original, English."]
    for r in rows:
        english = r["english"].encode("ascii")
        if len(english) + 1 > r["size"]:
            raise ValueError(f"{r['source']} {r['addr']:#x}: {r['english']!r} needs {len(english) + 1} bytes, has {r['size']}")
        ident = 0 if r["source"] == "elf" else OVERLAY_IDS[r["source"]]
        lines.append(f"{{0x{ident:02X}u, 0x{r['addr']:06X}u, {r['size']}u, 0x{r['hash']:08X}u, {c_string(r['english'])}}},")
    return "\n".join(lines) + "\n"


def main() -> None:
    if sys.argv[1:] == ["scan"]:
        scan()
        return
    if sys.argv[1:] == ["merge"]:
        merge()
        return
    text = render(read_rows())
    if sys.argv[1:] == ["--check"]:
        if not INC.exists() or INC.read_text(encoding="utf-8") != text:
            print(f"{INC.relative_to(ROOT)} is out of date: run tools/debugroom_strings.py", file=sys.stderr)
            sys.exit(1)
        return
    INC.write_text(text, encoding="utf-8")
    print(f"wrote {INC.relative_to(ROOT)} ({len(read_rows())} strings)")


if __name__ == "__main__":
    main()
