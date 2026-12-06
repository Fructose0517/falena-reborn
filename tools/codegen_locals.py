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
GOTO = re.compile(r"goto\s+(label_\w+)\s*;")
STRING = re.compile(r'"(?:[^"\\]|\\.)*"')
COMMENT = re.compile(r"//[^\n]*")
# ctx passed on for its own use only: the store trace (pc and ra in a debug watch) and the runtime's
# load / store slow paths (exceptions; they never read the GPRs).
SAFE_CTX = re.compile(r'"WRITE\d+", ctx\)|runtime->(?:Load|Store)\d+\(rdram, ctx,')
RUNTIME_CALL = re.compile(r"runtime->(\w+)")
SAFE_RUNTIME = {"eeCheckpointDue"} | {f"{op}{bits}" for op in ("Load", "Store") for bits in (8, 16, 32, 64, 128)}

# Guest calls through the full dispatch -> suikodenCallGuest (runtime/suikoden5_cg.h).
DISPATCH_CALL = re.compile(r'runtime->dispatchGuestBranch\(rdram, ctx, ([^,()]+), ([^,()]+), ([^,()]+), '
                           r'(PS2Runtime::GuestBranchKind::(?:DirectCall|IndirectCall)), ("JALR?")\)')
DIRECT_CALL = r"suikodenCallGuest(rdram, ctx, runtime, \1, \2, \3, \4, \5)"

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
    direct_calls: int = 0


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


LOCAL_READ = re.compile(r"\bL_GPR_(U32|S32|U64|S64|VEC)\((\d+)\)")
LOCAL_WRITE = re.compile(r"\bL_SET_GPR_(U32|S32|ZE32|U64|S64|VEC)\((\d+),")
FLUSH_HERE = "@@CG_FLUSH@@"
RELOAD_AT = re.compile(r"@@CG_RELOAD:(\w+)@@")
NEXT = "@next"


def slots(match: re.Match) -> int:
    """Bit mask of a register access: bit r for the low 64 bits, bit 32 + r for the upper 64."""
    reg = int(match.group(2))
    if reg == 0:
        return 0
    return (1 << reg) | ((1 << (32 + reg)) if match.group(1) == "VEC" else 0)


def mask_of(pattern: re.Pattern, text: str) -> int:
    mask = 0
    for match in pattern.finditer(code_only(text)):
        mask |= slots(match)
    return mask


def definite_writes(text: str) -> int:
    """Registers the chunk always writes before it can leave: setters that start a statement at
    depth 0, before any goto or return."""
    mask = 0
    depth = 0
    for line in text.splitlines():
        code = code_only(line)
        if re.search(r"\bgoto\b|\breturn\b", code):
            break
        if depth == 0 and code.lstrip().startswith("L_SET_GPR_"):
            match = LOCAL_WRITE.match(code.lstrip())
            if match:
                mask |= slots(match)
        depth += code.count("{") - code.count("}")
    return mask


@dataclass
class Node:
    kind: str  # "label", "locals" or "sync"
    text: str
    label: str = ""
    reads: int = 0
    writes: int = 0
    kills: int = 0
    targets: list[str] = field(default_factory=list)
    checkpoint: bool = False


def flush_code(mask: int) -> str:
    parts = []
    for r in range(1, 32):
        if mask >> r & 1:
            parts.append(f"PS2_CG_SET_LO(ctx, {r}, gpr{r});")
        if mask >> (32 + r) & 1:
            parts.append(f"PS2_CG_SET_HI(ctx, {r}, gprh{r});")
    return " ".join(parts)


def reload_code(mask: int) -> str:
    parts = []
    for r in range(1, 32):
        if mask >> r & 1:
            parts.append(f"gpr{r} = PS2_CG_LO(ctx, {r});")
        if mask >> (32 + r) & 1:
            parts.append(f"gprh{r} = PS2_CG_HI(ctx, {r});")
    return " ".join(parts)


def analyse(nodes: list[Node]) -> tuple[list[int], list[int], int]:
    """dirty_in per node (registers that may differ from ctx: written since the last write-back),
    live_in per node (registers whose local value may be read, by code or by a later write-back,
    before they are written), and the dirty set at the function's end. The graph: each node to the
    next (conservative), and to the labels its gotos name."""
    count = len(nodes)
    index = {node.label: i for i, node in enumerate(nodes) if node.kind == "label"}
    succ = []
    for i, node in enumerate(nodes):
        out = [i + 1] if i + 1 < count else []
        out += [index[t] for t in node.targets if t in index]
        succ.append(out)
    preds: list[list[int]] = [[] for _ in nodes]
    for i, out in enumerate(succ):
        for j in out:
            preds[j].append(i)

    def dirty_out(i: int, dirty_in: int) -> int:
        node = nodes[i]
        if node.kind == "sync":
            return 0
        return dirty_in | node.writes

    dirty = [0] * count
    changed = True
    while changed:
        changed = False
        for i in range(count):
            value = 0
            for p in preds[i]:
                value |= dirty_out(p, dirty[p])
            if value != dirty[i]:
                dirty[i] = value
                changed = True
    end_dirty = dirty_out(count - 1, dirty[count - 1]) if count else 0

    def uses(i: int) -> int:
        node = nodes[i]
        if node.kind == "sync":
            return dirty[i]  # its write-back reads them
        value = node.reads
        if node.checkpoint:
            value |= dirty[i] | node.writes
        return value

    live = [0] * count
    changed = True
    while changed:
        changed = False
        for i in reversed(range(count)):
            node = nodes[i]
            out = 0
            for j in succ[i]:
                out |= live[j]
            if i == count - 1:
                out |= end_dirty  # the final write-back
            if node.kind == "sync":
                value = uses(i)  # everything after it is reloaded as needed
            else:
                value = uses(i) | (out & ~node.kills)
            if value != live[i]:
                live[i] = value
                changed = True
    return dirty, live, end_dirty


