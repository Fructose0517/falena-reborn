"""List likely code entry points of one overlay for RecoverIndirectTargets.java.

Sources: hi/lo constant pairs (lui + addiu/ori on the same register within 8
instructions) in the main program and in the overlay's own text, and aligned
words in the overlay's data section, that point into the overlay's text. Only
addresses outside the given Ghidra range export are printed, so already
disassembled code (and resolved jump-table cases) is left alone.

    python tools/overlay_seeds.py private/game/SLUS_212.91 private/overlays/batle.bin \
        private/overlays/ranges/batle.csv
"""
import csv
import struct
import sys

LOAD = 0x00A51600


def hilo_targets(words, lo_addr, hi_addr):
    found = set()
    for i, w in enumerate(words):
        if w >> 26 != 0x0F:  # lui
            continue
        rt = (w >> 16) & 31
        hi = (w & 0xFFFF) << 16
        for w2 in words[i + 1:i + 9]:
            op = w2 >> 26
            if op in (0x09, 0x0D) and (w2 >> 21) & 31 == rt:
                imm = w2 & 0xFFFF
                value = (hi + (imm - 0x10000 if op == 0x09 and imm & 0x8000 else imm)) & 0xFFFFFFFF
                if lo_addr <= value < hi_addr and value % 4 == 0:
                    found.add(value)
                break
            # rt overwritten: immediate ALU ops and loads write rt, R-type writes rd.
            # (A j/jal/branch word only looks like it: 0x225948 "j" before the
            # addiu that builds 0x2258E0, battle-fixed-555.)
            writes_rt = op in range(0x08, 0x10) or op in range(0x18, 0x1A) or op in range(0x20, 0x28) \
                or op in (0x1A, 0x1B, 0x1E, 0x37, 0x31, 0x35)
            if (writes_rt and (w2 >> 16) & 31 == rt) or (op == 0 and (w2 >> 11) & 31 == rt):
                break
    return found


def main():
    elf, image_path, ranges_path = sys.argv[1:4]
    image = open(image_path, "rb").read()
    text = struct.unpack_from("<I", image, 0x0C)[0]
    data = struct.unpack_from("<I", image, 0x10)[0]
    ts, te = LOAD + 0x40, LOAD + 0x40 + text
    raw = open(elf, "rb").read()
    phoff, = struct.unpack_from("<I", raw, 0x1C)
    _, off, vaddr, _, filesz = struct.unpack_from("<IIIII", raw, phoff)
    main_words = struct.unpack_from(f"<{filesz // 4}I", raw, off)
    ovl_words = struct.unpack_from(f"<{text // 4}I", image, 0x40)
    seeds = hilo_targets(main_words, ts, te) | hilo_targets(ovl_words, ts, te)
    for o in range(0x40 + text, 0x40 + text + data, 4):
        w, = struct.unpack_from("<I", image, o)
        if ts <= w < te and w % 4 == 0:
            seeds.add(w)
    covered, starts = set(), set()
    for row in csv.DictReader(open(ranges_path)):
        starts.add(int(row["Start"], 16))
        covered.update(range(int(row["Start"], 16), int(row["End"], 16), 4))

    def word(address):
        return struct.unpack_from("<I", image, address - LOAD)[0]

    def boundary(target):
        # A pointer into a range that is not its start: keep it when it begins a
        # stack frame right after jr $ra + delay slot, or after nop padding that
        # follows jr $ra or the start of text. Ghidra merged batle's 0xA51680 with
        # the 0x40 bytes of nops before it, and the game calls it through a pointer
        # (battle-fixed-554).
        if word(target) >> 16 != 0x27BD or not word(target) & 0x8000:
            return False
        if word(target - 8) == 0x03E00008:
            return True
        address = target - 4
        while address >= ts and word(address) == 0:
            address -= 4
        return address < target - 4 and (address < ts or word(address - 4) == 0x03E00008)

    inner = {a for a in seeds & covered if a not in starts and boundary(a)}
    print(f"{len(seeds - covered)} outside ranges, {len(inner)} inside ranges at function boundaries",
          file=sys.stderr)
    print(" ".join(f"0x{a:08X}" for a in sorted((seeds - covered) | inner)))


if __name__ == "__main__":
    main()
