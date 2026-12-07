from bisect import bisect_right
import csv
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from tools.discs import EU, ROOT, US


MAP = ROOT / EU.address_lists / "address-map.csv"
HEADER = ROOT / "runtime"
CXX = shutil.which("c++")
CMAKE = shutil.which("cmake")


class RuntimeDiscMapTests(unittest.TestCase):
    @unittest.skipUnless(CXX, "C++20 compiler required")
    def test_consteval_lookup(self):
        source = '#include "suikoden5_disc.h"\n#include <string_view>\n'
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for disc in (US, EU):
                with self.subTest(disc=disc.serial):
                    subprocess.run([sys.executable, "-B", ROOT / "tools/generate_runtime_disc_map.py",
                                    "--disc", disc.serial, "--output", root / "suikoden5_disc_map.inc"],
                                   check=True, capture_output=True)
                    compile_cpp = [CXX, "-std=c++20", "-fsyntax-only", "-I", HEADER, "-I", root, "-x", "c++", "-"]

                    def check(body):
                        return subprocess.run(compile_cpp, input=source + body, text=True, capture_output=True)

                    body = (f'static_assert(std::string_view(s5disc::kBootElf) == "{disc.boot}");\n'
                            f'static_assert(std::string_view(SUIKODEN_GAME_NAME " x") == '
                            f'"Suikoden V ({disc.serial}) x");\n')
                    if disc == US:
                        body += """
static_assert(s5disc::kUs);
static_assert(s5disc::detail::kAddresses.empty() && s5disc::detail::kGpOffsets.empty());
static_assert(s5disc::A(0x00123456u) == 0x00123456u);
static_assert(s5disc::G(-0x1234u) == -0x1234u);
"""
                    else:
                        body += f"""
static_assert(!s5disc::kUs);
static_assert(s5disc::A({US.overlay_load:#x}u) == {EU.overlay_load:#x}u);
static_assert(s5disc::A({US.gp:#x}u) == {EU.gp:#x}u);
static_assert(s5disc::G(0x439Cu) == 0x4F1Cu);
static_assert(s5disc::G(-0x77F8u) == -0x77F8u);
"""
                    result = check(body)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    if disc == EU:
                        # The address and GP namespaces cannot satisfy each other's lookups.
                        for expr in ("s5disc::A(0x439Cu)", f"s5disc::G({US.overlay_load:#x}u)"):
                            result = check(f"constexpr auto missing = {expr};\n")
                            self.assertNotEqual(result.returncode, 0)
                            self.assertIn("Missing guest address", result.stderr)

    def test_all_wrapped_sites_are_in_the_eu_map(self):
        with MAP.open(newline="") as stream:
            rows = {("G" if row["kind"] == "gp" else "A", int(row["us"], 0))
                    for row in csv.DictReader(stream)}
        sites = set()
        for folder, pattern in ((HEADER, "*.cpp"), (HEADER, "*.h"), (ROOT / "tools/cmake", "*.cmake")):
            for path in folder.glob(pattern):
                sites.update((kind, int(address, 0)) for kind, address in re.findall(
                    r"s5disc::([AG])\((-?0x[0-9A-Fa-f]+)u\)", path.read_text(encoding="utf-8")))
        self.assertTrue(sites)
        self.assertEqual(sites - rows, set())

    def test_mapped_code_has_a_translated_range(self):
        ranges = {}
        with MAP.open(newline="") as stream:
            for row in csv.DictReader(stream):
                if row["kind"] != "code":
                    continue
                overlay, sep, _ = row["note"].partition(": ")
                overlay_list = MAP.parent / "overlays" / f"{overlay}.csv"
                path = overlay_list if sep and overlay_list.is_file() else MAP.parent / "instruction-ranges.csv"
                if path not in ranges:
                    with path.open(newline="") as ranges_stream:
                        spans = sorted((int(entry["Start"], 0), int(entry["End"], 0))
                                       for entry in csv.DictReader(ranges_stream))
                    ranges[path] = tuple(zip(*spans))
                starts, ends = ranges[path]
                pc = int(row["eu"], 0)
                index = bisect_right(starts, pc) - 1
                self.assertTrue(index >= 0 and pc < ends[index], row)

    @unittest.skipUnless(CMAKE, "CMake required")
    def test_cmake_writes_us_map_without_python(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.19)
project(disc_map NONE)
include("{(ROOT / 'tools/cmake/runtime-disc.cmake').as_posix()}")
suikoden_generate_runtime_disc_map("${{CMAKE_BINARY_DIR}}/cmake.inc" "{US.elf_sha256}")
""", encoding="utf-8")
            build = root / "out"
            subprocess.run([CMAKE, "-S", root, "-B", build, f"-DSUIKODEN_DISC={US.serial}",
                            f"-DSUIKODEN_PYTHON={root / 'no-python'}"], check=True, capture_output=True)
            subprocess.run([sys.executable, "-B", ROOT / "tools/generate_runtime_disc_map.py",
                            "--disc", US.serial, "--output", root / "python.inc"],
                           check=True, capture_output=True)
            self.assertEqual((build / "cmake.inc").read_bytes(), (root / "python.inc").read_bytes())
            (root / "CMakeLists.txt").write_text((root / "CMakeLists.txt").read_text().replace(
                US.elf_sha256, EU.elf_sha256), encoding="utf-8")
            wrong = subprocess.run([CMAKE, "-S", root, "-B", build], capture_output=True, text=True)
            self.assertNotEqual(wrong.returncode, 0)
            self.assertIn("requires the verified SLUS_212.91 ELF", wrong.stderr)

    @unittest.skipUnless(CMAKE, "CMake required")
    def test_cmake_regenerates_after_csv_change(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = [MAP, ROOT / "tools/discs.py", ROOT / "tools/cmake/runtime-disc.cmake",
                     ROOT / "tools/generate_runtime_disc_map.py"]
            for path in files:
                dest = root / path.relative_to(ROOT)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, dest)
            (root / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.19)
project(disc_map NONE)
include(tools/cmake/runtime-disc.cmake)
suikoden_generate_runtime_disc_map("${{CMAKE_BINARY_DIR}}/suikoden5_disc_map.inc" "{EU.elf_sha256}")
""", encoding="utf-8")
            build = root / "out"
            subprocess.run([CMAKE, "-S", root, "-B", build, f"-DSUIKODEN_DISC={EU.serial}",
                            f"-DSUIKODEN_PYTHON={sys.executable}"], check=True, capture_output=True)
            generated = build / "suikoden5_disc_map.inc"
            added = "0x00123454u, 0x00123478u"
            self.assertNotIn(added, generated.read_text())
            copied = root / MAP.relative_to(ROOT)
            with copied.open("a", encoding="utf-8") as handle:
                handle.write("0x00123454,0x00123478,code,synthetic,configure dependency test\n")
            # A fast machine appends within the second CMake configured in; move the file's time
            # past the build's own files so the build sees it as newer without depending on timing.
            later = max(generated.stat().st_mtime, (build / "CMakeCache.txt").stat().st_mtime) + 2
            os.utime(copied, (later, later))
            subprocess.run([CMAKE, "--build", build], check=True, capture_output=True)
            self.assertIn(added, generated.read_text())
