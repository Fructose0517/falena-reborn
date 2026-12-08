# Eight more PS2 PC ports: what they do that we don't (survey 2, 2026-12-07)

The first survey (`ps2-ports-60fps-survey.md`, 2026-12-05) read the ten most-starred PS2 entries of RecompLauncher's
catalog plus God of War, for 60 fps and builds. This one reads the next tier, chosen because they work as we do:
static recompilations, most of them built on the player's PC from the disc. Same catalog
(`recomplauncher.com/pc-catalog.json`, 149 PS2 entries on 2026-12-07); rank is by GitHub stars.

| Rank | Project (repo, commit read) | Game | How it is made | Built where | Stars / players |
|---|---|---|---|---|---|
| 10 | aikatore/recvx-enhanced-port (d19d0c6) | Resident Evil Code: Veronica X | decompilation port (C), not a recomp | prebuilt | 305 / 339 |
| 13 | God-Hand-Rearmed/God-Hand-Rearmed (621c5a2) | God Hand | PS2Recomp fork, PCSX2 GS as renderer | **prebuilt zip with the translated game in it** | 288 / 234 |
| 29 | Sinan-Karakaya/DQ8-Recompiled (9042b5c) | Dragon Quest VIII | PS2Recomp, own SDL3 GPU renderer | player's PC (Windows, macOS, Linux) | 152 / 164 |
| 40 | Destinity13/TimeSplitters-2-Native-Recomp-… (17e3d07) | TimeSplitters 2 | PS2Recomp fork, PCSX2 GS through a bridge | player's PC, **bundled zig clang 22, ~3 min** | 106 / 76 |
| 41 | victor-takai/rogue-galaxy-recomp (34ede64) | Rogue Galaxy | PS2Recomp + 46 patches, DQ8's renderer | player's PC, ~20 min (as ours) | 102 / 97 |
| 42 | thiagordsfx/urban-reign-recomp (8090119) | Urban Reign | PS2Recomp, PCSX2 GS (moved from a pixel-accurate one) | prebuilt | 94 / 210 |
| 43 | ptfpinho23/rule-of-rose-recomp (4769bc5) | Rule of Rose | own recompiler (Python to C) and runtime | player's PC, **bundled compiler + prebuilt runtime, a few minutes** | 92 / 46 |
| 45 | Yaz-Myst/ZOE-Recompiled (b6a11d0) | Zone of the Enders | PS2Recomp copy | player's PC (VS 2022) | 84 / 78 |

Licences: GPL-3.0 (God Hand, DQ8, TimeSplitters 2, Rogue Galaxy, Urban Reign, ZOE) and MIT (RE CVX, Rule of Rose); all
compatible with ours if code is taken, with credit.

## 1. Setup in minutes, nothing to install (Rule of Rose, TimeSplitters 2)

Ours: setup installs Visual Studio Build Tools with Clang (about 9 GB) and compiles everything, about 21 minutes on the
test PC for an update (Windows Sandbox run 25). Two ports get this down to a few minutes with nothing installed:

- **Rule of Rose** ships a "build kit" (`release/make-kit.sh`): a pinned C compiler (Zig 0.13 on Linux; llvm-mingw
  objects on Windows), a standalone Python, the recompiler, and **the runtime already compiled**. Only what is derived
  from the game is compiled on the player's PC: the generated code plus three runtime files that include generated
  headers (`ONDEVICE="support.c vu.c interp.c"`). The launcher's PREPARE GAME runs `ror-build --iso … --out …`;
  `ror-build --check` answers at once whether the prepared game matches this disc and this package. Each disc is
  prepared into its own folder, with its own memory card.
- **TimeSplitters 2**: "Each package brings its own compiler and prebuilt libraries": zig's clang 22, about 3 minutes
  on a desktop PC (README; 7-Zip advised for the 8,000 small compiler files).

For us this is issue #19 with a second half the first survey did not have: **a prebuilt runtime**. paraLLEl-GS,
Granite, raylib, ps2xRuntime and ps2xIOP contain nothing from the game, so CI can compile them once per release.
Before deciding, count how much of our 1,399 build steps is runtime and how much is generated code; the generated part
stays on the player's PC either way.

## 2. A shipped PGO profile (TimeSplitters 2)

