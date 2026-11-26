"""Check the corrected MMI permutation macros in tools/cmake/mmi-macros.cmake against
the R5900 instruction definitions, by compiling them with the host C compiler."""

import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]

PROGRAM = r"""
#include <emmintrin.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
%s
static void dump(const char *name, __m128i v) {
    uint16_t h[8]; _mm_storeu_si128((__m128i *)h, v);
    printf("%%s", name);
    for (int i = 0; i < 8; ++i) printf(" %%04x", h[i]);
    printf("\n");
}
int main(void) {
    /* halfword i of rs = 0x10+i, of rt = 0x20+i */
    __m128i rs = _mm_setr_epi16(0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17);
    __m128i rt = _mm_setr_epi16(0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27);
    dump("PEXEW", PS2_PEXEW(rt));
    dump("PROT3W", PS2_PROT3W(rt));
    dump("PEXEH", PS2_PEXEH(rt));
    dump("PINTH", PS2_PINTH(rs, rt));
    dump("PINTEH", PS2_PINTEH(rs, rt));
    printf("CVT %%d %%d %%d %%d %%d\n", FPU_CVT_W_S(255.6f), FPU_CVT_W_S(-1.5f), FPU_CVT_W_S(0.9999f),
           FPU_CVT_W_S(3.0e9f), FPU_CVT_W_S(-3.0e9f));
    return 0;
}
"""


def words(halfwords):
    return [halfwords[2 * i:2 * i + 2] for i in range(4)]


def flatten(ws):
    return [h for w in ws for h in w]


class MmiMacroTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "needs a host C compiler")
    def test_permutations_match_r5900(self):
        text = (ROOT / "tools" / "cmake" / "mmi-macros.cmake").read_text()
        defines = "\n".join(m.group(1) for m in re.finditer(r'set\(SUIKODEN_MMI_\w+ "(#define [^"]+)"\)', text))
        self.assertEqual(defines.count("#define"), 5)
        cvt_fn = re.search(r'set\(SUIKODEN_FPU_CVT_W_S_FN \[=\[(.*?)\]=\]\)', text, re.S).group(1)
        cvt_def = re.search(r'set\(SUIKODEN_FPU_CVT_W_S "(#define [^"]+)"\)', text).group(1)
        defines += "\n" + cvt_fn.replace("static_cast<int32_t>(value)", "(int32_t)(value)").replace(
            "std::memcpy", "memcpy") + "\n" + cvt_def
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "mmi.c"
            exe = pathlib.Path(tmp) / "mmi"
            src.write_text(PROGRAM % defines)
            subprocess.run(["cc", "-msse2", "-o", str(exe), str(src)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
        got = {line.split()[0]: [int(x, 16) for x in line.split()[1:]] for line in out.splitlines()
               if not line.startswith("CVT")}
        cvt = [int(x) for x in next(l for l in out.splitlines() if l.startswith("CVT")).split()[1:]]
        # CVT.W.S truncates toward zero and saturates.
        self.assertEqual(cvt, [255, -1, 0, 2147483647, -2147483648])
        rs = list(range(0x10, 0x18))
        rt = list(range(0x20, 0x28))
        w = words(rt)
        expected = {
            # PEXEW: exchange words 0 and 2; words 1 and 3 unchanged.
            "PEXEW": flatten([w[2], w[1], w[0], w[3]]),
            # PROT3W: rotate words 0-2 (rd.w0=rt.w1, w1=rt.w2, w2=rt.w0); w3 unchanged.
            "PROT3W": flatten([w[1], w[2], w[0], w[3]]),
            # PEXEH: within each doubleword exchange halfwords 0 and 2.
            "PEXEH": [rt[2], rt[1], rt[0], rt[3], rt[6], rt[5], rt[4], rt[7]],
            # PINTH: lower halfwords of rt interleaved with upper halfwords of rs.
            "PINTH": [rt[0], rs[4], rt[1], rs[5], rt[2], rs[6], rt[3], rs[7]],
            # PINTEH: even halfwords of rt interleaved with even halfwords of rs.
            "PINTEH": [rt[0], rs[0], rt[2], rs[2], rt[4], rs[4], rt[6], rs[6]],
        }
        for name, value in expected.items():
            self.assertEqual(got[name], value, name)


if __name__ == "__main__":
    unittest.main()
