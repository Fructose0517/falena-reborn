# Contributing to Falena Reborn

Thanks for looking. This guide covers how the project is laid out, how to build and test it, and the
few rules that keep it legal and reproducible. The engineering history (every bug, how it was traced
and fixed) is in [docs/DEVLOG.md](docs/DEVLOG.md); code comments cite its sections as
`DEVLOG "Section title"`.

## Ground rules

- **No game data, ever.** Do not commit or upload the disc image, anything extracted from it, BIOS
  files, generated C++, game executables, save states, memory cards, screenshots of debug dumps or
  HD texture packs. `private/`, `external/`, `build/` and `resources/` are git-ignored for this
  reason. The address lists in `address-lists/` are the one exception: they hold function addresses
  only, no code or data.
- **Never edit `external/PS2Recomp` by hand.** The pinned upstream checkout may only differ from
  `ps2recomp-revision.txt` by the committed series in `patches/ps2recomp/`. Every other runtime or
  IOP change is a build-copy patch in `tools/cmake/*.cmake`: it copies an upstream source into the
  build directory and replaces exact text there (`suikoden_replace_once` fails the configure when
  upstream text changes). Game-specific behaviour goes in `runtime/suikoden5_overrides.cpp`.
- **Evidence over impressions.** A fix comes with the run that shows it (before and after), and a
  DEVLOG section saying what was wrong, how it was found and what changed. A screenshot or a running
  game is not proof of correct behaviour; compare with real hardware or PCSX2 where possible.
- **Prefer translating the game's own code** to replacing it with host stubs: several of the
  hardest bugs were HLE stubs with the wrong ABI or semantics (DEVLOG "Elliptical shadows",
  "Lordlake colour wash").
- Contributions are accepted under the project's licence, GPL-3.0-or-later.

## Layout

| Path | What it is |
| --- | --- |
| `runtime/` | The game-side C++ added to PS2Recomp's runtime: overrides, renderer glue (paraLLEl-GS), widescreen, frame interpolation, sound, save states, settings, in-game PC options |
| `tools/project.py` | The pipeline: `bootstrap` (pinned externals + patch series), `prepare` (check and extract the disc), `recompile`, `recompile-overlay`, `extract-iop-cdvdfsv` |
| `tools/cmake/` | Build-copy patches of PS2Recomp's runtime and IOP, included by `runtime-integration.cmake` |
| `tools/ghidra/` | Ghidra scripts: export instruction ranges, recover indirect targets, decompile |
| `tools/vu1/` | VU1 microprogram translator, decoder, disassembler and simulator |
| `tools/analysis/` | Investigation tools: GS dump parsing, texture and frame dumps, FPU audit, IOP timing, IRX disassembly |
| `tools/movies/` | Optional AI upscaling of the game's movies (local only) |
| `tools/*.ps1`, `tools/probe.sh` | Windows build, play, and the one-command debug run |
| `patches/ps2recomp/` | The small committed patch series applied to the PS2Recomp checkout |
| `address-lists/` | Function ranges of the boot ELF and its 17 overlays (see its README) |
| `launcher/FalenaSetup/` | The WPF setup window (`FalenaRebornSetup.exe`) over `setup.ps1` |
| `third_party/` | Vendored code from transformers-armada-recomp (VU1 JIT, SPU2 model) |
| `tests/` | Python tests, IOP tests, the VU1 replay harness and other test executables |

## Building

On Windows, `setup.ps1 -Iso <your disc image>` does everything from scratch (see the README).
For day-to-day work:

```powershell
.\tools\build-windows.ps1 -Stage Tools      # the recompiler, once
.\tools\build-windows.ps1 -Stage Runtime -DebugKeys   # configure and build the game, with the development keys
.\tools\rebuild-windows.ps1                 # incremental rebuild of a configured build
```

`-DebugKeys` compiles the development hotkeys into the game: F1 debug menu, F4/Space fast-forward
(with `SUIKODEN_DEBUG=1`, which `tools/probe.sh` sets), F5/F9 save and load a state, F6 upscaler and
F7 frame generation toggles. Player builds (`setup.ps1`, the setup window) leave them out; F3 (frame
rate) and F11 (full screen) are in every build.

The analysis side (Python, Ghidra, `tools/probe.sh`) is developed under WSL; the build always runs
with MSVC on Windows, driven from WSL through `powershell.exe` (run it from a Windows directory, not
the `\\wsl$` path). After re-exporting function ranges from Ghidra, run
`tools/project.py recompile --ghidra-csv private/config/instruction-ranges.csv --update` and copy the
lists into `address-lists/`.

## Testing

```sh
.venv/bin/python -m unittest discover -s tests                     # Python tests (synthetic data only)
cmake -S tests/iop-cd-buffer -B build/iop-cd-buffer -G Ninja && cmake --build build/iop-cd-buffer && ctest --test-dir build/iop-cd-buffer
```

`suikoden_priority_test.exe` in the Windows build directory is the EE kernel regression test, and
`suikoden_vu1_replay` replays recorded VU1 calls against the reference interpreter.

In-game checks use `tools/probe.sh` (WSL): it rebuilds, runs the game with a scripted input route
and optional diagnostics, and archives everything in `private/attempts/<name>-<NN>/`.

```sh
tools/probe.sh -n title-check --skip-intro -s "wait:8,cap:title"     # run tools/probe.sh -h for all options
tools/probe.sh -n walk --game --load my-state -s "waitload,key:UP:#120,cap:walk,quit"   # private/states/my-state.state
```

Use save states (`save:NAME` steps, `--load`) and the deterministic flip clock (DEVLOG
"Deterministic routes: the flip clock") so a round takes seconds instead of minutes. Settings and
debug switches are environment variables named `SUIKODEN_*`, all declared in `runtime/switches.json`
(listed in [docs/SWITCHES.md](docs/SWITCHES.md)). A new or changed switch goes there first; then run
`tools/switches.py`, which regenerates the PC Settings model, the launcher manifest's settings, the
list and the constants that code reads them with: `suikodenSwitch(suikoden_switch::NAME)` from
`runtime/suikoden5_switch.h` (an undeclared name does not compile). `tests/test_switches.py` fails when code reads an undeclared switch or a player setting is
missing from the README.

## Reporting a problem

The setup window's "Something wrong?" card (or `FalenaRebornSetup.exe --collect-logs`) zips the
logs without any game data. Please say what you did, what you expected and what happened; a save
state or memory card save of the spot helps, but share it privately: it contains game data.
