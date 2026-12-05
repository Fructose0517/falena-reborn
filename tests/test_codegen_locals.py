"""tools/codegen_locals.py: the register-locals rewrite of translated code."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import codegen_locals as cg  # noqa: E402

HEAD = '#include "ps2_runtime_macros.h"\n#include "ps2_runtime.h"\n\n'
OPEN = "void code_00100000_0x100000(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {\n"

# Shapes taken from the generated tree: a straight instruction, a loop back edge with its
# checkpoint, a JAL (delay slot outside a block) and a JR $ra return.
BODY = """\
    switch (ctx->pc) {
        case 0x100010u: goto label_100010;
        default: break;
    }

    ctx->pc = 0x100000u;

label_100000:
    g_suikodenEeInstructions += 2u;
    // 0x100000: 0x24840001  addiu       $a0, $a0, 0x1
    ctx->pc = 0x100000u;
    SET_GPR_S32(ctx, 4, (int32_t)ADD32(GPR_U32(ctx, 4), 1));
    // 0x100004: 0x1485fffe  bne         $a0, $a1, . + 4 + (-0x2 << 2)
    ctx->pc = 0x100004u;
    {
        const bool branch_taken_0x100004 = (GPR_U64(ctx, 4) != GPR_U64(ctx, 5));
        ctx->pc = 0x100008u;
        // 0x100008: 0x78a20000  lq          $v0, 0x0($a1) (Delay Slot)
        SET_GPR_VEC(ctx, 2, READ128(ADD32(GPR_U32(ctx, 5), 0)));
        if (branch_taken_0x100004) {
            ctx->pc = 0x100000u;
            if (runtime->eeCheckpointDue()) {
                return;
            }
            goto label_100000;
        }
    }
    // 0x10000c: 0xc06c730  jal         func_1B1CC0
    ctx->pc = 0x10000Cu;
    SET_GPR_U32(ctx, 31, 0x100014u);
    // 0x100010: 0x200202d  daddu       $a0, $s0, $zero (Delay Slot)
    SET_GPR_U64(ctx, 4, (uint64_t)GPR_U64(ctx, 16) + (uint64_t)GPR_U64(ctx, 0));
    if (!runtime->dispatchGuestBranch(rdram, ctx, 0x1B1CC0u, 0x10000Cu, 0x100014u, PS2Runtime::GuestBranchKind::DirectCall, "JAL")) {
        return;
    }
    if (GPR_U32(ctx, 2) == 0u) goto label_100010;
label_100010:
    // 0x100014: 0x3e00008  jr          $ra
    ctx->pc = 0x100014u;
    {
        const uint32_t jumpTarget = GPR_U32(ctx, 31);
        ctx->pc = jumpTarget;
        return;
    }
    ctx->pc = 0x10001Cu;
