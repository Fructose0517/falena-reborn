"""Debug room MAP test names in English (tools/debugroom_names.py, DEVLOG "Debug room: English map names")."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import debugroom_names  # noqa: E402


class DebugRoomNamesTest(unittest.TestCase):
    def setUp(self):
        self.rows = debugroom_names.read_rows()

    def test_every_area_and_map_named(self):
        areas = [r for r in self.rows if r["kind"] == "A"]
        self.assertEqual([r["area"] for r in areas], list(range(60)))
        self.assertEqual(len({r["word"] for r in self.rows}), len(self.rows))

    def test_strings_stay_in_the_original_space(self):
        slots, placed, pointers = debugroom_names.pack(self.rows)
        spans = sorted((a, a + len(t) + 1) for t, a in placed.items())
        for (a0, e0), (a1, _) in zip(spans, spans[1:]):
            self.assertLessEqual(e0, a1)  # no overlap
        for a, e in spans:
            self.assertTrue(any(s <= a and e <= s + n for s, n in slots), hex(a))
        for word, orig, new in pointers:
            self.assertIn(new, placed.values())

    def test_generated_table_up_to_date(self):
        self.assertEqual(debugroom_names.main(["--check"]), 0)


if __name__ == "__main__":
    unittest.main()
