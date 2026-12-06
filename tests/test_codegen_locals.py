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
    def test_prologue_loads_only_registers_read_before_written(self):
        out, stats = rewrite(BODY)
        self.assertEqual(stats.rewritten, 1)
        self.assertIn('#include "ps2_runtime.h"\n#include "suikoden5_cg.h"\n', out)
        for reg in (2, 4, 5):
            self.assertIn(f"    uint64_t gpr{reg} = PS2_CG_LO(ctx, {reg});\n", out)
        self.assertIn("    uint64_t gpr31 = 0;\n", out)  # written by the JAL before any read
        self.assertNotIn("gpr16 =", out)  # used only in the classic delay slot of the call
        self.assertNotIn("gprh4", out)
        # the prologue comes before the resume switch (no goto skips the declarations)
        self.assertLess(out.index("uint64_t gpr2"), out.index("switch (ctx->pc)"))

    def test_computing_chunks_use_locals(self):
        out, _ = rewrite(BODY)
        self.assertIn("L_SET_GPR_S32(4,  (int32_t)ADD32(L_GPR_U32(4), 1));", out)
        self.assertIn("L_SET_GPR_VEC(2,  L_READ128(ADD32(L_GPR_U32(5), 0)));", out)
        self.assertIn("(L_GPR_U64(4) != L_GPR_U64(5))", out)

    def test_checkpoint_writes_back_only_when_it_returns(self):
        out, _ = rewrite(BODY)
        self.assertIn("if (runtime->eeCheckpointDue()) { PS2_CG_SET_LO(ctx, 2, gpr2); PS2_CG_SET_HI(ctx, 2, gprh2); "
                      "PS2_CG_SET_LO(ctx, 4, gpr4); return; }", out)
        self.assertIn("            goto label_100000;\n", out)  # the loop itself writes nothing back

    def test_call_writes_back_what_changed(self):
        out, stats = rewrite(BODY)
        self.assertIn("    PS2_CG_SET_LO(ctx, 2, gpr2); PS2_CG_SET_HI(ctx, 2, gprh2); PS2_CG_SET_LO(ctx, 4, gpr4); "
                      "PS2_CG_SET_LO(ctx, 31, gpr31);\n    // 0x100010", out)
        self.assertNotIn("PS2_CG_SET_LO(ctx, 5,", out)  # only read: never written back
        self.assertIn("SET_GPR_U64(ctx, 4, (uint64_t)GPR_U64(ctx, 16)", out)  # the delay slot, classic
        self.assertIn("const uint32_t jumpTarget = GPR_U32(ctx, 31);", out)  # the return, classic
        # nothing after the call reads a local: no reload, the goto stays plain
        call = out.index("suikodenCallGuest")
        self.assertNotIn("= PS2_CG_LO(ctx", out[call:])
        self.assertIn("if (GPR_U32(ctx, 2) == 0u) goto label_100010;", out)
        self.assertGreaterEqual(stats.chunks_synced, 2)

    def test_reload_after_a_call_names_the_registers_read_next(self):
        body = ("    // 0x100000: 0x0  jal\n"
                "    SET_GPR_U32(ctx, 31, 0x100008u);\n"
                "    if (!runtime->dispatchGuestBranch(rdram, ctx, 0x200000u, 0x100000u, 0x100008u, "
                "PS2Runtime::GuestBranchKind::DirectCall, \"JAL\")) {\n        return;\n    }\n"
                "    // 0x100008: 0x0  addu\n"
                "    SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16) + GPR_U64(ctx, 17));\n"
                "    // 0x10000c: 0x0  addu\n"
                "    SET_GPR_U64(ctx, 5, GPR_U64(ctx, 4));\n")
        out, _ = rewrite(body)
        self.assertIn("    gpr16 = PS2_CG_LO(ctx, 16); gpr17 = PS2_CG_LO(ctx, 17);\n", out)
        self.assertNotIn("gpr4 = PS2_CG_LO", out)  # written before it is read
        self.assertTrue(out.endswith("    PS2_CG_SET_LO(ctx, 4, gpr4); PS2_CG_SET_LO(ctx, 5, gpr5);\n}\n"))

    def test_goto_out_of_a_call_reloads_for_its_target(self):
        body = ("    // 0x100000: 0x0  jal\n"
                "    if (!runtime->dispatchGuestBranch(rdram, ctx, 0x200000u, 0x100000u, 0x100008u, "
                "PS2Runtime::GuestBranchKind::DirectCall, \"JAL\")) {\n        return;\n    }\n"
                "    if (ctx->pc == 0x100010u) goto label_100010;\n"
                "    // 0x100008: 0x0  addu\n"
                "    SET_GPR_U64(ctx, 4, GPR_U64(ctx, 5));\n"
                "label_100010:\n"
                "    // 0x100010: 0x0  addu\n"
                "    SET_GPR_U64(ctx, 6, GPR_U64(ctx, 7));\n")
        out, _ = rewrite(body)
        # gpr4 too: the final write-back stores it (written on the other path), so it must hold ctx's
        self.assertIn("{ gpr4 = PS2_CG_LO(ctx, 4); gpr7 = PS2_CG_LO(ctx, 7); goto label_100010; }", out)
        self.assertIn("    gpr5 = PS2_CG_LO(ctx, 5); gpr7 = PS2_CG_LO(ctx, 7);\n", out)  # fallthrough

    def test_conditional_write_is_not_a_kill(self):
        # movz-like: the register keeps its old value when the condition fails, so it is loaded
        body = ("    // 0x100000: 0x0  movz\n"
                "    if (GPR_U64(ctx, 6) == 0) SET_GPR_U64(ctx, 4, GPR_U64(ctx, 5));\n"
                "    // 0x100004: 0x0  jr\n"
                "    {\n        ctx->pc = GPR_U32(ctx, 31);\n        return;\n    }\n")
        out, _ = rewrite(body)
        self.assertIn("    uint64_t gpr4 = PS2_CG_LO(ctx, 4);\n", out)
        self.assertIn("PS2_CG_SET_LO(ctx, 4, gpr4);", out)

    def test_guest_calls_go_direct(self):
        out, stats = rewrite(BODY)
        self.assertEqual(stats.direct_calls, 1)
        self.assertIn("if (!suikodenCallGuest(rdram, ctx, runtime, 0x1B1CC0u, 0x10000Cu, 0x100014u, "
                      "PS2Runtime::GuestBranchKind::DirectCall, \"JAL\")) {", out)
        self.assertNotIn("dispatchGuestBranch", out)
        out, stats = cg.rewrite_file(HEAD + OPEN + BODY + "}\n", cg.Stats(), direct_calls=False), None
        self.assertIn("runtime->dispatchGuestBranch(rdram, ctx, 0x1B1CC0u", out)

    def test_register_zero(self):
        out, _ = rewrite("    // 0x100000: 0x0  daddu $zero\n    SET_GPR_U64(ctx, 0, GPR_U64(ctx, 4) + READ64(4u));\n")
        self.assertIn("PS2_DISCARD( L_GPR_U64(4) + L_READ64(4u));", out)  # the load still happens
        self.assertNotIn("PS2_CG_SET_LO(ctx, 4,", out)  # nothing written back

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
