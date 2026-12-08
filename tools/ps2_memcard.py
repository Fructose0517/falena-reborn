"""Read PCSX2 / PS2 memory card images (.ps2) and copy saves into the game's mc0 folder.

The runtime keeps the memory card as a host folder, mc0/<save directory>/<files> (DEVLOG
"Memory card saves"). A PCSX2 card is the raw 8 MiB card with its ECC: 528-byte pages (512 data +
16 spare), clusters of `pages_per_cluster` pages, a FAT reached through two levels of indirection
(superblock ifc_list -> indirect clusters -> FAT clusters), and 512-byte directory entries.

    python tools/ps2_memcard.py list Mcd001.ps2
    python tools/ps2_memcard.py import Mcd001.ps2 private/game/mc0 [--all] [--overwrite]

`import` copies Suikoden V saves (directories starting with BASLUS-21291 or BESLES-54087) by default, `--all`
every save; an existing save directory is left alone unless `--overwrite` (then it is moved to
<name>.before-import-<time> first). File times come from the card's modification times, which the
PS2 keeps in Japan time (UTC+9).
"""
import argparse
import datetime
import os
import shutil
import struct
import sys
from pathlib import Path

MAGIC = b"Sony PS2 Memory Card Format "
# Save directories of the US and the European disc; the game lists only its own region's saves.
GAME_PREFIXES = ("BASLUS-21291", "BESLES-54087")
DF_EXISTS = 0x8000
DF_DIRECTORY = 0x0020
DF_FILE = 0x0010
FAT_END = 0xFFFFFFFF
JST = datetime.timezone(datetime.timedelta(hours=9))


class CardError(ValueError):
    pass


class Entry:
    def __init__(self, raw: bytes):
        (self.mode, _, self.length) = struct.unpack_from("<HHI", raw, 0)
        self.created = raw[8:16]
        (self.cluster, self.dir_entry) = struct.unpack_from("<II", raw, 16)
        self.modified = raw[24:32]
        self.name = raw[64:96].split(b"\0", 1)[0].decode("ascii", "replace")

    @property
    def exists(self) -> bool:
        return bool(self.mode & DF_EXISTS)

    @property
    def is_dir(self) -> bool:
        return bool(self.mode & DF_DIRECTORY)

    def time(self) -> datetime.datetime | None:
        # sceMcStDateTime: unused, sec, min, hour, day, month, year (u16), Japan time.
        _, sec, minute, hour, day, month, year = struct.unpack("<BBBBBBH", self.modified)
        try:
            return datetime.datetime(year, month, day, hour, minute, sec, tzinfo=JST)
        except ValueError:
            return None


