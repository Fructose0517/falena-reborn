import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import scan_code_pointers as scanner  # noqa: E402

BASE = 0x00100000
JR_RA, NOP, CODE = 0x03E00008, 0, 0x8C820000  # lw $v0, 0($a0)


def synthetic_elf(words: list[int]) -> bytes:
    body = struct.pack(f"<{len(words)}I", *words)
    header = bytearray(0x54)
    header[:6] = b"\x7fELF\x01\x01"
    struct.pack_into("<I", header, 0x1C, 0x34)  # e_phoff
    struct.pack_into("<H", header, 0x2C, 1)  # e_phnum
    struct.pack_into("<8I", header, 0x34, 1, 0x54, BASE, BASE, len(body), len(body), 5, 4)
    return bytes(header) + body


class ScanCodePointersTest(unittest.TestCase):
    def test_reports_untranslated_targets_with_evidence(self):
        words = [CODE, JR_RA, NOP,          # 0x00: known function
                 CODE, JR_RA, NOP,          # 0x0C: untranslated, after jr ra
                 NOP, CODE, JR_RA, NOP,     # 0x18: nop-led candidate
                 BASE + 0x00, BASE + 0x0C,  # 0x28: table (known, missing)
                 BASE + 0x18, BASE + 0x04]  # 0x30: nop target; mid-function
        elf = scanner.Elf(synthetic_elf(words))
        ranges = [(BASE, BASE + 0x0C), (BASE + 0x40, BASE + 0x44)]
        rows = {row["target"]: row for row in scanner.scan(elf, ranges)}
        self.assertEqual(set(rows), {BASE + 0x0C, BASE + 0x18})
        self.assertEqual(rows[BASE + 0x0C]["boundary"], "after-jr-ra")
        self.assertEqual(rows[BASE + 0x0C]["references"], [BASE + 0x2C])
        self.assertEqual(rows[BASE + 0x0C]["table_neighbours"], 1)
        self.assertFalse(rows[BASE + 0x0C]["starts_with_nop"])
        self.assertTrue(rows[BASE + 0x18]["starts_with_nop"])

    def test_rejects_non_elf32_little_endian(self):
        with self.assertRaises(ValueError):
            scanner.Elf(b"not an elf")


if __name__ == "__main__":
    unittest.main()
