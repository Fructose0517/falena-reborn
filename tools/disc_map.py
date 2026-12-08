#!/usr/bin/env python3
# adapted from Dawn over Falena's tools/map_addresses.py (MIT)
"""Derive SLES-54087 address lists from the SLUS-21291 lists and both discs.

Only addresses, sizes and mapping evidence are written. Discs are read-only.
Use load_pair(us_dir, eu_dir) for a reusable mapper for runtime addresses.
"""

from __future__ import annotations

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
import csv
from dataclasses import dataclass
from difflib import SequenceMatcher
from functools import cached_property
from pathlib import Path
import struct
import sys
from time import perf_counter

if __package__:
    from .discs import EU, US, verify_elf
    from .overlays import unpack_rom
else:
    from discs import EU, US, verify_elf
    from overlays import unpack_rom

# MIT notice for the adapted MIPS normalization and ELF parsing:
# Copyright (c) 2026 Dawn over Falena contributors
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.


LISTS = Path(__file__).resolve().parents[1] / "address-lists"
BOOT = "instruction-ranges"
REVIEWED_ELF_PAIR = (US.elf_sha256, EU.elf_sha256)
U32 = 0xFFFFFFFF
LOW_MASK = 0xFFFF0000
GP = 28
ADDRESS_ADDITION = (0x09, 0x0D, 0x19)  # ADDIU, ORI, DADDIU
WORD = struct.Struct("<I")
BASE_MASK = 31 << 21
JR_RA = 0x03E00008
ELF_HEADER = struct.Struct("<16sHHIIIIIHHHHHH")
PROGRAM_HEADER = struct.Struct("<8I")
SECTION_HEADER = struct.Struct("<10I")
PT_LOAD, PT_MIPS_REGINFO = 1, 0x70000000
SHT_PROGBITS, SHT_MIPS_REGINFO = 1, 0x70000006
PF_X, SHF_ALLOC_EXEC = 1, 6


class MappingError(ValueError):
    """The input or the available evidence cannot support a mapping."""


def signed16(word):
    return (word & 0x7FFF) - (word & 0x8000)


def branch(word):
    op, rs, rt = word >> 26, (word >> 21) & 31, (word >> 16) & 31
    return (op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17)
            or (op == 1 and rt in (0, 1, 2, 3, 16, 17, 18, 19))
            or (0x10 <= op <= 0x12 and rs == 8))


def memory_op(op):
    # Includes the EE's LQ, SQ, LWC1, SWC1, LQC2 and SQC2.
    return op in (0x1A, 0x1B, 0x1E, 0x1F) or 0x20 <= op <= 0x2E or (
        op in (0x30, 0x31, 0x34, 0x36, 0x37, 0x38, 0x39, 0x3C, 0x3E, 0x3F))


def written_register(word, op, rs, rt):
    if op in (0, 0x1C):
        return (word >> 11) & 31
    if op in (0x10, 0x11, 0x12) and rs <= 3:
        return rt
    if 8 <= op <= 15 or op in (0x18, 0x19, 0x1A, 0x1B, 0x1E, 0x30, 0x34, 0x37, 0x38, 0x3C) or (
            0x20 <= op <= 0x27):
        return rt
    return 0


def low_part(word, op, base):
    if op == 0x0D:  # ORI uses an unsigned immediate.
        return base | (word & 0xFFFF)
    return (base + signed16(word)) & U32


def copied_register(word, op, rs, rt):
    # MOVE can be encoded as OR, ADDU or DADDU with a zero operand.
    if op == 0 and word & 63 in (0x21, 0x25, 0x2D) and (rs == 0 or rt == 0):
        return rs or rt
    return None


def frame_start(word):
    # ADDIU or DADDIU sp, sp, -frame_size.
    return word >> 16 in (0x27BD, 0x67BD) and signed16(word) < 0


def flow_boundary(word):
    return word >> 26 in (2, 3) or (word >> 26 == 0 and word & 63 in (8, 9))


def fp_saved_base(word):
    base = (word >> 21) & 31
    return base if word >> 26 in (0x31, 0x39) and 16 <= base <= 23 else None


@dataclass(eq=False)
class Code:
    base: int
    payload: bytes
    memory: tuple
    gp: int | None = None

    def contains(self, address):
        offset = address - self.base
        return offset % 4 == 0 and 0 <= offset <= len(self.payload) - 4

    @property
    def end(self):
        return self.base + len(self.payload)

    def covers(self, span):
        return self.contains(span.start) and span.end <= self.end

    def word(self, address):
        return WORD.unpack_from(self.payload, address - self.base)[0]

    @cached_property
    def decoded(self):
        """Mask relocation fields and retain decoded address operands in memory."""
        masked = bytearray(self.payload)
        references = {}
        constants = {}
        low, high = min(lo for lo, _ in self.memory), max(hi for _, hi in self.memory)
        delay_slot = False
        for offset, (word,) in enumerate(WORD.iter_unpack(self.payload)):
            op, rs, rt = word >> 26, (word >> 21) & 31, (word >> 16) & 31
            if frame_start(word):
                constants.clear()
            base, origin = constants.get(rs, (None, offset))
            if rs == GP:
                base = self.gp
            elif rs == 0:
                base = 0
            elif offset - origin > 32:
                base = None

            uses_low = memory_op(op) or op in ADDRESS_ADDITION
            address = low_part(word, op, base) if uses_low and base is not None else None
            in_image = address is not None and low <= address < high and any(
                lo <= address < hi for lo, hi in self.memory)
            if in_image:
                references[self.base + 4 * offset] = address

            replacement = word
            if op in (2, 3):
                replacement &= 0xFC000000
            elif op == 15 or (uses_low and (rs == GP or in_image or (rs == 0 and memory_op(op)))):
                replacement &= LOW_MASK
            if replacement != word:
                WORD.pack_into(masked, 4 * offset, replacement)

            dest = written_register(word, op, rs, rt)
            if dest:
                copied = constants.get(copied_register(word, op, rs, rt))
                constants.pop(dest, None)
                if op == 15:
                    constants[dest] = ((word & 0xFFFF) << 16, offset)
                elif op in ADDRESS_ADDITION and address is not None and rs not in (0, GP):
                    constants[dest] = (address, origin)
                elif copied is not None:
                    constants[dest] = copied
            if delay_slot:
                constants.clear()
            delay_slot = flow_boundary(word)
        return bytes(masked), references

    @cached_property
    def branchless(self):
        masked = bytearray(self.decoded[0])
        for offset, (word,) in enumerate(WORD.iter_unpack(self.payload)):
            if branch(word):
                WORD.pack_into(masked, 4 * offset, word & LOW_MASK)
        return bytes(masked)

    def normalized(self, relax_branches):
        return self.branchless if relax_branches else self.decoded[0]

    @cached_property
    def fp_bases_masked(self):
        masked = bytearray(self.decoded[0])
        for offset, (word,) in enumerate(WORD.iter_unpack(self.decoded[0])):
            if fp_saved_base(word) is not None:
                WORD.pack_into(masked, offset * 4, word & ~BASE_MASK)
        return bytes(masked)


