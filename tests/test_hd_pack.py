"""tools/hd_pack.py on synthetic archives (no texture pack needed)."""
import hashlib
import io
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import hd_pack  # noqa: E402


def make_zip(path: Path, prefix: str) -> None:
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(prefix + "SLUS-21291/replacements/a.dds", b"A")
        z.writestr(prefix + "SLUS-21291/replacements/UI/b.png", b"B")
        z.writestr(prefix + "readme.txt", b"not installed")


class HdPackTest(unittest.TestCase):
    def install(self, archive: Path, dest: Path, sha: str | None = None) -> None:
        with redirect_stdout(io.StringIO()):
            hd_pack.install(str(archive), dest, sha)

    def test_zip_at_top_and_one_folder_down(self):
        for prefix in ("", "SuikoV_3.0/"):
            with tempfile.TemporaryDirectory() as tmp:
                tmp = Path(tmp)
                make_zip(tmp / "pack.zip", prefix)
                dest = tmp / "data" / "textures" / "SLUS-21291" / "replacements"
                self.install(tmp / "pack.zip", dest)
                self.assertEqual((dest / "a.dds").read_bytes(), b"A")
                self.assertEqual((dest / "UI" / "b.png").read_bytes(), b"B")
                self.assertFalse((dest / "readme.txt").exists())

    def test_7z_and_replacing_an_old_pack(self):
        try:
            import py7zr
        except ImportError:
            self.skipTest("py7zr is not installed")

        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            src = tmp / "src" / "SLUS-21291" / "replacements"
            src.mkdir(parents=True)
            (src / "new.dds").write_bytes(b"N")
            with py7zr.SevenZipFile(tmp / "pack.7z", "w") as z:
                z.writeall(tmp / "src" / "SLUS-21291", "SLUS-21291")
            dest = tmp / "textures" / "SLUS-21291" / "replacements"
            dest.mkdir(parents=True)
            (dest / "old.dds").write_bytes(b"O")
            self.install(tmp / "pack.7z", dest)
            self.assertEqual(sorted(p.name for p in dest.iterdir()), ["new.dds"])

    def test_7z_command_without_py7zr(self):
        if not hd_pack.seven_zip():
            self.skipTest("no 7z command")
        import subprocess
        from unittest import mock

        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            src = tmp / "src" / "SuikoV_3.0" / "SLUS-21291" / "replacements"
            (src / "UI").mkdir(parents=True)
            (src / "a b.dds").write_bytes(b"A")
            (src / "UI" / "c.png").write_bytes(b"C")
            (tmp / "src" / "SuikoV_3.0" / "readme.txt").write_bytes(b"R")
            subprocess.run([hd_pack.seven_zip(), "a", "-bd", str(tmp / "pack.7z"), "SuikoV_3.0"],
                           cwd=tmp / "src", check=True, capture_output=True)
            dest = tmp / "textures" / "SLUS-21291" / "replacements"
            with mock.patch.dict(sys.modules, {"py7zr": None}):  # import py7zr raises ImportError
                self.install(tmp / "pack.7z", dest)
            self.assertEqual((dest / "a b.dds").read_bytes(), b"A")
            self.assertEqual((dest / "UI" / "c.png").read_bytes(), b"C")
            self.assertFalse((dest / "readme.txt").exists())

    def test_checksum_and_wrong_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            make_zip(tmp / "pack.zip", "")
            dest = tmp / "replacements"
            with self.assertRaises(SystemExit):
                self.install(tmp / "pack.zip", dest, "0" * 64)
            self.assertFalse(dest.exists())
            good = hashlib.sha256((tmp / "pack.zip").read_bytes()).hexdigest()
            self.install(tmp / "pack.zip", dest, good)
            self.assertTrue((dest / "a.dds").exists())
            with zipfile.ZipFile(tmp / "other.zip", "w") as z:
                z.writestr("SLES-12345/replacements/x.dds", b"X")
            with self.assertRaises(SystemExit):
                self.install(tmp / "other.zip", tmp / "other")

    def test_manifest_matches_the_known_pack(self):
        info = hd_pack.manifest()
        self.assertEqual(len(info["sha256"]), 64)
        self.assertTrue(info["file"].startswith("SLUS-21291"))


if __name__ == "__main__":
    unittest.main()
