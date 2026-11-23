"""List main-program addresses that overlay code calls but the main translation lacks.

Overlays call into the main program with jal/j. Functions reached only from an
overlay are not seen when the main ELF is analysed alone, so they are missing from
private/config/instruction-ranges.csv (battle-fixed-553: jal 0x224570 from batle).
Prints the targets that are not the start of an exported range, for
RecoverIndirectTargets.java on the main Ghidra project.

    python tools/overlay_main_calls.py private/config/instruction-ranges.csv private/overlays/*.bin
"""
import bisect
import csv
import struct
import sys

from overlay_seeds import hilo_targets

# Also run on the main program's own lui/addiu pairs: scan_code_pointers.py only reads
# data words, and the battle called 0x2258E0, built at 0x22594C (battle-fixed-555).

JR_RA = 0x03E00008

LOAD = 0x00A51600


def main() -> None:
    starts, ranges = set(), []
    with open(sys.argv[1], newline="") as f:
        for row in csv.DictReader(f):
            s, e = int(row["Start"], 16), int(row["End"], 16)
            starts.add(s)
            ranges.append((s, e))
    ranges.sort()
    range_starts = [s for s, _ in ranges]

    def covered(target):
        i = bisect.bisect_right(range_starts, target) - 1
        return i >= 0 and ranges[i][0] <= target < ranges[i][1]

    main_raw = open(sys.argv[1].replace("config/instruction-ranges.csv", "game/SLUS_212.91"), "rb").read()
    phoff, = struct.unpack_from("<I", main_raw, 0x1C)
    _, seg_off, seg_vaddr, _, seg_size = struct.unpack_from("<IIIII", main_raw, phoff)

    def main_word(address):
        return struct.unpack_from("<I", main_raw, seg_off + address - seg_vaddr)[0]

    # The main ELF is one section (code and data). Code ends at the first gap of
    # more than 128 KiB between ranges (about 0x44xxxx); seeds beyond it are data
    # words that only look like pointers to boundaries (85 bogus functions, removed
    # again with RemoveRecoveredFunctions.java + RestorePointers.java).
    code_end = ranges[0][1]
    for start, end in ranges:
        if start - code_end > 0x20000:
            break
        code_end = max(code_end, end)

    def follows_return(target):
        address = target - 8
        while main_word(address + 4) == 0 and main_word(address) == 0:
            address -= 4
        # jr $ra or an unconditional j (tail call, 0x2258D0 before 0x2258E0).
        return main_word(address) == JR_RA or main_word(address) >> 26 == 2

    def boundary(target):
        # Pointer into a range: keep only a stack-frame start after jr $ra (+ nop padding).
        w = main_word(target)
        if w >> 16 != 0x27BD or not w & 0x8000:
            return False
        address = target - 8
        while main_word(address + 4) == 0 and main_word(address) == 0:
            address -= 4
        return main_word(address) == JR_RA or main_word(address) >> 26 == 2

    found = {}
    for path in sys.argv[2:]:
        image = open(path, "rb").read()
        # Only words inside the overlay's own disassembled ranges (data in .text is skipped).
        code = []
        with open(path.replace(".bin", ".csv").replace("/overlays/", "/overlays/ranges/"), newline="") as f:
            code = [(int(r["Start"], 16), int(r["End"], 16)) for r in csv.DictReader(f)]
        text = struct.unpack_from("<I", image, 0x0C)[0]
        for off in range(0x40, 0x40 + text, 4):
            w, = struct.unpack_from("<I", image, off)
            if w >> 26 not in (2, 3):
                continue
            pc = LOAD + off
            if not any(s <= pc < e for s, e in code):
                continue
            target = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            if 0x100000 <= target < LOAD and target not in starts:
                found.setdefault(target, set()).add(path.rsplit("/", 1)[-1])
        # Function pointers the overlay builds (lui/addiu) or stores in its data.
        words = struct.unpack_from(f"<{len(image) // 4}I", image[:len(image) // 4 * 4], 0)
        text_words = words[0x10:0x10 + text // 4]
        data_size = struct.unpack_from("<I", image, 0x10)[0]
        pointers = hilo_targets(text_words, 0x100000, LOAD)
        pointers |= {w for w in words[0x10 + text // 4:0x10 + (text + data_size) // 4] if 0x100000 <= w < LOAD and w % 4 == 0}
        for target in pointers:
            if target in starts or not (seg_vaddr <= target < code_end):
                continue
            if covered(target) and not boundary(target):
                continue
            if not covered(target) and (main_word(target) == 0 or not follows_return(target)):
                continue
            found.setdefault(target, set()).add(path.rsplit("/", 1)[-1] + "(ptr)")
    main_words = struct.unpack_from(f"<{seg_size // 4}I", main_raw, seg_off)
    main_pointers = set()
    for s, e in ranges:
        main_pointers |= hilo_targets(main_words[(s - seg_vaddr) // 4:(e - seg_vaddr) // 4 + 8], 0x100000, code_end)
    for target in main_pointers:
        if target in starts:
            continue
        if covered(target) and not boundary(target):
            continue
        if not covered(target) and (main_word(target) == 0 or not follows_return(target)):
            continue
        found.setdefault(target, set()).add("main(ptr)")
    for target in sorted(found):
        inside = any(s <= target < e for s, e in ranges)
        print(f"0x{target:08X} {'inside' if inside else 'outside'} {','.join(sorted(found[target]))}", file=sys.stderr)
    print(" ".join(f"0x{t:08X}" for t in sorted(found)))


if __name__ == "__main__":
    main()
