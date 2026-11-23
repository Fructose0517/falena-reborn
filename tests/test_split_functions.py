import csv
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from split_functions import branch_target, find_split_groups  # noqa: E402


def elf_image(vaddr: int, words: list[int]) -> bytes:
    """Minimal little-endian ELF with one PT_LOAD segment holding WORDS at VADDR."""
    body = b"".join(struct.pack("<I", w) for w in words)
    header = bytearray(0x34)
    header[:4] = b"\x7fELF"
    struct.pack_into("<I", header, 0x1C, 0x34)  # e_phoff
    phdr = struct.pack("<IIIIIIII", 1, 0x54, vaddr, vaddr, len(body), len(body), 5, 4)
    return bytes(header) + phdr + body


class SplitFunctionsTest(unittest.TestCase):
    def test_branch_decoding(self):
        # 0x1B2848: b . + 4 + (-0x17 << 2) -> 0x1B27F0
        self.assertEqual(branch_target(0x1000FFE9, 0x1B2848), (0x1B27F0, "branch"))
        # bnez $t5, . + 4 + (-0x19 << 2) at 0x1B2800 -> 0x1B27A0
        self.assertEqual(branch_target(0x15A0FFE7, 0x1B2800), (0x1B27A0, "branch"))
        self.assertEqual(branch_target(0x08040004, 0x100000), (0x100010, "j"))
        self.assertIsNone(branch_target(0x0C000004, 0x100000))  # jal is a call

    def test_merges_pieces_but_not_called_functions(self):
        base = 0x100000
        nop, jr_ra = 0, 0x03E00008
        words = [
            # 0x100000 main: jal 0x100020, then falls into piece 0x100008
            0x0C000000 | (0x100020 >> 2), nop,
            # 0x100008 piece: b 0x100000 (back into main), jr $ra
            0x1000FFFD, nop, jr_ra, nop, nop, nop,
            # 0x100020 called function (jal target): jr $ra
            jr_ra, nop,
        ]
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "game.elf").write_bytes(elf_image(base, words))
            (tmp / "overlays").mkdir()
            ranges = tmp / "ranges.csv"
            text = io.StringIO()
            writer = csv.writer(text, lineterminator="\n")
            writer.writerow(["Name", "Start", "End", "Size"])
            for s, e in ((0x100000, 0x100008), (0x100008, 0x100020), (0x100020, 0x100028)):
                writer.writerow([f"code_{s:08X}", f"0x{s:08X}", f"0x{e:08X}", e - s])
            ranges.write_text(text.getvalue())
            _, spans, groups, _, _ = find_split_groups(ranges, tmp / "game.elf", tmp / "overlays")
        self.assertEqual([[spans[k][0] for k in g] for g in groups], [[0x100000, 0x100008]])


if __name__ == "__main__":
    unittest.main()