def startup_gp(code, entry):
    """Recognize a split immediate initializing gp near the ELF entry."""
    constants = {0: 0}
    stop = min(code.base + len(code.payload), entry + 0x800)
    for address in range(entry, stop, 4):
        word = code.word(address)
        op, rs, rt = word >> 26, (word >> 21) & 31, (word >> 16) & 31
        dest = written_register(word, op, rs, rt)
        if not dest:
            continue
        base = constants.get(rs)
        copied = constants.get(copied_register(word, op, rs, rt))
        constants.pop(dest, None)
        if op == 15:
            constants[rt] = (word & 0xFFFF) << 16
        elif op in ADDRESS_ADDITION and base is not None:
            constants[rt] = low_part(word, op, base)
        elif copied is not None:
            constants[dest] = copied
        if dest == GP and op != 15 and constants.get(GP):
            return constants[GP]
    return None


def headers(data, header, offset, stride, count):
    if count and (stride < header.size or offset + stride * count > len(data)):
        raise MappingError("Truncated ELF header table.")
    return [header.unpack_from(data, offset + stride * i) for i in range(count)]


def elf_fixed_addresses(data, gp, slot):
    """Read the entry and overlay limit from the same ELF that supplied gp and the slot."""
    header = ELF_HEADER.unpack_from(data)
    loads = [segment for segment in headers(data, PROGRAM_HEADER, header[5], header[9], header[10])
             if segment[0] == PT_LOAD]
    limits = {addr + mem for _, _, addr, _, _, mem, _, _ in loads if addr == slot and mem}
    heaps = {addr for _, _, addr, _, size, mem, _, _ in loads if size == mem == 0}
    if len(limits) != 1 or not limits <= heaps:
        raise MappingError("ELF overlay segment does not end at the heap segment.")
    return {
        ("code", header[4]): ("entry", "ELF entry point"),
        ("data", gp): ("gp", "verified boot gp"),
        ("data", slot): ("overlay_load", "verified ELF overlay slot"),
        ("data", next(iter(limits))): ("overlay_limit", "ELF overlay segment end / heap start"),
    }


def read_elf(data):
    if len(data) < ELF_HEADER.size:
        raise MappingError("Truncated ELF header.")
    (ident, _, machine, _, entry, phoff, shoff, _, _, phsize, phnum, shsize,
     shnum, shstrndx) = ELF_HEADER.unpack_from(data)
    if ident[:7] != b"\x7fELF\x01\x01\x01" or machine != 8:
        raise MappingError("Expected a little-endian 32-bit MIPS ELF.")
    programs = headers(data, PROGRAM_HEADER, phoff, phsize, phnum)
    sections = headers(data, SECTION_HEADER, shoff, shsize, shnum)
    loads = [(off, addr, size, mem, flags) for kind, off, addr, _, size, mem, flags, _ in programs
             if kind == PT_LOAD]
    if not loads or any(off + size > len(data) or size > mem or addr + mem > U32 + 1
                        for off, addr, size, mem, _ in loads):
        raise MappingError("Invalid ELF load segments.")
    memory = tuple((addr, addr + mem) for _, addr, _, mem, _ in loads if mem)

    # Some EE ELFs mark a whole segment executable, including its data and the
    # empty overlay slot. Prefer executable sections backed by PT_LOAD bytes.
    spans = [(off, addr, size) for _, kind, flags, addr, off, size, *_ in sections
             if kind == SHT_PROGBITS and size and flags & SHF_ALLOC_EXEC == SHF_ALLOC_EXEC
             and any(addr - va == off - start and 0 <= off - start <= length - size
                     for start, va, length, _, _ in loads)]
    if not spans:
        spans = [(off, addr, size) for off, addr, size, _, flags in loads if size and flags & PF_X]
    executable = [Code(addr, data[off:off + size - size % 4], memory) for off, addr, size in spans]
    if not executable or any(code.base % 4 for code in executable):
        raise MappingError("ELF has no aligned executable code.")

    reginfo = [(off, size) for _, kind, _, _, off, size, *_ in sections if kind == SHT_MIPS_REGINFO]
    reginfo += [(off, size) for kind, off, _, _, size, *_ in programs if kind == PT_MIPS_REGINFO]
    if any(size < 24 or off + size > len(data) for off, size in reginfo):
        raise MappingError("Truncated MIPS register information.")
    gps = {WORD.unpack_from(data, off + 20)[0] for off, _ in reginfo} - {0}
    if len(gps) > 1:
        raise MappingError("Conflicting ELF gp values.")
    gp = next(iter(gps), None)
    if gp is None:
        entry_code = next((code for code in executable if code.contains(entry)), None)
        if entry_code is not None:
            gp = startup_gp(entry_code, entry)
    for code in executable:
        code.gp = gp
    # The zero-size *.ovl sections describe the shared runtime overlay slot.
    # It moves between discs even though all overlays within one disc share it.
    slots = set()
    if 0 < shstrndx < len(sections):
        _, _, _, _, off, size, *_ = sections[shstrndx]
        names = data[off:off + size]
        for name, kind, flags, addr, _, size, *_ in sections:
            if (kind == SHT_PROGBITS and size == 0 and flags & SHF_ALLOC_EXEC == SHF_ALLOC_EXEC
                    and names[name:].split(b"\0", 1)[0].endswith(b".ovl")):
                slots.add(addr)
    if len(slots) > 1:
        raise MappingError("Conflicting ELF overlay load addresses.")
    return executable, memory, gp, next(iter(slots), None)


@dataclass(frozen=True, order=True)
class Span:
    start: int
    end: int

    @property
    def size(self):
        return self.end - self.start

    def shifted(self, delta):
        return Span(self.start + delta, self.end + delta)


@dataclass(frozen=True)
class Match:
    target: Code
    span: Span
    evidence: str
    # Identical-size bodies verified word for word can also map interior sites.
    whole_body: bool = True


def padding(word):
    # NOP and its shift-amount variants (e.g. SSNOP) on the EE.
    return word & ~0x7C0 == 0


def body(code, span, relaxed=False):
    return code.normalized(relaxed)[span.start - code.base:span.end - code.base]


def same_body(source, old, target, new, relaxed=False):
    if not target.covers(new) or body(source, old, relaxed) != body(target, new, relaxed):
        return False
    if relaxed:
        # Don't mask control-flow changes *within* a function of unchanged size.
        for offset, (a, b) in enumerate(zip(WORD.iter_unpack(body(source, old)),
                                             WORD.iter_unpack(body(target, new)))):
            if a != b and branch(a[0]) and any(
                0 <= offset + 1 + signed16(word) < old.size // 4 for word in (a[0], b[0])
            ):
                return False
    return True


def window_index(targets, patterns, relaxed=False, *, fp_bases=False):
    """Index aligned occurrences of just the requested windows, not the entire ELF."""
    by_size = defaultdict(set)
    for pattern in patterns:
        by_size[len(pattern)].add(pattern)
    if not by_size:
        return {}
    hits = defaultdict(list)
    for target in targets:
        data = target.fp_bases_masked if fp_bases else target.normalized(relaxed)
        for size, requested in by_size.items():
            for offset in range(0, len(data) - size + 1, 4):
                window = data[offset:offset + size]
                if window in requested:
                    hits[window].append((target, target.base + offset))
    return hits


