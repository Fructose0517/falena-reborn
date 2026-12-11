# How Falena Reborn fits together

A map for new contributors: what each part does, where it lives and which DEVLOG section explains
it. The DEVLOG ([docs/DEVLOG.md](DEVLOG.md)) holds the evidence for every claim; cite its sections
as `DEVLOG "Section title"`. For the rules of changing things, see [CONTRIBUTING](../CONTRIBUTING.md).

## From the disc to the game

```
player's ISO ──► tools/project.py prepare ──► private/game/  (boot ELF SLUS_212.91, DATA.PAK, MODULES, OVL/)
                  (ISO 9660, SYSTEM.CNF and ELF hash checked)
boot ELF + address-lists/ ──► PS2Recomp (ps2xRecomp) ──► private/generated/*.cpp  (one C++ function per
                  guest function; tools/project.py recompile applies our translation fixes)
OVL/*.ROM ──► tools/overlays.py + recompile-overlay ──► private/generated-ovl/<overlay>/
generated C++ + PS2Recomp runtime (patched at build time) + runtime/ ──► FalenaReborn.exe
```

- **Static recompilation.** The game's MIPS (Emotion Engine) code is translated ahead of time into
  C++ (`private/generated/`, never committed: it is derived from the game). Function boundaries come
  from Ghidra (`tools/ghidra/`, exported to `address-lists/`). `tools/project.py` rewrites known
  translator mistakes after every recompile (SQRT.S operands, MOVZ/MOVN, soft-float libm stubs...:
  DEVLOG "Cause found and fixed: SQRT.S operand", "Elliptical shadows: wrong-ABI libm stubs").
  `tools/analysis/audit_fpu.py` checks every translated FPU instruction against its word.
