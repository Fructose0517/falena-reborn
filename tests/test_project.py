import contextlib
from dataclasses import replace
import hashlib
import io
import json
import shutil
import struct
import subprocess
import os
import re
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

from tools import project
from tools import discs
from test_discs import write_iso


def synthetic_elf(words=None, *, data=None) -> bytes:
    words = words or {0x100000: 0}
    segments = [(pc, struct.pack("<I", word), 5, 4) for pc, word in sorted(words.items())]
    if data:
        segments += [(start, b"", 6, size) for start, size in data]
    header = b"\x7fELF\x01\x01\x01" + bytes(9)
    header += struct.pack("<HHIIIIIHHHHHH", 2, 8, 1, segments[0][0], 52, 0,
                          0, 52, 32, len(segments), 40, 0, 0)
    payload = b""
    for pc, code, flags, size in segments:
        offset = 52 + 32 * len(segments) + len(payload)
        header += struct.pack("<IIIIIIII", 1, offset, pc, pc, len(code), size, flags, 4)
        payload += code
    return header + payload


def synthetic_ioprp() -> tuple[bytes, bytes]:
    module = bytearray(synthetic_elf())
    struct.pack_into("<H", module, 16, 0xFF80)
    entries = [("RESET", 0), ("ROMDIR", 80), ("EXTINFO", 3), ("CDVDFSV", len(module))]
    directory = b"".join(struct.pack("<10sHI", name.encode(), 0, size)
                         for name, size in entries) + bytes(16)
    return directory + b"abc" + bytes(13) + bytes(module) + bytes((-len(module)) % 16), bytes(module)


class PreparationTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_iop_patch_rejects_missing_or_duplicate_source(self):
        module = project.ROOT / "tools/cmake/iop-cd-buffer.cmake"
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, output, script = root / "input", root / "output", root / "test.cmake"
            script.write_text(
                f'include("{module.as_posix()}")\n'
                f'file(READ "{source.as_posix()}" source)\n'
                'suikoden_replace_once(source "needle" "replacement")\n'
                f'file(WRITE "{output.as_posix()}" "${{source}}")\n',
                encoding="utf-8",
            )
            source.write_text("before needle after", encoding="utf-8")
            subprocess.run(["cmake", "-P", str(script)], check=True, capture_output=True)
            self.assertEqual(output.read_text(encoding="utf-8"), "before replacement after")
            for value in ("no match", "needle and needle"):
                with self.subTest(value=value):
                    source.write_text(value, encoding="utf-8")
                    result = subprocess.run(["cmake", "-P", str(script)], capture_output=True)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(b"Unexpected upstream source", result.stderr)

    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_callback_stack_patch_replaces_both_initializations_and_rejects_drift(self):
        module = project.ROOT / "tools/cmake/callback-stack.cmake"
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "runtime.cpp"
            output = root / "patched.cpp"
            script = root / "patch.cmake"
            script.write_text(
                f'include("{module.as_posix()}")\n'
                f'suikoden_patch_callback_stack("{source.as_posix()}" "{output.as_posix()}")\n',
                encoding="utf-8",
            )
            original = ("before\nm_asyncCallbackStackTop = PS2_RAM_SIZE;\n"
                        "middle\nm_asyncCallbackStackTop = PS2_RAM_SIZE;\nafter\n"
                        "constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;\n"
                        "constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;\n"
                        "            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);\n"
                        "        m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE);\n")
            source.write_text(original, encoding="utf-8")
            subprocess.run(["cmake", "-P", str(script)], check=True, capture_output=True)
            self.assertEqual(output.read_text(encoding="utf-8"),
                             original.replace("m_asyncCallbackStackTop = PS2_RAM_SIZE",
                                              "m_asyncCallbackStackTop = 0x00100000u")
                             .replace("kGuestHeapHardLimit = 0x01F00000u", "kGuestHeapHardLimit = 0x000C1000u")
                             .replace("kGuestHeapDefaultBase = 0x00100000u", "kGuestHeapDefaultBase = 0x000B1000u")
                             .replace("m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);",
                                      "m_guestHeapSuggestedBase = 0x000B1000u;")
                             .replace("m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE);",
                                      "m_asyncCallbackStackFloor = hardLimit;"))
            source.write_text("m_asyncCallbackStackTop = PS2_RAM_SIZE;\n", encoding="utf-8")
            failed = subprocess.run(["cmake", "-P", str(script)], capture_output=True)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn(b"Unexpected upstream callback-stack initialization", failed.stderr)

    def test_guest_layout_keeps_runtime_blocks_apart_below_the_elf_and_the_game_heap_below_its_stack(self):
        layout = {name: int(value.rstrip("u"), 16) for name, value in re.findall(
            r"^set\((SUIKODEN_\w+) (0x[0-9A-Fa-f]+u)\)", (project.ROOT / "tools/cmake/guest-layout.cmake")
            .read_text(encoding="utf-8"), re.MULTILINE)}
        patch_text = next(path for path in project.patch_files() if path.name.startswith("0002-")).read_text(encoding="utf-8")
        pools = {name: int(value, 16) for name, value in re.findall(
            r"^\+static constexpr uint32_t (k\w+PoolBase) = (0x[0-9A-Fa-f]+);", patch_text, re.MULTILINE)}
        sizes = {name: int(value, 16) for name, value in re.findall(
            r"^ static constexpr uint32_t (k\w+PoolBytes) = (0x[0-9A-Fa-f]+);", patch_text, re.MULTILINE)}
        self.assertEqual(len(pools), 4)
        self.assertEqual(min(pools.values()), layout["SUIKODEN_FIXED_POOLS_BASE"])
        order = sorted(pools.items(), key=lambda item: item[1])
        for (name, base), (_, following) in zip(order, order[1:]):
            self.assertLessEqual(base + sizes[name.replace("Base", "Bytes")], following, name)
        pools_end = max(base + sizes[name.replace("Base", "Bytes")] for name, base in pools.items())
        self.assertLessEqual(pools_end, layout["SUIKODEN_RUNTIME_HEAP_BASE"])
        self.assertLess(layout["SUIKODEN_RUNTIME_HEAP_BASE"], layout["SUIKODEN_RUNTIME_HEAP_END"])
        self.assertLess(layout["SUIKODEN_RUNTIME_HEAP_END"], layout["SUIKODEN_CALLBACK_STACK_TOP"])
        self.assertLessEqual(layout["SUIKODEN_CALLBACK_STACK_TOP"], 0x100000)  # the game's ELF
        self.assertLessEqual(layout["SUIKODEN_GAME_HEAP_END"], 0x1FC0000)  # the game's stack

    def test_zip_uses_fixed_destination_and_rejects_ambiguous_images(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "game.zip"
            with zipfile.ZipFile(source, "w") as archive:
                archive.writestr("../../outside.iso", b"synthetic image")
            with patch.object(project, "PRIVATE", root / "private"):
                result = project.unpack_zip(source)
                self.assertEqual(result, root / "private/disc/game.iso")
                self.assertEqual(result.read_bytes(), b"synthetic image")
                with self.assertRaises(FileExistsError):
                    project.unpack_zip(source)
                with zipfile.ZipFile(source, "a") as archive:
                    archive.writestr("second.iso", b"another image")
                with self.assertRaises(ValueError):
                    project.unpack_zip(source)

    def test_sync_generated_replaces_only_changed_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output, staging = root / "generated", root / "staging"
            output.mkdir()
            staging.mkdir()
            (output / "same.cpp").write_text("same")
            (output / "changed.cpp").write_text("old")
            (output / "removed.cpp").write_text("gone")
            os.utime(output / "same.cpp", (1, 1))
            (staging / "same.cpp").write_text("same")
            (staging / "changed.cpp").write_text("new")
            (staging / "added.cpp").write_text("added")
            counts = project.sync_generated(staging, output)
            self.assertEqual(counts, {"added": 1, "changed": 1, "removed": 1, "unchanged": 1,
                                      "additive_headers": 0})
            self.assertEqual(sorted(p.name for p in output.iterdir()),
                             ["added.cpp", "changed.cpp", "same.cpp"])
            self.assertEqual((output / "changed.cpp").read_text(), "new")
            self.assertEqual((output / "same.cpp").stat().st_mtime, 1)
            self.assertFalse(staging.exists())

    def test_header_with_only_added_declarations_keeps_timestamp(self):
        declaration = ("void code_{0}_0x{1}(uint8_t* rdram, R5900Context* ctx, "
                       "PS2Runtime *runtime);")
        old = "#ifndef H\n" + declaration.format("00100000", "100000") + "\n#endif\n"
        added = old.replace("#endif", declaration.format("00100010", "100010") + "\n#endif")
        self.assertTrue(project.declarations_only_added(old, added))
        self.assertFalse(project.declarations_only_added(old, old.replace("#endif", "int x;\n#endif")))
        self.assertFalse(project.declarations_only_added(old, added.replace("00100000", "00100004")))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output, staging = root / "generated", root / "staging"
            output.mkdir()
            staging.mkdir()
            (output / "functions.h").write_text(old)
            os.utime(output / "functions.h", (5, 5))
            (staging / "functions.h").write_text(added)
            counts = project.sync_generated(staging, output)
            self.assertEqual(counts["additive_headers"], 1)
            self.assertEqual((output / "functions.h").read_text(), added)
            self.assertEqual((output / "functions.h").stat().st_mtime, 5)

    def test_sync_generated_refuses_subdirectories(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "staging" / "nested").mkdir(parents=True)
            (root / "generated").mkdir()
            with self.assertRaises(RuntimeError):
                project.sync_generated(root / "staging", root / "generated")

    def test_translator_guard_ignores_runtime_only_changes(self):
        porcelain = (" M ps2xIOP/src/iop_subsystem.cpp\n"
                     " M ps2xRuntime/include/ps2_runtime.h\n"
                     " M ps2xRuntime/include/runtime/ps2_memory.h\n"
                     " M ps2xRecomp/src/lib/code_generator.cpp\n"
                     "R  ps2xAnalyzer/a.cpp -> ps2xAnalyzer/b.cpp\n")
        self.assertEqual(project.translator_dirty_paths(project.dirty_paths(porcelain)), [
            "ps2xRuntime/include/runtime/ps2_memory.h",
            "ps2xRecomp/src/lib/code_generator.cpp",
            "ps2xAnalyzer/a.cpp",
            "ps2xAnalyzer/b.cpp",
        ])

    def test_upstream_success_message_does_not_hide_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "recompiler.log"
            log.write_text("  [error] unhandled-instruction\n"
                           "  [warning] unresolved-target\n"
                           "Recompilation completed successfully\n")
            self.assertEqual(project.diagnostic_counts(log), {"errors": 1, "warnings": 1})

    def test_only_analyzer_classified_runtime_stubs_present_in_map_are_enabled(self):
        with tempfile.TemporaryDirectory() as directory:
            function_map = Path(directory) / "functions.csv"
            function_map.write_text(
                "Name,Start,End,Size\n"
                "code_001F27A0,0x001F27A0,0x001F27B0,16\n"
                "code_001F2528,0x001F2528,0x001F2530,8\n",
                encoding="utf-8",
            )
            config = {"general": {"stubs": [
                "sceSifInitRpc@0x001F27A0",
                "sceSifSendCmd@0x001F2528",
                "sceCdRead@0x001F4000",
                "fabs@0x001F27A0",
            ]}}
            self.assertEqual(project.matched_runtime_stubs(config, function_map), [
                "sceSifInitRpc@0x001F27A0",
                "sceSifSendCmd@0x001F2528",
            ])

    def test_sqrt_uses_ft_operand(self):
        # 0x46040104 = SQRT.S $f4, $f4 (ft=4, fs=0); PS2Recomp emitted f[0].
        src = ("    // 0x1b76d4: 0x46040104  c1          0x40104\n"
               "    ctx->pc = 0x1b76d4u;\n"
               "    ctx->f[4] = FPU_SQRT_S(ctx->f[0]);\n"
               "    // 0x170d98: 0x46000084  c1          0x84\n"
               "    ctx->pc = 0x170d98u;\n"
               "    ctx->f[2] = FPU_SQRT_S(ctx->f[0]);\n")
        out, fixed = project.fix_r5900_sqrt(src)
        self.assertEqual(fixed, 1)
        self.assertIn("ctx->f[4] = FPU_SQRT_S(ctx->f[4]);", out)
        self.assertIn("ctx->f[2] = FPU_SQRT_S(ctx->f[0]);", out)

    def test_movzn_moves_64_bits(self):
        src = ("    // 0x100ad0: 0x83980a  movz        $s3, $a0, $v1\n"
               "    ctx->pc = 0x100ad0u;\n"
               "    if (GPR_U64(ctx, 3) == 0) SET_GPR_VEC(ctx, 19, GPR_VEC(ctx, 4));\n"
               "        // 0x104dd8: 0x2a2200b  movn        $a0, $s5, $v0 (Delay Slot)\n"
               "        if (GPR_U64(ctx, 2) != 0) SET_GPR_VEC(ctx, 4, GPR_VEC(ctx, 21));\n"
               "    // 0x100ad4: 0x0  pcpyld\n"
               "    SET_GPR_VEC(ctx, 5, GPR_VEC(ctx, 6));\n")
        out, fixed = project.fix_r5900_movzn(src)
        self.assertEqual(fixed, 2)
        self.assertIn("SET_GPR_U64(ctx, 19, GPR_U64(ctx, 4));", out)
        self.assertIn("SET_GPR_U64(ctx, 4, GPR_U64(ctx, 21));", out)
        self.assertIn("SET_GPR_VEC(ctx, 5, GPR_VEC(ctx, 6));", out)

    def test_sign_branches_test_64_bits(self):
        src = "        const bool branch_taken_0x104890 = (GPR_S32(ctx, 2) <= 0);\n"
        out, fixed = project.fix_r5900_sign_branches(src)
        self.assertEqual(fixed, 1)
        self.assertIn("(GPR_S64(ctx, 2) <= 0);", out)

    def test_phmadh_per_lane(self):
        src = ("    // 0x2afd84: 0x71095449  phmadh      $t2, $t0, $t1\n"
               "    ctx->pc = 0x2afd84u;\n"
               "    { __m128i evens = x; \n   int64_t acc = 0; \n   SET_GPR_U64(ctx, 10, acc); }\n"
               "    // 0x2afd88: 0x78880010  lq          $t0, 0x10($a0)\n")
        out, fixed = project.fix_r5900_phmadh(src)
        self.assertEqual(fixed, 1)
        self.assertIn("GPR_VEC(ctx, 8)", out)
        self.assertIn("SET_GPR_VEC(ctx, 10, _mm_setr_epi32(", out)
        self.assertIn("// 0x2afd88", out)
        self.assertNotIn("evens", out)

    def test_boot_and_unsafe_paths(self):
        for path in ("/../bad", "/C:/bad", "/A\\bad", "//bad", "/NUL.txt", "/BAD."):
            with self.subTest(path=path), self.assertRaises(ValueError):
                project.disc_relative(path)

    def test_elf_validation(self):
        self.assertEqual(project.elf_info(synthetic_elf())["entry"], "0x00100000")
        invalid_machine = bytearray(synthetic_elf())
        struct.pack_into("<H", invalid_machine, 18, 62)
        invalid_entry = bytearray(synthetic_elf())
        struct.pack_into("<I", invalid_entry, 24, 0x200000)
        for data in (b"not an elf", synthetic_elf()[:-1], invalid_machine, invalid_entry):
            with self.subTest(data=data[:24]), self.assertRaises(ValueError):
                project.elf_info(data)

    def test_preparation_extracts_nested_files_and_refuses_overwrite(self):
        for disc in discs.DISCS:
            with self.subTest(disc=disc.serial), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source, private = root / "test.iso", root / "private"
                elf = synthetic_elf()
                write_iso(source, disc, {f"/{disc.boot};1": elf, "/OVL/TEST.ROM;1": b"synthetic overlay"})
                with patch.object(project, "PRIVATE", private), self.assertRaisesRegex(ValueError, "SHA-256"):
                    project.prepare(source)
                self.assertFalse(private.exists())
                known = replace(disc, elf_sha256=hashlib.sha256(elf).hexdigest())
                with patch.object(project, "PRIVATE", private), patch.object(discs, "DISCS", (known,)):
                    project.prepare(source)
                    self.assertEqual((private / "game/OVL/TEST.ROM").read_bytes(), b"synthetic overlay")
                    prepared, manifest = project.prepared_disc()
                    self.assertEqual(prepared, known)
                    self.assertEqual((manifest["serial"], manifest["boot"], manifest["elf_sha256"]),
                                     (disc.serial, disc.boot, known.elf_sha256))
                    with self.assertRaises(FileExistsError):
                        project.prepare(source)

    def test_check_disc_is_read_only_on_success_and_digest_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, private = root / "test.bin", root / "private"
            disc, elf = discs.EU, synthetic_elf()
            write_iso(source, disc, {f"/{disc.boot};1": elf})
            before = source.read_bytes()
            known = replace(disc, elf_sha256=hashlib.sha256(elf).hexdigest())
            argv = ["project.py", "check-disc", "--iso", str(source)]
            with patch.object(project, "PRIVATE", private), patch("sys.argv", argv):
                stderr = io.StringIO()
                with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit) as failure:
                    project.main()
                self.assertEqual(failure.exception.code, 1)
                self.assertIn(f"{disc.serial}: {disc.boot} SHA-256 does not match", stderr.getvalue())
                stdout = io.StringIO()
                with patch.object(discs, "DISCS", (known,)), contextlib.redirect_stdout(stdout):
                    project.main()
                self.assertIn(f"{disc.serial} v{disc.version} ({disc.boot})", stdout.getvalue())
                self.assertIn(f"SHA-256 verified ({known.elf_sha256})", stdout.getvalue())
            self.assertEqual(list(root.iterdir()), [source])
            self.assertEqual(source.read_bytes(), before)

    def test_extract_iop_cdvdfsv_and_refuse_overwrite(self):
        image, module = synthetic_ioprp()
        with tempfile.TemporaryDirectory() as directory:
            private = Path(directory)
            source = private / "game/MODULES/IOPRP300.IMG"
            source.parent.mkdir(parents=True)
            source.write_bytes(image)
            (private / "game/disc-manifest.json").write_text(json.dumps({"serial": discs.US.boot}))
            with patch.object(project, "PRIVATE", private):
                project.extract_iop_cdvdfsv()
                destination = private / "iop/CDVDFSV.IRX"
                self.assertEqual(destination.read_bytes(), module)
                with self.assertRaises(FileExistsError):
                    project.extract_iop_cdvdfsv()
                self.assertEqual(destination.read_bytes(), module)
                self.assertEqual(list(destination.parent.iterdir()), [destination])

    def test_reject_invalid_iop_reset_images(self):
        image, _ = synthetic_ioprp()
        missing = bytearray(image)
        missing[48:58] = b"OTHER\0\0\0\0\0"
        duplicate = bytearray(image)
        duplicate[48:58] = b"EXTINFO\0\0\0"
        invalid_elf = bytearray(image)
        invalid_elf[96] = 0
        for invalid in (b"", image[:-9], missing, duplicate, invalid_elf):
            with self.subTest(length=len(invalid)), self.assertRaises(ValueError):
                project.cdvdfsv_from_ioprp(invalid)


