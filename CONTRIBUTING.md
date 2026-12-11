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

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) explains how the parts fit together.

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
| `tools/smoke.sh`, `tools/map-sweep.sh`, `tools/overlay-sweep.sh` | The release smoke test and the debug-room sweeps of every map and test (on top of `probe.sh`) |
| `tools/worktree.sh`, `tools/lane.sh`, `tools/lane.ps1`, `tools/run-lock.sh` | Work lanes and the one-game-at-a-time run lock ("Working in parallel" below) |
| `tools/hd_pack.py`, `tools/jp_voices.py`, `tools/ps2_memcard.py` | Setup helpers: the HD texture pack, the Japanese voices, memory card import |
| `tools/overlays.py`, `tools/overlay_seeds.py`, `tools/overlay_main_calls.py`, `tools/scan_code_pointers.py`, `tools/split_functions.py` | Overlay extraction and the static triage that feeds `RecoverIndirectTargets.java` |
| `tools/text_dump.py`, `tools/debugroom_names.py`, `tools/debugroom_strings.py` | The game's text and the debug room's translated strings |
| `tools/switches.py`, `tools/compact-attempts.py`, `tools/bmp2png.py` | Switch registry generator, lossless shrinking of old probe runs, frame dump conversion |
| `tools/pgs/`, `tools/pgs-shaders/`, `tools/compile_pgs_shaders.sh` | paraLLEl-GS: offline GS dump replay, our shader variants and their SPIR-V headers |
| `setup.sh`, `play.sh`, `tools/build-linux.sh` | The native Linux build and launch (DEVLOG "Native Linux build") |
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
.\tools\build-windows.ps1 -Stage Runtime -Dev   # configure and build the game as a development build
.\tools\rebuild-windows.ps1                 # incremental rebuild of a configured build
```

`-Dev` (CMake `FALENA_DEV`; `-DebugKeys` is its old name) makes a development build: the hotkeys
(F1 debug menu, F4/Space fast-forward, F5/F9 save and load a state, F6 upscaler, F7 frame
generation), every debug-tier switch of `runtime/switches.json`, and PS2Recomp's ImGui "Runtime
Debugger" window (CMake `PS2X_ENABLE_DEBUG_UI`; hidden at start, F10 toggles it), the F-key hotkeys
(F1 menu, F3 frame rate, F4/Space, F5/F9, F6, F7, F8). Player builds (`setup.ps1`, the setup window)
leave all of that out and read debug switches as unset; only F11 (full screen) is in every build. `tools/probe.sh` sets only debug switches by default and runs without
settings.ini (`--settings user|none|FILE`; `--free` runs use the player's file).

Every build uses one MSVC toolset, pinned in `tools/toolchain.ps1` (now 14.51, Visual Studio
Build Tools 2026): the build scripts find the Visual Studio instance that has it and enter its
shell with `-vcvars_ver`, so players compile with the compiler the game is tested with. Install
the side-by-side component it names (Visual Studio Installer > Modify > Individual components) so a
Visual Studio update does not remove it; without it the build warns and uses the newest compiler.
Moving to a newer toolset is one change to that file, checked with `tools/smoke.sh` and the
regression tests.

The analysis side (Python, Ghidra, `tools/probe.sh`) is developed under WSL; the build always runs
with MSVC on Windows, driven from WSL through `powershell.exe` (run it from a Windows directory, not
the `\\wsl$` path). After re-exporting function ranges from Ghidra, run
`tools/project.py recompile --ghidra-csv private/config/instruction-ranges.csv --update` and copy the
lists into `address-lists/`.

### On Linux

The game also builds natively with GCC or Clang (DEVLOG "Native Linux build"). `./setup.sh --iso <your
disc image>` does everything from scratch; for day-to-day work:

```sh
tools/build-linux.sh --stage tools        # the recompiler, once (build/linux-tools)
tools/build-linux.sh --dev                # configure and build the game as a development build
cmake --build build/linux-runtime --target ps2EntryRunner   # incremental rebuild
```

On macOS the same script builds into `build/macos-tools` and `build/macos-runtime`.

The game is `build/linux-runtime/ps2xRuntime/FalenaReborn` (`build/macos-runtime/...` on macOS); `./play.sh` starts it with the disc image
setup.sh remembered. Code shared with Windows has to compile with both MSVC and GCC: no MSVC-only
keywords (`__stdcall`, `__forceinline`) without a guard, and no function declarations inside
functions of an anonymous namespace (they get internal linkage and do not link under GCC).
`tools/probe.sh` and `tools/smoke.sh` still drive the Windows build from WSL.

## Testing

```sh
.venv/bin/python -m unittest discover -s tests                     # Python tests (synthetic data only)
cmake -S tests/iop-cd-buffer -B build/iop-cd-buffer -G Ninja && cmake --build build/iop-cd-buffer && ctest --test-dir build/iop-cd-buffer
```

`suikoden_priority_test.exe` in the Windows build directory is the EE kernel regression test (on
Linux: `cmake --build build/linux-runtime --target suikoden_priority_test`, then run it from
`build/linux-runtime/ps2xRuntime`), and
`suikoden_vu1_replay` replays recorded VU1 calls against the reference interpreter.

Before a release, `tools/smoke.sh` plays five short scenes (title, a walk, a battle, a movie ending,
a memory card save) with what players get and checks each: no missing translated code, frame rate,
sound, and the picture against stored references (`--update` stores new ones). Run it on both
discs: a second checkout prepared for the European disc has its own states, references and test
card in its `private/`, and runs the same scenes in English (DEVLOG "European disc: smoke test"). It runs the
development build, so also build the game as players do (`tools/build-windows.ps1 -Stage Runtime
-BuildRoot <another folder>`, without `-Dev`) and update a folder set up by the last release in
Windows Sandbox (DEVLOG "Updates missed address-list changes; player builds did not compile"). Before moving
`ps2recomp-revision.txt`, `tools/check-upstream.ps1 -Ref <revision>` lists every one of our
PS2Recomp changes that no longer applies, without touching the checkout; `-Compile` also builds and
links the runtime and IOP libraries (name clashes), `-Checkout DIR` checks a checkout being reworked.
A text check passing is not enough: read upstream's changes too (ROADMAP section 5, "PS2Recomp
upstream move").

In-game checks use `tools/probe.sh` (WSL): it rebuilds, runs the game with a scripted input route
and optional diagnostics, and archives everything in `private/attempts/<name>-<NN>/`.
`tools/compact-attempts.py` shrinks older runs without losing anything (PPM frames to PNG, dumps
to `.zst`); unpack a dump with `zstd -dk` before reading it with a tool.

The game reads the disc image from `private/disc/` by default, over `\\wsl.localhost`, which slows
the game thread down noticeably (DEVLOG "Lowest tier: probe overhead"). For runs that measure speed,
copy the image to a Windows disk and put its WSL path on one line in `private/config/probe-iso`
(for example `/mnt/d/Falena/Suikoden V.iso`); `SUIKODEN_PROBE_ISO` overrides it for one run. Each
run writes the image it read to `disc.txt` in its folder. Timing runs also need the PC to
themselves: no other game window or build while they run.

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

Text we show with the game's font is written in English and passed through `suikodenTr()`
(`runtime/suikoden5_i18n.h`); give it a row in `runtime/i18n.tsv` (French, Italian, German,
Spanish, and the most characters its place holds) and run `tools/i18n.py`. `tests/test_i18n.py`
fails when a translated string or a PC Settings label, tab or choice has no row, or a translation is
too long, not Latin-1 or has other placeholders.

## Working in parallel

Several people or agent sessions can work at once in work lanes: extra git worktrees at fixed
paths next to the main checkout (`../<repo>-lane-1` to `-lane-3`), each with its own branch and
its own build folder (`%LOCALAPPDATA%\Falena-Reborn\build-lane-<N>`, about 3.6 GB).

```sh
tools/worktree.sh claim my-change    # a free lane (made on first use), branch work/my-change from main
tools/worktree.sh build 1            # only the first time a lane is used (~15 minutes)
tools/worktree.sh release            # in the lane, once work/my-change is merged into main
tools/worktree.sh status             # who has which lane
```

Open the session (or editor) in the lane's folder. Its `probe.sh`, `smoke.sh` and
`rebuild-windows.ps1` use the lane's own build folder; a released lane keeps its folder and build,
so the next user rebuilds incrementally. `tools/worktree.sh remove N` deletes a free lane and its
build folder.

Shared between all lanes: `private/` (save states, attempt runs with one numbering, the disc
image, generated code), `external/`, `.venv`, `resources/` and `CLAUDE.md` are links to the main
checkout's. So:
- run `tools/project.py recompile` from one checkout at a time, and only for translation changes
  meant for everyone (all lanes build from the same generated code);
- a branch that changes the PS2Recomp pin or `patches/ps2recomp` cannot build in a lane (the build
  stops at the patch check against the shared `external/PS2Recomp`);
- the PC is shared too: `probe.sh` and `smoke.sh` take a run lock (`private/run.lock`, shared by
  every lane), so one game runs at a time: a second run waits, printing who holds it, and also
  waits for a game started by hand. `FALENA_RUN_LOCK_WAIT=0` fails at once instead, and
  `FALENA_RUN_LOCK=off` skips the lock. Builds outside a probe (`worktree.sh build`,
  `rebuild-windows.ps1`) do not take it: timing runs still need the PC without them.

In a shared checkout (two sessions in the same folder), never stage files for someone else's
commit: `git add` puts them in the index every checkout of that folder commits from.

## Reporting a problem

The setup window's "Something wrong?" card (or `FalenaRebornSetup.exe --collect-logs`) zips the
logs without any game data. Please say what you did, what you expected and what happened; a save
state or memory card save of the spot helps, but share it privately: it contains game data.
