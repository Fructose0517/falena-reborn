"""List data words that look like pointers to untranslated guest code.

This is static triage for RecoverIndirectTargets.java, not proof that a target
is code. Each candidate is reported with the evidence behind it; review the
disassembly before recovering anything.
"""

import argparse
import bisect
import csv
import struct
import sys
from pathlib import Path

JR_RA = 0x03E00008


class Elf:
    def __init__(self, data: bytes):
        if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
            raise ValueError("Expected a little-endian ELF32 file")
        phoff = struct.unpack_from("<I", data, 0x1C)[0]
        count = struct.unpack_from("<H", data, 0x2C)[0]
        self.segments = []
        for index in range(count):
            kind, offset, vaddr, _, filesz, _, flags, _ = struct.unpack_from(
                "<8I", data, phoff + index * 32)
            if kind == 1:
                self.segments.append((offset, vaddr, filesz, flags))
        self.data = data

    def word(self, address: int) -> int | None:
        for offset, vaddr, size, _ in self.segments:
            if vaddr <= address and address + 4 <= vaddr + size:
                return struct.unpack_from("<I", self.data, offset + address - vaddr)[0]
        return None

    def words(self):
        for offset, vaddr, size, _ in self.segments:
            for delta in range(0, size - 3, 4):
                yield vaddr + delta, struct.unpack_from("<I", self.data, offset + delta)[0]


def load_ranges(path: Path) -> list[tuple[int, int]]:
    with path.open(newline="", encoding="utf-8-sig") as stream:
        return sorted((int(row["Start"], 0), int(row["End"], 0))
                      for row in csv.DictReader(stream) if row.get("Start"))


def follows_epilogue(elf: Elf, target: int) -> str | None:
    """Return why target plausibly starts a function, or None."""
    if elf.word(target - 8) == JR_RA:
        return "after-jr-ra"
    address = target - 4
    for _ in range(4):  # alignment padding between functions
        if elf.word(address) != 0:
            break
        address -= 4
    else:
        return None
    if address < target - 4 and elf.word(address - 4) == JR_RA:
        return "after-jr-ra-padding"
    return None


def scan(elf: Elf, ranges: list[tuple[int, int]]) -> list[dict]:
    starts = [start for start, _ in ranges]
    starts_set = set(starts)
    low, high = ranges[0][0], max(end for _, end in ranges)

    def covered(address: int) -> bool:
        index = bisect.bisect_right(starts, address) - 1
        return index >= 0 and ranges[index][0] <= address < ranges[index][1]

    candidates = {}
    for location, value in elf.words():
        if not (low <= value < high) or value % 4 or covered(value):
            continue
        boundary = follows_epilogue(elf, value)
        if not boundary:
            continue
        # Table context: nearby words (stride 4 or 8) that are known function starts.
        neighbours = sum(
            1 for delta in (-16, -8, -4, 4, 8, 16)
            if elf.word(location + delta) in starts_set)
        entry = candidates.setdefault(value, {
            "target": value, "boundary": boundary, "references": [], "table_neighbours": 0,
            "starts_with_nop": elf.word(value) == 0})
        entry["references"].append(location)
        entry["table_neighbours"] = max(entry["table_neighbours"], neighbours)
    return sorted(candidates.values(), key=lambda item: item["target"])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("ranges", type=Path, help="ExportInstructionRanges.java CSV")
    parser.add_argument("--min-neighbours", type=int, default=0,
                        help="Only list pointers with at least this many known-function neighbours")
    args = parser.parse_args()
    elf = Elf(args.elf.read_bytes())
    rows = [row for row in scan(elf, load_ranges(args.ranges))
            if row["table_neighbours"] >= args.min_neighbours]
    writer = csv.writer(sys.stdout)
    writer.writerow(["target", "boundary", "table_neighbours", "starts_with_nop", "references"])
    for row in rows:
        writer.writerow([f"0x{row['target']:08X}", row["boundary"], row["table_neighbours"],
                         int(row["starts_with_nop"]),
                         " ".join(f"0x{ref:08X}" for ref in row["references"])])


if __name__ == "__main__":
    main()
