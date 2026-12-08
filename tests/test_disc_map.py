import csv
from dataclasses import replace
import contextlib
import hashlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import disc_map as dm  # noqa: E402
import overlays  # noqa: E402


NOP, SSNOP, JR_RA = 0, 0x40, 0x03E00008


def words(instructions):
    return struct.pack(f"<{len(instructions)}I", *instructions)


def imm(op, rs, rt, value):
    return op << 26 | rs << 21 | rt << 16 | (value & 0xFFFF)


def body(tag, count=10):
    # Non-address ADDIU immediates make each synthetic function recognizable.
    return [imm(9, 0, 2, tag * 32 + i) for i in range(count - 2)] + [JR_RA, NOP]


def code(base, instructions, memory=None, gp=None):
    payload = words(instructions)
    return dm.Code(base, payload, memory or ((base, base + len(payload)),), gp)


def span(base, instructions):
    return dm.Span(base, base + 4 * len(instructions))


def elf(base, instructions, data_page, gp, overlay_slot):
    """ELF with an executable section, a data segment, reginfo, and an overlay slot."""
    payload = words(instructions)
    names = b"\0.text\0.reginfo\0.shstrtab\0.example.ovl\0"
    text_off = 0x100
    reg_off = text_off + len(payload)
    names_off = reg_off + 24
    shoff = (names_off + len(names) + 3) & ~3
    header = dm.ELF_HEADER.pack(b"\x7fELF\1\1\1" + bytes(9), 2, 8, 1, base, 52, shoff, 0,
                                52, 32, 4, 40, 5, 3)
    program = dm.PROGRAM_HEADER.pack(1, text_off, base, base, len(payload), len(payload), 5, 4)
    program += dm.PROGRAM_HEADER.pack(1, 0, data_page, data_page, 0, 0x10000, 6, 4)
    program += dm.PROGRAM_HEADER.pack(1, 0, overlay_slot, overlay_slot, 0, 0x1000, 7, 4)
    heap = overlay_slot + 0x1000
    program += dm.PROGRAM_HEADER.pack(1, 0, heap, heap, 0, 0, 6, 4)
    sections = b"".join(dm.SECTION_HEADER.pack(*section, 0, 0, 4, 0) for section in (
        (0, 0, 0, 0, 0, 0),
        (names.index(b".text"), 1, 6, base, text_off, len(payload)),
        (names.index(b".reginfo"), dm.SHT_MIPS_REGINFO, 0, 0, reg_off, 24),
        (names.index(b".shstrtab"), 3, 0, 0, names_off, len(names)),
        (names.index(b".example.ovl"), 1, 6, overlay_slot, 0, 0),
    ))
    return ((header + program).ljust(text_off, b"\0") + payload + bytes(20) + words([gp])
            + names).ljust(shoff, b"\0") + sections


def rom(base, name, text, data=(), constructor=None):
    """Synthetic MWo3 ROM and LZSS stream consisting entirely of literals."""
    table = table_end = 0
    if constructor is not None:
        table = base + 0x40 + 4 * (len(text) + len(data))
        table_end = table + 4
        data = [*data, constructor]
    overlay = struct.pack("<4sIIIIIII", b"MWo3", 1, base, len(text) * 4, len(data) * 4, 0, table, table_end)
    overlay += f"{name}.ovl".encode().ljust(32, b"\0") + words(text) + words(data)
    image = b"\0nib" + bytes(60) + words([len(overlay)]) + overlay
    stream = b"".join(b"\xff" + image[i:i + 8] for i in range(0, len(image), 8))
    header = b"\0mor" + bytes(4) + b"\0szl" + words([len(image), 0x40 + len(stream)])
    return header.ljust(0x40, b"\0") + stream


def write_list(path, ranges):
    with path.open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["Name", "Start", "End", "Size"])
        for entry in ranges:
            writer.writerow([f"code_{entry.start:08X}", hex(entry.start), hex(entry.end), entry.size])


