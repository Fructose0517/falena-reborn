"""Merge game functions that the analysis split into several translated functions.

A translated function returns to the EE dispatcher whenever control leaves its
range. When Ghidra cut one game function into several ranges, a branch between the
pieces is a dispatcher round trip instead of a jump: in the Withered Forest the main
thread went through the dispatcher about 4 million times a second inside the
allocator at 0x1B2740, which Ghidra had cut into 0x1B2740/0x1B27F0/0x1B2848
(DEVLOG "Forest speed: split functions").

Groups adjacent ranges joined by branches (conditional branches, `b`, and `j` into
a piece that nothing calls). A merged range must not swallow the start of a function
that something may call: jal/j targets and pointer words in the main ELF or any
overlay, lui/addiu pairs, and (unless --merge-framed) pieces that open a stack frame.
Branches into such a function are listed as "into-called" and left alone.

`tools/project.py recompile` applies the merge to the Ghidra export before
translating. Standalone:

    python tools/split_functions.py private/config/instruction-ranges.csv [--write OUT]
"""
import argparse
import bisect
import csv
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from discs import US, read_manifest  # noqa: E402
from overlay_seeds import hilo_targets  # noqa: E402


def branch_target(word: int, pc: int):
    """Return (target, kind) for a branch or jump, else None."""
    op = word >> 26
    offset = (((word & 0xFFFF) ^ 0x8000) - 0x8000) << 2
    if op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17):
        return pc + 4 + offset, "branch"
    if op == 1 and ((word >> 16) & 0x1F) in (0, 1, 2, 3, 0x10, 0x11, 0x12, 0x13):
        return pc + 4 + offset, "branch"
    if op == 0x11 and ((word >> 21) & 0x1F) == 8:  # BC1F/BC1T/BC1FL/BC1TL
        return pc + 4 + offset, "branch"
    if op == 2:
        return ((pc + 4) & 0xF0000000) | ((word & 0x03FFFFFF) << 2), "j"
    return None


def find_split_groups(ranges_csv: Path, elf: Path, overlay_dir: Path, merge_framed: bool = False,
                      *, overlay_slot: int | None = None):
    """Return (rows, ranges, groups, blocked_edges, edge_count); groups are lists of range indices."""
    with open(ranges_csv, newline="") as f:
        rows = list(csv.DictReader(f))
    ranges = sorted((int(r["Start"], 16), int(r["End"], 16)) for r in rows)
    if overlay_slot is not None:
        # The EU boot export keeps overlay aliases for parity with the US list.
        # Their instructions only exist in the ROMs, so do not scan boot ELF bytes
        # for their branch targets. write_merged keeps the untouched rows.
        ranges = [(start, end) for start, end in ranges if end <= overlay_slot]
    starts = [s for s, _ in ranges]
    start_set = set(starts)

    raw = elf.read_bytes()
    phoff, = struct.unpack_from("<I", raw, 0x1C)
    _, seg_off, seg_vaddr, _, seg_size = struct.unpack_from("<IIIII", raw, phoff)

    def word(address):
        return struct.unpack_from("<I", raw, seg_off + address - seg_vaddr)[0]

    def index_of(address):
        i = bisect.bisect_right(starts, address) - 1
        if i >= 0 and ranges[i][0] <= address < ranges[i][1]:
            return i
        return None

    called = set()
    for start, end in ranges:
        words = [word(pc) for pc in range(start, end, 4)]
        for k, w in enumerate(words):
            if w >> 26 == 3:
                called.add(((start + 4 * k + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2))
        called |= hilo_targets(words, ranges[0][0], ranges[-1][1]) & start_set
    for offset in range(0, seg_size - 3, 4):
        value, = struct.unpack_from("<I", raw, seg_off + offset)
        if value in start_set:
            called.add(value)
    # Overlays call into the main program too (DEVLOG "First battle runs").
    for path in sorted(overlay_dir.glob("*.bin")):
        data = path.read_bytes()
        words = [struct.unpack_from("<I", data, o)[0] for o in range(0, len(data) - 3, 4)]
        for w in words:
            if w >> 26 in (2, 3):
                called.add((w & 0x03FFFFFF) << 2)
            elif w in start_set:
                called.add(w)
        called |= hilo_targets(words, ranges[0][0], ranges[-1][1]) & start_set
    # A piece that opens a stack frame is most likely a function of its own reached
    # in a way this scan does not see (jalr through a computed address).
    if not merge_framed:
        called |= {s for s in starts if word(s) >> 16 == 0x27BD and word(s) & 0x8000}

    parent = list(range(len(ranges)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    edges = 0
    blocked_edges = []
    for i, (start, end) in enumerate(ranges):
        for pc in range(start, end, 4):
            hit = branch_target(word(pc), pc)
            if not hit:
                continue
            target, _ = hit
            j = index_of(target)
            if j is None or j == i:
                continue
            edges += 1
            a, b = sorted((i, j))
            if any(ranges[k][0] in called for k in range(a + 1, b + 1)):
                blocked_edges.append((pc, target))
                continue
            for k in range(a, b):
                parent[find(k + 1)] = find(k)

    groups = {}
    for i in range(len(ranges)):
        groups.setdefault(find(i), []).append(i)
    merged = sorted(sorted(m) for m in groups.values() if len(m) > 1)
    return rows, ranges, merged, blocked_edges, edges


def write_merged(rows, ranges, groups, out: Path) -> None:
    replace, drop = {}, set()
    for members in groups:
        replace[ranges[members[0]][0]] = ranges[members[-1]][1]
        drop.update(ranges[k][0] for k in members[1:])
    with open(out, "w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["Name", "Start", "End", "Size"])
        for r in rows:
            s, e = int(r["Start"], 16), int(r["End"], 16)
            if s in drop:
                continue
            e = replace.get(s, e)
            writer.writerow([r["Name"], f"0x{s:08X}", f"0x{e:08X}", e - s])


def merge_split_functions(ranges_csv: Path, out: Path, elf: Path, overlay_dir: Path,
                          *, overlay_slot: int | None = None) -> int:
    rows, ranges, groups, _, _ = find_split_groups(ranges_csv, elf, overlay_dir, overlay_slot=overlay_slot)
    write_merged(rows, ranges, groups, out)
    return len(groups)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("ranges", type=Path)
    parser.add_argument("--elf", type=Path, default=None)
    parser.add_argument("--overlays", type=Path, default=None)
    parser.add_argument("--write", type=Path, default=None)
    parser.add_argument("--merge-framed", action="store_true")
    args = parser.parse_args()
    private = args.ranges.resolve().parent.parent
    manifest = private / "game/disc-manifest.json"
    disc = read_manifest(manifest)[0] if args.elf is None and manifest.is_file() else US
    elf = args.elf or private / "game" / disc.boot
    overlays = args.overlays or private / "overlays"
    slot = disc.overlay_load if disc.serial != US.serial else None
    rows, ranges, groups, blocked, edges = find_split_groups(args.ranges, elf, overlays, args.merge_framed,
                                                             overlay_slot=slot)
    print(f"cross-range branches: {edges}; mergeable groups: {len(groups)}; "
          f"branches into called functions (left alone): {len(blocked)}", file=sys.stderr)
    for members in groups:
        print("merge " + " ".join(f"{ranges[k][0]:08X}" for k in members)
              + f" -> {ranges[members[0]][0]:08X}-{ranges[members[-1]][1]:08X}")
    for pc, target in blocked:
        print(f"into-called {pc:08X} -> {target:08X}")
    if args.write:
        write_merged(rows, ranges, groups, args.write)


if __name__ == "__main__":
    main()