TimeSplitters 2 builds the player's game with a profile recorded once from an instrumented build run through story,
sniper and deathmatch (`docs/PERFORMANCE.md`): menus 48.6 to 59.9 fps, about 12% less CPU. It works because the
compiler is pinned (the bundled zig clang 22), so the profile always matches it. We measured MSVC PGO on 2026-11-26
(DEVLOG "60 fps: LTO and PGO": about +1 fps mean, +3 on the worst second of the throne room) and left it out of player
builds because the profile has to come from the same compiler version. clang-cl follows the player's Visual Studio
release, so the same objection holds; with a bundled, pinned clang (item 1) it falls away. The generated code is the
same on every PC with the US disc, so one profile fits all.

## 3. Interpolation without guessing: replay the 3D program (Rule of Rose)

The user still sees artefacts with our geometry interpolation (2026-12-06). Rule of Rose had the same faults and
documents them (`recomp/NOTES.md`, "Frame interpolation: validated pairs and shared vertices"): about 11% of pairs
made by draw-list position joined two different triangles, and primitives without a partner opened cracks along
shared edges ("black outlines"). Its fixes, in order:

1. **Check every pair** (`hwi_check`): same vertex count, equal texture coordinates (0.75 texel), area within a factor
   of 4, same facing, within 96 pixels. Failed pairs look for another partner with the same texture coordinates, taken
   only if it is twice nearer than the second nearest.
2. **Vote per shared vertex**: every pair touching a vertex must name the same previous position; the majority wins
   and dissenting pairs are dissolved. That closes the cracks and keeps multi-pass layers together.
3. **Replay the frame's VU1 commands with interpolated inputs** (`recomp/rt/vinterp.c`): runs and objects are matched
   by command structure and the addresses their data comes from; the frame's commands are then run again on a private
   VIF/VU1 with the camera interpolated (rotation slerp, eye lerp) and each object's matrices slerped and lerped. The
   result is a real in-between pose for every matched run, not a blend of guessed pairs. Pairing by position stays
   only as a fallback.

Ours (`runtime/suikoden5_interp.cpp`) has packet alignment by signature (Myers diff) and texture-coordinate pairing for
unmatched packets, but no per-pair check and no per-vertex vote. Steps 1-2 are contained changes in that file. Step 3
needs Suikoden V's VU1 command format (where the camera and object matrices are) and our VU1 JIT run on a copy; it is
the larger step, and the one that removes guessing.

## 4. The GPU cost on weaker PCs: PCSX2's hardware renderer (Urban Reign, God Hand, TimeSplitters 2)

Three of the eight draw through PCSX2's GS (GPL-3.0, like us). Urban Reign wrote down why it left a pixel-accurate GS
like ours (`docs/GS_PCSX2.md`, Portuguese): internal resolution there is supersampling, so 2x costs 4 samples per pixel
and 4x 16 (~6 ms at 1x, ~13 ms at 2x with 8 fighters, ~50 ms projected at 4x), and HD textures do not fit a 4 MB
emulated VRAM. PCSX2's hardware renderer draws each GS primitive as a native GPU draw at the target scale and has
texture replacement built in. That is our "Hardware tiers" finding (supersampling is nearly the whole GPU cost; the
Ryzen's Radeon at ~14 fps in the palace) and issue #13.

This is a large change with risks we know from emulation: the hardware renderer needs per-game fixes where
paraLLEl-GS is exact, and our HD textures, interpolation and widescreen layers all sit on paraLLEl-GS. Smaller steps
first, from TimeSplitters 2: an **Auto resolution** that starts low and steps down fast when the frame rate drops (and
remembers the step), and a **Weak PC preset** (1x, no extra filtering). Its "no GPU readback every frame" item is
worth a check on our side too.

## 5. 60 fps logic: tests at 30 and 60 (God Hand), the time step (Rogue Galaxy)

- **God Hand** replays recorded cases headless at 30 and at 60 fps and compares the game state frame by frame
  (`Replay-Cases.cmd`, `tools/fps60/`: CSV of RAM counters, object timelines, whole-RAM snapshot comparison with the
  words that vary between two runs of the same build left out). Every build replays every case: a 60 fps change that
  shifts the game's logic shows up as a differing line. Its 60 fps code is the community PCSX2 patch ported into
  switchable recompiler patches (`src/kamite/frame_patches.cpp` maps each pnach line to its patch).
- **Rogue Galaxy** found the game's own time step (`GameSceneGetTimeStep`, a scale from the measured frame time) and
  drives it (`src/scene_timing.cpp`, `docs/sixty-fps-logic.md`), then went through what the game still counts in
  frames (pad auto-repeat, NPC chase speed still open).

We have smoke captures but no 30/60 equivalence check. Our 60 fps mode changes walk speed, timers and other sites
(DEVLOG "60 fps"); a God Hand-style comparison (same pad file at 30 and 60, compare positions and counters at matching
game times) would catch the ones still missed.

## 6. Other regions and languages (RE CVX, Rule of Rose, Rogue Galaxy)

PR #22 makes the European disc a second game build. Two other ways exist:
- **RE CVX** keeps the US release as the game and **imports** other releases' texts from the player's own images
  into `mods/import/<source>/<lang>/` (`docs/LANGUAGES.md`): French, German, Spanish in about 7 seconds each, with
  fonts, menus, subtitles. For issue #14 (French text) this avoids a second set of address lists.
- **Rogue Galaxy** does the same kind of thing for its "Text in French, German, Spanish or Italian (experimental)"
  and its undub (`Install-European.bat`, `Install-Undub.bat`).
- **Rule of Rose** keeps one prepared game and one memory card folder per disc, chosen by the launcher from the disc
  it is given. PR #22 gets the same separation by asking for a separate setup folder per disc (and a separate resume
  state in the shared data folder); the setup window could make that folder itself.