class DiscMapTest(unittest.TestCase):
    def test_ghidra_merge_keeps_mapped_ranges_and_adds_only_disjoint_ranges(self):
        mapped = [dm.Span(0x1020, 0x1040), dm.Span(0x1060, 0x1080)]
        added = [dm.Span(0x1010, 0x1020), dm.Span(0x1048, 0x1058), dm.Span(0x1080, 0x1088)]
        dropped = [dm.Span(0x1020, 0x1028), dm.Span(0x102C, 0x1034),
                   dm.Span(0x1038, 0x1048), dm.Span(0x1058, 0x1068)]
        # An export of the right ELF repeats most mapped spans.
        elsewhere = [dm.Span(0x2000 + 0x10 * i, 0x2008 + 0x10 * i) for i in range(6)]
        merged, added_count, same_count, dropped_count = dm.merge_ranges(
            (mapped + elsewhere)[::-1], added[::-1] + dropped + [mapped[1]] + elsewhere)

        self.assertEqual(merged, [added[0], mapped[0], added[1], mapped[1], added[2]] + elsewhere)
        self.assertEqual((added_count, same_count, dropped_count), (3, 7, 4))
        self.assertTrue(all(a.end <= b.start for a, b in zip(merged, merged[1:])))
        with self.assertRaisesRegex(dm.MappingError, "overlapping merged instruction ranges"):
            dm.merge_ranges(mapped + [dm.Span(0x1030, 0x1050)], [])

    def test_ghidra_merge_refuses_an_export_of_another_elf(self):
        mapped = [dm.Span(0x1000 + 0x20 * i, 0x1010 + 0x20 * i) for i in range(4)]
        other = [dm.Span(0x1004 + 0x20 * i, 0x1014 + 0x20 * i) for i in range(3)] + [mapped[0]]
        with self.assertRaisesRegex(dm.MappingError, "repeats only 1 of 4 mapped ranges"):
            dm.merge_ranges(mapped, other)
        self.assertEqual(dm.merge_ranges(mapped, [])[0], mapped)  # (no export: mapped only)

    def test_piecewise_shift_and_ambiguous_stub(self):
        us, eu = 0x1000, 0x2000
        left, right, later, stub = body(1), body(2), body(3), [JR_RA, NOP]
        src = left + stub + right + later
        target = [NOP] * 4 + left + stub + right + [NOP] * 8 + later + stub
        ranges = [span(us, left), span(us + 40, stub), span(us + 48, right), span(us + 88, later)]
        old, new = code(us, src), code(eu, target)
        mapper = dm.ListMap([old], [new], ranges)

        self.assertEqual(mapper.unmapped, {})
        self.assertEqual([m.span.start - s.start for s, m in mapper.matches.items()],
                         [eu - us + 16] * 3 + [eu - us + 48])
        self.assertEqual([m.evidence for m in mapper.matches.values()],
                         ["unique window", "neighbour delta", "unique window", "unique window"])

        # A repeated stub with no anchors should not pick an arbitrary address.
        alone = dm.ListMap([old], [new], [ranges[1]])
        self.assertEqual(alone.unmapped, {ranges[1]: "ambiguous masked body"})

    def test_changed_size_and_non_padding_gap(self):
        us, eu = 0x1000, 0x2000
        first, next_ = body(1, 14), body(2)
        edited = first[:6] + [imm(9, 0, 3, 500), imm(9, 0, 3, 501)] + first[6:]
        extra = body(9, 7)
        target = [NOP, SSNOP] + edited + [NOP] + extra + [SSNOP] * 10 + next_
        ranges = [span(us, first), span(us + 4 * len(first), next_)]
        mapper = dm.ListMap([code(us, first + next_)], [code(eu, target)], ranges)

        match = mapper.matches[ranges[0]]
        self.assertEqual((match.span, match.evidence), (span(eu + 8, edited), "size changed"))
        gap = eu + 4 * (2 + len(edited) + 1)
        self.assertEqual(list(mapper.gaps()), [(span(gap, extra[:-1]), 24)])
        pair = dm.DiscPair({dm.BOOT: mapper})
        self.assertEqual(pair.map_code(us), eu + 8)
        self.assertEqual(pair.map_code(us + 8 * 4), eu + 8 + 10 * 4)

    def test_refuses_unverified_end(self):
        source = body(1, 12)
        destination = source[:5] + body(2, 12)[:-2]
        original = span(0x1000, source)
        mapper = dm.ListMap([code(0x1000, source)], [code(0x2000, destination)], [original])
        self.assertEqual(mapper.unmapped, {original: "start matched but no verified function end"})

    def test_load_pair_references_and_overlay_code_in_data(self):
        us, eu = 0x100000, 0x120000
        old_gp, new_gp = 0x28800, 0x48C00
        old_data, new_data = 0x2FFF0, 0x40120
        old_slot, new_slot = 0x800000, 0x900000

        def refs(address, gp_offset, call):
            return [
                imm(15, 0, 8, (address + 0x8000) >> 16),
                imm(9, 8, 9, address),
                imm(0x23, dm.GP, 10, gp_offset),
                0x0C000000 | call >> 2, NOP, JR_RA, NOP,
            ]

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("us/OVL", "eu/OVL", "lists/overlays"):
                (root / name).mkdir(parents=True)
            a, b = refs(old_data, -0x120, us), refs(new_data, -0x30, eu + 8)
            old_elf = elf(us, a, 0x20000, old_gp, old_slot)
            new_elf = elf(eu, [NOP] * 2 + b, 0x40000, new_gp, new_slot)
            (root / "us" / dm.US.boot).write_bytes(old_elf)
            (root / "eu" / dm.EU.boot).write_bytes(new_elf)
            overlay_text, overlay_data_code, rewritten = body(7), body(8), body(9, 20)
            alias = span(old_slot + 0x40, overlay_text)
            write_list(root / "lists" / f"{dm.BOOT}.csv", [span(us, a), alias])
            entry = old_slot + 0x40 + 4 * (len(overlay_text) + 1)
            eu_entry = entry + new_slot - old_slot + 8
            for region, load, prefix, constructor, address in (
                ("us", old_slot, [NOP], overlay_data_code, entry),
                ("eu", new_slot, [NOP] * 3, rewritten, eu_entry),
            ):
                (root / region / "OVL" / "ONE.ROM").write_bytes(
                    rom(load, "one", overlay_text, prefix + constructor + [NOP], address)
                )
                (root / region / "OVL" / "TWO.ROM").write_bytes(rom(load, "two", overlay_text))
            write_list(root / "lists/overlays/one.csv",
                       [span(old_slot + 0x40, overlay_text), span(entry, overlay_data_code)])
            write_list(root / "lists/overlays/two.csv", [span(old_slot + 0x40, overlay_text)])
            old_disc = replace(dm.US, gp=old_gp, overlay_load=old_slot,
                               elf_sha256=hashlib.sha256(old_elf).hexdigest(),
                               code_in_data=(("one.ovl", entry, entry + 4 * len(overlay_data_code)),))
            new_disc = replace(dm.EU, gp=new_gp, overlay_load=new_slot,
                               elf_sha256=hashlib.sha256(new_elf).hexdigest(),
                               code_in_data=(("one.ovl", eu_entry, eu_entry + 4 * len(rewritten)),))
            with (patch.object(dm, "LISTS", root / "lists"),
                  patch.object(dm, "US", old_disc), patch.object(dm, "EU", new_disc),
                  patch.object(dm, "_active_pair", None)):
                pair = dm.load_pair(root / "us", root / "eu")
                self.assertEqual(dm.map_code(us + 12), eu + 8 + 12)
                self.assertEqual(pair.map_code(us, strict=True), eu)
                self.assertEqual(pair.map_data(old_gp, strict=True), new_gp)
                self.assertEqual(pair.map_data(old_slot, strict=True), new_slot)
                self.assertEqual(pair.map_data(old_slot + 0x1000, strict=True), new_slot + 0x1000)
                self.assertEqual(dm.map_data(old_data), new_data)
                self.assertEqual(pair.map_data(old_gp - 0x120), new_gp - 0x30)
                self.assertEqual(pair.map_code(entry, overlay="ONE.ROM"), eu_entry)
                with self.assertRaisesRegex(dm.MappingError, "ambiguous overlay"):
                    pair.map_code(old_slot + 0x40)
                with self.assertRaisesRegex(dm.MappingError, "no mapped data reference"):
                    pair.map_data(old_data + 4)

                dm.write_results(pair, root / "output")
                with (root / "output" / "function-map.csv").open(newline="") as handle:
                    rows = list(csv.DictReader(handle))
                self.assertEqual(len(rows), 5)
                self.assertEqual(rows[1]["list"], f"{dm.BOOT}.csv")
                self.assertEqual(int(rows[1]["eu_start"], 0), new_slot + 0x40)
                self.assertEqual(rows[2]["list"], "overlays/one.csv")
                self.assertEqual(rows[0]["evidence"], "unique window")
                self.assertEqual(rows[3]["evidence"], "size changed (MWo3 constructor)")
                self.assertEqual(int(rows[3]["eu_size"]), 4 * len(rewritten))

                exports = root / "ghidra"
                (exports / "overlays").mkdir(parents=True)
                write_list(exports / "overlays/one.csv",
                           [span(new_slot + 0x40, overlay_text), dm.Span(eu_entry - 4, eu_entry),
                            span(eu_entry, rewritten)])
                merged = root / "merged"
                dm.write_results(pair, merged, ghidra=exports)
                self.assertEqual(dm.load_ranges(merged / "overlays/one.csv"),
                                 [span(new_slot + 0x40, overlay_text), dm.Span(eu_entry - 4, eu_entry),
                                  span(eu_entry, rewritten)])
                for filename in (f"{dm.BOOT}.csv", "overlays/two.csv", "function-map.csv"):
                    self.assertEqual((merged / filename).read_bytes(), (root / "output" / filename).read_bytes())
                report = (merged / "unmapped.txt").read_text()
                self.assertIn("overlays/one.csv Ghidra: 1 added, 2 as mapped, 0 overlapping a mapped range (dropped)", report)
                self.assertIn("overlays/two.csv Ghidra: 0 added, 0 as mapped, 0 overlapping a mapped range (dropped) (no export)", report)
            overlay = (root / "eu/OVL/ONE.ROM").read_bytes()
            with self.assertRaisesRegex(ValueError, "expects MWo3"):
                overlays.unpack_rom(overlay, old_disc)
            image, info = overlays.unpack_rom(overlay, new_disc)
            sections, _, _, _ = dm.read_elf(overlays.build_elf(image, info, new_disc))
            self.assertIn(span(eu_entry, rewritten), [dm.Span(section.base, section.end) for section in sections])

    def test_strict_name_windows_and_gp_conflicts(self):
        us, eu = 0x1000, 0x2000
        old_gp, new_gp = 0x3100, 0x4100

        def fn(tag, offset):
            return body(tag)[:-2] + [imm(0x23, dm.GP, 10, offset), JR_RA, NOP]

        funcs = [fn(1, -8), fn(2, -8), fn(3, -4)]
        old = code(us, sum(funcs, []), ((us, 0x4000),), old_gp)
        new = code(eu, sum([fn(1, -12), fn(2, -16), fn(3, -20)], []),
                   ((eu, 0x5000),), new_gp)
        length = len(funcs[0]) * 4
        mapper = dm.ListMap([old], [new], [span(us + i * length, func) for i, func in enumerate(funcs)])
        pair = dm.DiscPair({dm.BOOT: mapper})
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            names = root / "names.txt"
            names.write_text("0x1000 code synthetic function\n0x30fc data synthetic global\n"
                             "-4 gp synthetic offset\n-8 gp conflict\n0x9998 code missing\n")
            errors = io.StringIO()
            with (patch.object(dm, "load_pair", return_value=pair),
                  contextlib.redirect_stderr(errors), contextlib.redirect_stdout(io.StringIO())):
                status = dm.main(["--us", tmp, "--eu", tmp, "--out", tmp, "--names", str(names)])
            self.assertEqual(status, 1)
            with (root / "address-map.csv").open(newline="") as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual([(int(row["us"], 0), int(row["eu"], 0), row["kind"]) for row in rows],
                             [(us, eu, "code"), (0x30FC, 0x40EC, "data"), (-4, -20, "gp")])
            self.assertIn("unique window", rows[0]["evidence"])
            self.assertIn("-0x8 -> -0x10", errors.getvalue())
            self.assertIn("-0x8 -> -0xc", errors.getvalue())
            self.assertIn("outside US executable sections", (root / "unmapped.txt").read_text())

    def test_strict_name_does_not_take_a_neighbour_delta_alone(self):
        stub = [JR_RA, NOP]
        padding = [NOP] * 16
        first = body(5)
        old = code(0x1000, first + padding + stub)
        new = code(0x2000, first + padding + stub + padding + stub)
        site = 0x1000 + 4 * (len(first) + len(padding))
        mapper = dm.ListMap([old], [new], [span(old.base, first), span(site, stub)])
        pair = dm.DiscPair({dm.BOOT: mapper})
        self.assertEqual(pair.map_code(site), site + 0x1000)
        with self.assertRaisesRegex(dm.MappingError, "containing range: neighbour delta"):
            pair.map_code(site, strict=True)

    def test_strict_fp_window_allows_only_a_consistent_base_rename(self):
        us, eu = 0x1000, 0x2000
        old = body(9, 14)
        for i in (1, 3, 5, 7):
            old[i] = imm(0x39, 18, i, 4 * i)
        new = [word if i not in (1, 3, 5, 7) else imm(0x39, 19, i, 4 * i)
               for i, word in enumerate(old)]
        site = us + 4
        for pattern, expected in ((new, eu + 4), (new + new, None),
                                  (new[:5] + [imm(0x39, 20, 5, 20)] + new[6:], None)):
            mapper = dm.ListMap([code(us, old)], [code(eu, pattern)], [])
            pair = dm.DiscPair({dm.BOOT: mapper})
            evidence = {}
            if expected is not None:
                self.assertEqual(pair.map_code(site, strict=True, evidence=evidence), expected)
                self.assertIn("FP base register renamed", evidence[site])
            else:
                with self.assertRaisesRegex(dm.MappingError, "no unique instruction window"):
                    pair.map_code(site, strict=True, evidence=evidence)
