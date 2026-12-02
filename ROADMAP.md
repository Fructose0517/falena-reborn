# Falena Reborn roadmap

Tracked plan for the port. docs/DEVLOG.md remains the source of truth for what is
verified (with evidence in `private/attempts/`); this file lists what is planned
and its status. Update both when an item changes state.

Status keys: `todo`, `in progress`, `done (evidence)`, `blocked (reason)`.

## 1. Reach and verify gameplay (before any alpha)

| Item | Status |
| --- | --- |
| Boot, intro movie, title, New Game, name entry, Options | done (DEVLOG "Title screen and New Game", "Name entry ignores input") |
| Opening boat scene and its dialogue | done (attempts 179-181, 205) |
| Boat-scene movie end / dock transition | done (attempts 203-205: MPEG Nodata + `sceMpegIsEnd`) |
| Name entry and harbour geometry (wrong MMI `PEXEW`) | done (attempts 228, 236) |
| DMA chain tag limit truncating harbour frames | done (attempt 247) |
| Harbour field scene textures (VIF V2/V3 unpack lanes, PATH3 mask granularity) | done (attempts 265-269) |
| Harbour character shadows (soft-float libm stubs with wrong ABI) | done (attempt 284) |
| Harbour water foam along the quay (SQRT.S operand: frustum planes unnormalised) | done (attempt 325) |
| Grey 1px line on portraits/dialogue boxes, garbage bottom row (GS attribute sampling) | done (attempt 332) |
| Flicker in intro/title/boat cutscene (presentation latch, window vsync) | done; user reports it gone (2026-11-18; vsync confirmed active, attempt 372) |
| FPU translation audit (`tools/analysis/audit_fpu.py`) | done; SQRT.S fixed, others match |
| Translation fixes from transformers-armada-recomp (MOVZ/MOVN 64-bit, sign branches bit 63, PHMADH lanes, VIF V4-5) | done (DEVLOG "Other PS2 recompilation ports"); in every build since, with the gameplay coverage runs (forest battles, menus, all 31 movies) |
| Harbour field scene frame rate | done: full speed at 30 fps; ~56 fps in 60 fps mode, steady parts 58-60 (DEVLOG "60 fps: batched EE timers, the harbour"); was ~3.9 frames/s before the VU1 JIT and GPU renderer |
| Get past the harbour scene | done; reaches the Sol-Falena panorama and a palace interior (attempt 370, `route-harbour-showall.steps`) |
| Dialogue-box 1 px steps | done: box geometry matches a PS2 video frame of the same scene within ~1 px (`boat-lyon-743`); the video cannot show single-pixel steps |
| Prince's face renders cyan on name entry (`CVT.W.S` rounding) | done (attempt 241) |
| Debug room (developers' menu: map warp, battle/sound/movie tests) | done: dev builds, `tools/probe.sh --warp A:M` / `--debug-room M:S` (DEVLOG "Debug room") |
| Player-controlled movement on a field map | done: Lordlake field, D-pad walks the Prince (attempt 400) |
| Menus (status, items, equipment, formation) | done: every field menu entry opens and works (DEVLOG "Gameplay coverage: menus"); Entourage empty this early |
| First battle (overlay `OVL/BATLE.ROM`) | done: Withered Forest battles run, eight in a row at ~30 fps (`battles-polish-716`) |
| Saving and loading (memory card) | done: the user's save loads, saving works, entry times correct (DEVLOG "Memory card saves", attempts 724-728) |
| Lordlake field colour wash (hue-cycling full-screen haze/glow) | done: game heap + translated float trig kernels; table matches PCSX2 (attempt 422); lamp glow colour: the save point's own 6-colour cycle, not a defect (DEVLOG) |
| Palace freeze, second form: ADX "Specified handle is invalid", IOP thread spins with interrupts suspended at CRI_ADXI +0xB160 (attempt 461, 1 in ~11 runs) | fixed: RPC servers now wait for higher-priority IOP threads (DEVLOG "Palace freeze: RPC server priority"); 3 full routes clean (`rpc-route-759`-`761`) |
| Palace freeze on a dialogue line (~900-1140 s, about half the runs) | done: IOP emulator ignored `CpuSuspendIntr`, CRI ADX list went circular; 3/3 runs pass (attempts 393-395) |
| SPU2 RAM + voice emulation (key-on, ADPCM end/loop flags, ENDX) | done, on by default since 2026-11-28 (`SUIKODEN_SPU2=0` / `probe.sh --no-sound` off; DEVLOG "Sound: SPU2 model", "Sound was off for players"): transformers-armada-recomp model under our IOP |
| Audio output (BGM, SFX, voices; CRI ADX + SSM) | done: music, effects, voices and movie sound play; title music and voices match the disc, scene-change silences match a PCSX2 recording (DEVLOG "Sound compared with a PCSX2 recording", "Voices checked"). Open: our reverb ~3 dB wider than PCSX2; sequenced music and effects not compared with a reference |
| Other movies end correctly | done: all 31 played to their end via `SUIKODEN_MOVIE_SWAP` (DEVLOG "Gameplay coverage: movie endings") |
| Longer play sessions without stalls (checkpoint/resume stress) | two 30-minute scripted sessions clean (DEVLOG "Gameplay coverage: long unattended sessions"); longer human sessions still useful |
| Name-entry background vs a real PS2 reference | todo |

**Alpha criteria (proposal):** a new game can be played from the opening through
the first town, one battle and one save/reload without crashes, at full speed,
with audio.

## 2. Debugging iteration speed (highest priority)

| Item | Status |
| --- | --- |
| In-game input scripts on emulated time (`--game`), framebuffer captures, `quit` | done (attempts 213-214) |
| Speed multiplier for probes (`--speed N`) | done; `--speed 16` Lordlake route in ~7 min (`route-lordlake-fast.steps`, attempt 454); presses wait for game pad reads |
| Saved routes (`private/config/route-*.steps`), `steps.txt` per attempt | done |
| Complete GS trace (`--gs-trace`), VU1 statistics (`--vu1-stats`), disc log (`--cd-log`) | done |
| GS packet recording with ordering markers (`--gs-record`), diff against PCSX2 dumps (`tools/analysis/gsdump_parse.py`) | done (attempts 264-269) |
| **Save states**: snapshot at a scheduler checkpoint, resume a probe at the harbour scene in seconds | done (DEVLOG "Save states"): `save:NAME` / `--load NAME`, F5/F9 in the window; Lordlake street in 18 s instead of 11 min; states in `private/states/` |
| Play recordings (`pad.txt` every run, `--play`, `--free`) | done (DEVLOG "Recording and replaying play sessions"); stick axes recorded since 2026-11-19 night; lockstep VBlank replay opt-in only |
| VU1/GS host performance (also needed for full speed) | done: VU1 JIT + paraLLEl-GS; full speed at 30 fps, ~52-60 fps in 60 fps mode (section 3) |
| VU1 snapshot + offline disassembler/simulator (`--vu1-snapshot`, `tools/vu_*.py`) | done |
| EE data watchpoint (`--write-watch`, `--write-watch-values`), read watchpoint (`--read-watch`), GS texture decoder (`tools/analysis/gs_texdump.py`) | done |
| Probe runs that time the game like a player's PC (2026-12-02) | done (DEVLOG "Lowest tier: probe overhead"): probes no longer record a 50 MB VU1 corpus when `SUIKODEN_VU1_CORPUS_AT` is unset (it read "" as second 0); timing runs read a local copy of the disc image (`SUIKODEN_PROBE_ISO=/mnt/d/Falena-Reborn-probe/Suikoden V.iso`) instead of `private/disc/` over `\\wsl.localhost`. Together they were ~45% of the game thread at 50% CPU clock. Timing runs need the PC to themselves: no other game window (sessions or hand play) during a batch. The local copy is the probe default since the same day: `private/config/probe-iso` names it, each run records the image in `disc.txt` (DEVLOG "Probes read a local disc image"); timing runs before 2026-12-02 noon read over `\\wsl.localhost` |
| Work lanes: several sessions at once without conflicts (user request, 2026-12-02) | done (DEVLOG "Work lanes"): `tools/worktree.sh` claim / build / release / status / remove; up to 3 worktrees at `../<repo>-lane-N`, own branch and build folder (`build-lane-N`, ~3.6 GB each), kept between uses; `private/`, `external/`, `.venv`, `resources/`, `CLAUDE.md` linked to the main checkout (Windows scripts take them from there: `tools/lane.ps1`, `tools/lane.sh`). Todo: a lock so two game runs never overlap (timing runs need the PC alone) |
| DMA chain / scratchpad DMA log (`--dma-log`) | done |

Save-state plan: snapshot only at an EE scheduler boundary (all guest threads
in context structures, no native guest frames on the host stack). State to
serialize: EE RAM and scratchpad; EE threads, semaphores, event flags,
alarms, INTC/DMAC handlers and the scheduler clock; COP0/FPU/VU0 registers;
GS registers and VRAM; VU1 memory, registers and pipeline; VIF1/DMA
registers; SIF RPC client/server tables; IOP RAM, CPU, kernel objects
(threads, semaphores, event flags, VPLs, heap) and module list; SPU2; CD
stream and pad state; HLE stub state (MPEG playback refused in v1: no saving
while a movie decodes). Version every block, verify by save → load → compare
the next N frames against an uninterrupted run.

## 3. Performance

| Item | Status |
| --- | --- |
| 60 vsyncs/s in menus and the opening | done (DEVLOG "Run speed") |
| VU1 replay harness (`--vu1-corpus`, `suikoden_vu1_replay`) | done; harbour corpus replays exactly (attempt 352) |
| VU1 lean run loop + specialised upper/lower instructions + per-pair cache + slot bitmasks | done; exact on the corpus, ~3.3x in replay |
| Presentation latch queued on the GS worker + 3-VBlank backpressure | done: harbour ~5.9 → ~7 flips/s (attempts 430/434) |
| Band-parallel rasterisation across primitives (rows owned per thread, as transformers-armada-recomp) | done: 8 band threads, exact page hazards, 2-flip backpressure; harbour ~14.5 flips/s (attempts 437-444) |
| GS queue as vector, CLUT loads in band order, scheduler fast paths | done: harbour ~24 flips/s in the w20-w60 window (attempt 449) |
| Texture uploads without a full barrier (~1,400/s, most frequent remaining) | todo; GS is no longer the limit (attempt 450) |
| VIF1/VU1/GS front end on its own thread (EE thread is now the limit: ~1.1 s of each 2 s in VIF1 kicks) | todo; structural, as transformers-armada-recomp (GIF_STAT catch-up) |
| IOP emulation on its own thread (~12% of the EE thread; ~25% with the SPU2 model in a battle at 50% CPU clock, `prof2-cpu50-battle-2457`) | todo; structural. The biggest remaining gain for the lowest CPU tier (DEVLOG "Lowest tier: probe overhead") |
| On-screen FPS overlay (F3, `SUIKODEN_SHOW_FPS=1`): players see only the number of pictures shown per second, top right (DEVLOG "Frame-rate counter"); development runs keep the detailed line | done |
| GS rasterisation on a worker thread (`runtime/suikoden5_gs_async.cpp`) | done; with the VU1 work 3.2x VU1 throughput at the harbour (attempt 365); batching the queue was slower (373/374) |
| VU1+VIF1 on a worker thread (MTVU-style) | set aside: the game reads GIF_STAT right after each VIF1 kick, so it would sync immediately (attempts 375-377) |
| Block-level VU1 translation (`tools/vu1/vu1_blocks.py`, `runtime/suikoden5_vu1_lean.h`) | done but disabled by default: exact, no gain in game (attempt 378); engine floor ~40 ns per VU1 cycle |
| SIMD lane arithmetic / flag classification for the VU1 templates | done: exact, no gain (bookkeeping dominates, ~45 ns per pair) |
| VU1 flag liveness + per-block static timing | superseded by the JIT below |
| VU1 JIT from transformers-armada-recomp (`tools/cmake/vu1-jit.cmake`, xbyak) | done, default: harbour VIF1-kick time 1.68 s → 0.30 s per 2 s window, VU1 calls +45% (attempts 424/425); `SUIKODEN_VU1_JIT=OFF` restores the lean engine |
| C++ exception unwinding for checkpoints/waits (`_NLG_Return2` in profiles) | todo |
| GPU (hardware) GS renderer instead of the software rasterizer | done: paraLLEl-GS, the default renderer (GPU only, 16x supersampling; plan below) |
| Hardware tiers: how the game runs on weaker PCs (user question, 2026-12-02) | first look (DEVLOG "Hardware tiers"): weaker GPUs simulated on this PC (the Ryzen's Radeon through `VK_LOADER_DRIVERS_DISABLE=*nv*`, RTX clocks locked with `nvidia-smi -lgc`). Supersampling is nearly the whole GPU cost; with the defaults the Radeon gets ~14 flips/s in the palace. CPU tiers (affinity, power-plan clock cap): the clock decides, not the cores (4 cores without SMT hold 60 fps mode); 30 fps mode needs ~56% of this Ryzen 7 9800X3D (~2.6 GHz), 60 fps mode ~85% or more (re-measured after the probe's own costs were removed, DEVLOG "Lowest tier: probe overhead"); the remaining big cost at the lowest tier is the IOP and sound model on the game thread (~25%), see "IOP emulation on its own thread". README Requirements has a minimum/recommended table (2026-12-02, estimates: CPU and GPU models mapped from the slowed-down runs, none tested). Todo: a real older PC (IPC, cache) to confirm the table, forest/Lordlake, memory use, CPU-side speed work if the line is too high; see QoL 19 |

### GPU renderer plan: paraLLEl-GS (2026-11-23)

[paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) (Arntzen Software,
LGPL-3.0+, depends on Granite, MIT) emulates the GS in Vulkan compute with the accuracy
of a software renderer, plus 2x/4x/8x/16x supersampling. Shaders ship precompiled; a
`PARALLEL_GS_STANDALONE` build is a static library with a null Granite platform.
API (`gs/gs_interface.hpp`): `gif_transfer(path, data, size)`, `write_register`,
`map_vram_write/read`, `get_priv_register_state()` (PMODE, SMODE, DISPFB, DISPLAY...),
`vsync(VSyncInfo)` returning the scanout as a Vulkan image. Tested by its authors on
Windows (RTX 4070, Arc). This PC: RTX 5070 Ti, Vulkan 1.4.

| Step | What | Status |
| --- | --- | --- |
| A. Source | Clone with its Granite submodule into `external/parallel-gs` (ignored, like PS2Recomp); LGPL, so linking it keeps our code separable | done (commit `cc6184a`) |
| B. Build | Static library in the Windows build (`PARALLEL_GS_STANDALONE=ON`), headless Vulkan device | done (`tools/cmake/parallel-gs.cmake`, `tools/pgs/`; harbour dump renders, `pgs-harbour-775`) |
| C. Shadow mode | Tee every raw GIF packet (`GS::processGIFPacket`, image uploads, register writes) and the privileged registers to paraLLEl-GS beside the CPU rasteriser; at each latched frame read its scanout back and compare it with ours (`--present-dump`, `tools/analysis/present_vs_reference.py`) | done: same picture as the CPU rasteriser, mean difference 4.8/255 (`pgs-shadow-788`) |
| D. Present | `SUIKODEN_PGS=present` / `probe.sh --gpu N`: its scanout in the window through an async readback, supersampling factor option | done: 30 fps at 4x and 16x; the user checked the window picture |
| E. Readbacks | Local-to-host transfers, `sceGsExecStoreImage`, SIGNAL/FINISH from paraLLEl-GS; then drop the CPU rasteriser when it is on | done as GPU-only mode (`--gpu-only`): CPU VRAM refreshed from paraLLEl-GS at readbacks, saves, captures; front end still decodes registers (`gpu-only-834`-`837`) |
| F. Direct Vulkan presentation | Swap chain instead of readback + OpenGL, if the readback costs too much | todo |



| Feature | Notes | Status |
| --- | --- | --- |
| Internal resolution x2/x3/x4 | paraLLEl-GS x16: 2560x1792 (4x) output by default, FSR 1 to the window (DEVLOG "4x output", "Upscaling: FSR 1"); flat 2D stays at native detail | done |
| Widescreen (16:9, 21:9) | 16:9 is the default (4:3 in PC Settings): camera from the PCSX2 pnach, 2D kept as a centred 4:3 layer, movies pillarboxed, backdrops widened (DEVLOG "Display aspect and widescreen", "Widescreen: the Sol-Falena backdrop"); 21:9 todo | 16:9 done; 21:9 todo |
| Battle speed-up x2/x3 (user decision 2026-11-25) | L2 in battles cycles normal/x2/x3, remembered in settings.ini; fast-forward is development-build only (`FALENA_DEV`); sound keeps its pitch and real-time speed (IOP on measured speed). Hint: a row of the battle's own command menu at the bottom right, "L2/LT/Shift Speed xN" by device, "Button prompts" setting; shown only with the main command menu, checked against submenus, Bribe, Retreat and the victory screen (DEVLOG "Battle speed") | done; x3 host-limited (~2.5x) |
| Dynamic shadows (user idea, 2026-11-26) | Dropped (user decision 2026-11-27): it changes the game's original lighting and look | dropped |
| Third-person camera (user idea, 2026-11-26) | Dropped (user decision 2026-11-27): it alters the game's original direction (fixed, composed views) | dropped |
| Cel-shading on characters (user idea, 2026-11-26) | Dropped (user decision 2026-11-27): it alters the game's original art style | dropped |
| Vibrant colours, ReShade style (user idea, 2026-11-26) | Easy. A colour pass in the window after upscaling (vibrance, contrast, optional sharpening; FSR's RCAS already sharpens), a PC Settings choice "Colours: Original / Vibrant". ReShade itself should also work on the OpenGL window. Built (DEVLOG "Vibrant colours"): vibrance 0.35, saturation 0.05, contrast 0.15, live in PC Settings > Graphics > Colours | done, user to judge the strength |
| Uncapped / higher frame rate | Opt-in 60 fps (`SUIKODEN_FPS60=1`): frame interval 1, halved walk speed, menu auto-repeat table doubled; battle, cutscene and dialogue timing checked equal to 30 fps (DEVLOG "60 fps mode: game speed checked"). 120/144 Hz: in-between pictures drawn from the game's own geometry on a second paraLLEl-GS instance (`SUIKODEN_FRAMEGEN=geometry`, `probe.sh --interp`; DEVLOG "Frame interpolation from GS packets"), ~110-120 pictures/s at 60 game fps, no added latency; 240 Hz (three per frame) experimental (`SUIKODEN_INTERP_MAX=3`) | done, opt-in; user to judge |
| HD textures by default (user priority, 2026-11-23) | Load the user's PCSX2 pack (`resources/SLUS-21291_SuikoV_3.0.7z`: 7,646 files, `replacements/` with UI/Text_box, widescreen portraits, icons and 6,775 general textures, DDS). PCSX2 names them `<TEX0Hash>[-<CLUTHash>][-r<W>x<H>]-<bits>.ext`: TEX0Hash = XXH3-64 of the texture's raw 256-byte GS blocks in block order (expanded texels for small/region textures), CLUTHash = XXH3-64 of the 16/256 palette entries, bits = PSM, TW, TH (+TEXA for 16-bit formats); `00005d93` = PSMT8 64x128, the dialogue box's format. Steps: (1) done: the dialogue box texture (PSMT8 64x128 at 0x3D40, palette 0x3D7C, uploaded as PSMCT32 32x64 plus a 16x16 palette) hashes to `a191c69462b2756d-3d9ff0bf6906d4cc-00005d93`, a file of the pack (`replacements/UI`) - DEVLOG "HD textures: hash check"; (2) extract and index the pack; (3) hash textures where paraLLEl-GS creates its cached textures (host VRAM copy); (4) sample replacement images in the shaders with a per-texture scale (shader changes, rebuilt with Granite's `slangmosh`, present in the checkout) | done (DEVLOG "HD textures": PSMCT32/PSMT8/PSMT4 with CT32 palettes; pack font skipped; 16-bit formats and sub-block textures open) |
| Texture filtering / upscaled texture packs | PCSX2 HD texture packs load by PCSX2 hash (DEVLOG "HD textures"); the setup installs Panda_Venom's pack. Open: texture dumping for new packs | done (packs); dumping todo |
| Anti-aliasing (MSAA/FXAA/SMAA) | paraLLEl-GS 16x supersampling, kept at 2560x1792 (DEVLOG "4x output"), FSR 1 to the window | done (supersampling) |
| Keyboard/mouse remapping and modern gamepad support (XInput/SDL) | Input currently goes through raylib/GLFW keys | todo |
| Configurable settings file and in-game overlay menu | Settings file done (`%LOCALAPPDATA%\Falena-Reborn\settings.ini`, DEVLOG "Settings file"). In-game menu: a "PC Settings" page on the game's own Options screen (R1), DEVLOG "In-game options menu": window mode, window size, aspect, upscaling, rendering resolution, HD textures, frame rate, interpolation; writes settings.ini. Open: the in-game (save menu) variant untested, anti-aliasing beyond the rendering resolution | done (title variant), user to try |
| Save states | F5/F9 in the window, `save:`/`--load` in probes (DEVLOG "Save states") | done (debug tool; no in-game menu) |
| "Echo" pillarboxing (user idea, 2026-11-23, low priority) | Fill black side bands of 4:3 content in widescreen (movies...) with a blurred, darkened, stretched copy of the picture. Drafted and rolled back on request: detect fully black columns of each paraLLEl-GS frame, shrink the content to 256x144 then 32x18 render textures (bilinear blur), draw it over the window box tinted ~43%, then the content on top | todo (low priority) |
| HD / widescreen movies (low priority, user decision 2026-11-24) | Original movies by default. Built and kept opt-in: AI 2x/4x upscaled movies swapped in at run time (`SUIKODEN_HD_MOVIES=1`, DEVLOG "HD movies", "HD movies at 4x"; only the boat movie exists). Outpainting to 16:9 tested with Wan 2.1 VACE 1.3B (DEVLOG "Movie outpainting test"): plausible sides but judged not good enough; ~6.5 h per boat movie | later |
| AI-upscaled character portraits (low priority, user request 2026-11-24) | Dialogue portraits are 2D PSMT8 textures drawn at native detail (flat 2D is interpolated once per PS2 pixel). Dump each portrait texture with its palette, upscale it with a faithful model (e.g. the ComfyUI route used for movies), and load the results through the HD texture replacement hook (`suikodenPgsReplacement`, PCSX2 hash names). Check the pack's own portraits first (`UI/Widescreen_portraits` is skipped for its double squeeze) | later |
| Skip / fast-forward cutscenes and text | Space / F4: fast-forward with drawing (~1.25x, game-thread bound). The hold-Start skip (3 s with a ring, hidden 4x, ~2.5-3x real) is built but off by default (`SUIKODEN_SKIP=1`), user decision 2026-11-24 (DEVLOG "Fast-forward and cutscene skip") | fast-forward done |
| Instant cutscene skip, per command (low priority, user request 2026-11-24) | Make each event script command finish at once while skipping (movements placed, messages closed, counters done) so story state stays right. Interpreter, command table (116 + extended), scheduler and frame waits are mapped (DEVLOG "Cutscene skip: the event interpreter"). Next: log commands with their frame (read watch on 0x492D0C + flip count), rank by frames used in several scenes, handle the top ones | later |
| Multiple voice tracks (Japanese and English first) | Japanese voices from the player's Japanese disc: `tools/jp_voices.py` rebuilds GEN5_ADX.AFS in US order, the runtime swaps its sectors (PC Settings > Voices; DEVLOG "Japanese voices"). Movies too: their PCM audio bytes are replaced while the US file streams. Open: lip-sync and text timing checks, other languages | done (Japanese, 2026-11-26) |
| Lip-sync with Japanese voices (user report, 2026-11-26) | Mouth animation comes from the event script, identical with either voice language (DEVLOG "Lip-sync: the mouths follow the script"). Compare the Japanese disc's event data (DATA.PAK event ROMs) with the US one: if the mouth timing differs, take it from the Japanese disc with the voices | todo |
| Button glyphs in our hints (user idea, 2026-11-26) | The game's own button texture has ✕, △, START, L1 and R1 (HD pack: `UI/bc50f6e9655f7efd-…-00005993`). Draw "R1: PC Settings" / "L1/R1: back" with those glyphs (the game's icon sprite, or the window overlay used by the battle hint) instead of letters. Superseded by QoL item 15 (all glyphs from the bundled Kenney pack) | superseded |
| Multiple text languages (French and English first) | Text format decoded (DEVLOG "Text format"): event files carry 5 language slots (only English filled on the US disc), the executable has full French/Italian/German/Spanish system texts, the font has Latin-1 accents, `SUIKODEN_TEXT_LANGUAGE` switches the language function, and `SUIKODEN_TEXT_PATCH` replaces lines (tested in French on the boat). Limits: 40 characters per line, 3 lines per box. Next: a full translation TSV, the screens that ignore the language function | in progress |
| Packaging: installer or zip, user supplies their own ISO | No game data is distributed: `FalenaRebornSetup.exe` builds from the player's disc; the release also has `FalenaReborn-<tag>-Windows-x64.zip` for RecompLauncher (section 4) | done |

