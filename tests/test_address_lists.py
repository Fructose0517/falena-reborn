"""The committed address lists (address-lists/) match the working copies in private/."""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PAIRS = [(ROOT / "address-lists" / "instruction-ranges.csv", ROOT / "private" / "config" / "instruction-ranges.csv")]
PAIRS += [(path, ROOT / "private" / "overlays" / "ranges" / path.name)
          for path in sorted((ROOT / "address-lists" / "overlays").glob("*.csv"))]


class AddressListsTest(unittest.TestCase):
    def test_committed_lists_match_working_copies(self):
        for committed, working in PAIRS:
            if not working.is_file():
                continue  # (a tree without private/, e.g. a player's copy before setup)
            with self.subTest(list=committed.name):
                self.assertEqual(committed.read_bytes(), working.read_bytes(),
                                 f"{committed} is out of date: copy {working} over it")

    def test_every_overlay_has_a_list(self):
        self.assertEqual(len(PAIRS) - 1, 17)


if __name__ == "__main__":
    unittest.main()