class Card:
    def __init__(self, data: bytes):
        if not data.startswith(MAGIC):
            raise CardError("not a formatted PS2 memory card (no superblock)")
        self.data = data
        (self.page_len, self.pages_per_cluster, self.pages_per_block) = struct.unpack_from("<HHH", data, 0x28)
        (self.clusters, self.alloc_offset, self.alloc_end, self.root_cluster) = struct.unpack_from("<IIII", data, 0x30)
        self.ifc_list = struct.unpack_from("<32I", data, 0x50)
        if self.page_len != 512 or self.pages_per_cluster not in (1, 2, 4, 8):
            raise CardError(f"unsupported card geometry (page {self.page_len}, {self.pages_per_cluster} pages per cluster)")
        # 528-byte pages when the image carries ECC (PCSX2's 8,650,752-byte cards), 512 otherwise.
        pages = self.clusters * self.pages_per_cluster
        if len(data) >= pages * 528:
            self.raw_page = 528
        elif len(data) >= pages * 512:
            self.raw_page = 512
        else:
            raise CardError("card image is shorter than its superblock says")
        self.cluster_size = self.page_len * self.pages_per_cluster

    def cluster(self, absolute: int) -> bytes:
        out = bytearray()
        for page in range(absolute * self.pages_per_cluster, (absolute + 1) * self.pages_per_cluster):
            start = page * self.raw_page
            out += self.data[start:start + self.page_len]
        return bytes(out)

    def fat(self, relative: int) -> int:
        per = self.cluster_size // 4
        fat_index, entry = divmod(relative, per)
        indirect_index, fat_slot = divmod(fat_index, per)
        indirect = self.cluster(self.ifc_list[indirect_index])
        fat_cluster = struct.unpack_from("<I", indirect, fat_slot * 4)[0]
        return struct.unpack_from("<I", self.cluster(fat_cluster), entry * 4)[0]

    def chain(self, first: int) -> list[int]:
        clusters, current, seen = [], first, set()
        while current != FAT_END and len(clusters) < self.clusters:
            if current in seen:
                raise CardError("cluster chain loops")
            seen.add(current)
            clusters.append(current)
            value = self.fat(current)
            if value == FAT_END:
                break
            if not value & 0x80000000:
                raise CardError(f"cluster {current} points at a free cluster")
            current = value & 0x7FFFFFFF
        return clusters

    def read(self, first: int, length: int) -> bytes:
        data = b"".join(self.cluster(self.alloc_offset + c) for c in self.chain(first))
        if len(data) < length:
            raise CardError("file is longer than its clusters")
        return data[:length]

    def entries(self, first: int, count: int) -> list[Entry]:
        raw = self.read(first, count * 512)
        return [Entry(raw[i * 512:(i + 1) * 512]) for i in range(count)]

    def root(self) -> list[Entry]:
        dot = self.entries(self.root_cluster, 1)[0]
        return self.entries(self.root_cluster, dot.length)

    def saves(self) -> list[tuple[Entry, list[Entry]]]:
        out = []
        for entry in self.root():
            if entry.exists and entry.is_dir and entry.name not in (".", ".."):
                files = [f for f in self.entries(entry.cluster, entry.length)
                         if f.exists and not f.is_dir and f.name not in (".", "..")]
                out.append((entry, files))
        return out


def load(path: Path) -> Card:
    return Card(path.read_bytes())


def list_card(path: Path) -> None:
    card = load(path)
    for directory, files in card.saves():
        when = directory.time()
        print(f"{directory.name}  ({len(files)} files, modified {when:%Y-%m-%d %H:%M} JST)" if when
              else f"{directory.name}  ({len(files)} files)")
        for f in files:
            print(f"    {f.name:<32} {f.length:>8} bytes")


def import_card(path: Path, mc0: Path, everything: bool = False, overwrite: bool = False) -> list[str]:
    """Copies the card's saves into mc0; returns the save directories written."""
    card = load(path)
    written = []
    mc0.mkdir(parents=True, exist_ok=True)
    for directory, files in card.saves():
        if not everything and not directory.name.startswith(GAME_PREFIXES):
            continue
        if any(c in directory.name for c in '<>:"/\\|?*') or directory.name in ("", ".", ".."):
            print(f"skipped {directory.name!r}: not a usable folder name", file=sys.stderr)
            continue
        target = mc0 / directory.name
        if target.exists():
            if not overwrite:
                print(f"kept {directory.name}: already in {mc0}", file=sys.stderr)
                continue
            stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
            target.rename(mc0.parent / f"{mc0.name}.{directory.name}.before-import-{stamp}")
        staging = mc0 / f".{directory.name}.importing"
        if staging.exists():
            shutil.rmtree(staging)
        staging.mkdir()
        for f in files:
            if any(c in f.name for c in '<>:"/\\|?*'):
                raise CardError(f"{directory.name}/{f.name}: not a usable file name")
            out = staging / f.name
            out.write_bytes(card.read(f.cluster, f.length))
            if when := f.time():
                os.utime(out, (when.timestamp(), when.timestamp()))
        staging.rename(target)
        written.append(directory.name)
    return written


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    listing = commands.add_parser("list")
    listing.add_argument("card", type=Path)
    importing = commands.add_parser("import")
    importing.add_argument("card", type=Path)
    importing.add_argument("mc0", type=Path)
    importing.add_argument("--all", action="store_true", help="every save, not only Suikoden V's")
    importing.add_argument("--overwrite", action="store_true", help="replace saves already in mc0 (old ones kept aside)")
    args = parser.parse_args()
    try:
        if args.command == "list":
            list_card(args.card)
        else:
            written = import_card(args.card, args.mc0, args.all, args.overwrite)
            print(f"imported {len(written)} save(s): {', '.join(written) or 'none'}")
    except (CardError, OSError) as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