### Quality of life and accessibility (user list, 2026-11-28)

Nothing here changes the game's look. Order chosen by the user: 3, 1, 5 first.

| # | Feature | Notes | Status |
| --- | --- | --- | --- |
| 1 | Colour-blind modes | Deuteranopia / protanopia / tritanopia correction (daltonisation) in `grade()` (`runtime/suikoden5_colour.cpp`), a PC Settings choice next to "Colours". Built (DEVLOG "Quality of life and accessibility") | done, to be judged by a colour-blind player |
| 2 | Flash reduction (photosensitivity) | Limit the frame-to-frame brightness change of full-screen flashes (battle magic, fades) in the same colour pass; measure flashes with the brightness log first | todo |
| 3 | Quick-resume slot | Player-facing save state: suspend on quit, "Resume" from the title. Uses the debug save states (DEVLOG "Save states"); must wait for a moment where states are allowed (no movie decoding, no pending host closure). Built (DEVLOG "Quick resume"); Quit dialog with the last auto-save's age (DEVLOG "Quit dialog"); auto-save after every scene change (DEVLOG "Auto-save"). HIDDEN for v0.1.0 (user decision 2026-11-28: it does not feel part of the game): experimental, `SUIKODEN_RESUME=1` only (DEVLOG "Quick resume and auto-save hidden for v0.1.0") | experimental |
| 3b | Auto-save into the memory card | User's goal: auto-saves handled like normal saves. At safe moments (field walking, not cutscenes or battles) run the game's own save routine into a reserved "Auto-save" slot, shown in the game's own load screen; never touch the player's slots; works in PCSX2 too. Needs the game's save routine and card slot layout worked out first (`SUIKODEN_MC_LOG=1`, DEVLOG "Memory card saves"). Memory cards stay compatible, always: cards written by earlier versions (and PCSX2 imports) must keep loading. Save states may become incompatible with future versions (they already do across PS2Recomp moves, DEVLOG "Upstream move: the pin moves to ccc1655"); if states or quick resume are ever offered to players, tell them so where the feature is shown (user rule, 2026-12-01) | todo, low priority (user decision 2026-12-01) |
| 4 | Pause on focus loss, pause key | Window level | todo |
| 5 | Separate music / voice / effects volumes | Music = ADX streams, voices = AHX through CRI's PSM, effects = SSM/libsd voices on the SPU2 model; The game's own Options screen already has BGM/SFX/Voice bars; BGM checked working in the port (DEVLOG "Separate volumes"). Movies (one mixed PCM track) ignore the BGM bar and play at the default level (DEVLOG "Movie sound and the BGM volume") | exists in game; SFX/Voice unmeasured |
| 6 | Input remapping, XInput/SDL gamepads, hold/toggle | See "Keyboard/mouse remapping" above | todo |
| 7 | Field speed-up | Like battle speed (L2), for walking and menus; reuse the IOP sound sync | todo |
| 8 | Faster loading | Instant disc reads as an option, if loads are disc-bound (measure with `--cd-log` first) | todo |
| 9 | Auto-advance text | Dialogue continues after the voice clip ends, or after a delay from text length (`[INK]`/`[AVLOG]` detect text and voice) | todo |
| 10 | Dialogue log (backlog) | L / R3 opens the last 1,000 lines with speakers, game paused (DEVLOG "Dialogue log"). Open: narration lines without a name box, choices, battle texts, a PC Settings entry for the key | done (boat scene checked) |
| 11 | Encounter rate (normal / half / off) | Opt-in; find the encounter counter (debug room for testing) | todo |
| 12 | Larger text | HD font makes it possible; box widths and line breaks limit it | todo |
| 13 | Text-to-speech for dialogue boxes | Read unvoiced dialogue aloud with a Windows SAPI voice, the speaker's name when it changes (PC Settings > Sound > Read dialogue aloud: Unvoiced scenes / Every unvoiced line; Speech speed); an English Windows voice. Same capture as 10; the event script marks voiced lines (command FF B5 before show-message) and voice-acted scenes; the voice clips read from the disc decide where the script was not seen (DEVLOG "Text-to-speech"). Started before section 5 was finished (user decision 2026-11-29). Open: narration boxes without a name (previous speaker kept), choices, battle texts (not captured); a voice picker (row 18); a full-screen movie starting during a line not yet seen. Listened to by the user twice (accent and cutscene lines fixed). Lines shown over a movie are not read: the boat scene's voices are in its movie soundtrack (user report 2026-11-30, DEVLOG "Text-to-speech: lines over a movie") | done (palace, Lordlake, boat, harbour, field talk checked) |
| 14 | Instant per-command cutscene skip | See the feature table above | later |
| 15 | All input glyphs from the bundled pack (user request, 2026-11-28) | Every button shown by the game or by us uses the Kenney Input Prompts icons in `assets/prompts/` (CC0, already used by the battle hint), matching the device in use (Xbox / PlayStation / keyboard, "Button prompts" setting). The game's own button sprite sheet (HD pack `UI/bc50f6e9655f7efd-…-00005993`: ✕, △, START, L1, R1...) can be swapped per device through the texture replacement hook (`suikodenPgsReplacement`), with a sheet built from the pack at the same layout; glyphs inside text (if the font has any) need the text format. Replaces "Button glyphs in our hints" above | todo |
| 16 | Better menus (user request, 2026-11-28) | PC Settings is one scrolling list on the game's Options screen (16 entries). Split it into tabs or pages: Display, Graphics, Sound, Gameplay, Accessibility (colour blindness, flash reduction, larger text, text-to-speech, confirm quit...), switched with L1/R1 as the game's own screens do | todo |
| 17 | Remove PS2 references (user request, 2026-11-28) | The memory card / save screens and messages talk about the "memory card (PS2)", slots, "do not remove the memory card", the analog controller... Reword them for PC ("save data", no slot choice). Found: the memory-card strings are in the executable (32-byte slots around 0x4F83E0, structs of line pointers, per-language table at 0x4FDFB0; DEVLOG "Text format") | todo (strings located) |
| 18 | Text-to-speech voices (planned 2026-11-30, after section 5) | Follows 13. Step 1: a *Voice* setting "Automatic / Female / Male" (fixed choices, so it fits the switch registry; SAPI voices carry Gender and Language attributes; fall back to any English voice), and Automatic first uses Windows' default voice when it is English (today the first English voice wins). Step 2: an optional natural voice with Piper, downloaded when ticked in setup like the HD pack (not bundled, not mirrored): a manifest like `hd-pack.json` with the pinned Piper release (`OHF-Voice/piper1-gpl`, GPL-3.0 like this project, with espeak-ng; the original `rhasspy/piper` is archived) and one voice from the official `piper-voices` set with a clear licence (e.g. LJSpeech-based, public domain), each with its SHA-256; files in `%LOCALAPPDATA%\Falena-Reborn\speech\`; `piper.exe` as a separate process, its audio through our sound output; SAPI stays the fallback. Measure the delay per line in game (the 400 ms settle should hide a medium voice). Piper also gives a native Linux build (row 9 in section 5) text-to-speech: SAPI is Windows-only, and Wine's SAPI has no voices | todo |
| 19 | Low picture setting for weak GPUs (planned 2026-12-02; built the same day on user request, before section 5 is finished) | Integrated GPUs cannot hold 30 fps with the defaults: on the Ryzen 7 9800X3D's Radeon (2 CUs) the palace runs at ~14 flips/s with 16x supersampling, ~50 at 4x, 60 at 1x, whatever the rendering resolution (DEVLOG "Hardware tiers"). Built (DEVLOG "Low picture setting"): `SUIKODEN_PGS_SS` is now a player setting, *Picture quality* High (x16) / Medium (x4) / Low (x1) in PC Settings > Graphics and RecompLauncher (`picture_quality`); frame interpolation never samples more than the real frames; setup sets Medium when the graphics check finds only integrated graphics and no quality is set. 4x rendering resolution still needs High | done, see DEVLOG for what was checked |

