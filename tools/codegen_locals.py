#!/usr/bin/env python3
"""Register-locals rewrite of translated code (DEVLOG "Game thread: register locals").

Each translated function keeps the guest GPRs it uses in C++ locals (runtime/suikoden5_cg.h)
instead of reading and writing ctx->r[] for every instruction. Adapted from God of War's PS2Recomp
patch 08 (Vnnc1/gow-native-pc, from KillzoneRecomp's patch 0017), but done here as a pass over the
finished text: tools/project.py fix_generated_tree runs rewrite_file last on every translated file
(main program and overlays), so the R5900 rewrites keep working on the classic form and nothing is
added to the PS2Recomp patch series. SUIKODEN_CODEGEN=classic at recompile time leaves it out
(diagnostics).

A function body is cut into chunks at depth 0: one per label, one per top-level instruction (from
its "// 0x..." comment to the next one; a branch with its delay slot is one chunk). A chunk that only
computes is rewritten to the locals macros. A chunk that hands ctx to other code (guest calls,
returns, syscalls, stubs, runtime calls other than loads, stores and the loop checkpoint) stays
classic between PS2_FLUSH() and PS2_RELOAD(), and its gotos reload first. The loop checkpoint
writes the registers back only when it returns. ctx->pc stores are left as they are. A function
with a label inside a block, or with no register use, stays classic.

By hand, on a classic tree (SUIKODEN_CODEGEN=classic), e.g. for an A/B build with
build-windows.ps1 -GeneratedDir:
  tools/codegen_locals.py SRC DST      copy SRC to DST (a new folder) with every .cpp rewritten
  tools/codegen_locals.py --stats SRC  rewrite in memory, print counts only
"""
from __future__ import annotations

import argparse
import re
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

FUNCTION_START = re.compile(r"^void (\w+)\(uint8_t\* rdram, R5900Context\* ctx, PS2Runtime \*runtime\) \{$")
LABEL_LINE = re.compile(r"^label_\w+:\s*$")
INSTRUCTION_COMMENT = re.compile(r"^    // 0x[0-9a-f]+: ")
CHECKPOINT = re.compile(r"if \(runtime->eeCheckpointDue\(\)\) \{\s*return;\s*\}")
CHECKPOINT_LOCALS = "if (runtime->eeCheckpointDue()) { PS2_FLUSH(); return; }"
GOTO = re.compile(r"goto\s+(label_\w+)\s*;")
STRING = re.compile(r'"(?:[^"\\]|\\.)*"')
COMMENT = re.compile(r"//[^\n]*")
# ctx passed on for its own use only: the store trace (pc and ra in a debug watch) and the runtime's
# load / store slow paths (exceptions; they never read the GPRs).
SAFE_CTX = re.compile(r'"WRITE\d+", ctx\)|runtime->(?:Load|Store)\d+\(rdram, ctx,')
RUNTIME_CALL = re.compile(r"runtime->(\w+)")
SAFE_RUNTIME = {"eeCheckpointDue"} | {f"{op}{bits}" for op in ("Load", "Store") for bits in (8, 16, 32, 64, 128)}

GPR_GET = {"GPR_U32", "GPR_S32", "GPR_U64", "GPR_S64", "GPR_VEC"}
GPR_SET = {"SET_GPR_U32", "SET_GPR_S32", "SET_GPR_ZE32", "SET_GPR_U64", "SET_GPR_S64", "SET_GPR_VEC"}
READS = {"READ8", "READ16", "READ32", "READ64", "READ128"}
IDENT = re.compile(r"[A-Za-z_]\w*")
MACRO_ARGS = re.compile(r"\(\s*ctx\s*,\s*(\d+)\s*([,)])")


@dataclass
class Usage:
    used: set[int] = field(default_factory=set)
    written: set[int] = field(default_factory=set)
    hi_used: set[int] = field(default_factory=set)
    hi_written: set[int] = field(default_factory=set)

    def merge(self, other: "Usage") -> None:
        self.used |= other.used
        self.written |= other.written
        self.hi_used |= other.hi_used
        self.hi_written |= other.hi_written