- **Overlays.** `OVL/*.ROM` are LZSS-packed code loaded at `0xA51600` (battle, menus...). Each is
  recompiled on its own; the runtime picks the table by the overlay id (`runtime/suikoden5_overlays.cpp`,
  DEVLOG "Overlays"). `tools/overlays.py` wraps each in an ELF; code the header counts as data
  (the duel's constructor) is listed there (`CODE_IN_DATA`) and gets an executable section.
- **Players build it themselves.** `setup.ps1` (and the setup window in `launcher/FalenaSetup/`; `setup.sh` on Linux)
  runs this whole pipeline on the player's PC from their own disc: nothing derived from the game
  is distributed (DEVLOG "Setup for players", "Building from the ISO alone"). Every build script
  takes the compiler from `tools/toolchain.ps1` (MSVC 14.51, Build Tools 2026; DEVLOG "Pinned
  toolchain"), so players compile with the toolset the game is tested with. The game itself is
  compiled with that Visual Studio's clang-cl against the MSVC 14.51 headers and libraries
  (`build-windows.ps1 -Compiler`, default clang-cl for the game, cl for the recompiler; DEVLOG
  "60 fps: clang-cl for every build"). The build scripts run on
  setup's own pinned Python, a portable CPython in `.tools\python` (python-build-standalone, also
  pinned in `tools/toolchain.ps1`; DEVLOG "Portable Python"), never the PC's.

## The running game

| Piece | What it does | Where |
| --- | --- | --- |
| EE (game) thread | Runs the translated functions. A dispatcher resumes guest PCs through a function table; translated code returns to it at checkpoints, where the scheduler charges EE cycles (counted per basic block), runs timers, VBlank and interrupts. Each translated function keeps the guest GPRs it uses in C++ locals, written back (only those changed) around guest calls, returns and other code that reads `ctx`, and reloaded (only those read again) after them; JAL/JALR call targets of the main table through one inline helper, `suikodenCallGuest` (`tools/codegen_locals.py`, run last by `fix_generated_tree`; `runtime/suikoden5_cg.h`; `SUIKODEN_CODEGEN=classic` at recompile time leaves it out) | PS2Recomp runtime + `tools/cmake/runtime-integration.cmake`; DEVLOG "Forest speed: split functions and EE cycle charge", "Game thread: register locals", "Game thread: write-backs and direct calls" |
| Game-specific overrides | Guest functions replaced by C++ (`runtime.replaceFunction`): MPEG end, pad, heap, frame interval, widescreen, options page, battle hint, battle clock (battle speed)... | `runtime/suikoden5_overrides.cpp` and the feature files |
| IOP | The PlayStation 2's second processor, emulated: the game's own IOP modules (CRI ADX, sound driver, CD service) run on an R3000 interpreter driven by EE cycles; RPCs bridge the two | `external/PS2Recomp/ps2xIOP` + `tools/cmake/iop-*.cmake` (`iop-fast.cmake` + `runtime/suikoden5_iop_fast.h`: the common instructions inline); DEVLOG "Palace freeze: IOP critical sections", "Palace freeze: RPC server priority", "Game thread: the IOP interpreter's fast path" |
| Sound | An SPU2 model (from transformers-armada-recomp) under the IOP, played through raylib | `third_party/transformers-armada-recomp/spu2`, `runtime/suikoden5_spu2_glue.cpp`, `runtime/suikoden5_audio.cpp`; DEVLOG "Sound: SPU2 model" |
| VU1 / VIF / DMA | Vector unit 1 programs (the 3D transform) through a JIT, with an exact interpreter as reference; VIF unpack and PATH3 ordering | `tools/cmake/vu1-*.cmake`, `vif-unpack-log.cmake`, `third_party/.../vu1`; DEVLOG "Harbour speed", "PATH3 window order" |
| GS (graphics) | The game's GIF packets go to paraLLEl-GS (Vulkan) on a worker thread; a CPU rasteriser remains as fallback and reference; *Screen shading*: the HD pack's two shading gradients can be refused (`suikodenPgsReplacement`) and the camera-wide subtractive shade layer of the capital's maps given alpha 0 on its way to paraLLEl-GS (`bottomShade`, DEVLOG "Screen shading"); *HD pack*: textures match by their PCSX2 key, on either disc; the European font's two keys take the US pages' files (DEVLOG "HD texture pack on the European disc") | `runtime/suikoden5_pgs.cpp`, `runtime/suikoden5_gs_async.cpp`, `tools/cmake/parallel-gs.cmake`; DEVLOG "GPU renderer: paraLLEl-GS" |
| Window | raylib/OpenGL window: picture latch at VBlank, vsync (or, with *Variable refresh*, `SUIKODEN_VRR`, no vsync and one swap per published picture: `suikodenWindowFrameCap`, DEVLOG "Variable refresh"), FSR 1 upscaling (its EASU pass once per new picture, `suikodenUpscaleDrawFrame`; DEVLOG "Window redraws: EASU once per picture"), colour pass, 16:9 handling, overlays (dialogue log, quit dialog, the background pause, toasts; the dialogs and the background pause hold the game thread at the save-state hook through `g_suikodenPauseGame` / `g_suikodenPauseBackground`, `runtime/suikoden5_resume.cpp`, DEVLOG "Pause in background"; in the game's window art from the HD pack, or from the disc's `DATA.PAK` when the pack is off or missing: DEVLOG "Window art from the disc") | `tools/cmake/runtime-integration.cmake` (window loop), `runtime/suikoden5_upscale.cpp`, `suikoden5_colour.cpp`, `suikoden5_widescreen_*.cpp`, `suikoden5_game_ui.cpp`, `suikoden5_disc_art.cpp`, `suikoden5_pgs_share.cpp` (prototype: the picture in shared GPU memory, `SUIKODEN_PGS_SHARE=1`; DEVLOG "Window thread: the picture in shared GPU memory") |
| Frame interpolation | Optional in-between pictures drawn from GS packets on a second paraLLEl-GS instance; the window times them by the VBlanks between frame ends (`suikodenPgsMidSpan`); x4 by default (2x picture), `SUIKODEN_INTERP_SS=16` gives the 4x output shrunk on the GPU to the window size (`suikodenPgsSetMidTarget`) | `runtime/suikoden5_interp.cpp`, `suikoden5_framegen.cpp`; DEVLOG "Frame interpolation from GS packets" |
| macOS | The Linux scripts also build on an arm64 Mac: the x86 SSE code goes through sse2neon, the VU1 fast engine runs as its pair interpreter (its JIT is x86-64), the GPU renderer through MoltenVK | `runtime/suikoden5_simd.h`, `tools/cmake/vu1-jit.cmake`; DEVLOG "macOS (Apple silicon) build" |
| Controllers | raylib reads pads through GLFW's gamepad API; on Linux, mappings for pads GLFW has none for are added after the window opens (a built-in list, `gamecontrollerdb.txt` in the data folder, Steam's `SDL_GAMECONTROLLERCONFIG`). Windows is unchanged | `runtime/suikoden5_gamepad.cpp`; DEVLOG "Linux play test and controllers without a mapping" |
| Movies | MPEG decode as HLE (FFmpeg) behind the game's own libmpeg calls; the HD movies (opt-in) and the test movie swap know each movie by its sectors in `movies\index.txt` (US sectors, `tools/movies/hd_movie_index.py`; the European build adds `s5disc::kMoviesShift`, DEVLOG "Movie index on the European disc") | `tools/cmake/ee-mpeg-nodata.cmake`, `runtime/suikoden5_movie_hd.cpp`; DEVLOG "The boat scene is a movie background" |
| Disc | Reads from the player's ISO through the disc's own CD service. With Japanese voices, reads of the voice archive and of movie audio are served from the archive `tools/jp_voices.py` built (stored in US sectors; the European build adds `s5disc::kVoicesShift` / `kMoviesShift`, DEVLOG "Japanese voices on the European disc") | `tools/cmake/ee-cd-image.cmake`, `experimental-cdvd-service.cmake`, `iop-cd-buffer.cmake`, `disc-voices.h`, `runtime/suikoden5_disc.h` |
| Our text | Text we draw with the game's font (PC Settings, dialogs, the dialogue log, the battle speed row, messages) goes through `suikodenTr()`, which returns it in the game's language: the European disc's language byte (`s5disc::kLanguageByte`), English on the US disc. The table is `runtime/i18n.tsv` (English, a length limit, French, Italian, German, Spanish), checked and packed by `tools/i18n.py` into `runtime/suikoden5_i18n.inc`; `tests/test_i18n.py` fails when a translated string or a PC Settings label has no row (DEVLOG "Our text in five languages") | `runtime/suikoden5_i18n.cpp`, `runtime/i18n.tsv`, `tools/i18n.py` |
| Dialogue capture | Every dialogue line the game shows, with its speaker, for the dialogue log (L / R3), auto-advance (answers the message waits FF 3F / FF 40 through the input-queue check 0x269DB0, and presses Cross from the pad hook in the box waits FF 26 / FF 27; DEVLOG "Auto-advance text") and text-to-speech (Windows SAPI on its own thread, a voice in the game's language; voiced lines are marked in the event script, FF B5 before show-message; fallback: the voice clips the disc reads) | `runtime/suikoden5_text.cpp`, `suikoden5_dialogue_log.cpp`, `suikoden5_speech.cpp`, `tools/cmake/disc-voices.h`; DEVLOG "Dialogue log", "Text-to-speech" |
| Memory card | A folder per card; saves are the game's own files | `private/game/mc0`; DEVLOG "Memory card saves" |
| Save states | Whole-machine snapshots at clean checkpoints (debug tool, F5/F9, probes), tied to the translated function starts (hashed at configure time) | `runtime/suikoden5_savestate.cpp`, `runtime/savestate/`; DEVLOG "Save states" |

## Changing PS2Recomp without forking it

`external/PS2Recomp` stays at the revision in `ps2recomp-revision.txt` plus the small committed
series in `patches/ps2recomp/`. Everything else is a **build-copy patch**: CMake reads an upstream
file, replaces exact text with `suikoden_replace_once` (which fails when upstream changes) and
compiles the copy (`tools/cmake/*.cmake`, entry point `runtime-integration.cmake`, included through
`CMAKE_PROJECT_PS2RetroX_INCLUDE`). `tools/check-upstream.ps1` tries all of them against a newer
upstream revision without touching the checkout (`-Compile` also links). Upstream main has since
re-implemented several of these areas itself (its own SPU2, threaded GS backend, IOP scheduling); the
pin moved from `e563698` to `ccc1655` on 2026-12-01 as a merge, area by area (ROADMAP section 5,
"PS2Recomp upstream move"; DEVLOG "Upstream move: the pin moves to ccc1655"). `project.py bootstrap`
moves an existing checkout to a new pin, and `setup.ps1` then rebuilds the recompiler and
recompiles when `private/generated/provenance.json` names another revision. The rewrites
`fix_generated_tree` applies to the translated code (R5900 corrections, widescreen, 60 fps..., and
last the register-locals pass of `tools/codegen_locals.py`) are
fingerprinted (`project.py fixes-id`, recorded as `fixes` in `private/generated/provenance.json` and
`private/generated-ovl/<overlay>/provenance.json`); when it differs, `setup.ps1` refreshes that tree
in place (`recompile --update`, `recompile-overlay`) so only changed files rebuild. Library functions
upstream's analyzer newly replaces with its own stubs stay translated unless chosen otherwise
(`GUEST_SEMANTICS` in `tools/project.py`).

## Settings and switches

Every `SUIKODEN_*` variable is declared once in `runtime/switches.json` with a tier: **player** (PC
Settings, settings.ini, RecompLauncher), **experimental** (settings.ini only), **system** (set by
the setup or launcher), **debug** (development builds only). `tools/switches.py` generates the PC
Settings model, the launcher's settings, the reader's constants and [SWITCHES.md](SWITCHES.md);
code reads them with `suikodenSwitch(suikoden_switch::NAME)` (`runtime/suikoden5_switch.h`).
`settings.ini` (in the data folder, `runtime/suikoden5_paths.h`) is applied to the environment at
startup (`runtime/suikoden5_settings.cpp`). DEVLOG "Switch registry". A player setting appears
everywhere at once (PC Settings page, F1 menu, launcher) only through the registry: a new option
goes there with a `launcher` block (`"page": false` keeps one off the PC Settings page when the
game's own Options screen already has it: the music, effects and voice volumes). The music, effects and voice volumes are the game's own Options
values, synchronised both ways by hooks in `runtime/suikoden5_options_page.cpp`. A `"live": "Preset"`
setting (Graphics preset) writes other settings: its `presets` map each choice to their values, and
its own value follows them, Custom when they match none (DEVLOG "Graphics preset"). The PC Settings
page is in tabs, one per registry `group` in registry order (Gameplay, Display, Graphics, Sound,
Accessibility; L1/R1 change tab, DEVLOG "PC Settings in tabs"); keep each group's entries together
in `switches.json`, since the F1 menu draws a header at every change of group. Below each tab's
options the page has Back, *Return to title* (sets the game's unused reset request, gp+0x48B4; a
pad hook, `suikodenTitleFilter`, closes the menus with Triangle until the main loop takes it; it
asks in a window dialog like the quit dialog (`runtime/suikoden5_resume.cpp`), the window shows
black until the title, and the main loop's top-of-loop hook (`suikodenTitleAtLoopTop`) turns the
logos state into the title state; DEVLOG "Return to title", "Return to title: a dialog, straight to
the title screen") and *Quit game* (the quit dialog).

## Development builds and debugging

- `tools/build-windows.ps1 -Dev` / `tools/build-linux.sh --dev` (`FALENA_DEV`): hotkeys (F1 menu, F4 fast-forward, F5/F9 states...),
  debug switches and PS2Recomp's ImGui "Runtime Debugger" window (`PS2X_ENABLE_DEBUG_UI`, shown at
  start, F1 hides it). Player builds have none of them.
- `tools/probe.sh` builds incrementally, runs the game with a script of presses and captures, and
  archives everything in `private/attempts/<name>-<NN>/` (the evidence the DEVLOG cites). Start from
  save states (`--load`), use the flip clock for reproducible runs, and the game's own debug room
  (`--warp AREA:MAP`) to reach any map; on a checkout prepared for the European disc it first passes
  the boot's language and TV-mode screens (`--lang`). In development builds the room's map warp shows its area and
  map names in English (`runtime/debugroom-map-names.tsv`, packed by `tools/debugroom_names.py` into
  `runtime/suikoden5_debugroom_names.inc`, written by `runtime/suikoden5_turbo.cpp` when the room opens).
  The test screens' labels and help are English too: `runtime/debugroom-strings.tsv` (made by
  `tools/debugroom_strings.py` from the private translation notes) lists strings of the executable and
  of overlays that `runtime/suikoden5_turbo.cpp` overwrites in place, an overlay's whenever it is loaded.
- Diagnostic switches (watchpoints, GS/VU1/IOP logs, dumps) are listed in [SWITCHES.md](SWITCHES.md).

## Tests

- `tests/*.py`: Python tests (CI on every push), including the switch registry's consistency.
- `tests/iop-cd-buffer`: IOP tests on Linux (`cmake --build build/iop-cd-buffer && ctest ...`).
- `suikoden_priority_test.exe` (Windows build): the EE kernel regression test.
- `suikoden_vu1_replay`, `suikoden_gs_replay`: replay recorded VU1 calls or GS streams and compare.
