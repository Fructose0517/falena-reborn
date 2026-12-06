# European disc address lists

These lists target the European release `SLES-54087` v1.01 (`SLES_540.87`). The supported boot ELF's SHA-256, GP and overlay load address are in [tools/discs.py](../../tools/discs.py). This directory contains addresses, sizes, and evidence labels only. No game code or data is included.

## Regenerate and verify

Pass the directories of your own extracted discs. Each must contain its boot ELF and `OVL/`. The mapper verifies both ELF digests and checks the overlay `MWo3` headers against the disc table before deriving addresses. It reads, but never changes, the disc files.

Export the EU boot ELF and overlay ELFs with Ghidra 12.2, a 64-bit JDK 25, and the Ghidra 12.2 package of `ghidra-emotionengine-reloaded` v2.1.39. See [Reproduce from a clean workspace](../../docs/DEVLOG.md#reproduce-from-a-clean-workspace) for the installation layout. Run from the repository root with absolute paths. Use a fresh local analysis directory outside the checkout for the projects, extracted overlays, and exports. The overlay tool needs the EU `disc-manifest.json` from `project.py prepare` to select the correct disc layout.

```fish
set eu_disc /path/to/extracted-eu
set analysis /path/to/local/eu-analysis
set -x JAVA_HOME "$PWD/external/jdk-25.0.5+8"
set headless "$PWD/external/ghidra_12.2_PUBLIC/support/analyzeHeadless"
mkdir -p "$analysis/projects" "$analysis/exports/overlays"

bash "$headless" "$analysis/projects" Suikoden5EU \
  -import "$eu_disc/SLES_540.87" -processor r5900:LE:32:default \
  -scriptPath "$PWD/tools/ghidra" \
  -postScript ExportInstructionRanges.java "$analysis/exports/instruction-ranges.csv" \
  -analysisTimeoutPerFile 600 -max-cpu 2

python tools/overlays.py "$eu_disc/OVL" "$analysis/overlay-elfs" \
  --manifest /path/to/eu-preparation/disc-manifest.json
for elf in "$analysis"/overlay-elfs/*.elf
  set stem (path change-extension '' (path basename "$elf"))
  bash "$headless" "$analysis/projects" Suikoden5EUOverlays \
    -import "$elf" -processor r5900:LE:32:default \
    -scriptPath "$PWD/tools/ghidra" \
    -postScript ExportInstructionRanges.java "$analysis/exports/overlays/$stem.csv" \
    -analysisTimeoutPerFile 600 -max-cpu 2
end
```

Check the headless output for successful analysis and export for every ELF. Then generate the lists into a separate directory for comparison.

```fish
python tools/disc_map.py --us /path/to/extracted-us --eu "$eu_disc" \
  --names address-lists/SLES-54087/names.txt --ghidra "$analysis/exports" --out "$analysis/mapped"
```

To check an ISO without extracting it or touching an existing preparation, use `python tools/project.py check-disc --iso /path/to/disc.iso` with the project's Python requirements installed.

The mapper starts from the shipped US boot and overlay lists. It compares aligned MIPS instruction windows with relocation operands masked. It uses locally verified offsets and independently bounded edits when an entire function no longer matches. Boot-list rows in the shared overlay slot are compared against the ROMs rather than the boot ELF. The mapper prefers an exact US overlay-list entry, then looks for agreement across ROMs. It omits conflicting or overlapping EU destinations. The rewritten `ikki` initializer is bounded by the overlay's sole `MWo3` constructor and its return and delay slot. Its EU span is `0x00A94900–0x00A9558C` (end exclusive).

The merge keeps every mapped range, including proven US hand recoveries. It adds EU Ghidra ranges only if they neither share a start with nor overlap any mapped range in the same list. It drops a conflicting Ghidra range whole rather than trimming it. This adds EU-only code, such as language and PAL code, and code that Ghidra finds but the mapper cannot prove against the US lists. Lists without an export stay mapped-only, as do all lists when `--ghidra` is omitted. `unmapped.txt` records the added and dropped counts per list.

`instruction-ranges.csv` and `overlays/*.csv` are the recompiler inputs. `function-map.csv` records the US and EU ranges and evidence. `names.txt` selects the named sites for `address-map.csv`, with `overlay=NAME` before the note for sites in a named overlay. A named code address needs an independently unique instruction window or exact normalized body. The mirror-quad exception requires a unique 12-instruction window and one consistent FP base-register rename. The text setter, language getter and IOP heap free routine use reviewed code bounds checked against mapped direct callers. Named data addresses need agreeing mapped references or verified ELF metadata. GP offsets need agreeing signed operands in exact mapped bodies. A missing or ambiguous named address makes the command exit nonzero and is recorded in `unmapped.txt`.

The native runtime build selects the disc with CMake's `SUIKODEN_DISC` cache variable (default `SLUS-21291`). The build scripts pass the preparation's serial. CMake generates `suikoden5_disc_map.inc` from the CSV on EU and uses an empty identity map on US. A runtime address missing from the EU table fails to compile. Debug room translations are US-only.

## Coverage

The boot list contains 15,674 ranges, including 15,049 mapped rows (21 of them overlay aliases). The 17 overlay lists contain 5,674 ranges, including 5,644 mapped rows. All 151 named sites mapped, including the generated fix sites, the `sceSifInitRpc` binding and the runtime bindings.

The generated `unmapped.txt` lists unmapped US ranges and candidate EU gaps from mapping alone, before the Ghidra merge. Those gaps can include embedded data and are not confirmed functions. The merged lists do not guarantee complete code coverage.

Two US hand entries are intentionally left out of the EU boot list. `0x004A6434` is data, a Shift-JIS string that Ghidra disassembled as code. The US boot entry at `0x00A5EEE0` is in the zero-filled overlay segment and has no EU boot counterpart. The real function is in the `checker` overlay list at EU `0x00A690D0`.
