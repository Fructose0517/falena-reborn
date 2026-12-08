"""Per-disc generated rewrites on synthetic ELF segments and recompiler-shaped text."""

import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools.discs import EU
from tools.project import DiscAddresses, GENERATED_FIXES, REGISTER_LOCALS, RewriteSites, fix_generated_tree
from test_project import synthetic_elf


class EURewritesTest(unittest.TestCase):
    CODE = {
        0x247664: (0x110000, 0x3C020001),  # Deliberately not the shipped instruction word.
        0x1B8820: (0x110100, 0xE4820004),
        0x256E08: (0x110200, 0x46800360),
        0x2280C0: (0x110300, 0),
        0x26515C: (0x110400, 0),
        0x265EE8: (0x110500, 0xC7A00090),
        0x265EEC: (0x110504, 0x39 << 26 | 20 << 21),
        0x2C17FC: (0x110600, 0x0040F809),
        0x2C1804: (0x110608, 0),
        0x2388D4: (0x110700, 0xAC600100),
    }
    DATA = {0x799348: 0x220000, 0x799358: 0x220010}

    def configure(self, root, *, exclude=None):
        addresses = DiscAddresses(EU, root)
        addresses.path.parent.mkdir(parents=True)
        rows = [(us, pc, "code") for us, (pc, _) in self.CODE.items()]
        rows += [(us, address, "data") for us, address in self.DATA.items()]
        addresses.path.write_text("us,eu,kind,evidence,note\n" + "".join(
            f"{us:#x},{eu:#x},{kind},synthetic,fixture\n" for us, eu, kind in rows if us != exclude
        ))
        elf = synthetic_elf(dict(self.CODE.values()), data=[(0x220000, 0x40)])
        return RewriteSites(addresses, elf)

    def source(self):
        return (
            '#include "ps2_runtime_macros.h"\n#include "ps2_runtime.h"\n'
            'void code_00110000_0x110000(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {\n'
            '    // 0x110000: 0x3c020001  lui         $v0, 0x3F80\n'
            '    ctx->pc = 0x110000u;\n'
            '    SET_GPR_S32(ctx, 2, (int32_t)((uint32_t)16256 << 16));\n'
            '    // 0x110100: 0xe4820004  swc1        $f2, 0x68($a0)\n'
            '    ctx->pc = 0x110100u;\n'
            '    WRITE32(0, 0);\n'
            '    // 0x110200: 0x46800360  cvt.s.w     $f13, $f0 (Delay Slot)\n'
            '    { ctx->f[13] = 0; }\n'
            '    ctx->in_delay_slot = false;\n'
            '    ctx->pc = 0x110300u;\n'
            '    // 0x110500: 0xc7a00090  lwc1        $f0, 0x90($sp)\n'
            '    ctx->pc = 0x110500u;\n'
            '    // 0x110600: 0x40f809  jalr        $v0\n'
            '    {\n'
            '        const uint32_t jumpTarget = GPR_U32(ctx, 2);\n'
            '        ctx->pc = jumpTarget;\n'
            '        if (!runtime->dispatchGuestBranch(rdram, ctx, jumpTarget, 0x110600u, 0x110608u, '
            'PS2Runtime::GuestBranchKind::IndirectCall, "JALR")) {\n'
            '            return;\n'
            '        }\n'
            '    }\n'
            '    // 0x110700: 0xac600100  sw          $zero, 0x100($v1)\n'
            '    ctx->pc = 0x110700u;\n'
            '    do { uint32_t _value = static_cast<uint32_t>(GPR_U32(ctx, 0)); WRITE32(0, _value); } while (0);\n'
            '}\n'
        )

    def test_all_rewrites_precede_register_locals(self):
        for mode in ("", "classic"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                sites = self.configure(root)
                source = root / "boot.cpp"
                source.write_text(self.source())
                with patch.dict(os.environ, {"SUIKODEN_CODEGEN": mode}):
                    counts = fix_generated_tree(root, sites)
                for name, marker, _ in GENERATED_FIXES:
                    if isinstance(marker, int):
                        self.assertEqual(counts[name], 1, name)
                out = source.read_text()
                self.assertEqual(out.count("extern int g_suikodenWidescreen;"), 1)
                for text in ("!= 0x110400u", "ctx->f[13] = 448.0f", "if (jumpTarget == 0u)",
                             "[SJFIX] null CRI method at 0x110600", "READ32(0x220000u)", "READ32(0x220010u)"):
                    self.assertIn(text, out)
                if mode == "classic":
                    self.assertEqual(counts[REGISTER_LOCALS], 0)
                    self.assertIn("SET_GPR_S32(ctx, 2, (int32_t)(g_suikodenFps60", out)
                    self.assertIn("ADD32(GPR_U32(ctx, 20)", out)
                else:
                    self.assertEqual(counts[REGISTER_LOCALS], 1)
                    self.assertRegex(out, r"L_SET_GPR_S32\(2,\s+\(int32_t\)\(g_suikodenFps60")
                    self.assertIn("L_GPR_U32(20)", out)
                    self.assertIn("suikodenCallGuest(rdram, ctx, runtime, jumpTarget, 0x110600u, 0x110608u", out)

    def test_absent_secondary_mapping_fails_before_editing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            sites = self.configure(root, exclude=0x799358)
            source = root / "boot.cpp"
            source.write_text(self.source())
            with self.assertRaisesRegex(ValueError, "SLES-54087: no mapping for US address 0x799358"):
                fix_generated_tree(root, sites)
            self.assertEqual(source.read_text(), self.source())

    def test_address_with_wrong_word_does_not_match(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            sites = self.configure(root)
            (root / "boot.cpp").write_text(self.source().replace("0x3c020001", "0x3c020002"))
            with self.assertRaisesRegex(ValueError, "expected one opt-in 60 fps walk speed.*applied 0"):
                fix_generated_tree(root, sites)
