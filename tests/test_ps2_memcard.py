"""tools/ps2_memcard.py on a small synthetic card (no game data)."""
import datetime
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import ps2_memcard  # noqa: E402

PAGE, SPARE, PPC = 512, 16, 2
CLUSTER = PAGE * PPC
ALLOC = 8            # first allocatable cluster (absolute)
CLUSTERS = 32
END = 0xFFFFFFFF


def entry(mode, length, cluster, name, when=(2026, 11, 23, 21, 9, 15)):
    year, month, day, hour, minute, sec = when
    tod = struct.pack("<BBBBBBH", 0, sec, minute, hour, day, month, year)
    raw = struct.pack("<HHI", mode, 0, length) + tod + struct.pack("<II", cluster, 0) + tod
    raw += struct.pack("<I", 0) + b"\0" * 28 + name.encode().ljust(32, b"\0")
    return raw.ljust(512, b"\0")


def build_card(saves):
    """saves: {dir name: {file name: bytes}} -> raw card image with ECC spare bytes."""
    clusters = {}
    fat = {}
    next_free = [0]

    def allocate(data):
        count = max(1, -(-len(data) // CLUSTER))
        first = next_free[0]
        for i in range(count):
            n = first + i
            clusters[ALLOC + n] = data[i * CLUSTER:(i + 1) * CLUSTER].ljust(CLUSTER, b"\xff")
            fat[n] = END if i == count - 1 else 0x80000000 | (n + 1)
        next_free[0] += count
        return first

    root_entries = [None, None]
    root_first = None
    # Root needs its own clusters first (root cluster 0): reserve 2 entries + one per save.
    root_size = (2 + len(saves)) * 512
    root_first = allocate(b"\0" * root_size)
    dirs = []
    for name, files in saves.items():
        file_entries = []
        for file_name, data in files.items():
            first = allocate(data)
            file_entries.append(entry(0x8497, len(data), first, file_name))
        dir_raw = entry(0x8427, 0, 0, ".") + entry(0x8427, 0, 0, "..") + b"".join(file_entries)
        first = allocate(dir_raw)
        dirs.append(entry(0x8427, 2 + len(file_entries), first, name))
    root_raw = entry(0x8427, 2 + len(saves), root_first, ".") + entry(0x8427, 0, 0, "..") + b"".join(dirs)
    for i in range(-(-len(root_raw) // CLUSTER)):
        clusters[ALLOC + root_first + i] = root_raw[i * CLUSTER:(i + 1) * CLUSTER].ljust(CLUSTER, b"\0")
    # FAT: indirect cluster 2 -> FAT cluster 3.
    fat_cluster = b"".join(struct.pack("<I", fat.get(i, 0x7FFFFFFF)) for i in range(CLUSTER // 4))
    clusters[3] = fat_cluster
    clusters[2] = struct.pack("<I", 3).ljust(CLUSTER, b"\0")
    superblock = ps2_memcard.MAGIC + b"1.2.0.0".ljust(12, b"\0")
    superblock += struct.pack("<HHHH", PAGE, PPC, 16, 0xFF00)
    superblock += struct.pack("<IIII", CLUSTERS, ALLOC, CLUSTERS, root_first)
    superblock += struct.pack("<II", 0, 0) + b"\0" * 8
    superblock += struct.pack("<32I", 2, *([0] * 31))
    clusters[0] = superblock.ljust(CLUSTER, b"\xff")
    image = bytearray()
    for c in range(CLUSTERS):
        data = clusters.get(c, b"\xff" * CLUSTER)
        for p in range(PPC):
            image += data[p * PAGE:(p + 1) * PAGE] + b"\xff" * SPARE
    return bytes(image)


class MemoryCardTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.big = bytes(range(256)) * 9  # 2304 bytes: three clusters
        card = build_card({
            "BASLUS-2129100": {"BASLUS-2129100": self.big, "icon.sys": b"PS2D" + b"\1" * 960},
            "BESLES-OTHER": {"data": b"other game"},
        })
        self.card = self.dir / "Mcd001.ps2"
        self.card.write_bytes(card)

    def tearDown(self):
        self.tmp.cleanup()

    def test_lists_saves_and_reads_multi_cluster_files(self):
        saves = {d.name: {f.name: f for f in files} for d, files in ps2_memcard.load(self.card).saves()}
        self.assertEqual(set(saves), {"BASLUS-2129100", "BESLES-OTHER"})
        card = ps2_memcard.load(self.card)
        f = saves["BASLUS-2129100"]["BASLUS-2129100"]
        self.assertEqual(card.read(f.cluster, f.length), self.big)

    def test_imports_only_this_game_and_keeps_existing(self):
        mc0 = self.dir / "mc0"
        self.assertEqual(ps2_memcard.import_card(self.card, mc0), ["BASLUS-2129100"])
        out = mc0 / "BASLUS-2129100" / "BASLUS-2129100"
        self.assertEqual(out.read_bytes(), self.big)
        expected = datetime.datetime(2026, 11, 23, 21, 9, 15, tzinfo=ps2_memcard.JST).timestamp()
        self.assertEqual(int(os.path.getmtime(out)), int(expected))
        self.assertFalse((mc0 / "BESLES-OTHER").exists())
        # A second import leaves the save alone; --overwrite moves it aside first.
        out.write_bytes(b"newer save")
        self.assertEqual(ps2_memcard.import_card(self.card, mc0), [])
        self.assertEqual(out.read_bytes(), b"newer save")
        self.assertEqual(ps2_memcard.import_card(self.card, mc0, overwrite=True), ["BASLUS-2129100"])
        self.assertEqual(out.read_bytes(), self.big)
        self.assertEqual(len(list(self.dir.glob("mc0.BASLUS-2129100.before-import-*"))), 1)

    def test_refuses_unformatted_card(self):
        blank = self.dir / "blank.ps2"
        blank.write_bytes(b"\xff" * (CLUSTERS * PPC * (PAGE + SPARE)))
        with self.assertRaises(ps2_memcard.CardError):
            ps2_memcard.load(blank)


if __name__ == "__main__":
    unittest.main()