def prefix_length(a, b):
    for pos in range(0, min(len(a), len(b)), 4):
        if a[pos:pos + 4] != b[pos:pos + 4]:
            return pos
    return min(len(a), len(b))


def anchors(sites, targets, relaxed=False):
    """Find a unique whole body or a unique long prefix for end recovery."""
    original = {span: body(source, span, relaxed) for span, source in sites.items()}
    seeds = {}
    for span, data in original.items():
        # Some overlay exports start with an alignment block. Seed on the code
        # after it, but keep the leading words in every verification.
        lead = next((i * 4 for i, (word,) in enumerate(WORD.iter_unpack(data)) if not padding(word)), len(data))
        remaining = len(data) - lead
        if remaining >= 8:
            size = 16 if remaining >= 16 else 8
            seeds[span] = (lead, data[lead:lead + size])
    index = window_index(targets, (seed for _, seed in seeds.values()), relaxed)
    exact, edited, reasons = {}, {}, {}
    for span, source in sites.items():
        data = original[span]
        lead, seed = seeds.get(span, (0, b""))
        full, prefixes = [], []
        for target, pc in index.get(seed, ()):
            start = pc - lead
            if not target.contains(start):
                continue
            new = Span(start, start + span.size)
            if same_body(source, span, target, new, relaxed):
                full.append(Match(target, new, "unique window"))
                if len(full) > 1:
                    break
            elif span.size >= 28:
                offset = start - target.base
                width = min(span.size, 48 * 4)
                prefix = prefix_length(data[:width], target.normalized(relaxed)[offset:offset + width])
                if prefix >= lead + 16:
                    prefixes.append((prefix, target, start))
        if len(full) == 1:
            exact[span] = full[0]
        elif len(full) > 1:
            reasons[span] = "ambiguous masked body"
        elif prefixes:
            width = max(prefix for prefix, _, _ in prefixes)
            best = [(target, start) for prefix, target, start in prefixes if prefix == width]
            if len(best) == 1:
                edited[span] = (*best[0], width, relaxed)
            else:
                reasons[span] = "ambiguous start window"
        else:
            reasons[span] = "no matching start window"
    return exact, edited, reasons


