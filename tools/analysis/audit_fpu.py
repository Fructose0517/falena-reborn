"""Audit translated R5900 COP1 instructions in private/generated against the
operand fields of each instruction word (diagnosis; see DEVLOG "SQRT.S").

Usage: python3 tools/analysis/audit_fpu.py [GENERATED_DIR]
Prints per-form counts of matching and mismatching translations and examples.
"""
import collections
import glob
import re
import sys

SITE = re.compile(r'// 0x([0-9a-f]+): 0x([0-9a-f]+) [^\n]*\n((?:(?!    // 0x)[^\n]*\n){0,5})')
F = r'ctx->f\[(\d+)\]'


def expected(word):
    rs = (word >> 21) & 31
    ft, fs, fd, funct = (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31, word & 63
    rt = ft
    if rs == 0x10:
        binop = {0: 'FPU_ADD_S', 1: 'FPU_SUB_S', 2: 'FPU_MUL_S', 3: 'FPU_DIV_S'}
        if funct in binop:
            return funct, rf'{F} = {binop[funct]}\({F}, {F}\)', (fd, fs, ft)
        if funct == 4:
            return funct, rf'{F} = FPU_SQRT_S\({F}\)', (fd, ft)
        unop = {5: 'FPU_ABS_S', 6: 'FPU_MOV_S', 7: 'FPU_NEG_S'}
        if funct in unop:
            return funct, rf'{F} = {unop[funct]}\({F}\)', (fd, fs)
        if funct in (24, 25, 26):
            op = {24: 'FPU_ADD_S', 25: 'FPU_SUB_S', 26: 'FPU_MUL_S'}[funct]
            return funct, rf'FPU_SET_ACC\(ctx, {op}\({F}, {F}\)\)', (fs, ft)
        if funct in (28, 29):
            op = 'FPU_ADD_S' if funct == 28 else 'FPU_SUB_S'
            return funct, rf'{F} = {op}\(ctx->f_acc, FPU_MUL_S\({F}, {F}\)\)', (fd, fs, ft)
        if funct in (30, 31):
            op = 'FPU_ADD_S' if funct == 30 else 'FPU_SUB_S'
            return funct, rf'FPU_SET_ACC\(ctx, {op}\(ctx->f_acc, FPU_MUL_S\({F}, {F}\)\)\)', (fs, ft)
        if funct == 36:
            return funct, rf'FPU_CVT_W_S\({F}\); std::memcpy\(&{F}', (fs, fd)
        if funct in (40, 41):
            op = 'max' if funct == 40 else 'min'
            return funct, rf'{F} = std::{op}\({F}, {F}\)', (fd, fs, ft)
        if funct in (48, 50, 52, 54):
            return funct, rf'FPU_C_\w+\({F}, {F}\)', (fs, ft)
        return funct, None, None
    if rs == 0x14 and funct == 32:
        return 'cvt.s.w', rf'std::memcpy\(&tmp, &{F}, sizeof\(tmp\)\); {F} = FPU_CVT_S_W', (fs, fd)
    if rs == 0:
        return 'mfc1', rf'std::memcpy\(&bits, &{F}, sizeof\(bits\)\); SET_GPR_U32\(ctx, (\d+)', (fs, rt)
    if rs == 4:
        return 'mtc1', rf'GPR_U32\(ctx, (\d+)\); std::memcpy\(&{F}', (rt, fs)
    return ('rs', rs), None, None


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else 'private/generated'
    stats = collections.Counter()
    bad = collections.defaultdict(list)
    for path in glob.glob(f'{root}/*.cpp'):
        text = open(path, encoding='utf-8').read()
        for m in SITE.finditer(text):
            word = int(m.group(2), 16)
            if (word >> 26) != 0x11 or ((word >> 21) & 31) == 0x08:
                continue
            key, pattern, regs = expected(word)
            if pattern is None:
                stats[(key, 'unchecked')] += 1
                continue
            hit = re.search(pattern, m.group(3))
            got = tuple(int(g) for g in hit.groups()) if hit else None
            ok = got == regs
            stats[(key, 'ok' if ok else 'BAD')] += 1
            if not ok and len(bad[key]) < 3:
                bad[key].append((path.split('/')[-1], m.group(1), m.group(2), regs, got))
    for k in sorted(stats, key=str):
        print(k, stats[k])
    for k, v in bad.items():
        for e in v:
            print('BAD', k, e)


if __name__ == '__main__':
    main()