@dataclass
class Stats:
    files: int = 0
    functions: int = 0
    rewritten: int = 0
    classic_label_in_block: int = 0
    classic_no_registers: int = 0
    chunks_locals: int = 0
    chunks_synced: int = 0


def code_only(text: str) -> str:
    return STRING.sub('""', COMMENT.sub("", text))


def brace_delta(line: str) -> int:
    code = code_only(line)
    return code.count("{") - code.count("}")


def rewrite_macros(text: str, use: Usage) -> str | None:
    """GPR_U32(ctx, 4) -> L_GPR_U32(4), SET_GPR_S32(ctx, 4, v) -> L_SET_GPR_S32(4, v) (register 0:
    PS2_DISCARD(v)), READ32(a) -> L_READ32(a). None when a macro has a form this does not know."""
    out: list[str] = []
    local = Usage()
    pos = 0
    for match in IDENT.finditer(text):
        name = match.group(0)
        if match.start() < pos:
            continue
        if name in READS:
            out.append(text[pos:match.start()] + "L_" + name)
            pos = match.end()
            continue
        if name not in GPR_GET and name not in GPR_SET:
            continue
        args = MACRO_ARGS.match(text, match.end())
        if not args:
            return None
        reg = int(args.group(1))
        if reg > 31:
            return None
        vec = name.endswith("VEC")
        out.append(text[pos:match.start()])
        if name in GPR_SET:
            if args.group(2) != ",":
                return None
            if reg == 0:
                out.append("PS2_DISCARD(")
            else:
                out.append(f"L_{name}({reg}, ")
                local.used.add(reg)
                local.written.add(reg)
                if vec:
                    local.hi_used.add(reg)
                    local.hi_written.add(reg)
        else:
            if args.group(2) != ")":
                return None
            out.append(f"L_{name}({reg})")
            if reg != 0:
                local.used.add(reg)
                if vec:
                    local.hi_used.add(reg)
        pos = args.end()  # a setter's value follows; its closing parenthesis stays
    out.append(text[pos:])
    result = "".join(out)
    if "ctx->r[" in result:
        return None
    use.merge(local)
    return result


def needs_sync(text: str) -> bool:
    """Does the chunk hand ctx (its GPRs) to other code, or leave the function?"""
    # (the safe uses first: the trace's operation name is a string, which code_only blanks)
    code = code_only(SAFE_CTX.sub("", CHECKPOINT.sub("", text)))
    if re.search(r"\breturn\b|\bthrow\b|ctx->r\b|ps2_stubs::|ps2_syscalls::", code):
        return True
    if any(call not in SAFE_RUNTIME for call in RUNTIME_CALL.findall(code)):
        return True
    rest = code
    rest = re.sub(r"\b(?:" + "|".join(sorted(GPR_GET | GPR_SET)) + r")\s*\(\s*ctx\s*,", "(", rest)
    return re.search(r"\bctx\b(?!\s*->)", rest) is not None


def split_chunks(body: list[str]) -> list[tuple[str, str]] | None:
    """(kind, text) chunks of a function body; None when a label sits inside a block."""
    chunks: list[tuple[str, str]] = []
    current: list[str] = []
    depth = 0

    def close() -> None:
        if current:
            chunks.append(("code", "".join(current)))
            current.clear()

    for line in body:
        if LABEL_LINE.match(line):
            if depth != 0:
                return None
            close()
            chunks.append(("label", line))
            continue
        if depth == 0 and INSTRUCTION_COMMENT.match(line):
            close()
        current.append(line)
        depth += brace_delta(line)
        if depth < 0:
            return None
    close()
    return chunks if depth == 0 else None


