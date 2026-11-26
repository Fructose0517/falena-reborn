# Address lists

Function ranges of the US release's boot ELF (`instruction-ranges.csv`) and of its 17 code
overlays (`overlays/<name>.csv`): name (`code_<address>`), start, end and size of each function,
recovered with Ghidra plus this project's recovery passes. They contain addresses only, no code or
data from the game.

The recompiler needs them (`tools/project.py recompile --ghidra-csv`, `recompile-overlay`), and a
player's PC cannot run Ghidra, so `setup.ps1` reads them from here. They only fit the boot ELF whose
SHA-256 `tools/project.py` checks (`KNOWN_ELF_SHA256`).

Development: the working copies are `private/config/instruction-ranges.csv` and
`private/overlays/ranges/*.csv`; after re-exporting ranges, copy them here
(`tests/test_address_lists.py` fails while they differ).
