import io
import json
from pathlib import Path
import tempfile
import unittest

import pycdlib

from tools import discs


def write_iso(path, disc, files):
    image = pycdlib.PyCdlib()
    image.new()
    try:
        contents = {"/SYSTEM.CNF;1": f"BOOT2 = cdrom0:\\{disc.boot};1\r\n".encode(), **files}
        for directory in sorted({str(Path(name).parent) for name in contents} - {"/"}):
            image.add_directory(directory)
        for name, content in contents.items():
            image.add_fp(io.BytesIO(content), len(content), iso_path=name)
        image.write(str(path))
    finally:
        image.close()


class DiscsTest(unittest.TestCase):
    def test_detect_iso_and_cnf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for disc in discs.DISCS:
                with self.subTest(disc=disc.serial):
                    # VER and the image filename aren't what selects the translation.
                    cnf = f"BOOT2=cdrom0:\\{disc.boot};1\r\nVER = 9.99\r\n".encode()
                    path = root / "SYSTEM.CNF"
                    path.write_bytes(cnf)
                    self.assertEqual(discs.detect(cnf), disc)
                    self.assertEqual(discs.detect(path), disc)
                    iso = root / "synthetic.bin"
                    write_iso(iso, disc, {})
                    self.assertEqual(discs.detect(iso), disc)

    def test_refuses_missing_unsupported_and_nested_boot_entries(self):
        for cnf in (b"VER = 1.0", b"BOOT2 = cdrom0:\\SLES_000.00;1",
                    b"BOOT2 = cdrom0:\\..\\SLUS_212.91;1"):
            with self.subTest(cnf=cnf), self.assertRaises(ValueError):
                discs.detect(cnf)

    def test_manifest_supports_legacy_us_but_checks_the_pair(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "disc-manifest.json"
            for row, expected in (({"serial": discs.US.boot}, discs.US),
                                  ({"serial": discs.EU.serial, "boot": discs.EU.boot}, discs.EU)):
                path.write_text(json.dumps(row))
                self.assertEqual(discs.read_manifest(path), (expected, row))
            for boot in (discs.US.boot, "../" + discs.EU.boot, None):
                path.write_text(json.dumps(dict(serial=discs.EU.serial, boot=boot)))
                with self.assertRaisesRegex(ValueError, "unsupported disc"):
                    discs.read_manifest(path)

    def test_runtime_has_the_same_voice_and_movie_shifts(self):
        # runtime/suikoden5_disc.h repeats the European shifts for the C++ side (Japanese voices).
        header = (Path(__file__).resolve().parents[1] / "runtime" / "suikoden5_disc.h").read_text(encoding="utf-8")
        self.assertEqual((discs.US.voices_shift, discs.US.movies_shift), (0, 0))
        for name, value in (("kVoicesShift", discs.EU.voices_shift), ("kMoviesShift", discs.EU.movies_shift)):
            self.assertIn(f"{name} = kUs ? 0u : {value}u;", header)