## 4. First release (user plan, 2026-11-25)

**Released 2026-11-29: v0.1.0** (tag on `c4d1458`; `FalenaRebornSetup.exe` and
`FalenaReborn-v0.1.0-Windows-x64.zip` built by `setup-exe.yml`, published by hand from the draft).
Open rows below carry over to the next release (section 5 first).

Order: frame interpolation fixes, then the in-game options menu and the battle speed-up
(feature table above), then this section.

**Constraint:** the generated C++ is a translation of the game's executable, so it is derived
from copyrighted code. It cannot be committed, built on GitHub's machines or shipped. CI builds
everything that is not derived from the game; the game itself is recompiled and built on the
player's machine from their own ISO.

| Item | Notes | Status |
| --- | --- | --- |
| Launcher (Windows) | `FalenaRebornSetup.exe` (`launcher/FalenaSetup/`, WPF: disc check, tools with winget on consent, picture preset, PCSX2 save import, GPU check, build progress, Play, log collection; DEVLOG "Setup window") over `setup.ps1` (resumable build) and `Play.bat`. Released alone, it downloads the project's source archive (DEVLOG "GitHub Actions and the released setup exe"). RecompLauncher: `recomplauncher.json` + windowless `--prepare`/`--play` (DEVLOG "RecompLauncher"; listed on recomplauncher.com since 2026-11-30, README badge; Redump `dumps` for both discs, checked against the guide 2026-11-30: DEVLOG "RecompLauncher: checked against the current guide"). Open: HD pack download (needs the author's OK), update check (must stay off when `RECOMPLAUNCHER=1`: the launcher updates the game), CHD disc images, `RECOMPLAUNCHER_MODE`/`RECOMPLAUNCHER_PAD` | done for v0.1.0 |
| Local toolchain | Proposal (as transformers-armada-recomp): the setup lists prerequisites with sizes and installs the missing ones with winget on the player's consent: Visual Studio Build Tools, Python, CMake, Git. Alternatives: bundled clang/LLVM, or a prebuilt runtime | done (winget on consent; the winget install path is untested on a PC without the tools) |
| Recovered address lists | Shipped in `address-lists/` (user decision 2026-11-26: only because the recompile needs them; addresses and generic names only). A clean tree with the ISO and these lists recompiles byte-identical code on Linux and Windows (DEVLOG "Building from the ISO alone") | done |
| ISO check | Size and hash against the known US release (SLUS-21291); clear message for other regions and bad dumps | done (setup window `IsoCheck.cs` and `project.py prepare`: ISO 9660, SYSTEM.CNF, boot ELF SHA-256) |
| HD texture pack toggle | Setup window option "Install the HD texture pack": `tools/hd_pack.py` (setup.ps1 `-HdPack`) downloads it from its author's link in `hd-pack.json` (MediaFire pages resolved) or unpacks an archive the player picked, checks the SHA-256, replaces an older pack (DEVLOG "HD texture pack install"). Open: update check for new pack versions, removing it | done (download tested 2026-11-26) |
| First-run setup | In the setup window: picture preset and PCSX2 memory card import (`tools/ps2_memcard.py`, DEVLOG "PCSX2 save import"). Vulkan/GPU capability check against paraLLEl-GS's minimum (DEVLOG "Setup window: graphics check") | done |
| Diagnostics | Logs collected into one zip from the setup window or `FalenaRebornSetup --collect-logs` (game and setup logs, settings, system summary; no game data; DEVLOG "Setup window: logs"). "Report a problem" opens the GitHub issue form with version and PC filled in (DEVLOG "Setup window: Report a problem"). Crash minidumps in `<data>\crashes`, the three newest added to the zip (DEVLOG "Crash dumps") | done |
| Updates | Update check for the launcher and runtime; a runtime update triggers a local rebuild | todo |
| Licences | `THIRD_PARTY_NOTICES.md` written from the licence files and the game's link line (DEVLOG "Licence audit"). PS2Recomp is GPL-3.0, so the project must be GPL-3.0-compatible; FFmpeg is an LGPL DLL build. The project's own code: GPL-3.0-or-later (user decision 2026-11-26), `LICENSE`. Open: code signing | done |
| CI (GitHub Actions) | Builds the launcher .exe on Windows (user decision 2026-11-25: Actions are for the launcher only) and publishes it as a draft release from tags; the game itself is always recompiled and built on the player's machine; no game data anywhere. Also the Python tests (`tests.yml`) | done (`setup-exe.yml`, `tests.yml`; first green runs 2026-11-26) |
| Cleanup: PS2Recomp patches | The 12 uncommitted upstream edits (CD service) are now the committed series `patches/ps2recomp/`, applied by bootstrap and checked byte for byte by the build scripts (DEVLOG "PS2Recomp patch series"); bootstrap also fetches paraLLEl-GS and xxHash. Later: move the `tools/cmake/*.cmake` text patches into the series too | done (series) |
| Cleanup: tests | `suikoden_priority_test`, `suikoden_gs_rasterization_test`, `suikoden_gs_replay` and `suikoden_vu1_replay` link and run again (hook stubs, DEVLOG "Test executables link again"). Open: `suikoden_vu1_replay` differs from the harbour corpus recorded before the VU1 JIT (1-ulp results near FLT_MAX) | done; VU1 corpus to re-check |
| Cleanup: debug vs player features | Switch registry (`runtime/switches.json`, section 5 item 1): every `SUIKODEN_*` switch has a tier; player settings are generated into PC Settings and the launcher; fast-forward, hotkeys and debug switches exist only in development builds (`FALENA_DEV`); probes set only debug switches (DEVLOG "Switch registry", "Switch registry, stage C") | done |
| Cleanup: privacy | No personal paths or attempt names in shipped code or messages | done (no personal paths in tracked files or history; commits use a noreply address; repository recreated 2026-11-26) |
| Name: "Falena Reborn" (user decision 2026-11-25) | Done: title subtitle (DEVLOG "Title subtitle"), repository `Fructose0517/falena-reborn` (moved from `dreadloke` on 2026-11-28), window title and `FalenaReborn.exe`, DEVLOG title (DEVLOG "Rename: Falena Reborn"). Internal `SUIKODEN_*` names and `%LOCALAPPDATA%\Suikoden5-PC` kept | done |
| Frame interpolation in the first release | Shipped in v0.1.0 as an option, off by default (PC Settings "Frame interpolation"); its faint lines are listed in the release notes and under Known issues | decided (option, off) |

