"""tools/jp_voices.py name pairing (no disc needed)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import jp_voices  # noqa: E402


class PairTest(unittest.TestCase):
    def test_names_cut_at_different_lengths(self):
        us = ["g5_mu00.idx", "PC009C_s02001ad02.ah", "AC004C_S01_122_1C_ka", "ale_fight_Ea01.ahx", "only_us.ahx"]
        jp = ["ale_fight_Ea01.", "g5_mu00.idx", "AC004C_S01_122_1C_kari", "PC009C_s02001ad02.ahx", "only_jp.ahx"]
        self.assertEqual(jp_voices.pair(us, jp), [1, 3, 2, 0, None])

    def test_repeated_names_pair_in_order(self):
        us = ["DUMMY.adx", "a.ahx", "DUMMY.adx", "DUMMY.adx"]
        jp = ["DUMMY.adx", "DUMMY.adx", "a.ahx"]
        self.assertEqual(jp_voices.pair(us, jp), [0, 2, 1, None])

    def test_ambiguous_prefix_is_not_paired(self):
        self.assertEqual(jp_voices.pair(["PC001C_00"], ["PC001C_001.ahx", "PC001C_002.ahx"]), [None])


if __name__ == "__main__":
    unittest.main()