def rewrite_function(header: str, body: list[str], stats: Stats) -> str:
    """header: the 'void name(...) {' line; body: the lines up to (not including) the closing '}'."""
    classic = header + "".join(body) + "}\n"
    chunks = split_chunks(body)
    if chunks is None:
        stats.classic_label_in_block += 1
        return classic
    use = Usage()
    out: list[str] = []
    locals_chunks = synced = 0
    for kind, text in chunks:
        if kind == "label":
            out.append(text)
            continue
        if not needs_sync(text):
            rewritten = rewrite_macros(CHECKPOINT.sub(CHECKPOINT_LOCALS, text), use)
            if rewritten is not None:
                out.append(rewritten)
                locals_chunks += 1
                continue
        synced += 1
        out.append("    PS2_FLUSH();\n")
        out.append(GOTO.sub(r"{ PS2_RELOAD(); goto \1; }", text))
        out.append("    PS2_RELOAD();\n")
    if not use.used:
        stats.classic_no_registers += 1
        return classic
    stats.rewritten += 1
    stats.chunks_locals += locals_chunks
    stats.chunks_synced += synced
    regs = sorted(use.used)
    prologue = []
    for r in regs:
        prologue.append(f"    uint64_t gpr{r} = PS2_CG_LO(ctx, {r});\n")
        if r in use.hi_used:
            prologue.append(f"    uint64_t gprh{r} = PS2_CG_HI(ctx, {r});\n")
    prologue.append("    constexpr uint64_t gpr0 = 0, gprh0 = 0; (void)gpr0; (void)gprh0;\n")
    flush = " ".join(
        f"PS2_CG_LO(ctx, {r}) = gpr{r};" + (f" PS2_CG_HI(ctx, {r}) = gprh{r};" if r in use.hi_written else "")
        for r in sorted(use.written))
    reload = " ".join(
        f"gpr{r} = PS2_CG_LO(ctx, {r});" + (f" gprh{r} = PS2_CG_HI(ctx, {r});" if r in use.hi_used else "")
        for r in regs)
    prologue.append(f"#define PS2_FLUSH() do {{ {flush} }} while (0)\n")
    prologue.append(f"#define PS2_RELOAD() do {{ {reload} }} while (0)\n")
    return (header + "".join(prologue) + "".join(out) + "    PS2_FLUSH();\n}\n"
            "#undef PS2_FLUSH\n#undef PS2_RELOAD\n")


def rewrite_file(text: str, stats: Stats) -> str:
    lines = text.splitlines(keepends=True)
    out: list[str] = []
    i = 0
    found = False
    while i < len(lines):
        if FUNCTION_START.match(lines[i].rstrip("\r\n")):
            end = i + 1
            while end < len(lines) and lines[end].rstrip("\r\n") != "}":
                end += 1
            if end == len(lines):
                raise ValueError(f"function at line {i + 1} has no closing brace")
            stats.functions += 1
            before = stats.rewritten
            out.append(rewrite_function(lines[i], lines[i + 1:end], stats))
            found = found or stats.rewritten != before
            i = end + 1
            continue
        out.append(lines[i])
        i += 1
    if not found:
        return text
    result = "".join(out)
    anchor = '#include "ps2_runtime.h"\n'
    if anchor not in result:
        raise ValueError("no ps2_runtime.h include to put suikoden5_cg.h after")
    return result.replace(anchor, anchor + '#include "suikoden5_cg.h"\n', 1)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path, nargs="?")
    parser.add_argument("--stats", action="store_true", help="rewrite in memory and print counts only")
    args = parser.parse_args()
    if not args.stats and args.dest is None:
        parser.error("DEST is required without --stats")
    if args.dest is not None and args.dest.exists():
        sys.exit(f"{args.dest} exists; remove it or choose another folder")
    stats = Stats()
    if args.dest is not None:
        shutil.copytree(args.source, args.dest)
    root = args.dest if args.dest is not None else args.source
    for path in sorted(root.rglob("*.cpp")):
        text = path.read_text(encoding="utf-8")
        new = rewrite_file(text, stats)
        stats.files += 1
        if args.dest is not None and new != text:
            path.write_text(new, encoding="utf-8")
    print(f"files {stats.files}, functions {stats.functions}: rewritten {stats.rewritten}, classic "
          f"{stats.classic_label_in_block} (label inside a block) + {stats.classic_no_registers} (no registers); "
          f"chunks: {stats.chunks_locals} locals, {stats.chunks_synced} synced")


if __name__ == "__main__":
    main()
