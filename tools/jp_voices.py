"""Build a Japanese voice archive for the US or European game from the player's own Japanese disc.

usage: jp_voices.py build --jp-iso JP.iso [--us DATA.PAK|US.iso|EU.iso] [--out FILE]
       jp_voices.py status [--out FILE]

The voices of both releases are in COMMON/GEN5_ADX.AFS inside DATA.PAK (a CRI CVM: an ISO 9660
volume behind a 0x1800-byte header). The game reads the archive's table of contents from the disc
and then reads clips by index, so a rebuilt archive with the US entry order and Japanese clip data
can stand in for the US one: the runtime (`runtime/suikoden5_voices.cpp`) serves its sectors in
place of the US archive's when SUIKODEN_VOICES=ja. Entries are paired by name (the two name tables
cut names at different lengths); entries without a Japanese counterpart keep the US clip.

The European disc (SLES-54087) has the same archive and movies, byte for byte, a few sectors further
on (tools/discs.py voices_shift / movies_shift). The English side can be either disc; the output keeps
its disc positions as US sectors, so one build serves a US and a European install alike (the runtime
adds the shift; DEVLOG "Japanese voices on the European disc").

The movies' voices (MOVIE/*.PSS PCM tracks) are swapped too: see "Movies" below.

Nothing from either disc leaves the player's PC: the output goes to
%LOCALAPPDATA%\\Falena-Reborn\\voices\\ja\\GEN5_ADX.AFS with a small JSON description beside it
(DEVLOG "Japanese voices").
"""
from __future__ import annotations

import argparse
import collections
import io
import json
import os
import struct
import sys
from pathlib import Path

import pycdlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import discs  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SECTOR = 2048
CVM_HEADER = 0x1800
AFS_PATH = "/COMMON/GEN5_ADX.AFS;1"
FORMAT = 1
KNOWN = ("SLUS_212.91", "SLES_540.87", "SLPM_662.86")


class Window(io.RawIOBase):
    """A read-only view of part of a file (the ISO volume inside DATA.PAK)."""

    def __init__(self, f, base: int, size: int):
        self.f, self.base, self.size, self.pos = f, base, size, 0

    def readable(self):
        return True

    def seekable(self):
        return True

    def seek(self, offset, whence=0):
        self.pos = offset if whence == 0 else (self.pos + offset if whence == 1 else self.size + offset)
        return self.pos

    def tell(self):
        return self.pos

    def readinto(self, b):
        self.f.seek(self.base + self.pos)
        data = self.f.read(min(len(b), max(0, self.size - self.pos)))
        b[:len(data)] = data
        self.pos += len(data)
        return len(data)


class Afs:
    """GEN5_ADX.AFS of one disc: where it is and its entries."""

    def __init__(self, path: Path):
        self.f = open(path, "rb")
        self.disc: discs.Disc | None = None  # the US or European disc (None: the Japanese one)
        pak_offset, pak_size, self.pak_lbn = self._find_pak(path)
        cvm = pycdlib.PyCdlib()
        cvm.open_fp(Window(self.f, pak_offset + CVM_HEADER, pak_size - CVM_HEADER))
        record = cvm.get_record(iso_path=AFS_PATH)
        self.inner_lbn, self.size = record.extent_location(), record.data_length
        self.start = pak_offset + CVM_HEADER + self.inner_lbn * SECTOR
        self.f.seek(self.start)
        head = self.f.read(8)
        if head[:4] != b"AFS\0":
            raise SystemExit(f"{path}: GEN5_ADX.AFS is not an AFS archive")
        count = struct.unpack_from("<I", head, 4)[0]
        table = self.f.read(8 * count + 8)
        self.entries = [struct.unpack_from("<II", table, 8 * i) for i in range(count)]
        self.names_offset, self.names_size = struct.unpack_from("<II", table, 8 * count)
        self.f.seek(self.start + self.names_offset)
        self.name_table = self.f.read(self.names_size)
        self.names = [self.name_table[i * 0x30:i * 0x30 + 32].split(b"\0")[0].decode("latin1") for i in range(count)]

    def _find_pak(self, path: Path) -> tuple[int, int, int]:
        self.f.seek(0)
        if self.f.read(4) == b"CVMH":  # DATA.PAK extracted from the disc
            manifest = path.parent / "disc-manifest.json"
            if manifest.is_file():
                self.disc = discs.read_manifest(manifest)[0]
            return 0, path.stat().st_size, -1
        iso = pycdlib.PyCdlib()
        iso.open_fp(self.f)
        cnf = io.BytesIO()
        iso.get_file_from_iso_fp(cnf, iso_path="/SYSTEM.CNF;1")
        serial = next((s for s in KNOWN if s in cnf.getvalue().decode("latin1")), None)
        if serial is None:
            raise SystemExit(f"{path} is not Suikoden V (US SLUS-21291, European SLES-54087 or Japanese SLPM-66286).")
        self.serial = serial
        self.disc = next((d for d in discs.DISCS if d.boot == serial), None)
        record = iso.get_record(iso_path="/DATA.PAK;1")
        return record.extent_location() * SECTOR, record.data_length, record.extent_location()

    def clip(self, index: int) -> bytes:
        offset, size = self.entries[index]
        self.f.seek(self.start + offset)
        return self.f.read(size)