def rewrite_function(header: str, body: list[str], stats: Stats) -> str:
    """header: the 'void name(...) {' line; body: the lines up to (not including) the closing '}'."""
    classic = header + "".join(body) + "}\n"
    chunks = split_chunks(body)
    if chunks is None:
        stats.classic_label_in_block += 1
        return classic
    use = Usage()
    nodes: list[Node] = []
    for kind, text in chunks:
        if kind == "label":
            nodes.append(Node("label", text, label=text.strip().rstrip(":")))
            continue
        if not needs_sync(text):
            checkpoint = CHECKPOINT.search(text) is not None
            rewritten = rewrite_macros(
                CHECKPOINT.sub("if (runtime->eeCheckpointDue()) { " + FLUSH_HERE + " return; }", text), use)
            if rewritten is not None:
                nodes.append(Node("locals", rewritten, reads=mask_of(LOCAL_READ, rewritten),
                                  writes=mask_of(LOCAL_WRITE, rewritten), kills=definite_writes(rewritten),
                                  targets=GOTO.findall(rewritten), checkpoint=checkpoint))
                continue
        nodes.append(Node("sync", text, targets=GOTO.findall(text)))
    if not use.used:
        stats.classic_no_registers += 1
        return classic
    dirty, live, end_dirty = analyse(nodes)
    declared = 0  # the locals the function has (a write-back or reload never names another)
    for r in use.used:
        declared |= 1 << r
    for r in use.hi_used:
        declared |= 1 << (32 + r)
    dirty = [d & declared for d in dirty]
    live = [v & declared for v in live]
    end_dirty &= declared
    index = {node.label: i for i, node in enumerate(nodes) if node.kind == "label"}

    def live_at(target: str, i: int) -> int:
        if target == NEXT:
            return live[i + 1] if i + 1 < len(nodes) else 0
        return live[index[target]] if target in index else declared  # (an unknown label: all)

    out: list[str] = []
    locals_chunks = synced = 0
    for i, node in enumerate(nodes):
        if node.kind == "label":
            out.append(node.text)
        elif node.kind == "locals":
            locals_chunks += 1
            out.append(node.text.replace(FLUSH_HERE, flush_code((dirty[i] | node.writes) & declared)))
        else:
            synced += 1
            flush = flush_code(dirty[i])
            if flush:
                out.append(f"    {flush}\n")

            def goto(match: re.Match, i: int = i) -> str:
                reload = reload_code(live_at(match.group(1), i))
                return f"{{ {reload} goto {match.group(1)}; }}" if reload else match.group(0)

            out.append(GOTO.sub(goto, node.text))
            reload = reload_code(live_at(NEXT, i))
            if reload:
                out.append(f"    {reload}\n")
    stats.rewritten += 1
    stats.chunks_locals += locals_chunks
    stats.chunks_synced += synced
    entry = live[0] if nodes else 0
    prologue = []
    for r in sorted(use.used):
        value = f"PS2_CG_LO(ctx, {r})" if entry >> r & 1 else "0"
        prologue.append(f"    uint64_t gpr{r} = {value};\n")
        if r in use.hi_used:
            value = f"PS2_CG_HI(ctx, {r})" if entry >> (32 + r) & 1 else "0"
            prologue.append(f"    uint64_t gprh{r} = {value};\n")
    prologue.append("    constexpr uint64_t gpr0 = 0, gprh0 = 0; (void)gpr0; (void)gprh0;\n")
    tail = flush_code(end_dirty)
    return header + "".join(prologue) + "".join(out) + (f"    {tail}\n" if tail else "") + "}\n"


def rewrite_file(text: str, stats: Stats, direct_calls: bool = True) -> str:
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
    result = "".join(out)
    if direct_calls:
        result, calls = DISPATCH_CALL.subn(DIRECT_CALL, result)
        stats.direct_calls += calls
        found = found or calls > 0
    if not found:
        return text
    anchor = '#include "ps2_runtime.h"\n'
    if anchor not in result:
        raise ValueError("no ps2_runtime.h include to put suikoden5_cg.h after")
    return result.replace(anchor, anchor + '#include "suikoden5_cg.h"\n', 1)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path, nargs="?")
    parser.add_argument("--stats", action="store_true", help="rewrite in memory and print counts only")
    parser.add_argument("--no-direct-calls", action="store_true", help="keep guest calls on the full dispatch")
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
        new = rewrite_file(text, stats, direct_calls=not args.no_direct_calls)
        stats.files += 1
        if args.dest is not None and new != text:
            path.write_text(new, encoding="utf-8")
    print(f"files {stats.files}, functions {stats.functions}: rewritten {stats.rewritten}, classic "
          f"{stats.classic_label_in_block} (label inside a block) + {stats.classic_no_registers} (no registers); "
          f"chunks: {stats.chunks_locals} locals, {stats.chunks_synced} synced; direct calls {stats.direct_calls}")


if __name__ == "__main__":
    main()
