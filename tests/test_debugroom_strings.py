"""Debug room labels in English (tools/debugroom_strings.py, DEVLOG "Debug room: English labels")."""
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import debugroom_strings  # noqa: E402


class DebugRoomStringsTest(unittest.TestCase):
    def setUp(self):
        self.rows = debugroom_strings.read_rows()

    def test_each_string_fits_its_space(self):
        for r in self.rows:
            self.assertTrue(r["english"].isascii(), r)
            self.assertLessEqual(len(r["english"]) + 1, r["size"], r)

    def test_no_overlap(self):
        for source in {r["source"] for r in self.rows}:
            spans = sorted((r["addr"], r["addr"] + r["size"]) for r in self.rows if r["source"] == source)
            for (a0, e0), (a1, _) in zip(spans, spans[1:]):
                self.assertLessEqual(e0, a1, f"{source} {a0:#x}")

    def test_clear_of_map_name_spaces(self):
        # The MAP test's names are rewritten by tools/debugroom_names.py in these spaces.
        spaces = debugroom_strings.map_name_spaces()
        for r in self.rows:
            if r["source"] == "elf":
                for a, b in spaces:
                    self.assertFalse(a < r["addr"] + r["size"] and r["addr"] < b, f"{r['addr']:#x}")

    def test_known_sources(self):
        for r in self.rows:
            self.assertIn(r["source"], ["elf"] + debugroom_strings.OVERLAY_STEMS)

    def test_generated_table_up_to_date(self):
        self.assertEqual(debugroom_strings.render(self.rows),
                         debugroom_strings.INC.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