"""


def rewrite(body: str) -> tuple[str, cg.Stats]:
    stats = cg.Stats()
    return cg.rewrite_file(HEAD + OPEN + body + "}\n", stats), stats


class CodegenLocalsTest(unittest.TestCase):
    def test_prologue_loads_every_register_used(self):
        out, stats = rewrite(BODY)
        self.assertEqual(stats.rewritten, 1)
        self.assertIn('#include "ps2_runtime.h"\n#include "suikoden5_cg.h"\n', out)
        for reg in (2, 4, 5, 31):
            self.assertIn(f"    uint64_t gpr{reg} = PS2_CG_LO(ctx, {reg});\n", out)
        self.assertNotIn("gpr16 =", out)  # used only in the classic delay slot of the call
        self.assertIn("    uint64_t gprh2 = PS2_CG_HI(ctx, 2);\n", out)  # written by a 128-bit load
        self.assertNotIn("gprh4 =", out)
        # the prologue comes before the resume switch (no goto skips the declarations)
        self.assertLess(out.index("uint64_t gpr2"), out.index("switch (ctx->pc)"))

    def test_computing_chunks_use_locals(self):
        out, _ = rewrite(BODY)
        self.assertIn("L_SET_GPR_S32(4,  (int32_t)ADD32(L_GPR_U32(4), 1));", out)
        self.assertIn("L_SET_GPR_VEC(2,  L_READ128(ADD32(L_GPR_U32(5), 0)));", out)
        self.assertIn("(L_GPR_U64(4) != L_GPR_U64(5))", out)

    def test_checkpoint_writes_back_only_when_it_returns(self):
        out, _ = rewrite(BODY)
        self.assertIn("if (runtime->eeCheckpointDue()) { PS2_FLUSH(); return; }", out)
        self.assertNotIn("PS2_RELOAD(); goto label_100000", out)

    def test_calls_and_returns_stay_classic_between_flush_and_reload(self):
        out, stats = rewrite(BODY)
        call = out.index("dispatchGuestBranch")
        self.assertLess(out.rindex("PS2_FLUSH();", 0, call), call)
        self.assertIn("SET_GPR_U64(ctx, 4, (uint64_t)GPR_U64(ctx, 16)", out)  # the delay slot, classic
        self.assertIn("{ PS2_RELOAD(); goto label_100010; }", out)  # a goto from a synced chunk reloads
        self.assertIn("const uint32_t jumpTarget = GPR_U32(ctx, 31);", out)  # the return, classic
        self.assertGreaterEqual(stats.chunks_synced, 2)
        self.assertTrue(out.rstrip().endswith("#undef PS2_RELOAD"))

    def test_flush_writes_only_registers_written(self):
        out, _ = rewrite(BODY)
        flush = next(line for line in out.splitlines() if line.startswith("#define PS2_FLUSH()"))
        self.assertIn("PS2_CG_LO(ctx, 4) = gpr4;", flush)
        self.assertIn("PS2_CG_HI(ctx, 2) = gprh2;", flush)
        self.assertNotIn("PS2_CG_LO(ctx, 5)", flush)  # only read
        self.assertNotIn("PS2_CG_LO(ctx, 16)", flush)

    def test_register_zero(self):
        out, _ = rewrite("    // 0x100000: 0x0  daddu $zero\n    SET_GPR_U64(ctx, 0, GPR_U64(ctx, 4) + READ64(4u));\n")
        self.assertIn("PS2_DISCARD( L_GPR_U64(4) + L_READ64(4u));", out)  # the load still happens
        self.assertNotIn("PS2_CG_LO(ctx, 4) = gpr4", out)  # nothing written

    def test_label_inside_a_block_keeps_the_function_classic(self):
        body = "    {\nlabel_100000:\n        SET_GPR_U32(ctx, 4, 1);\n    }\n"
        out, stats = rewrite(body)
        self.assertEqual(stats.classic_label_in_block, 1)
        self.assertEqual(out, HEAD + OPEN + body + "}\n")

    def test_unknown_ctx_use_is_synced(self):
        out, stats = rewrite("    // 0x100000: 0x0  mfhi\n    SET_GPR_U32(ctx, 4, getRegU32(ctx, 5));\n")
        self.assertEqual(stats.chunks_locals, 0)
        self.assertIn("SET_GPR_U32(ctx, 4, getRegU32(ctx, 5));", out)

    def test_store_trace_and_fast_paths_stay_local(self):
        line = ('    do { uint32_t _value = static_cast<uint32_t>(GPR_U32(ctx, 3)); ps2TraceGuestWrite(rdram, 0xA4C180u, '
                '4u, _value, 0u, "WRITE32", ctx); FAST_WRITE32(0xA4C180u, _value); } while (0);\n')
        out, stats = rewrite("    // 0x100000: 0x0  sw\n" + line)
        self.assertEqual((stats.chunks_locals, stats.chunks_synced), (1, 0))
        self.assertIn("static_cast<uint32_t>(L_GPR_U32(3))", out)


if __name__ == "__main__":
    unittest.main()
