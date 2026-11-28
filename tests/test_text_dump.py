"""tools/text_dump.py: byte-pair decoding and the event files' message tables (DEVLOG "Text format")."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import text_dump  # noqa: E402


def message_section(strings: list[bytes]) -> bytes:
    n = len(strings) + 1
    offs, blob, at = [], b"", 4 * n
    for s in strings:
        offs.append(at)
        blob += s + b"\0"
        at += len(s) + 1
    table = struct.pack(f"<I{n - 1}I", n, *offs) + blob
    return struct.pack("<I", len(table)) + table


class TextDumpTest(unittest.TestCase):
    def test_bpe_pair_expansion(self):
        # One block: codes 0..127 literal, 128 = 'a''b', 129..255 literal; data 0x80 'c' 0x80.
        stream = bytes([0xFF, 0x61, 0x62, 0xFE, 0x00, 0x03, 0x80, 0x63, 0x80])
        self.assertEqual(text_dump.bpe_decode(stream, 0, 5), b"abcab")

    def test_bpe_size_mismatch_raises(self):
        stream = bytes([0xFF, 0x61, 0x62, 0xFE, 0x00, 0x03, 0x80, 0x63, 0x80])
        with self.assertRaises(ValueError):
            text_dump.bpe_decode(stream, 0, 6)

    def test_message_table_and_sections(self):
        lines = [b"pc001", b"Ferid", b"VOL_COM:face_ec001.rom", b"Ah! $N!\nYou're back!"]
        secs = [b"SCRIPT__", message_section(lines)] + [message_section([b"Nothing!! F"])] * 4
        offs, at = [], 4 + 4 * len(secs)
        for s in secs:
            offs.append(at)
            at += len(s)
        body = struct.pack(f"<I{len(secs)}I", len(secs), *offs) + b"".join(secs)
        container = b"\0nib" + bytes(0x3C) + body
        parsed = text_dump.sections(container)
        self.assertEqual(len(parsed), 6)
        self.assertEqual(text_dump.message_table(parsed[1]), lines)
        self.assertEqual(text_dump.message_table(parsed[2]), [b"Nothing!! F"])
        self.assertIsNone(text_dump.message_table(parsed[0]))


if __name__ == "__main__":
    unittest.main()