## 7. Smaller things

| Idea | Where | For us |
|---|---|---|
| **Add to Steam** button in the launcher (library entry with art), Steam Deck in Game Mode | God Hand | Steam Deck players once Linux setup works (issue #15) |
| In-place updater: download the release zip, swap program files, keep settings/saves | God Hand (`launcher_update.cpp`) | Our setup exe is downloaded by hand each time |
| The game's sound driver translated to native code | ZOE 1.1.0 | Our IOP + SPU2 is ~8.5% of the game thread; low priority |
| Skip drawing a late frame, keep game and sound speed | ZOE 1.1.0 (and Tenkaichi 3 in survey 1) | Survey 1 item 6 |
| README options list and launcher manifest generated from the settings table, with a `--check` | God Hand (`tools/readme/gen_readme.py`, `gen_manifest.py`) | We generate PC Settings and the launcher from `switches.json`, and `tests/test_switches.py` checks that the README names every player setting; the README text itself is by hand |
| Renderer shared between projects (Rogue Galaxy uses DQ8's `dq8-gfx`) | Rogue Galaxy | Our paraLLEl-GS patches could be offered the same way |
| Ships the translated game in its release zip | God Hand | We decided against this (survey 1, GT4) |

## What we could do, in order

1. **Interpolation, steps 1-2** of item 3 (pair checks, per-vertex vote): contained, aimed at the artefacts the user
   reported. Step 3 (VU1 replay) after a look at Suikoden V's VU1 command lists.
2. **Issue #19 extended**: bundled pinned compiler + prebuilt runtime in the release; then a shipped PGO profile.
   First measure what share of the build is runtime.
3. **A 30/60 equivalence check** for the 60 fps mode.
4. **Auto resolution and a Weak PC preset** for issue #13 and weaker GPUs; PCSX2's renderer only as a later study.
5. For issue #14: compare the RE CVX import approach with PR #22's second build before French text work starts.

## Sources

Shallow clones (commits above) in the session scratchpad, read on 2026-12-07. Main documents: rule-of-rose-recomp
`README.md`, `recomp/NOTES.md`, `recomp/rt/vinterp.c`, `release/make-kit.sh`, `launcher/mainwindow.cpp`;
TimeSplitters-2 `README.md`, `docs/PERFORMANCE.md`; God-Hand-Rearmed `README.md`, `docs/BUILDING.md`,
`Replay-Cases.cmd`, `src/kamite/frame_patches.cpp`; rogue-galaxy-recomp `README.md`, `docs/HOW-IT-WORKS.md`,
`docs/sixty-fps-logic.md`, `patches/ps2recomp/`; DQ8-Recompiled `README.md`, `tools/launcher/launcher_tools.cpp`;
urban-reign-recomp `README.md`, `docs/GS_PCSX2.md`; ZOE-Recompiled `README.md`; recvx-enhanced-port `README.md`,
`docs/LANGUAGES.md`.