def stem(name: str) -> str:
    return name.split(".", 1)[0].lower()


def pair(us: list[str], jp: list[str]) -> list[int | None]:
    """For each US entry, the index of its Japanese counterpart (or None)."""
    by_stem = collections.defaultdict(list)
    for j, name in enumerate(jp):
        by_stem[stem(name)].append(j)
    stems = list(by_stem)
    used_by_stem = collections.Counter()
    result: list[int | None] = []
    for name in us:
        s = stem(name)
        candidates = s if s in by_stem else None
        if candidates is None:
            # One table cut the name before its extension: a unique prefix match.
            longer = [t for t in stems if t.startswith(s) or s.startswith(t)]
            candidates = longer[0] if len(longer) == 1 else None
        if candidates is None:
            result.append(None)
            continue
        # Repeated names: the k-th US occurrence takes the k-th Japanese one.
        k = used_by_stem[candidates]
        used_by_stem[candidates] += 1
        options = by_stem[candidates]
        result.append(options[k] if k < len(options) else None)
    return result


def default_out() -> Path:
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        raise SystemExit("LOCALAPPDATA is not set; give --out")
    return Path(local) / "Falena-Reborn" / "voices" / "ja" / "GEN5_ADX.AFS"


def build(jp_path: Path, us_path: Path, out: Path, us_pak_lbn: int | None) -> None:
    us, jp = Afs(us_path), Afs(jp_path)
    if getattr(jp, "serial", None) != "SLPM_662.86":
        raise SystemExit(f"{jp_path} is not the Japanese disc (SLPM-66286).")
    if us.disc is None:
        raise SystemExit(f"{us_path} is not the US or European disc.")
    if us.pak_lbn < 0:
        if us_pak_lbn is None:
            manifest = json.loads((us_path.parent / "disc-manifest.json").read_text())
            us_pak_lbn = next(f["lba"] for f in manifest["files"] if f["path"] == "DATA.PAK")
        us.pak_lbn = us_pak_lbn
    links = pair(us.names, jp.names)
    count = len(us.entries)
    first = us.entries[0][0]
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".part")
    table = bytearray(first)
    table[0:8] = b"AFS\0" + struct.pack("<I", count)
    names = bytearray(us.name_table)
    offset = first
    from_jp = 0
    with open(tmp, "wb") as f:
        f.write(b"\0" * first)
        for i in range(count):
            j = links[i]
            data = jp.clip(j) if j is not None else us.clip(i)
            from_jp += j is not None
            struct.pack_into("<II", table, 8 + 8 * i, offset, len(data))
            f.write(data)
            pad = -len(data) % SECTOR
            f.write(b"\0" * pad)
            offset += len(data) + pad
            if i % 200 == 0 or i == count - 1:
                print(f"[{i + 1}/{count}] Building the Japanese voice archive", flush=True)
        struct.pack_into("<II", table, 8 + 8 * count, offset, len(names))
        f.write(names)
        end = offset + len(names)
        if end > us.size:
            f.close()
            tmp.unlink()
            raise SystemExit(f"The Japanese archive ({end} bytes) does not fit in the US one ({us.size} bytes).")
        f.write(b"\0" * (us.size - end))
        f.seek(0)
        f.write(table)
    os.replace(tmp, out)
    # Kept as a US sector whichever disc was read (the European archive lies voices_shift further on).
    first_lbn = us.pak_lbn + CVM_HEADER // SECTOR + us.inner_lbn - us.disc.voices_shift
    new_entries = [struct.unpack_from("<II", table, 8 + 8 * i) for i in range(count)]
    info = {
        "format": FORMAT,
        "disc_lbn": first_lbn,
        "sectors": (us.size + SECTOR - 1) // SECTOR,
        "size": us.size,
        "entries": count,
        "japanese_entries": from_jp,
        # ADXF keeps one 16-bit sector count per entry in EE RAM; a save state made with the other
        # language gets its table swapped on load (disc-voices.h).
        "first_sector": first // SECTOR,
        "us_sectors": [(size + SECTOR - 1) // SECTOR for _, size in us.entries],
        "ja_sectors": [(size + SECTOR - 1) // SECTOR for _, size in new_entries],
    }
    out.with_suffix(".json").write_text(json.dumps(info) + "\n", encoding="utf-8")
    print(f"Japanese voices: {from_jp} of {count} entries from the Japanese disc, {out}", flush=True)


# --- Movies --------------------------------------------------------------------------------------
# MOVIE/*.PSS are MPEG program streams with 48 kHz stereo PCM audio (SShd/SSbd headers, 512-byte
# channel interleave) in private stream 1 packets (sub-stream 0xFF, a 4-byte "ff a0 00 00" header).
# The Japanese movies show the same pictures (only the title logo of MOV1_01 differs), so the US
# file is kept and only its audio payload bytes are replaced while the game streams it: NAME.pcm is
# the Japanese track cut or padded to the US track's length, NAME.map lists the US file's audio
# payloads (u32 file offset, u32 length, u32 offset in NAME.pcm), and movies.txt gives each movie's
# disc sectors (disc-voices.h).

def audio_payloads(data: bytes) -> list[tuple[int, int]]:
    """(offset, length) of each PCM payload in a PSS file (after the 4-byte sub-stream header)."""
    out, i, n = [], 0, len(data)
    while i + 4 <= n:
        if data[i:i + 3] != b"\0\0\1":
            i += 1
            continue
        sid = data[i + 3]
        if sid == 0xBA:  # pack header (MPEG-2)
            i += 14 + (data[i + 13] & 7)
            continue
        if sid == 0xB9:
            i += 4
            continue
        length = struct.unpack_from(">H", data, i + 4)[0]
        body = i + 6
        if sid == 0xBD:
            payload = body + 3 + data[body + 2]
            if data[payload:payload + 4] == b"\xff\xa0\0\0":
                out.append((payload + 4, body + length - payload - 4))
        i = body + length
    return out


def movie_track(data: bytes, payloads: list[tuple[int, int]]) -> bytes:
    return b"".join(data[o:o + n] for o, n in payloads)


class Disc:
    """Files of a disc image, or of the extracted US disc (private/game with disc-manifest.json)."""

    def __init__(self, path: Path):
        self.path = path
        self.disc: discs.Disc | None = None  # the US or European disc (None: the Japanese one)
        if path.is_dir():
            self.disc, manifest = discs.read_manifest(path / "disc-manifest.json")
            self.lba = {f["path"].upper(): f["lba"] for f in manifest["files"]}
            self.iso = None
        else:
            self.iso = pycdlib.PyCdlib()
            self.iso.open(str(path))
            try:
                self.disc = discs.boot_entry(discs.read_cnf(self.iso))[0]
            except ValueError:
                pass
            self.lba = {}
            for d, _, names in self.iso.walk(iso_path="/MOVIE"):
                for name in names:
                    rec = self.iso.get_record(iso_path=f"/MOVIE/{name}")
                    self.lba["MOVIE/" + name.split(";")[0].upper()] = rec.extent_location()

    def movies(self) -> list[str]:
        return sorted(p for p in self.lba if p.startswith("MOVIE/") and p.endswith(".PSS"))

    def read(self, name: str) -> bytes:
        if self.iso is None:
            return (self.path / name).read_bytes()
        out = io.BytesIO()
        self.iso.get_file_from_iso_fp(out, iso_path=f"/{name};1")
        return out.getvalue()


def build_movies(jp_path: Path, us_dir: Path, out_dir: Path) -> int:
    us, jp = Disc(us_dir), Disc(jp_path)
    if us.disc is None:
        raise SystemExit(f"{us_dir} is not the US or European disc.")
    out_dir.mkdir(parents=True, exist_ok=True)
    lines, names = [], [n for n in us.movies() if n in jp.lba]
    for k, name in enumerate(names, 1):
        print(f"[{k}/{len(names)}] Japanese movie voices: {name}", flush=True)
        us_data, jp_data = us.read(name), jp.read(name)
        us_payloads, jp_payloads = audio_payloads(us_data), audio_payloads(jp_data)
        us_track, jp_track = movie_track(us_data, us_payloads), movie_track(jp_data, jp_payloads)
        if not us_track or us_track == jp_track or us_track[:24] != jp_track[:24]:
            continue  # no audio, the same audio, or another format
        if abs(len(jp_track) - len(us_track)) > 48000 * 4:  # more than a second apart: not the same cut
            print(f"  {name}: the Japanese track is {len(jp_track) - len(us_track)} bytes longer; skipped", flush=True)
            continue
        # The US headers (SShd, SSbd with the US length), then the Japanese samples, trimmed or padded
        # with silence to the US length.
        track = us_track[:40] + jp_track[40:len(us_track)]
        track += b"\0" * (len(us_track) - len(track))
        stem = Path(name).stem
        (out_dir / f"{stem}.pcm").write_bytes(track)
        table, at = bytearray(), 0
        for offset, length in us_payloads:
            table += struct.pack("<III", offset, length, at)
            at += length
        (out_dir / f"{stem}.map").write_bytes(table)
        # A US sector whichever disc was read (the European movies lie movies_shift further on).
        lines.append(f"{stem} {us.lba[name] - us.disc.movies_shift} {(len(us_data) + SECTOR - 1) // SECTOR}")
    (out_dir / "movies.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Japanese movie voices: {len(lines)} of {len(names)} movies", flush=True)
    return len(lines)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build")
    b.add_argument("--jp-iso", type=Path, required=True, help="the Japanese disc image (SLPM-66286)")
    b.add_argument("--us", type=Path, default=ROOT / "private" / "game" / "DATA.PAK",
                   help="the US or European disc image, or its extracted DATA.PAK (default: private/game/DATA.PAK)")
    b.add_argument("--us-pak-lbn", type=int, help="DATA.PAK's first sector on that disc (read from disc-manifest.json)")
    b.add_argument("--out", type=Path)
    b.add_argument("--no-movies", action="store_true", help="only the dialogue voices (not the movies')")
    s = sub.add_parser("status")
    s.add_argument("--out", type=Path)
    args = parser.parse_args()
    out = args.out or default_out()
    if args.command == "build":
        if not args.no_movies:
            # The extracted US or European disc (private/game) or its image.
            build_movies(args.jp_iso, args.us.parent if args.us.name.upper() == "DATA.PAK" else args.us, out.parent / "movies")
        build(args.jp_iso, args.us, out, args.us_pak_lbn)  # its .json, written last, marks a finished build
    else:
        meta = out.with_suffix(".json")
        if not meta.is_file():
            print(f"No Japanese voices in {out.parent}")
            sys.exit(1)
        print(meta.read_text())


if __name__ == "__main__":
    main()