class SjNullMethodFixTest(unittest.TestCase):
    def test_guards_the_call_at_0x2c17fc(self):
        sites = us_sites({0x2C17FC: 0x0040F809, 0x2C1804: 0})
        text = (
            "    {\n"
            "        const uint32_t jumpTarget = GPR_U32(ctx, 2);\n"
            "        ctx->pc = jumpTarget;\n"
            "        if (!runtime->dispatchGuestBranch(rdram, ctx, jumpTarget, 0x2C17FCu, 0x2C1804u, "
            "PS2Runtime::GuestBranchKind::IndirectCall, \"JALR\")) {\n"
            "            return;\n"
            "        }\n"
            "    }\n")
        out, n = project.fix_sj_null_method(text, sites)
        self.assertEqual(n, 1)
        self.assertIn("if (jumpTarget == 0u)", out)
        self.assertIn("dispatchGuestBranch", out)
        self.assertEqual(project.fix_sj_null_method(text.replace("jumpTarget, 0x2C17FCu", "jumpTarget, 0x2C1000u"), sites)[1], 0)


def us_sites(words):
    return project.RewriteSites(project.DiscAddresses(discs.US), synthetic_elf(words))


class WidescreenFixTest(unittest.TestCase):
    def test_mirror_camera_call_is_not_widened_twice(self):
        text = ("void code_001B8800_0x1b8800(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {\n"
                "    // 0x1b8820: 0xe4820068  swc1        $f2, 0x68($a0)\n"
                "    ctx->pc = 0x1b8820u;\n"
                "    WRITE32(0, 0);\n")
        sites = us_sites({0x1B8820: 0xE4820068})
        out, n = project.fix_widescreen(text, sites, 0x1B8820)
        self.assertEqual(n, 1)
        self.assertIn("if (g_suikodenWidescreen && GPR_U32(ctx, 31) != 0x26515Cu) ctx->f[2] /= 0.75f;", out)
        self.assertEqual(project.fix_widescreen(out, sites, 0x1B8820), (out, 0))

    def test_mirror_quad_is_three_quarters_tall_in_widescreen(self):
        text = ("void code_00265D40_0x265d40(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {\n"
                "label_265ee8:\n"
                "    // 0x265ee8: 0xc7a00090  lwc1        $f0, 0x90($sp)\n"
                "    ctx->pc = 0x265ee8u;\n")
        sites = us_sites({0x265EE8: 0xC7A00090, 0x265EEC: (0x39 << 26) | (21 << 21)})
        out, n = project.fix_widescreen(text, sites, 0x265EE8)
        self.assertEqual(n, 1)
        self.assertIn("label_265ee8:\n    if (g_suikodenWidescreen) {", out)
        self.assertIn("ADD32(GPR_U32(ctx, 21), 16u + 4u * i)", out)
        self.assertIn("f *= 0.75f;", out)


