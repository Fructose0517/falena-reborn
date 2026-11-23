import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from project import fix_count_instructions  # noqa: E402

GENERATED = """#include "ps2_runtime.h"

void code_00100000_0x100000(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) {
    switch (ctx->pc) {
        case 0x100008u: goto label_100008;
        default: break;
    }

    // 0x100000: 0x24020001  addiu       $v0, $zero, 0x1
    ctx->pc = 0x100000u;
    // 0x100004: 0x24030002  addiu       $v1, $zero, 0x2
    ctx->pc = 0x100004u;
label_100008:
    // 0x100008: 0x1440fffe  bnez        $v0, . + 4 + (-0x2 << 2)
    ctx->pc = 0x100008u;
    {
        const bool branch_taken_0x100008 = (GPR_U64(ctx, 2) != GPR_U64(ctx, 0));
        // 0x10000c: 0x2442ffff  addiu       $v0, $v0, -0x1 (Delay Slot)
        if (branch_taken_0x100008) {
            ctx->pc = 0x100008u;
            if (runtime->eeCheckpointDue()) {
                return;
            }
            goto label_100008;
        }
    }
    ctx->pc = 0x100010u;
    // 0x100010: 0x3e00008  jr          $ra
    // 0x100014: 0x0  nop
}
"""


class InstructionCountTest(unittest.TestCase):
    def test_blocks_get_their_instruction_counts(self):
        out, blocks = fix_count_instructions(GENERATED)
        self.assertEqual(blocks, 3)
        lines = out.split("\n")
        counts = [line.strip() for line in lines if "g_suikodenEeInstructions +=" in line]
        # entry (2 instructions), loop head (branch + delay slot), fall-through (jr + nop)
        self.assertEqual(counts, ["g_suikodenEeInstructions += 2u;",
                                  "g_suikodenEeInstructions += 2u;",
                                  "g_suikodenEeInstructions += 2u;"])
        self.assertEqual(lines[lines.index("label_100008:") + 1].strip(), "g_suikodenEeInstructions += 2u;")
        self.assertIn("extern uint32_t g_suikodenEeInstructions;\nvoid code_00100000", out)
        # The increments sit after the resume switch, so a resumed loop counts from its label.
        self.assertLess(out.index("default: break;"), out.index("g_suikodenEeInstructions += 2u;"))

    def test_no_function_is_left_alone(self):
        self.assertEqual(fix_count_instructions("// nothing here\n"), ("// nothing here\n", 0))


if __name__ == "__main__":
    unittest.main()
