"""The committed address lists (address-lists/) match the working copies in private/."""
import unittest
from pathlib import Path

from tools import discs

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "private" / "game" / "disc-manifest.json"
# private/ holds the lists of the prepared disc only, so compare against that disc's lists.
DISC = discs.read_manifest(MANIFEST)[0] if MANIFEST.is_file() else discs.US


def pairs(disc):
    lists = ROOT / disc.address_lists
    found = [(lists / "instruction-ranges.csv", ROOT / "private" / "config" / "instruction-ranges.csv")]
    found += [(path, ROOT / "private" / "overlays" / "ranges" / path.name)
              for path in sorted((lists / "overlays").glob("*.csv"))]
    return found


class AddressListsTest(unittest.TestCase):
    def test_committed_lists_match_working_copies(self):
        for committed, working in pairs(DISC):
            if not working.is_file():
                continue  # (a tree without private/, e.g. a player's copy before setup)
            with self.subTest(list=committed.name):
                self.assertEqual(committed.read_bytes(), working.read_bytes(),
                                 f"{committed} is out of date: copy {working} over it")

    def test_every_overlay_has_a_list(self):
        for disc in discs.DISCS:
            with self.subTest(disc=disc.serial):
                self.assertEqual(len(pairs(disc)) - 1, 17)


if __name__ == "__main__":
    unittest.main()