def recover_end(source, old, candidate, limit):
    """Verify an edited function by its unique aligned suffix and body similarity."""
    target, start, prefix, relaxed = candidate
    limit = min(limit, start + old.size + min(4096, max(128, old.size // 2)))
    a = body(source, old, relaxed)
    b = body(target, Span(start, limit), relaxed)
    if len(b) < prefix + 12:
        return None
    old_words = tuple(WORD.iter_unpack(a))

    # An equal-size body can have isolated edits too. Keep distinct evidence
    # for it instead of falsely reporting that the size changed.
    for width in range(min(48 * 4, old.size - prefix), 11, -4):
        tail = a[-width:]
        if sum(not padding(w) for w, in WORD.iter_unpack(tail)) < 2:
            continue
        ends = []
        pos = b.find(tail, prefix)
        while pos != -1:
            if pos % 4 == 0:
                end = pos + width
                new_words = tuple(WORD.iter_unpack(b[:end]))
                aligned = SequenceMatcher(None, old_words, new_words, autojunk=False)
                # Compare the larger body so a tiny matching prefix and epilogue
                # can't claim an unrelated block between them.
                if aligned.ratio() >= 0.70:
                    ends.append(end)
            pos = b.find(tail, pos + 1)
        if len(ends) == 1:
            end = ends[0]
            evidence = "size changed" if end != old.size else "body changed"
            return Match(target, Span(start, start + end), evidence, whole_body=False)
        if ends:
            return None
    return None


def bounded_edit(source, old, left, right, matches):
    """Recover a register-rescheduled body only between two exact neighbours."""
    before, after = matches[left], matches[right]
    target = before.target
    delta = before.span.start - left.start
    if (after.target is not target or after.span.start - right.start != delta
            or not same_body(source, left, target, before.span)
            or not same_body(source, right, target, after.span)):
        return None
    new = old.shifted(delta)
    if not (before.span.end <= new.start < new.end <= after.span.start) or old.size < 64:
        return None
    for code, gap in ((source, Span(left.end, old.start)), (source, Span(old.end, right.start)),
                      (target, Span(before.span.end, new.start)), (target, Span(new.end, after.span.start))):
        if any(not padding(word) for word, in WORD.iter_unpack(body(code, gap))):
            return None
    a, b = body(source, old), body(target, new)
    # Exact head and tail fix the extent. Opcode and branch agreement guard
    # against accepting an unrelated function that happens to fit the gap.
    if a[:24] != b[:24] or a[-24:] != b[-24:]:
        return None
    count = old.size // 4
    identical = same_opcode = 0
    for (x,), (y,) in zip(WORD.iter_unpack(a), WORD.iter_unpack(b)):
        identical += x == y
        op = x >> 26
        same_opcode += op == y >> 26 and (op != 0 or x & 63 == y & 63)
        if x != y and (branch(x) or branch(y)):
            return None
    if identical * 2 >= count and same_opcode * 100 >= 95 * count:
        return Match(target, new, "body changed (neighbour bounds)", whole_body=False)
    return None


def colliding(matches):
    """Identify both sides of any overlap (including duplicate starts)."""
    groups = defaultdict(list)
    for old, match in matches.items():
        groups[match.target].append((match.span, old))
    conflicts = set()
    for ranges in groups.values():
        end, owner = -1, None
        for span, old in sorted(ranges):
            if span.start < end:
                conflicts.update((owner, old))
            if span.end > end:
                end, owner = span.end, old
    return conflicts


class ListMap:
    def __init__(self, source, targets, ranges, verified=None):
        self.source = source
        self.targets = targets
        verified = verified or {}
        eligible, reasons = {}, {}
        for span in ranges:
            section = next((code for code in source if code.covers(span)), None)
            if section is None:
                reasons[span] = "outside US executable sections"
            elif all(padding(w) for w, in WORD.iter_unpack(
                section.payload[span.start - section.base:span.end - section.base]
            )):
                reasons[span] = "US range contains only padding"
            else:
                eligible[span] = section
        matches, edited, errors = anchors({span: section for span, section in eligible.items()
                                            if span not in verified}, targets)
        matches.update({span: match for span, match in verified.items() if span in eligible})

        # Only relax branch offsets for sites that failed strict matching.
        pending = {span: eligible[span] for span, why in errors.items() if not why.startswith("ambiguous")}
        pending.update({span: eligible[span] for span in edited})
        relaxed_matches, relaxed_edits, _ = anchors(pending, targets, relaxed=True)
        for span, match in relaxed_matches.items():
            matches[span] = match
            edited.pop(span, None)

        # Bound suffix searches by verified starts, not by a presumed section-wide delta.
        starts = defaultdict(list)
        for match in matches.values():
            starts[match.target].append(match.span.start)
        for values in starts.values():
            values.sort()
        inferred_ends = {}
        for span in edited.keys() | relaxed_edits.keys():
            if span in matches:
                continue
            candidates = [where[span] for where in (edited, relaxed_edits) if span in where]
            for candidate in candidates:
                target, start, _, _ = candidate
                siblings = starts[target]
                i = bisect_left(siblings, start)
                limit = siblings[i] if i < len(siblings) else target.end
                match = recover_end(eligible[span], span, candidate, limit)
                if match is not None:
                    inferred_ends[span] = match
                    break
            else:
                errors[span] = "start matched but no verified function end"

        for span in colliding(matches):
            del matches[span]
            errors[span] = "overlapping EU matches"
        conflicts = colliding(matches | inferred_ends)
        matches.update({span: match for span, match in inferred_ends.items() if span not in conflicts})
        errors.update({span: "overlapping EU matches" for span in inferred_ends.keys() & conflicts})

        # Use the closest independent matches on either side in this section.
        # If both deltas verify but disagree, neither is good enough evidence.
        neighbours = defaultdict(list)
        for span in sorted(matches):
            neighbours[eligible[span]].append(span)
        inferred = {}
        ordered = sorted(eligible)
        adjacent = {span: (left, right) for left, span, right in zip(ordered, ordered[1:], ordered[2:])}
        for span, section in eligible.items():
            if span in matches:
                continue
            nearby = neighbours[section]
            i = bisect_left(nearby, span)
            predictions = set()
            for neighbour in nearby[max(0, i - 1):i + 1]:
                match = matches[neighbour]
                new = span.shifted(match.span.start - neighbour.start)
                if same_body(section, span, match.target, new) or same_body(
                    section, span, match.target, new, relaxed=True
                ):
                    predictions.add((match.target, new))
            if len(predictions) == 1:
                target, new = predictions.pop()
                inferred[span] = Match(target, new, "neighbour delta")
            elif predictions:
                errors[span] = "both neighbour deltas match different EU addresses"
            elif span in adjacent:
                left, right = adjacent[span]
                if (left in matches and right in matches and eligible[left] is section
                        and eligible[right] is section):
                    if edit := bounded_edit(section, span, left, right, matches):
                        inferred[span] = edit
        conflicts = colliding(matches | inferred)
        matches.update({span: match for span, match in inferred.items() if span not in conflicts})
        errors.update({span: "neighbour delta overlaps another EU match" for span in inferred.keys() & conflicts})

        # Padding-only ranges cannot be matched by their code, but some must be kept: each overlay
        # list starts with the padding block at the overlay's entry point, the function PS2Recomp
        # registers the overlay under ("No entry function name available for registration"
        # without it). Carry such a range by the delta of the nearest matched range in its section,
        # or, in an overlay with nothing matched (dbgmenu), by the overlay's load-address delta,
        # and accept it only where the EU bytes are padding of the same size too.
        padded = {}
        for span, why in reasons.items():
            if why != "US range contains only padding":
                continue
            section = next(code for code in source if code.covers(span))
            nearby = sorted(s for s in matches if s in eligible and eligible[s] is section)
            if nearby:
                neighbour = min(nearby, key=lambda s: abs(s.start - span.start))
                target, delta = matches[neighbour].target, matches[neighbour].span.start - neighbour.start
            elif len(targets) == 1 and len(source) == 1:
                target, delta = targets[0], targets[0].base - section.base
            else:
                continue
            new = span.shifted(delta)
            if target.covers(new) and all(padding(w) for w, in WORD.iter_unpack(body(target, new))):
                padded[span] = Match(target, new, "padding at neighbour delta", whole_body=False)
        conflicts = colliding(matches | padded)
        matches.update({span: match for span, match in padded.items() if span not in conflicts})

        self.matches = dict(sorted(matches.items()))
        self.unmapped = {span: reason for span, reason in sorted((reasons | errors).items())
                         if span not in matches}
        self.ranges = sorted(ranges)
        self.starts = [span.start for span in self.ranges]

    def containing_range(self, pc):
        i = bisect_right(self.starts, pc) - 1
        if i >= 0 and pc < self.ranges[i].end:
            return self.ranges[i]
        return None

    def locate(self, pcs, *, entries=True, strict=False, evidence=None):
        """Map runtime sites, falling back to windows for unlisted or edited code."""
        located, pending, bounds = {}, {}, {}
        for pc in pcs:
            span = self.containing_range(pc)
            match = self.matches.get(span)
            exact = match and match.whole_body
            if exact and strict:
                section = next(code for code in self.source if code.covers(span))
                exact = (match.evidence == "unique window"
                         and same_body(section, span, match.target, match.span))
            if exact or (not strict and match and entries and pc == span.start):
                located[pc] = match.target, match.span.start + pc - span.start
                if evidence is not None:
                    evidence[pc] = match.evidence
            else:
                code = next((section for section in self.source if section.contains(pc)), None)
                if code is not None:
                    pending[pc] = code
                    if match:
                        bounds[pc] = match

        for relaxed in ((False,) if strict else (False, True)):
            if not pending:
                break
            windows = {}
            for pc, code in pending.items():
                data = code.normalized(relaxed)
                offset = pc - code.base
                around = []
                for width in (48, 32, 16):
                    for before in (0, width // 2, width - 4):
                        lo = offset - before
                        if 0 <= lo <= len(data) - width:
                            pattern = data[lo:lo + width]
                            if sum(not padding(w) for w, in WORD.iter_unpack(pattern)) >= 3:
                                around.append((width, before, pattern))
                windows[pc] = around
            index = window_index(self.targets, (p for group in windows.values() for _, _, p in group), relaxed)
            for pc, group in windows.items():
                match = bounds.get(pc)
                for width in (48, 32, 16):
                    hits = [
                        {(target, start + before) for target, start in index.get(pattern, ())
                         if strict or match is None or (match.target is target and
                                              match.span.start <= start + before < match.span.end)}
                        for size, before, pattern in group if size == width
                    ]
                    hits = [hit for hit in hits if hit]
                    if hits:
                        agreement = set.intersection(*hits)
                        if len(agreement) == 1 and (not strict or any(len(hit) == 1 for hit in hits)):
                            target, address = agreement.pop()
                            if strict and match and not (match.target is target and
                                                         match.span.start <= address < match.span.end):
                                break
                            located[pc] = target, address
                            if evidence is not None:
                                evidence[pc] = f"unique instruction window ({width // 4} words)"
                            del pending[pc]
                        # Contradictory strong windows aren't fixed by shortening.
                        break
        if strict and pending:
            # A different saved register can hold the very same FP matrix in
            # a recompiled region (DEVLOG "Palace floor reflection: widened twice").
            # Require a long, unique window and one consistent FP base-register
            # rename. Do not mask arithmetic operands or any FP offsets here.
            windows = {}
            for pc, code in pending.items():
                for before in (0, 4, 8, 12, 16, 20, 24):
                    offset = pc - code.base - before
                    if 0 <= offset <= len(code.payload) - 48:
                        span = Span(code.base + offset, code.base + offset + 48)
                        words = [word for word, in WORD.iter_unpack(body(code, span))]
                        if sum(fp_saved_base(word) is not None for word in words) >= 2:
                            pattern = code.fp_bases_masked[offset:offset + 48]
                            windows.setdefault(pc, []).append((before, words, pattern))
            index = window_index(self.targets, (p for group in windows.values() for _, _, p in group),
                                 fp_bases=True)
            for pc, group in windows.items():
                found = set()
                for before, old_words, pattern in group:
                    hits = index.get(pattern, ())
                    if len(hits) != 1:
                        continue
                    code, start = hits[0]
                    address = start + before
                    match = bounds.get(pc)
                    if match and not (match.target is code and match.span.start <= address < match.span.end):
                        continue
                    new_words = [word for word, in WORD.iter_unpack(body(code, Span(start, start + 48)))]
                    old_bases, new_bases = zip(*[(fp_saved_base(a), fp_saved_base(b))
                                                  for a, b in zip(old_words, new_words)])
                    changed = [(a, b) for a, b in zip(old_bases, new_bases) if a != b]
                    unchanged = {a for a, b in zip(old_bases, new_bases) if a == b}
                    if (len(changed) >= 2 and len(set(changed)) == 1
                            and not (set(changed[0]) & (unchanged | {None}))):
                        found.add((code, address))
                if len(found) == 1:
                    located[pc] = found.pop()
                    if evidence is not None:
                        evidence[pc] = "unique instruction window (12 words, FP base register renamed)"
        return located

    def gaps(self):
        covered = defaultdict(list)
        for match in self.matches.values():
            covered[match.target].append(match.span)
        for section in self.targets:
            cursor = section.base
            for span in sorted(covered[section]) + [Span(section.end, section.end)]:
                if span.start > cursor:
                    start, end, size = None, None, 0
                    a, b = cursor - section.base, span.start - section.base
                    for i, (word,) in enumerate(WORD.iter_unpack(section.payload[a:b])):
                        if not padding(word):
                            pc = cursor + 4 * i
                            if start is None:
                                start = pc
                            end = pc + 4
                            size += 4
                    if size > 16:
                        yield Span(start, end), size
                cursor = span.end


def load_ranges(path):
    with path.open(newline="", encoding="utf-8-sig") as handle:
        reader = csv.DictReader(handle)
        if reader.fieldnames != ["Name", "Start", "End", "Size"]:
            raise MappingError(f"{path}: expected Name,Start,End,Size")
        spans = []
        for line, row in enumerate(reader, 2):
            try:
                span = Span(int(row["Start"], 16), int(row["End"], 16))
                if (not 0 <= span.start < span.end <= U32 + 1 or (span.start | span.end) % 4
                        or span.size != int(row["Size"]) or row["Name"].lower() != f"code_{span.start:08x}"):
                    raise ValueError
            except (TypeError, ValueError, AttributeError):
                raise MappingError(f"{path}:{line}: invalid instruction range") from None
            spans.append(span)
    spans.sort()
    if any(a.end > b.start for a, b in zip(spans, spans[1:])):
        raise MappingError(f"{path}: overlapping instruction ranges")
    return spans


@dataclass
class Overlay:
    text: Code
    data: Code
    code_in_data: list[Span]
    constructors: tuple[int, ...]
    constructor_table: int


def load_overlays(directory, memory, disc):
    directory = directory / "OVL"
    if not directory.is_dir():
        raise MappingError(f"missing overlay directory: {directory}")
    overlays = {}
    for path in sorted(directory.iterdir()):
        if path.suffix.lower() != ".rom" or not path.is_file():
            continue
        name = path.stem.lower()
        if name in overlays:
            raise MappingError(f"{path}: duplicate overlay name")
        try:
            image, info = unpack_rom(path.read_bytes(), disc)
        except (ValueError, IndexError, struct.error):
            raise MappingError(f"{path}: invalid overlay ROM or load address") from None
        load = info["load"]
        start = info["text_start"]
        stop = start + info["text"]
        end = stop + info["data"]
        if (start | stop | end) % 4 or start >= stop or info["end"] > U32 + 1:
            raise MappingError(f"{path}: invalid overlay code/data bounds")
        # Prefer the overlay's own size for references to its runtime slot.
        ranges = tuple((lo, hi) for lo, hi in memory if lo != load) + ((load, info["end"]),)
        table, table_end = struct.unpack_from("<II", image, 0x18)
        constructors = ()
        if stop <= table < table_end <= end and (table | table_end) % 4 == 0:
            constructors = tuple(pc for pc, in WORD.iter_unpack(image[table - load:table_end - load]))
        overlays[name] = Overlay(Code(start, image[start - load:stop - load], ranges, disc.gp),
                                 Code(stop, image[stop - load:end - load], ranges, disc.gp),
                                 [Span(a, b) for name, a, b in disc.code_in_data if name == info["name"]],
                                 constructors, table)
    return overlays


def slice_code(code, span):
    return Code(span.start, code.payload[span.start - code.base:span.end - code.base], code.memory, code.gp)


def leaf_constructor(overlay):
    """Bound a sole straight-line constructor by its return and delay slot."""
    if len(overlay.constructors) != 1:
        return None
    start = overlay.constructors[0]
    table, code = overlay.constructor_table, overlay.data
    if not code.covers(Span(start, table)) or start + 8 > table or padding(code.word(start)):
        return None
    for pc in range(start, table - 4, 4):
        instruction = code.word(pc)
        if instruction == JR_RA:
            delay = code.word(pc + 4)
            end = pc + 8
            if not (flow_boundary(delay) or branch(delay)) and all(
                padding(code.word(tail)) for tail in range(end, table, 4)
            ):
                return Span(start, end)
            return None
        if flow_boundary(instruction) or branch(instruction):
            return None
    return None


class DiscPair:
    """US-to-EU mappings. Supply overlay='name' to disambiguate the shared slot."""

    def __init__(self, lists, fixed=None):
        self.lists = lists
        self.fixed = fixed or {}

    def map_code(self, addr, *, overlay=None, strict=False, evidence=None):
        """Map an aligned US instruction address, or raise MappingError."""
        if not 0 <= addr <= U32 or addr % 4:
            raise MappingError(f"{addr:#x}: expected an aligned 32-bit instruction address")
        if overlay is None and (fixed := self.fixed.get(("code", addr))):
            value, proof = fixed
            if evidence is not None:
                evidence[addr] = proof
            return value
        owners = [
            (name, mapper) for name, mapper in self.selected(overlay)
            if any(code.contains(addr) for code in mapper.source)
        ]
        if not owners:
            raise MappingError(f"{addr:#x}: outside US executable sections")
        if len(owners) > 1:
            raise MappingError(f"{addr:#x}: ambiguous overlay address; pass overlay=NAME")
        _, mapper = owners[0]
        result = mapper.locate([addr], strict=strict, evidence=evidence).get(addr)
        if result is None:
            span = mapper.containing_range(addr)
            reason = mapper.unmapped.get(span, "no unique instruction window")
            if strict and span in mapper.matches:
                reason += f" (containing range: {mapper.matches[span].evidence})"
            raise MappingError(f"{addr:#x}: {reason}")
        return result[1]

    def map_data(self, addr, *, overlay=None, strict=False, evidence=None):
        """Map a US data address using agreeing references from corresponding instructions."""
        if not 0 <= addr <= U32:
            raise MappingError(f"{addr:#x}: expected a 32-bit data address")
        if overlay is None and (fixed := self.fixed.get(("data", addr))):
            value, proof = fixed
            if evidence is not None:
                evidence[addr] = proof
            return value
        values = Counter()
        for _, mapper in self.selected(overlay):
            pcs = [pc for source in mapper.source for pc, value in source.decoded[1].items() if value == addr]
            for target, pc in mapper.locate(pcs, entries=False, strict=strict).values():
                value = target.decoded[1].get(pc)
                if value is not None:
                    values[value] += 1
        if len(values) != 1:
            reason = ("conflicting mapped data references: " + ", ".join(map(hexaddr, sorted(values)))
                      if values else "no mapped data reference")
            raise MappingError(f"{addr:#x}: {reason}")
        value, count = next(iter(values.items()))
        if evidence is not None:
            evidence[addr] = f"mapped references ({count})"
        return value

    @cached_property
    def gp_pairs(self):
        # Matching the global addresses alone loses how an instruction addresses
        # them. Compare GP operands at aligned PCs of identical masked bodies.
        pairs = defaultdict(Counter)
        seen = set()
        for mapper in self.lists.values():
            for span, match in mapper.matches.items():
                if not match.whole_body or match.evidence != "unique window":
                    continue
                source = next(code for code in mapper.source if code.covers(span))
                if not same_body(source, span, match.target, match.span):
                    continue
                for off, (word,) in enumerate(WORD.iter_unpack(
                    source.payload[span.start - source.base:span.end - source.base]
                )):
                    op, rs = word >> 26, (word >> 21) & 31
                    if rs != GP or not (memory_op(op) or op in ADDRESS_ADDITION):
                        continue
                    target_pc = match.span.start + off * 4
                    key = (source, span.start + off * 4, match.target, target_pc)
                    if key not in seen:
                        seen.add(key)
                        pairs[signed16(word)][signed16(match.target.word(target_pc))] += 1
        return pairs

    def map_gp(self, offset, *, evidence=None):
        if not -0x8000 <= offset <= 0x7FFF:
            raise MappingError(f"{offset:#x}: expected a signed 16-bit gp offset")
        pairs = self.gp_pairs.get(offset)
        if not pairs:
            raise MappingError(f"{offset:#x}: no gp access in an identical mapped body")
        if len(pairs) > 1:
            details = ", ".join(f"{offset:#x} -> {new:#x} ({count})" for new, count in sorted(pairs.items()))
            raise MappingError(f"conflicting gp pairs: {details}")
        value, count = next(iter(pairs.items()))
        if evidence is not None:
            evidence[offset] = f"identical bodies, gp accesses ({count})"
        return value

    def selected(self, overlay):
        if overlay is None:
            return self.lists.items()
        name = Path(overlay).stem.lower()
        if name == BOOT or name not in self.lists:
            raise MappingError(f"unknown overlay: {overlay}")
        return ((name, self.lists[name]),)


def add_boot_overlay_ranges(lists, slot):
    """Keep the boot export's overlay aliases, without assuming one slot-wide delta."""
    boot = lists[BOOT]
    pending = {span for span, why in boot.unmapped.items()
               if span.start >= slot and why == "outside US executable sections"}
    candidates = defaultdict(list)
    declared = defaultdict(list)
    for name, mapper in lists.items():
        if name == BOOT:
            continue
        eligible = sorted(span for span in pending if any(code.covers(span) for code in mapper.source))
        if not eligible:
            continue
        verified = {}
        for span in eligible:
            owner = mapper.containing_range(span.start)
            match = mapper.matches.get(owner)
            if match and span.end <= owner.end:
                if owner == span:
                    verified[span] = match
                elif match.whole_body:
                    verified[span] = Match(match.target, span.shifted(match.span.start - owner.start),
                                           match.evidence)
                if owner == span:
                    declared[span].append((name, verified[span]))
        for span, match in ListMap(mapper.source, mapper.targets, eligible, verified).matches.items():
            candidates[span].append((name, match))

    accepted = {}
    for span in sorted(pending):
        # A range already identified in an overlay export is stronger evidence
        # than a coincidental match in another ROM loaded at the same address.
        options = declared.get(span) or candidates[span]
        if not declared.get(span):
            # Common library code appears in more than one ROM. A range that
            # keeps the same EU address in independent overlays is a boot-list
            # alias for that code, even when another ROM moved its private copy.
            groups = defaultdict(list)
            for name, match in options:
                if match.whole_body:
                    section = next(code for code in lists[name].source if code.covers(span))
                    groups[(match.span, body(section, span))].append((name, match))
            shared = [matches for matches in groups.values() if len(matches) >= 2]
            if len(shared) == 1:
                options = shared[0]
        if not options:
            boot.unmapped[span] = "no matching US/EU overlay range"
        elif len({match.span for _, match in options}) != 1:
            boot.unmapped[span] = "conflicting EU overlay ranges: " + ", ".join(
                f"{name} {hexaddr(match.span.start)}" for name, match in options)
        else:
            names = "/".join(name for name, _ in options)
            match = options[0][1]
            accepted[span] = Match(match.target, match.span, f"{match.evidence} ({names})", match.whole_body)

    # All aliases are written into one CSV even though only one ROM is resident
    # at a time. Never emit overlapping ranges from different ROMs in that CSV.
    cursor, owner = -1, None
    conflicts = set()
    for old, match in sorted(accepted.items(), key=lambda entry: (entry[1].span, entry[0])):
        if match.span.start < cursor:
            conflicts.update((owner, old))
        if match.span.end > cursor:
            cursor, owner = match.span.end, old
    for span in accepted.keys() - conflicts:
        del boot.unmapped[span]
    for span in conflicts:
        boot.unmapped[span] = "overlapping EU boot overlay ranges"
    boot.overlay_matches = {span: match for span, match in accepted.items() if span not in conflicts}


def add_reviewed_runtime_ranges(boot):
    """Keep the original guest code for runtime bindings missing translated ranges.

    Both ELF hashes are already checked. Verify each entry by its separately
    mapped caller or a unique instruction window. The range bounds were checked
    against the branches, return (or tail jump) and delay slot.
    """
    entries = [
        # Show-message command: the EU setter has a larger frame and reworked
        # wrapping. The US export splits it into three guest bodies.
        (0x0024DBDC, (
            (Span(0x00234EA0, 0x00234F20), Span(0x00235040, 0x002350C8)),
            (Span(0x00234F24, 0x00235074), Span(0x002350C8, 0x0023524C)),
            (Span(0x00235078, 0x002351CC), Span(0x0023524C, 0x002353F8)),
        ), "reviewed text setter (show-message call and branch bounds)"),
        # Same role and call site, but EU reads its current language rather
        # than returning the US constant.
        (0x00259C44, (
            (Span(0x0036D410, 0x0036D418), Span(0x0036E0E0, 0x0036E0E8)),
        ), "reviewed language getter (direct call and leaf return)"),
        # sceSifFreeSysMemory still calls the same IOP heap RPC function 2.
        (0x001F7688, (
            (Span(0x001F7608, 0x001F7680), Span(0x001F7688, 0x001F7700)),
        ), "reviewed IOP heap free (SDK caller and RPC function 2)"),
    ]
    reviewed = {}
    for pc, ranges, proof in entries:
        caller = boot.containing_range(pc)
        match = boot.matches.get(caller)
        source = next(code for code in boot.source if code.contains(pc))
        old, new = ranges[0]
        if not (match and match.whole_body and same_body(source, caller, match.target, match.span)
                and source.word(pc) == ((3 << 26) | (old.start >> 2))
                and match.target.word(match.span.start + pc - caller.start) == ((3 << 26) | (new.start >> 2))):
            raise MappingError(f"{hexaddr(old.start)}: reviewed runtime call no longer matches")
        for old, new in ranges:
            if old not in boot.unmapped or not match.target.covers(new):
                raise MappingError(f"{hexaddr(old.start)}: reviewed runtime range disagrees with ELF/lists")
            reviewed[old] = Match(match.target, new, proof, whole_body=False)

    # These entry PCs matched strictly, but the complete translated bodies
    # were missing. The retail Chdir body is absent even from the US export.
    bounds = (
        (Span(0x001FC410, 0x001FC550), Span(0x001FC490, 0x001FC5D0)),
        (Span(0x001F7DB0, 0x001F7FB8), Span(0x001F7E30, 0x001F8038)),
        (Span(0x0021F720, 0x0021F7BC), Span(0x0021F7A0, 0x0021F83C)),
        (Span(0x00252190, 0x00252374), Span(0x002526F0, 0x002528D4)),
    )
    evidence = {}
    located = boot.locate([old.start for old, _ in bounds], strict=True, evidence=evidence)
    for old, new in bounds:
        target, pc = located.get(old.start, (None, None))
        if pc != new.start or not target.covers(new) or old in boot.matches:
            raise MappingError(f"{hexaddr(old.start)}: reviewed bounds disagree with the mapped entry")
        proof = f"{evidence[old.start]}, reviewed bounds"
        reviewed[old] = Match(target, new, proof, whole_body=False)
    if colliding(boot.matches | reviewed):
        raise MappingError("Reviewed runtime ranges overlap another ELF match.")
    boot.matches.update(reviewed)
    for span in reviewed:
        boot.unmapped.pop(span, None)

    # Speaker setter's first text call, not the retry call or a similar loop
    # elsewhere. The same post-call branch sequence checks the setter result.
    old_ra, new_ra = 0x002522CC, 0x0025282C
    old_caller = boot.containing_range(old_ra)
    new_caller = reviewed[old_caller]
    source = next(code for code in boot.source if code.covers(old_caller))
    target = new_caller.target
    if not (new_caller.span.start <= new_ra < new_caller.span.end
            and source.word(old_ra - 8) == ((3 << 26) | (0x00234EA0 >> 2))
            and target.word(new_ra - 8) == ((3 << 26) | (0x00235040 >> 2))
            and body(source, Span(old_ra, old_ra + 20)) == body(target, Span(new_ra, new_ra + 20))):
        raise MappingError(f"{hexaddr(old_ra)}: reviewed text setter return site no longer matches")
    named = {("code", old.start): (match.span.start, match.evidence) for old, match in reviewed.items()}
    named["code", old_ra] = (new_ra, "reviewed speaker setter return (direct call and result check)")
    return named


_active_pair = None


def load_pair(us_dir, eu_dir, *, map_boot_overlays=True):
    """Load both extracted discs and the shipped US lists, installing a default pair.

    Returns a DiscPair with map_code/map_data methods. The module-level methods
    use the most recently loaded pair. Use the returned objects for independent pairs.
    """
    global _active_pair
    us_dir, eu_dir = Path(us_dir), Path(eu_dir)
    us_elf, eu_elf = (us_dir / US.boot).read_bytes(), (eu_dir / EU.boot).read_bytes()
    try:
        verify_elf(US, us_elf)
        verify_elf(EU, eu_elf)
    except ValueError as error:
        raise MappingError(str(error)) from error
    us, us_memory, us_gp, us_slot = read_elf(us_elf)
    eu, eu_memory, eu_gp, eu_slot = read_elf(eu_elf)
    for disc, gp, slot in ((US, us_gp, us_slot), (EU, eu_gp, eu_slot)):
        if gp != disc.gp or slot != disc.overlay_load:
            raise MappingError(f"{disc.serial}: ELF gp or overlay slot differs from the disc table")
    us_overlays = load_overlays(us_dir, us_memory, US)
    eu_overlays = load_overlays(eu_dir, eu_memory, EU)
    lists = {BOOT: ListMap(us, eu, load_ranges(LISTS / f"{BOOT}.csv"))}
    reviewed = {}
    if (US.elf_sha256, EU.elf_sha256) == REVIEWED_ELF_PAIR:
        reviewed = add_reviewed_runtime_ranges(lists[BOOT])
    for path in sorted((LISTS / "overlays").glob("*.csv")):
        name = path.stem
        if name not in us_overlays or name not in eu_overlays:
            raise MappingError(f"missing US or EU ROM for overlay {name}")
        old, new = us_overlays[name], eu_overlays[name]
        sources, targets = [old.text], [new.text]
        verified = {}
        for span in old.code_in_data:
            if not old.data.covers(span):
                raise MappingError(f"{name}: declared US code-in-data is outside overlay data")
            source = slice_code(old.data, span)
            sources.append(source)
            # The sole MWo3 constructor identifies the rewritten EU duel
            # initializer even when its instruction windows no longer match.
            if leaf_constructor(old) == span and (extent := leaf_constructor(new)) is not None:
                target = slice_code(new.data, extent)
                verb = ("size changed" if extent.size != span.size else
                        "same size" if same_body(source, span, target, extent) else "body changed")
                verified[span] = Match(target, extent, f"{verb} (MWo3 constructor)", verb == "same size")
                targets.append(target)
            else:
                # Without the metadata proof, search only the same ROM's data.
                found = ListMap([source], [new.data], [span]).matches.get(span)
                if found:
                    target = slice_code(new.data, found.span)
                    verified[span] = Match(target, found.span, found.evidence, found.whole_body)
                    targets.append(target)
        if sorted(new.code_in_data) != sorted(Span(code.base, code.end) for code in targets[1:]):
            raise MappingError(f"{name}: mapped code-in-data disagrees with the {EU.serial} disc table")
        lists[name] = ListMap(sources, targets, load_ranges(path), verified)
    if map_boot_overlays:
        add_boot_overlay_ranges(lists, US.overlay_load)
    old_fixed = elf_fixed_addresses(us_elf, US.gp, US.overlay_load)
    new_fixed = {name: address for (_, address), (name, _) in
                 elf_fixed_addresses(eu_elf, EU.gp, EU.overlay_load).items()}
    fixed = {key: (new_fixed[name], proof) for key, (name, proof) in old_fixed.items()}
    _active_pair = DiscPair(lists, fixed | reviewed)
    return _active_pair


def active_pair():
    if _active_pair is None:
        raise MappingError("call load_pair(us_dir, eu_dir) first")
    return _active_pair


def map_code(addr, *, overlay=None):
    """Map a code address using the most recently loaded disc pair."""
    return active_pair().map_code(addr, overlay=overlay)


def map_data(addr, *, overlay=None):
    """Map a data address using the most recently loaded disc pair."""
    return active_pair().map_data(addr, overlay=overlay)


def hexaddr(addr):
    return f"-0x{-addr:04X}" if addr < 0 else f"0x{addr:08X}"


def list_path(name):
    return f"{name}.csv" if name == BOOT else f"overlays/{name}.csv"


def write_names(pair, names, out):
    entries = {}
    contents = names.read_text(encoding="utf-8-sig")
    for number, line in enumerate(contents.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        try:
            address, kind, note = line.split(maxsplit=2)
            address = int(address, 0)
            overlay = None
            if note.startswith("overlay="):
                qualifier, note = note.split(maxsplit=1)
                overlay = qualifier.removeprefix("overlay=")
                if not overlay or kind == "gp":
                    raise ValueError
            if kind not in ("code", "data", "gp") or address in entries:
                raise ValueError
        except ValueError:
            raise MappingError(f"{names}:{number}: expected a unique "
                               "'us_address code|data|gp [overlay=NAME] note'") from None
        entries[address] = kind, overlay, note

    if names.resolve() != (out / "names.txt").resolve():
        (out / "names.txt").write_text(contents, encoding="utf-8", newline="\n")
    evidence, rows, errors = {}, [], []
    for address, (kind, overlay, note) in entries.items():
        if overlay:
            note = f"{overlay}: {note}"
        try:
            if kind == "gp":
                value = pair.map_gp(address, evidence=evidence)
            else:
                value = getattr(pair, f"map_{kind}")(address, overlay=overlay, strict=True, evidence=evidence)
            rows.append((hexaddr(address), hexaddr(value), kind, evidence[address], note))
        except MappingError as error:
            errors.append(f"{hexaddr(address)} {kind} {note}: {error}")
    with (out / "address-map.csv").open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle, lineterminator="\n")
        writer.writerow(["us", "eu", "kind", "evidence", "note"])
        writer.writerows(rows)
    if errors:
        with (out / "unmapped.txt").open("a", encoding="utf-8") as report:
            report.write("\n# Named sites without strict mapping evidence\n")
            for error in errors:
                print(error, file=sys.stderr)
                report.write(error + "\n")
    print(f"Named sites: {len(rows)} mapped, {len(errors)} unmapped")
    return not errors


def merge_ranges(mapped, ghidra):
    """Keep mapped spans whole and take only disjoint Ghidra spans.

    An export of the right ELF repeats most mapped spans exactly (14,833 of 15,469 for the EU boot
    ELF); one that repeats fewer than half belongs to another ELF or overlay, or is stale, and is
    refused rather than merged."""
    mapped = sorted(mapped)
    added, same, dropped = [], 0, 0
    i = 0
    for span in sorted(ghidra):
        while i < len(mapped) and mapped[i].end <= span.start:
            i += 1
        if i < len(mapped) and mapped[i] == span:
            same += 1
        elif i < len(mapped) and mapped[i].start < span.end:
            dropped += 1
        else:
            added.append(span)
    if ghidra and same * 2 < len(ghidra):
        raise MappingError(f"the Ghidra export repeats only {same} of {len(ghidra)} mapped ranges: "
                           "wrong or stale export")
    merged = sorted(mapped + added)
    if any(a.end > b.start for a, b in zip(merged, merged[1:])):
        raise MappingError("overlapping merged instruction ranges")
    return merged, len(added), same, dropped


def write_results(pair, out, *, ghidra=None):
    if out.resolve() == LISTS.resolve():
        raise MappingError("--out must not replace the source address lists")
    (out / "overlays").mkdir(parents=True, exist_ok=True)
    total_matches, total_errors = Counter(), Counter()
    gap_count = gap_size = 0
    merge_details = []
    with ((out / "function-map.csv").open("w", newline="", encoding="utf-8") as mapping,
          (out / "unmapped.txt").open("w", encoding="utf-8") as report):
        writer = csv.writer(mapping, lineterminator="\n")
        writer.writerow(["list", "us_start", "eu_start", "us_size", "eu_size", "evidence"])
        report.write("# US ranges without an EU mapping\n")
        for name, mapper in pair.lists.items():
            matches = mapper.matches | getattr(mapper, "overlay_matches", {})
            filename = list_path(name)
            spans = sorted(match.span for match in matches.values())
            merge_detail = ""
            if ghidra is not None:
                export = ghidra / filename
                exists = export.exists()
                try:
                    spans, added, same, dropped = merge_ranges(spans, load_ranges(export) if exists else [])
                except MappingError as error:
                    raise MappingError(f"{filename}: {error}") from error
                merge_detail = f"Ghidra: {added} added, {same} as mapped, {dropped} overlapping a mapped range (dropped)"
                if not exists:
                    merge_detail += " (no export)"
                merge_details.append(f"{filename} {merge_detail}")
            with (out / filename).open("w", newline="", encoding="utf-8") as handle:
                rows = csv.writer(handle, lineterminator="\n")
                rows.writerow(["Name", "Start", "End", "Size"])
                for span in spans:
                    rows.writerow([f"code_{span.start:08X}", hexaddr(span.start), hexaddr(span.end), span.size])
            for old, match in sorted(matches.items()):
                new = match.span
                writer.writerow([filename, hexaddr(old.start), hexaddr(new.start), old.size, new.size, match.evidence])
            for old, reason in mapper.unmapped.items():
                report.write(f"{filename} {hexaddr(old.start)}-{hexaddr(old.end)} {reason}\n")
            counts = Counter(match.evidence for match in mapper.matches.values())
            if aliases := getattr(mapper, "overlay_matches", {}):
                counts["overlay aliases"] = len(aliases)
            total_matches.update(counts)
            total_errors.update(reason.split(": ", 1)[0] for reason in mapper.unmapped.values())
            detail = ", ".join(f"{evidence} {count}" for evidence, count in sorted(counts.items()))
            suffix = f"; {merge_detail}" if merge_detail else ""
            print(f"{name}: {len(matches)} mapped ({detail}), {len(mapper.unmapped)} unmapped{suffix}")

        report.write("\n# EU executable gaps with >16 non-padding bytes (candidate code, not confirmed functions)\n")
        for name, mapper in pair.lists.items():
            for gap, size in mapper.gaps():
                report.write(f"{list_path(name)} {hexaddr(gap.start)}-{hexaddr(gap.end)} {size} non-padding bytes\n")
                gap_count += 1
                gap_size += size
        if merge_details:
            report.write("\n# Ghidra merge (EU gaps above are from mapping alone)\n")
            report.write("\n".join(merge_details) + "\n")
    print(f"Total: {sum(total_matches.values())} mapped, {sum(total_errors.values())} unmapped")
    for reason, count in sorted(total_errors.items()):
        print(f"  {count}: {reason}")
    print(f"EU gaps: {gap_count}, {gap_size} non-padding bytes")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--us", type=Path, required=True, help=f"directory containing {US.boot} and OVL/")
    parser.add_argument("--eu", type=Path, required=True, help=f"directory containing {EU.boot} and OVL/")
    parser.add_argument("--out", type=Path, default=LISTS / "SLES-54087", help="destination for address lists")
    parser.add_argument("--ghidra", type=Path,
                        help="EU export directory with instruction-ranges.csv and overlays/<stem>.csv")
    parser.add_argument("--names", type=Path,
                        help="write address-map.csv from 'us_address code|data|gp [overlay=NAME] note'")
    args = parser.parse_args(argv)
    start = perf_counter()
    try:
        pair = load_pair(args.us, args.eu)
        write_results(pair, args.out, ghidra=args.ghidra)
        if args.names and not write_names(pair, args.names, args.out):
            return 1
    except (OSError, MappingError) as error:
        print(f"disc_map: {error}", file=sys.stderr)
        return 1
    print(f"Elapsed: {perf_counter() - start:.2f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