class GeneratedFixesIdTest(unittest.TestCase):
    def test_is_stable(self):
        self.assertEqual(project.generated_fixes_id(), project.generated_fixes_id())
        self.assertRegex(project.generated_fixes_id(), r"^[0-9a-f]{16}$")

    def test_follows_a_fixer_constant(self):
        before = project.generated_fixes_id()
        with patch.object(project, "_WIDESCREEN_MIRROR_QUAD", project._WIDESCREEN_MIRROR_QUAD + " "):
            self.assertNotEqual(project.generated_fixes_id(), before)
        self.assertEqual(project.generated_fixes_id(), before)

    def test_follows_a_fixer_pattern(self):
        before = project.generated_fixes_id()
        with patch.object(project, "_SQRT_SITE", re.compile("changed")):
            self.assertNotEqual(project.generated_fixes_id(), before)

    def test_follows_the_register_locals_pass(self):
        base = project.generated_fixes_id()
        with patch.dict(os.environ, {"SUIKODEN_CODEGEN": "classic"}):
            self.assertNotEqual(project.generated_fixes_id(), base)
        self.assertEqual(project.generated_fixes_id(), base)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            rewriter = root / "tools" / "codegen_locals.py"
            rewriter.write_bytes(b"# rewriter\n")
            with patch.object(project, "ROOT", root):
                before = project.generated_fixes_id()
                rewriter.write_bytes(b"# rewriter, changed\n")
                self.assertNotEqual(project.generated_fixes_id(), before)

    def test_follows_the_address_lists_and_overlay_unpacker(self):
        # A function range added for a freeze must reach folders set up before it (DEVLOG
        # "Updates missed address-list changes"); CRLF line ends do not count.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "address-lists" / "overlays").mkdir(parents=True)
            (root / "tools").mkdir()
            main_csv = root / "address-lists" / "instruction-ranges.csv"
            overlay_csv = root / "address-lists" / "overlays" / "batle.csv"
            unpacker = root / "tools" / "overlays.py"
            main_csv.write_bytes(b"start,end\n100000,100010\n")
            overlay_csv.write_bytes(b"start,end\nA51600,A51610\n")
            unpacker.write_bytes(b"# unpacker\n")
            with patch.object(project, "ROOT", root):
                base = project.generated_fixes_id()
                main_csv.write_bytes(b"start,end\r\n100000,100010\r\n")
                self.assertEqual(project.generated_fixes_id(), base)
                for path, text in ((main_csv, b"start,end\n100000,100010\n100020,100030\n"),
                                   (overlay_csv, b"start,end\nA51600,A51620\n"),
                                   (unpacker, b"# unpacker, changed\n")):
                    before = path.read_bytes()
                    path.write_bytes(text)
                    self.assertNotEqual(project.generated_fixes_id(), base, path.name)
                    path.write_bytes(before)
                self.assertEqual(project.generated_fixes_id(), base)

    def test_eu_inputs_do_not_invalidate_us(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            eu_lists = root / discs.EU.address_lists
            eu_lists.mkdir(parents=True)
            with patch.object(project, "ROOT", root):
                us = project.generated_fixes_id(discs.US)
                eu = project.generated_fixes_id(discs.EU)
                for name in ("address-map.csv", "instruction-ranges.csv"):
                    path = eu_lists / name
                    path.write_bytes(b"new addresses\n")
                    self.assertNotEqual(project.generated_fixes_id(discs.EU), eu)
                    self.assertEqual(project.generated_fixes_id(discs.US), us)
                    path.unlink()
                (root / "address-lists/another-us-list.csv").write_bytes(b"new addresses\n")
                self.assertNotEqual(project.generated_fixes_id(discs.US), us)
                self.assertEqual(project.generated_fixes_id(discs.EU), eu)


class RegisterLocalsInTreeTest(unittest.TestCase):
    """fix_generated_tree runs the register-locals pass last (DEVLOG "Game thread: register locals")."""
    SOURCE = ('#include "ps2_runtime_macros.h"\n#include "ps2_runtime.h"\n\n'
              "void code_00100000_0x100000(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {\n"
              "    // 0x100000: 0x24840001  addiu       $a0, $a0, 0x1\n"
              "    ctx->pc = 0x100000u;\n"
              "    SET_GPR_S32(ctx, 4, (int32_t)ADD32(GPR_U32(ctx, 4), 1));\n"
              "}\n")

    def run_tree(self, env: dict) -> tuple[str, dict]:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "code_00100000_0x100000.cpp"
            path.write_text(self.SOURCE, encoding="utf-8")
            with patch.dict(os.environ, env):
                totals = project.fix_generated_tree(Path(tmp))
            return path.read_text(encoding="utf-8"), totals

    def test_on_by_default(self):
        out, totals = self.run_tree({"SUIKODEN_CODEGEN": ""})
        self.assertEqual(totals[project.REGISTER_LOCALS], 1)
        self.assertIn('#include "suikoden5_cg.h"', out)
        self.assertIn("L_SET_GPR_S32(4,", out)

    def test_classic_on_request(self):
        out, totals = self.run_tree({"SUIKODEN_CODEGEN": "classic"})
        self.assertEqual(totals[project.REGISTER_LOCALS], 0)
        self.assertNotIn("suikoden5_cg.h", out)
        self.assertIn("SET_GPR_S32(ctx, 4,", out)


if __name__ == "__main__":
    unittest.main()
