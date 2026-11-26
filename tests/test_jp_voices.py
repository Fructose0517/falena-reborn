"""tools/jp_voices.py name pairing (no disc needed)."""
import struct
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


def pack() -> bytes:
    # MPEG-2 pack header (14 bytes, no stuffing)
    return b"\0\0\1\xba" + bytes([0x44, 0, 4, 0, 4, 1, 1, 0x89, 0xC3, 0xF8])


def pes(sid: int, payload: bytes) -> bytes:
    header = bytes([0x81, 0x80, 5, 0x21, 0, 1, 0, 1])  # PTS only
    body = header + payload
    return b"\0\0\1" + bytes([sid]) + struct.pack(">H", len(body)) + body


class MovieTest(unittest.TestCase):
    def test_audio_payloads_skip_video_and_headers(self):
        audio1, audio2 = b"SShd" + b"A" * 20, b"B" * 30
        data = (pack() + pes(0xE0, b"\0\0\1\xb3video") + pes(0xBD, b"\xff\xa0\0\0" + audio1)
                + pack() + pes(0xBD, b"\xff\xa0\0\0" + audio2) + pes(0xBD, b"\x80other"))
        found = jp_voices.audio_payloads(data)
        self.assertEqual([data[o:o + n] for o, n in found], [audio1, audio2])
        self.assertEqual(jp_voices.movie_track(data, found), audio1 + audio2)


if __name__ == "__main__":
    unittest.main()