## 5. Next release: future-proofing first (user decision 2026-11-29)

The release after v0.1.0 makes the project easier to maintain before any new feature: no new
features until this section is done.

**v0.2.0 release checks (2026-11-30):** player smoke test passed (DEVLOG "Smoke test before
v0.2.0"), clean-PC build passed (DEVLOG "Clean-PC build before v0.2.0"), release notes final
(`docs/release-notes/v0.2.0.md`). Carried over: item 5 (the upstream move, planned; offering fixes
upstream) and item 9 (Proton check, user). Text-to-speech came in early (user decision 2026-11-29).
**v0.2.0 released 2026-11-30** (tag on `a0df420`; text-to-speech marked as a preview). The
section stays open for items 5 and 9.

**v0.3.0 release checks (2026-12-02):** player smoke test passed on `508fb5f` (DEVLOG "Smoke test
before v0.3.0"), clean-PC update from v0.2.6 passed (sandbox run 21, DEVLOG "Generated code follows
rewrite changes"), release notes final (`docs/release-notes/v0.3.0.md`). Items 5 (upstream PRs) and 9
(Proton, after pull request #8) carried over.

| # | Item | Notes | Status |
| --- | --- | --- | --- |
| 1 | Switch registry | One table for every `SUIKODEN_*` switch, docs and launcher derived and checked; stages A-C below | done |
| 2 | Player smoke test | One command before each release: start `FalenaReborn.exe` as players do (no `probe.sh` defaults), from states at the title, Lordlake street, a battle, a movie end and a memory card save/load; check sound (RMS), frame rate, no missing targets, pictures close to stored references (flip clock + `untilf:`) | done (`tools/smoke.sh`, DEVLOG "Player smoke test") |
| 3 | Save states tied to their build | States carry format version 1 only; add a build fingerprint and refuse a mismatch with a clear message (resume.state, F5 states, `private/states/` after recompiles) | done (CODE section; DEVLOG "Save states tied to their build") |
| 4 | Settings that survive renames | Old names per registry entry, so renamed keys in a player's settings.ini keep working | done (`aliases` in the registry; DEVLOG "Settings that survive renames") |
| 5 | Less fragile PS2Recomp changes | Monthly or pre-pin-update dry run of the build-copy patches (`suikoden_replace_once`) and `patches/ps2recomp/` against the newest upstream; offer generic translation fixes (VIF, FPU, MMI) upstream | dry run done (`tools/check-upstream.ps1`); moved to upstream `ccc1655` on 2026-12-01 (planned below); upstreaming: candidates listed below ("Fixes to offer upstream"), none offered yet |
| 6 | Crash dumps | Windows minidump on crash, included by "Report a problem" (was the open part of "Diagnostics", section 4) | done (DEVLOG "Crash dumps") |
| 7 | Architecture overview | `docs/ARCHITECTURE.md`: recompiled code, EE/IOP emulation, GS/paraLLEl-GS, sound, overrides, setup, with DEVLOG links; CLAUDE.md shrinks to rules and pointers | done (`docs/ARCHITECTURE.md`; CLAUDE.md 431 -> 182 lines, DEVLOG "Architecture overview") |
| 8 | Pinned tools | Pin winget packages and the MSVC toolset the setup installs; Dependabot for GitHub Actions | done: Dependabot; MSVC 14.51 + Build Tools 2026 + Python 3.12.10 in `tools/toolchain.ps1`, clean-PC sandbox build used them (DEVLOG "Pinned toolchain"); the patch level still follows Visual Studio updates |
| 9 | Linux / Steam Deck | First check whether the Windows build runs under Proton; native build later | todo (check only), after pull request #8 is merged (user decision 2026-12-02) |
| 10 | Generated code follows rewrite changes | Setup recompiled only when the PS2Recomp pin moved, so a changed rewrite of the translated code (`fix_generated_tree`, e.g. the widescreen reflection fix) never reached a folder already on the current pin | done: a fingerprint of the rewrites (`project.py fixes-id`) is recorded in each generated tree's `provenance.json`; setup refreshes a tree whose fingerprint differs in place (`recompile --update`, `recompile-overlay`), so only changed files rebuild (DEVLOG "Generated code follows rewrite changes"); clean-PC update test from v0.2.6 passed (sandbox run 21: pin move, preset and save kept, refresh in place in 2 min 43 s) |

### PS2Recomp upstream move (done 2026-12-01; plan, user decision 2026-11-29: stay pinned until it was done)

Upstream main `ccc1655` (one commit, #359, 91 changes) re-implements much of what we patch: its own
SPU2 (`IopSpu2` in `iop_spu2.cpp`, the same names as the transformers model we add, so both cannot
link), a threaded band-parallel CPU GS backend, IOP threads that never time-slice, RPCs held during
`CpuSuspendIntr` and behind higher-priority IOP threads, the shared IOP arena, `SQRT.S`/sign-branch
fixes, plus IPU, SIO2 memory card and libpad2 (DEVLOG "Upstream patch dry run"). The move is a
merge of two forks, done area by area in a separate checkout (`private/upstream/PS2Recomp`,
`tools/check-upstream.ps1 -Checkout DIR -Compile`); the pin moves only when every area passes. Each
area: adopt upstream where it covers ours (fewer patches), keep ours where ours is verified, then
EE regression, IOP tests, `tools/smoke.sh`, and the area's own check.

**Done 2026-12-01: the pin is `ccc1655`** (DEVLOG "Upstream move: the pin moves to ccc1655"). After the user's second play session (to the palace after Lordlake; nothing specific to the upstream build), `main` was merged into the branch, `patches/ps2recomp/0001` re-exported, `ps2recomp-revision.txt` moved and the branch merged into `main`. A fresh recompile matches the code the branch was tested with; full build, Python/IOP/EE tests and `tools/smoke.sh` pass on `main`. The pinned build's states, references and generated code are kept in `private/pinned-e563698/`.

| Area | Ours today | Approach | Check | Status |
| --- | --- | --- | --- | --- |
| Patch series | `0001` CDVDFSV search file | Re-applied (`--3way`, one test-header conflict) | IOP tests | done: re-exported against `ccc1655` (2026-12-01), applies to a fresh clone |
| Recompiler | `project.py` rewrites: SQRT.S, sign branches, MOVZ/MOVN, PHMADH | Drop the rewrites upstream now does; recompile into a separate generated folder and diff | generated code identical where both fix the same thing; `audit_fpu.py` | checked 2026-11-30 (DEVLOG "Upstream move: the recompiler"): SQRT.S and sign-branch rewrites are no-ops on upstream's output (keep them as checks), MOVZ/MOVN and PHMADH still needed; the only other change is 14,964 resume points; smoke test passed on upstream's code. State fingerprint moved to function starts so states survive the extra resume points (DEVLOG "Save-state fingerprint on function starts") |
| IOP kernel and RPC | critical sections, RPC server priority, timer period, DelayThread latency, arena leak (`iop-cd-buffer`, `iop-memory`, `iop-sif-get-other-data`) | Compare each with upstream's; keep the DelayThread latency and timer fix unless upstream matches them | palace freeze repro (`palace-iopcs`), sound timing at track changes | patches done on branch `upstream-move` 2026-11-30 (DEVLOG "Upstream move: IOP kernel and RPC"): interrupt gate, blocked-thread state, timer, DelayThread and batching kept; RPC priority, first-fit heap, module arena and sceSifGetOtherData taken from upstream; IOP tests pass. Hybrid build (pinned runtime + upstream IOP): palace repro passed 3/3 (hybrid-palace-2203..2205). Open: sound timing and smoke test (full build), save-state appendices (private access, dropped fields) |
| SPU2 | transformers model (`spu2.cmake`), checked against PCSX2 | Keep ours (confirmed 2026-11-30): leave upstream's out of the build (or rename), re-anchor our DMA/register hooks on upstream's new memory paths; evaluate upstream's later. Upstream's SPU2 is now a member of `IopMemory` and paces AutoDMA itself. Compared 2026-11-30 (DEVLOG "Upstream move: SPU2 comparison"): same level and spectrum, the user could not tell them apart blind, but upstream's has no reverb, Gaussian interpolation or noise: keep ours (decided), with our AutoDMA pacing (`iop_spu2_dma_test`) | title music vs the ADX decode, PCSX2 recording comparison | compared, ours kept (decision 2026-11-30); integrated on branch `upstream-move` (renamed build copy, upstream's m_spu2 calls routed to ours): route sound matches the pinned build, palace repro passed (DEVLOG "Our SPU2 on upstream's IOP"). Open: a listening session, save states |
| CPU GS backend | band rasteriser, GS worker, pixel-centre fix, partial barriers (`gs-parallel-raster`, `gs_async`) | Prefer upstream's threaded backend; keep only correctness fixes; it is the fallback renderer (`--cpu`) and the `--present-dump` shadow | `suikoden_gs_replay` against stored VRAM; `--cpu` street fps | done on branch `upstream-move` 2026-11-30 (DEVLOG "Upstream move: GS"): top-left coverage and sprite fixes kept, band parallelism and speed-ups dropped for upstream's own; every patch applies; dialogue boxes on the CPU renderer identical to the pinned build |
| EE stubs and pacing | `ee-gs-image` (StoreImage address), vblank 59.94 Hz, host pacing, `ee-cd-image` (disc reads: upstream's `CD.cpp` no longer has three `readCdSectors` calls) | Check upstream's libgraph/GS image/vblank re-anchor against our overrides | deterministic route pictures identical; harbour/street fps | done on branch `upstream-move` 2026-11-30 (DEVLOG "Upstream move: EE runtime, and the whole game on upstream"): 4 patches now upstream's, 6 re-anchored; the whole game builds and runs on upstream (CPU renderer patches skipped), frame rate as pinned on a 10-minute route |
| New upstream subsystems | MPEG HLE, memory card HLE, raylib pad | Keep IPU, SIO2 card and libpad2 unused unless they replace ours cleanly | movie endings, memory card save/load (smoke) | kept unused (2026-12-01): upstream's analyzer newly stubs libpad2, `sceCdLayerSearchFile`, `sceSifSearchModuleByAddress` and `sceVibSetActParam`; they stay translated (`GUEST_SEMANTICS`), as tested; smoke movie and memory card pass. Evaluating them is later work |

### Fixes to offer upstream (user decision 2026-12-01: PRs to PS2Recomp for changes it does not have)

Each fix upstream takes is one we stop carrying; `ccc1655` re-implemented areas in parallel with us,
which made the move a merge of two forks. Offered only for generic fixes (not game-specific
behaviour), one pull request each, written against upstream's current main with a standalone test
where possible. Each is opened from the user's GitHub account, after the user approves it.

| Order | Fix | Ours today | Status |
| --- | --- | --- | --- |
| 1 | MOVZ/MOVN translation | `project.py` rewrite after translation (still needed on `ccc1655`, DEVLOG "Upstream move: the recompiler") | todo |
| 2 | PHMADH translation | `project.py` rewrite (still needed on `ccc1655`) | todo |
| 3 | GS triangle coverage by the top-left rule, sprite edge fixes | `gs-parallel-raster.cmake` (DEVLOG "Upstream move: GS"; the grey lines) | todo |
| 4 | MSVC fallback for `__attribute__((always_inline))` | force-included `tools/cmake/msvc-gcc-attributes.h` | todo |
| 5 | IOP DelayThread latency and timer period | `iop-cd-buffer.cmake` (DEVLOG "Upstream move: IOP kernel and RPC") | todo |
| 6 | CDVDFSV search-file RPC (`sceCdSearchFile` on the IOP) | `patches/ps2recomp/0001` | todo |
| - | COP1 operand checks (`audit_fpu.py`) | a check, not a fix: offer as a recompiler test if upstream wants one | later |

Not offered: game-specific code (overrides, HD movies, voices, text-to-speech, the Suikoden V
stubs list) and our SPU2 model (upstream has its own under the same names; ours kept, decision
2026-11-30).

### Switch registry stages

Today 183 `SUIKODEN_*` switches are read with their own
`getenv` in 38 files; "debug" is decided three ways (`SUIKODEN_DEBUG=1`, the `-DebugKeys` build
flag, defaults exported by `tools/probe.sh`); a player setting is described by hand in the README,
release notes, `recomplauncher.json`, two PC Settings lists and the setup presets. Probes hid that
players had no sound (DEVLOG "Sound was off for players").

| Stage | Work | Status |
| --- | --- | --- |
| A | `runtime/switches.json` declares all 205 `SUIKODEN_*` switches the code reads, by tier (16 player, 15 experimental, 4 system, 170 debug); player entries carry label, group, choices, live/restart, README phrase and launcher id. `tools/switches.py` generates the PC Settings model (`runtime/suikoden5_switches.inc`; page and F1 menu use it), the `settings` of `recomplauncher.json` and `docs/SWITCHES.md`. `tests/test_switches.py` (CI too) fails on stale generated files, undeclared or unused switches, a README missing a player setting, or setup presets with unknown values (DEVLOG "Switch registry") | done |
| B | One C++ reader, `runtime/suikoden5_switch.h`: `suikodenSwitch(suikoden_switch::NAME)` (+ `Is`/`Set`/`Int`/`Float`), with one generated constant per declared switch (`runtime/suikoden5_switch_list.inc`), so an undeclared name does not compile. All 40 reads of player, experimental and system switches moved to it (runtime and build patches); the test rejects a string read of those and any `SUIKODEN_*` name in README/release notes that is not player or experimental (DEVLOG "Switch registry, stage B") | done |
| C | All debug reads (217 in 36 files) go through the reader, except one in the paraLLEl-GS patch (separate library). Each debug switch has an "about" line (`docs/SWITCHES.md`). `FALENA_DEV` (`tools/build-windows.ps1 -Dev`, old name `-DebugKeys`) replaces `SUIKODEN_DEBUG` and `FALENA_DEBUG_KEYS`: without it the reader returns "" for debug switches. Four switches a player may need moved to experimental (`PGS`, `AUDIO`, `ASPECT`, `DIALOGUE_LOG`). `probe.sh` sets only debug switches and runs without settings.ini unless `--settings user|FILE` or `--free`. Tests: player scripts use no debug switch; a compiled check that player builds ignore them (DEVLOG "Switch registry, stage C") | done |

## Known issues

Problems that are worked around or partly fixed and may come back elsewhere in the game. Each
links to its DEVLOG section; check there first if a similar symptom appears.

| Issue | Workaround / state | Where to look if it comes back |
| --- | --- | --- |
| A "Runtime Debugger" window covers the game at start in builds made by setup/RecompLauncher; F1 hides it (user report, 2026-12-01, v0.2.4) | Fixed: released in v0.2.5 (2026-12-01, branch `release/0.2`) and on main: PS2Recomp's ImGui debug panel (`PS2X_ENABLE_DEBUG_UI`, ON by default upstream, `m_visible = true`) was compiled into every build since v0.1.0; `build-windows.ps1` now sets it OFF unless `-Dev`. Player build without it built and started (player-no-debugui-01). Not confirmed by the reporter | DEVLOG "Runtime Debugger window in player builds" |
| Setup stops at "Building the game" with `git apply 0001-iop-cdvdfsv-search-file.patch failed on the pinned PS2Recomp files` (every patched file "No such file or directory"), then "PS2Recomp does not match patches/ps2recomp" (RecompLauncher report, 2026-12-02, v0.2.5; the same PC as the v0.2.4 `Remove-Item ... in use` report; game folder `E:\Games\Recomp Library\...`) | Fixed: released in v0.2.6 (2026-12-02, branch `release/0.2`) and on main: the patch check's `cmd /c "git -c safe.directory=$gitSource ..."` left the value unquoted, so a path with a space split the command (`git: 'space' is not a git command`), every `git show` failed silently (`2>nul`) and git apply found no file. Quoted; a failed `git show` of a file the series does not create now prints Git's error. In every release since v0.1.0. Reproduced and fixed with the real series in a folder with spaces (patch-check-space-01); whole clean-PC setup in `C:\Recomp Library\...` built the game (sandbox-setup-space-run20). Not confirmed by the reporter | DEVLOG "Patch check: a folder with a space" |
| Setup stops at "Installing Visual Studio: C++ 14.51 and CMake tools (added to Visual Studio Build Tools 2026)" with "The Visual Studio Installer could not add the C++ parts (exit code 87)" (RecompLauncher report, 2026-12-02, v0.2.5 and the releases before it; Windows 11 26H2, Ryzen 7 8700G, RTX 4080 SUPER) | Fixed: released in v0.2.6 (2026-12-02, branch `release/0.2`) and on main: setup passed `--wait`, an option of the downloaded bootstrapper only, to the installed `Installer\setup.exe` `modify`, which refuses it (exit 87, "unknown option 'wait'"): every PC on this path failed. Also, as transformers-armada-recomp: the workload by edition (VCTools for Build Tools, NativeDesktop for the IDE editions), the Windows SDK checked and added (`--includeRecommended` + `Windows11SDK.26100`), an unfinished install resumed then modified, a declined permission prompt reported; the installer's log reason goes into setup's log. Reproduced on the development PC (setup-vs-modify-87-01); clean-PC run: v0.2.5 arguments exit 87, fixed ones add 14.51 + CMake to Build Tools 2026 (sandbox-vs-modify-run16); Community and an interrupted Build Tools install repaired (sandbox-vs-repair-run18); waits for a busy Windows Installer, found as exit 1618 in sandbox-vs-repair-run17; whole setup from bare Build Tools built the game (sandbox-setup-space-run20). Release note `docs/release-notes/v0.2.6.md`. Not confirmed by the reporter | DEVLOG "Setup: Visual Studio Installer exit code 87" |
| Setup stops at "Building the game" with `Remove-Item : Cannot remove the item at '...\.recomplauncher-tmp\ps2recomp-patched-...' because it is in use` at `build-windows.ps1:82` (RecompLauncher report, 2026-12-01, v0.2.4, Windows 11 26H2) | Fixed: released in v0.2.5 (2026-12-01, branch `release/0.2`) and on main: the PS2Recomp patch check ran `git apply` from inside its temp folder; any Git stderr is a terminating error in Windows PowerShell 5.1 under `Stop`, so `Pop-Location` was skipped and the clean-up failed on the shell's own working folder, hiding Git's message. Now `git -C`, stderr captured and shown, clean-up only warns, the series applied as an LF copy (a `core.autocrlf=true` checkout has CRLF patches, which reproduce the exact report), `GIT_CEILING_DIRECTORIES` set; `project.py patches_applied` likewise (build-patchcheck-cwd-01). The reporter's actual Git message is unknown. Release note `docs/release-notes/v0.2.5.md`. Not confirmed by the reporter | DEVLOG "Setup stopped at the patch check" |
| Setup stops at "Checking the build tools" with `Sort-Object : Cannot convert the "System.Object[]" value ... to type "System.Version"` in `toolchain.ps1` on PCs with two or more Visual Studio installs (RecompLauncher report, 2026-11-30, v0.2.2/v0.2.3, after v0.2.2 installed Build Tools 2026 next to an older Visual Studio; GitHub issue #7, 2026-12-01, v0.2.3, Windows 10, same error in its logs, answered with v0.2.4) | Fixed: released in v0.2.4 (2026-11-30, branch `release/0.2`) and on main: Windows PowerShell 5.1's `ConvertFrom-Json` returned the vswhere array as one object; reproduced with 2 and 3 faked instances (setup-toolchain-two-instances-01); clean-PC run with Visual Studio 2022 installed first: Build Tools 2026 installed next to it, game built with 14.51 (sandbox-two-vs-run14). Release note `docs/release-notes/v0.2.4.md`. Not confirmed by the reporter | DEVLOG "Setup stopped on two Visual Studio installs" |
| Setup window: Build tools page shows every tool "Installed" with Continue greyed out and no message (GitHub issue #6, 2026-11-30, setup 0.2.1, RTX 3060 Ti) | Cause: the `toolchain.ps1` crash in the row below makes `setup.ps1 -CheckOnly` exit 1; the window treated "no @@MISSING line" as installed and logged nothing (the issue's zip held only `system.txt`). The crash is fixed in v0.2.2; since v0.2.3 (branch `release/0.2`, and main) the window shows "Not checked", the error and a "Report a problem" link, and writes `logs\tools-check-<date>.log` (setup-tools-check-failure-01). Release note `docs/release-notes/v0.2.3.md`. Not confirmed by the reporter | DEVLOG "Setup window hid a failed tools check" |
| Setup stops at "Checking the build tools" with `ForEach-Object : Index was outside the bounds of the array` in `toolchain.ps1` on PCs whose Visual Studio lacks MSVC 14.51 (RecompLauncher report, 2026-11-30, v0.2.0/v0.2.1) | Fixed: released in v0.2.2 (2026-11-30, branch `release/0.2`) and on main: an empty-array `[0]` under `Set-StrictMode -Version Latest` threw; reproduced and checked with a faked VS 2022 instance (setup-toolchain-strictmode-01). Release note `docs/release-notes/v0.2.2.md`. The reporter got past it with v0.2.2 (Build Tools 2026 installed) and then hit the two-installs row above | DEVLOG "Setup stopped on a Visual Studio without the pinned toolset" |
| Setup stops at "Checking the build tools" with `py.exe : Could not find platform independent libraries <prefix>` (RecompLauncher report, 2026-11-30, v0.1.0) | Fixed: released in v0.2.1 (2026-11-30, branch `release/0.2`) and on main: setup no longer uses the PC's Python at all but its own portable, pinned copy in `.tools\python`, and ignores `PYTHONHOME`/`PYTHONPATH`. Clean-PC build passed with a broken `PYTHONHOME` (sandbox run 13). Not confirmed by the reporter | DEVLOG "Setup stopped on a broken Python", "Portable Python" |
| v0.1.0 build stops at "Building the recompiler" on PCs with more than 18 threads (GitHub issue #5) | Fixed: released in v0.1.1 (2026-11-30, branch `release/0.1`) and on main; build scripts take up to 256 jobs, setup caps by memory. Not yet confirmed on a PC with more than 16 threads | DEVLOG "Build jobs: v0.1.0 failed on PCs with more than 18 threads" |
| Palace audience (Queen's scene, camera fly-over at its start): about 4 s at 25-40 game pictures/s in 60 fps mode (user report, 2026-11-29) | Measured 2026-11-30 (DEVLOG "Upstream move: GS renderer replaced at start"): VU1 work ~3.8x the usual, game thread busy throughout, no single cost; the same on the upstream build. Before: present in runs from before this session's changes (`dlog-pre-lordlake-2038`, `-2040`) as in `listen-2167` | DEVLOG "Text-to-speech" (measurement); `--profile`, `SUIKODEN_FPS=1` |
| 60 fps mode: characters' idle animations look different, possibly faster (user report, 2026-11-30) | Not investigated. Systems that count updates instead of using the frame interval run twice as fast (as menu auto-repeat did); battle, cutscene and dialogue timing were checked equal, idle animations were not. The play-time clock is not affected (DEVLOG "Play time and the frame rate") | DEVLOG "60 fps mode: game speed checked" (method: same state and inputs at 30 and 60 fps, captures at the same emulated times); a field state with idle NPCs, e.g. `user-lordlake-savepoint` |
| Frame interpolation: cracks, wedges or black polygons on scenery the game re-cuts near the camera every frame (the bridge panorama) | Confidence fallback: frames whose re-cut scenery covers more than `SUIKODEN_INTERP_RISK_MAX`% of the screen (50) get no in-between picture, with a 30-frame hold (`SUIKODEN_INTERP_RISK_HOLD`); the panorama plays at plain 60 fps (user confirmed it looks clean, 2026-11-25) | DEVLOG "Confidence fallback"; measure with `SUIKODEN_INTERP_TEST=N,COUNT` (risk values per frame), `SUIKODEN_INTERP_TINT=1`, `SUIKODEN_SHOW_DUMP_CROP`. Another scene with large near scenery may need the limit tuned |
| Frame interpolation: faint thin lines over the bridge water at the screen edge | Rare, below the fallback limit | DEVLOG "Frame interpolation: the bridge's water and near quads" |
| Frame interpolation: motion uneven ("shaking") when the game runs below 60 fps (user report, 2026-12-01) | Fixed on main and branch `upstream-move` (not yet played by the user): the old schedule went back from the in-between picture to the real frame when a frame ran long (8-12 backward steps per 40 s under load, 0 now) and placed pictures by the smoothed frame time; now by the VBlanks between frame ends. Left: the emulator hitches of 80-200 ms in the fly-over, and the confidence fallback switching in-between pictures off there | DEVLOG "Frame interpolation: even pacing below 60 fps"; `SUIKODEN_SHOW_TIMES` + `tools/analysis/show_pacing.py`; `SUIKODEN_INTERP_PACING=old` |
| Frame interpolation: thin detail (Withered Forest grass) blinks at 240 Hz (user report, 2026-12-01) | In-between pictures are a 2x picture (x4 supersampling) between 4x real frames, so thin blades go soft in them. `SUIKODEN_INTERP_SS=16` gives 4x in-between pictures (shrunk on the GPU to the window size): detail equal, but on an RTX 5070 Ti the window drops from ~235 to ~90-110 fps and in-between pictures from ~1.6 to ~0.6 per frame. Default stays x4; x16 stays a debug switch (user decision 2026-12-01: too heavy for a player option) | DEVLOG "Frame interpolation: blinking grass" |
| Palace floor reflection looks wrong after Lordlake (user report, 2026-12-01, while looking for Princess Lymsleia) | Fixed on main (2026-12-02): the widescreen patch widened the floor mirror's camera twice and left its 4:3 screen quad too tall, so in 16:9 the mirror images started well below the feet; 4:3 was right (a let's play clip from the user matched it). The mirror camera's call to 0x1B8800 is no longer widened and the quad is 3/4 as tall in 16:9 (`fix_widescreen`); checked on the palace maps loaded fresh and against 4:3 (refl-warp9-ws1-2403/ws0-2404). The quad's height is scaled each frame, so save states made before the fix are right too (refl-state-ws1-2440). Not confirmed by the user | DEVLOG "Palace floor reflection: widened twice" |
| Cutscene frame rate: the palace guards' room cutscene drops below 40 fps (user report, 2026-12-01) | Elsewhere in the palace frame rate was acceptable. Not yet measured; user's second state from the same session: `private/states/upstream/user-palace-2.state` First look 2026-12-01: the state is the save point before the statues' door, 59.9 flips/s there and walking to the door; the cutscene was not reached (needs where it starts). | later |
| Setup window: running it again reset the picture preset to Enhanced (found 2026-12-01, sandbox run 15) | Fixed on main (2026-12-01, for v0.3.0): the options page starts on the preset `settings.ini` matches; with a mix of no preset no card is selected and the build leaves the picture settings alone. RecompLauncher (`--prepare`) was never affected | DEVLOG "Setup window: the picture preset is kept" |
| In-between pictures drawn at half the resolution of real frames (x4 against x16 supersampling) | Not changed; could show as sharp/soft alternation on fine textures | `SUIKODEN_INTERP_SS` |
| Interpolation thread at 99-100% load in heavy scenes (~5,000 packets per frame) | In-between pictures only when the thread has no backlog | DEVLOG "Frame interpolation: bridge cracks and catching up" |
| Boat movie end freeze | Fixed twice (no Nodata after the sequence end; demux consumes 0 bytes after the program end); a timing race, so other movies could show a new form | DEVLOG "Boat movie end: ..."; `[CDSTALL]` in the log, `SUIKODEN_AV_LOG=1` |
| Movie sound noise after fast-forward | Fixed (callbacks get their own packet copy); noisy movie sound when the host falls behind not rechecked | DEVLOG "Movie sound: callbacks read a reused buffer" |
