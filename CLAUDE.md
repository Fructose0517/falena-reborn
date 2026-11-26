# Falena Reborn (Suikoden5-PC): instructions for agents

Static recompilation of the US Suikoden V PS2 ELF (`SLUS_212.91`) to a native
Windows x64 runtime, using PS2Recomp. **README.md is the source of truth** (ROADMAP.md tracks planned work and
features): read
"Current boot blocker" (newest sections at the end) and "Remaining port work"
before changing anything. Every claim there is backed by an archived run in
`private/attempts/<name>-<NN>/`; keep that standard.

## Current state (2026-11-18)

- Boot → intro movie (Enter skips) → title → New Game → name entry → Options →
  opening boat scene → harbour field scene → Sol-Falena panorama → palace
  audience → **Lordlake scene with Georg** (attempts 393-395, after the
  IOP critical-section fix). The harbour runs at about 3.9 game frames
  per second (3.2x the original).
- The title emblem's cyan/black flecks are present in its PSMT8 source texture
  (`private/attempts/gs-title-raw-vram-163/`). The name-entry red/black
  background changes substantially between same-run captures 2.1 seconds apart.
  The four observed PSMT8 texture/CLUT pages (`0x3100`/`0x311C`,
  `0x3120`/`0x313C`, `0x3140`/`0x315C`, `0x3160`/`0x317C`) are byte-identical
  across t=40/t=42 VRAM dumps (`private/attempts/gs-name-motion-vram-166/`).
  Five further screenshots about one second apart
  (`private/attempts/gs-name-motion-1s-168/`) each show a different pattern;
  the displayed framebuffer base changes between samples. Whether the effect
  matches the original PS2 remains unverified.
- **Recent runtime fix, needs continued stress testing:** a failure trace caught
  the dispatcher treating a recursive checkpoint-resume PC as a completed call.
  The live `0x001C3D20`/`0x001C3780`/`0x001C2F90` frames total 0x90 bytes and
  were left on the guest stack, making render routine `0x001C3F90` return to PC
  0. The checked runtime patch only converts an unchanged target PC to the call
  fallthrough when guest `$sp` and `$ra` are unchanged too. The Windows EE
  regression passes; 15 selected post-fix probes (152-153 and 169-181),
  including nine repeated name-confirmation runs through Options and three
  later dialogue probes, showed no recurrence of the main-thread
  `pc=00000000 run=0` failure signature, missing targets, or unhandled RPCs.
  Continue longer play-session stress tests; this does not prove the
  intermittent issue cannot recur.
- **IRQ masking update:** generated `di`/`ei` instructions change COP0 Status
  EIE (bit 16). The checked runtime integration now defers IRQ callbacks until
  both EIE and IE (bit 0) are set and coalesces repeated pending occurrences of
  the same registered handler while masked. The `suikoden_priority_test`
  regression passes; post-patch probe 178 reached Options without missing
  targets, unhandled RPCs, or the prior main-thread failure signature. Probes
  179-181 reached the opening boat scene and advanced its dialogue across
  multiple speakers; the longest ran to 188 seconds with no missing targets,
  unhandled RPCs, or `pc=00000000 run=0` in their logs. All three report the
  IOP warning `unhandled import modload:22`; the observed lookup for the loaded
  CRI driver currently takes the zero fallback's "present" path, but a faithful
  module-ID return is still outstanding. Player-controlled gameplay and
  broader interrupt behavior remain unverified.
- **Dock-transition black screen: diagnosed and fixed (README "The boat scene
  is a movie background").** The boat scene draws 3D characters over the
  streamed movie `/MOVIE/MOV1_01.PSS`; the black frames were the MPEG HLE's
  blank picture. Two port defects: (1) `sceMpegGetPicture` parked the only
  demux thread when frames ran out instead of calling the game's Nodata
  callback, so `tools/ee-mpeg-nodata.cmake` now invokes it; (2) the statically
  linked `sceMpegIsEnd` (`0x202968`) read a flag the HLE never sets, so the
  movie never ended. `runtime/suikoden5_overrides.cpp` now routes it to the HLE,
  which also treats sequence/program end as the end. Then two untranslated
  targets were recovered (`0x28B1C0`, `0x172DC0`). The opening now passes the
  movie end (`sceMpegReset` at ~306 s) to a later deck dialogue (Lyon and the
  Prince).
- **Fixed: wrong MMI `PEXEW` macro** (`tools/mmi-macros.cmake`; README "Cause:
  wrong MMI PEXEW macro"). It corrupted VIF packets built on the EE, breaking
  the name-entry background/Prince model and all harbour geometry. Header
  changes need the PCH rebuilt: delete
  `ps2xRuntime/CMakeFiles/ps2EntryRunner.dir/cmake_pch.cxx.pch` in the build dir
  (about 10 minutes of rebuild).
- **Fixed: `CVT.W.S` rounding** (now truncates/saturates like the R5900;
  `tools/mmi-macros.cmake`): fixed the Prince's cyan face and the START icon.
  Audit other FPU/MMI translations the same way (`tests/test_mmi_macros.py`).
- **Fixed: DMA chain tag limit** (4096 → 2^20 in `tools/dma-chain-log.cmake`);
  harbour frames have ~4.8k-tag VIF1 chains whose tail was dropped.
- **Fixed: harbour visuals** (README "Harbour visuals fixed: two VIF/PATH3
  defects"): VIF `UNPACK` V2 now writes X,Y,X,Y; V3 W follows PCSX2's memory
  (V3-8/16: 0; V3-32: next source word on even vectors, 0 on odd; checked
  against the harbour save state), and a PATH3 unmask (`MSKPATH3 0`) releases only one
  EOP-terminated GIF packet; the game opens one window per draw batch to
  stream textures into reused VRAM slots. Both are in
  `tools/vif-unpack-log.cmake`. Harbour now matches the PCSX2 screenshot
  (`private/attempts/harbour-path3-eop-269/`). Reference dump:
  `private/reference/harbour-pcsx2.gs.zst` (`zstd -d`).
- **Fixed: elliptical shadows** (README "Elliptical shadows: wrong-ABI libm
  stubs"): the game's `fabs`/`cos`/`sin`/`atan`/`floor` are soft-float double
  functions ($a0/$v0); the runtime's HLE stubs use $f12/$f0. `tools/project.py`
  excludes them (`SOFT_FLOAT_DOUBLE_LIBM`) so guest code is translated. Check
  any other libm/HLE stub against the guest ABI before trusting it.
- **Fixed: IOP module arena leak** (README "IOP module arena leak"): stopped
  modules now give their image space back; repeated CRI_ADXI loads had
  exhausted the arena and hung the game on a black screen.
- **Fixed: SQRT.S operand** (README "Cause found and fixed: SQRT.S operand"):
  the R5900 takes SQRT.S from ft; PS2Recomp used fs for 43 of 92 sites.
  `tools/project.py` rewrites them after every recompile. This fixed frustum
  planes and the missing harbour foam. Audit other FPU encodings the same way.
- **Fixed: grey 1px line on portraits/dialogue boxes and garbage bottom row**
  (README "Grey line across portraits and dialogue boxes"): the GS interpolates
  attributes at integer pixel coordinates; the rasterizer used pixel centres.
  Fixed in `tools/gs-parallel-raster.cmake` (attempt 332).
- **FPU audit:** `tools/audit_fpu.py` checks every translated COP1 instruction's
  operands against its word; rerun after recompiles (all ~42,000 match).
  Known remaining difference: EE FPU rounds toward zero, host to nearest.
- **Movie flicker (user reports it gone since the split latch, 2026-11-18;
  README "Movie flicker: presentation timing"):** decode (bit-identical to ffmpeg), GS drawing
  (deterministic replay) and the frames handed to the window
  (`--present-dump` + `tools/present_vs_reference.py`) are all verified
  correct. Fixed a DISPFB/VRAM latch race (now latched on the EE thread at
  VBlankStart) and a window without vsync (`FLAG_VSYNC_HINT`). `--vram`
  captures are lock-free and can show half-drawn frames: never use them as
  evidence of tearing. The bundled `ffmpeg.exe`/`ffprobe.exe` are in the build
  dir under `ThirdParty/ffmpeg-prefix/src/ffmpeg_external/bin`.
- **PCSX2 reference save state** at the harbour:
  `private/reference/harbour-pcsx2.p2s` (zip with zstd members, extracted to
  `private/reference/p2s/`: eeMemory.bin, vu1Memory.bin, GS.bin, ...). Used to
  diff DMA chains, mesh lists and VU1 memory against our dumps.
- **Read watchpoint:** `--read-watch ADDR,SIZE` (armed at `--write-watch-at`)
  reports each guest PC that loads from a range; it found the culling path.
- **Perf, 2026-11-19 (README "Harbour speed", "Band-parallel rasterisation"):**
  harbour 3.9 → ~24 displayed frames per host second at `--speed 4` (attempt 449).
  `SUIKODEN_HOST_PROFILE_CALLERS=Func,...` prints the calling chains of profiler
  samples; the symbol `_NLG_Return2` is really memcpy.
  Changes: the VU1 JIT from transformers-armada-recomp (`tools/vu1-jit.cmake`), the
  presentation latch queued on the GS worker, 8 band rasteriser threads
  (`SUIKODEN_GS_BANDS`), and backpressure of 2 game frames. Measure with
  `SUIKODEN_FPS=1` (stderr) or F3 in the window. `SUIKODEN_GS_STATS=1` prints GS
  barriers and producer waits. Captures now wait for the GS worker. Story timing at
  a given emulated second changes with host speed: routes may need extra presses.
- **Perf (older notes):** VU1 interpreter is ~70% of the EE thread at the
  harbour (`harbour-profile-271`); cheap pipeline micro-optimisations gave
  nothing (rejected patch in `private/notes/`). Plan: translate the game's VU1
  microprograms ahead of time, with the interpreter as fallback. The replay
  harness is ready (README "VU1 replay harness"): `--vu1-corpus S,N` records
  calls, `suikoden_vu1_replay [--engine reference|lean] [--no-gs]` re-runs
  them and diffs data, registers, cycles and XGKICK hashes. Reference corpus:
  `private/attempts/vu1-corpus-harbour-352/vu1-corpus.bin` (exact replay).
  Stage A done: lean run loop (`tools/vu1-lean.cmake`, default). Stage B in
  progress: upper instructions specialised per word
  (`runtime/suikoden5_vu1_upper.h`, table from `tools/vu1_translate.py` into
  `private/generated/vu1/`; regenerate after new corpora). Exact on the
  corpus. Per-pair cache, specialised lower ops, full-image tables and a
  flag-slot bitmask: ~3.1x in replay; with the async GS backend 3.2x VU1
  throughput in game (attempt 365). `--fallbacks`/`--profile` in
  `suikoden_vu1_replay` show what remains. Later trims (store bitmask, XGKICK
  memcpy) are exact but flat in game (attempt 371); lazy flag commit and GS
  queue batching were tried and reverted. At the harbour 72% of the game
  thread is inside VIF1 kicks ([VIF1KICK] with `--vu1-stats`); an MTVU-style
  worker is ruled out (GIF_STAT read right after each kick, attempts
  375-377). Block translation was built (`tools/vu1_blocks.py`, shared
  helpers in `runtime/suikoden5_vu1_lean.h`): exact, but no gain in game
  (attempt 378), so it is disabled by default (generated file moved to
  `private/generated/vu1/disabled/`). The engine is at about 40 ns per VU1
  cycle. SIMD lane math (`SUIKODEN_VU1_SIMD`) is exact but gave nothing:
  ~45 ns per pair, ~58% bookkeeping in many small pieces. Only flag
  liveness + static timing remains, at high complexity. Judge changes in game:
  replay timings vary ~10% between runs. Only flags, Q, P, stores
  and XGKICK are timing-visible. To pass env vars to the game from WSL,
  `export VAR=...; export WSLENV="VAR:$WSLENV"` (inline assignment fails).
- **Tracing EE data whose address moves between runs:**
  `--write-watch 0x100000,0x1F00000 --write-watch-at S --write-watch-values HEX,HEX`
  reports only stores of those exact 32-bit words.
- **GS stream diffing:** `--gs-record S,D` writes our GIF packets plus ordering
  markers (MSKPATH3/FLUSH/PATH3 queue) in PCSX2-dump record format;
  `tools/gsdump_parse.py FILE --kicks --verts --state --xfers --markers`
  dumps both formats; `suikoden_gs_replay` can replay ours after prefixing the
  reference dump's header/state.
- **Current blockers:** the harbour is still slow (about 3.9 game frames
  per host second, 3.2x the original; VU1 is about half of the game thread),
  but the game now gets past it. With `private/config/route-harbour-showall.steps`
  (Message Spd "Show All") and `key:X:3000,wait:4` presses, it reaches a
  Sol-Falena panorama, the palace audience and the Lordlake scene
  (`harbour-showall-370`, `palace-iopcs-393`; steps in
  `private/attempts/palace-fix-390/steps.txt`). GS
  rasterisation runs on a worker thread (`runtime/suikoden5_gs_async.cpp`,
  `SUIKODEN_GS_ASYNC=0` disables). Free movement is still untested. Name entry's cursor starts on "End"; the
  route presses Triangle first.
- **Other PS2Recomp ports:** transformers-armada-recomp (same PS2Recomp base,
  137 patches) gave the MOVZ/MOVN, sign-branch, PHMADH and VIF V4-5 fixes (now
  rewrites in `tools/project.py` / `tools/vif-unpack-log.cmake`). Its save
  states (patch 0005) and `iop_spu2.cpp` (patch 0001) are the next candidates
  to port (README "Other PS2 recompilation ports").
- **Debug method that worked:** `--vu1-snapshot` + `tools/vu_sim.py` to separate
  VU1 emulation faults from bad input data, then trace inputs back to EE code.
- **Palace freeze: fixed (README "Palace freeze: IOP critical sections").**
  The IOP emulator ignored `CpuSuspendIntr`. It preempted threads, ran HLE
  callbacks and let EE RPCs in during critical sections. A CRI ADX request
  list became circular, and IOP thread 27 spun at `CRI_ADXI .text+0x8248`.
  `tools/iop-cd-buffer.cmake` now keeps the thread running until it resumes
  interrupts. Three runs passed into the Lordlake scene (`palace-iopcs-393`
  to `-395`); before, about half froze. Lesson: when the game "freezes" but
  EE threads still run, check IOP threads (`--iop`) and disc reads
  (`--cd-log`) first. Opt-in logs: `SUIKODEN_SPU_LOG=1`,
  `SUIKODEN_IRQ_REPORT=1`. SPU2 voices are still not emulated (ENDX
  stopgap).
- **Palace freeze, second form: fixed (README "Palace freeze: RPC server priority").**
  "E2004090216 : Specified handle is invalid." was CRI_ADXI stopping itself (+0xB140
  fatal loop) after a stream thread (priority 39) used a ring buffer that an EE RPC had
  destroyed. The RPC bridge ran server functions at once; now a request waits until no
  IOP thread of higher priority than its server thread (recorded at sifcmd 17; states
  keep/rebuild it) is ready. `SUIKODEN_IOP_RPC_PRIORITY=0` disables.
- **Boat-transition freeze guarded (README "Boat-transition freeze: guarded"):** a call through a cleared CRI ring-buffer method at 0x2C17FC (object 0x4DB268, Options -> boat) is skipped by `fix_sj_null_method` (`[SJFIX]` in the log); the race behind it is not found.
- **Free movement reached (Lordlake, attempts 397-401).**
  `private/config/route-lordlake.steps` with `--speed 4 --game 1700
  --fast-until 1250` reaches the Lordlake field (`Exit Lordlake` label);
  the D-pad walks the Prince. Story timing drifts between runs (one run was
  ~100 s behind). **Colour wash fixed (attempt 422):** the sine/cosine table
  at `*(gp+0x4354)+0x60` was wrong. The fix was the game's own newlib heap
  plus translating newlib's float trig kernels (`__ieee754_rem_pio2f`,
  `__kernel_sinf`, `__kernel_cosf`; `GUEST_SEMANTICS` in `tools/project.py`).
  The table now matches the user's PCSX2 save state
  `private/reference/lordlake-pcsx2.p2s` (extracted to `p2s-lordlake/`; zip
  members are zstd, extract with Python + `zstd -d`). The street lamp's changing glow colour is the game's own 6-colour cycle (palette at 0x514DA0, README), not a defect. Lesson: runtime stubs that
  replace game functions are suspect even when their ABI matches; prefer
  translating the guest code.
  The game's own newlib heap now runs instead of the runtime malloc stubs
  (`tools/ee-guest-heap.cmake`, runtime heap at 0x1E80000-0x1F00000).
  New tools: `--ee-dump S` (32 MiB EE RAM), `SUIKODEN_HOST_PACE=0@S`. `gsdump_parse.py --kicks` now
  prints abe/tme/rgba (rgba printed as A,B,G,R hex).
- **Fast-forward:** `--fast-until S` skips VU1 programs (no 3D drawn) until
  emulated second S. The palace route with `--fast-until 850` takes about
  11 minutes instead of 25.
- **Dialogue-box 1 px steps (user report):** the steps reproduced in our frames
  come from the box texture itself (attempt 362, README); a PCSX2 screenshot
  of the same line is needed to show any real difference. User observation
  (2026-11-18): the steps only appear when a portrait is next to the box, so
  check the portrait-frame pieces first. 2026-11-23: box geometry matches a PS2 video frame of the same scene within ~1 px (`boat-lyon-743`); the video cannot show 1 px steps.
- **Next priority (user request): faster iteration.** Save states are planned
  in ROADMAP.md section 2; always prefer work that shortens debug rounds.
- **Deterministic routes (use these):** `SUIKODEN_SCRIPT_CLOCK=flips SUIKODEN_SCRIPT_READS_PER_SEC=30` (pass via WSLENV) + `--speed 16 --game 6000` + `private/config/route-lordlake-det.steps` reaches Lordlake in ~10 min; identical runs give identical pictures. Moves: `key:DIR:#N` (N game frames). README "Deterministic routes: the flip clock".
- **Save states (README "Save states"): use them.** Script step `save:NAME` writes `<attempt>/NAME.state`; `tools/probe.sh --load FILE -s "waitload,..."` starts there (Lordlake street in 18 s instead of 11 min). `untilf:N` waits for absolute frame N. States are refused while a movie decodes or a host closure is pending. Never call private member functions from `runtime/suikoden5_savestate.cpp` (MSVC mangles access).
- **Sound (README "Sound: SPU2 model"), on by default in `tools/probe.sh` since 2026-11-21 (`--no-sound` for the old silent HLE stubs and IOP timing; routes and recordings made before may drift):** `SUIKODEN_SPU2=1` runs the transformers port's SPU2 model under the IOP and plays it through raylib (`SUIKODEN_AUDIO=0` no device, `SUIKODEN_AUDIO_DUMP=FILE` raw 48 kHz stereo, `SUIKODEN_SPU2_STATS=1` key-ons/voices/level). Title music (ADX AutoDMA stream), menu effects and movie audio (libsd remote translated from the game, `GUEST_SEMANTICS`; stubs restored without the model) produce output; nobody has listened yet (`private/audio/*.wav`). Full speed at Lordlake (30 fps). **Track-change hang fixed (2026-11-20, README "Sound: the SSM tick and the stop poll"):** IOP hardware timers now restart at the compare match, not at service time (`tools/iop-timer-period.cmake`); SSM's tick had phase-locked with its own stop poll. The host audio no longer re-inits the device (crash in `ma_device_stop__wasapi`). **DelayThread latency (README "Sound: DelayThread latency"):** the real kernel's DelayThread resumes a thread 1,466 cycles after its delay (measured by `tools/iop_delay_cost.py`, an R3000 interpreter over the PCSX2 states' IOP RAM; `SUIKODEN_IOP_DELAY_LATENCY`); the silence at track changes went from ~10-14 s to ~6 s. PCSX2 has 3-7.6 s silences at the same scene changes, so ~6 s is the original (README "Sound compared with a PCSX2 recording"; reference `private/reference/pcsx2-rec-1124/`). Judge sound only from real-time runs: at `--speed 16` streams underrun. Open: our reverb makes the stereo ~3 dB wider than PCSX2. States saved without the model now get the game's mixer/master/reverb settings and core 0's AutoDMA bit on load (they had stayed muted for good); banks loaded before the save are still missing until the game reloads them. Without the AutoDMA bit the ADX stream's libsd transfers completed at once (8,700 callbacks/s instead of 94) and the IOP saturated: 15-18 fps; now 30 fps with sound in forest and battle. Title music matches an ffmpeg decode of its ADX track in `DATA.PAK` (LBN 1039475; gain 0.52, ~36 dB SNR, exact rate). Voices (AHX, decoded on the EE, mixed by CRI's PSM on the IOP) match the disc exactly: `tools/ahx_to_mp2.py` + ffmpeg mp2; the user's "crackle" is the game's own linear 24->48 kHz resampling images (README "Voices checked"); `--voice-filter` (`SUIKODEN_VOICE_FILTER=1`, `tools/cri-voice-resample.cmake`) replaces CRI's resampler at `CRI_ADXI .text+0xA3BC` with a half-band filter (images −30 dB). Diagnose IOP load with a temporary guest-PC histogram in the IOP build copy (README "Sound halved the frame rate"). IOP code reading: `SSM.IRX` base 0x83300, MODHSYN 0x58C00 (in these states); the IOP RAM of a `.state` file is a flat copy (find its offset by matching module text).
- **Overlays (README "Overlays"):** `OVL/*.ROM` are LZSS-packed Metrowerks overlays at `0xA51600`. Pipeline: `tools/overlays.py` (unpack + ELF) → Ghidra (`private/ghidra-ovl`) → `tools/overlay_seeds.py` + `RecoverIndirectTargets.java` → `tools/project.py recompile-overlay STEM` → `private/generated-ovl/STEM/`. The runtime picks the table by the `MWo3` id at `0xA51604` (magic at `0xA51600`; the first extraction was 4 bytes off, fixed 2026-11-20) (`runtime/suikoden5_overlays.cpp`). New overlay code can still hit missing targets: add the address to the seeds and redo the Ghidra/recompile steps.
- **Battles run (2026-11-20, README "First battle runs"):** state `forest-before-battle` gets into a Withered Forest encounter within seconds (`key:DOWN+LEFT:#300`, then Up, X = auto battle). Untranslated code reached only from overlays: run `tools/overlay_main_calls.py private/config/instruction-ranges.csv private/overlays/*.bin` (main) and `tools/overlay_seeds.py` (per overlay), recover, re-export, recompile. Never seed the main ELF's data area (code ends ~0x44xxxx); `clearListing` there destroys pointer tables (`RestorePointers.java`). The battle transition's blocks were the runtime's `sceGsExecStoreImage` HLE scaling `vram_addr` by 8 (`tools/ee-gs-image.cmake`). `tools/present_frames.py` turns `--present-dump` into PPM frames.
- **Forest speed (2026-11-20, README "Forest speed: split functions and EE cycle charge"):**
  forest 12 -> ~30 fps. `tools/split_functions.py` merges Ghidra ranges that are pieces
  of one function (applied by `project.py recompile`, output
  `private/config/instruction-ranges.merged.csv`); generated code counts executed
  instructions per basic block (`g_suikodenEeInstructions`) and checkpoints charge
  that instead of a flat 32/8 cycles (`SUIKODEN_EE_COUNT=0` for the old charge).
  "Game thread waits in processDueDeadlines" means emulated time is the limit, not
  the host.
- **Palace speed (README "Palace speed: chain buffer reuse"):** with sound 21-25 -> 26-28 fps; DMA source chains reuse one buffer per thread (`tools/dma-chain-log.cmake`). The 60 VBlanks/s in `SUIKODEN_FPS` hide host slowness (pacing jumps the EE clock); flips/s is the measure. After the UNPACK fast path (`SUIKODEN_VIF_FAST=0` disables; exact, `vifu*-667..669`) the GS is the limit (worker 69% in band barriers, producer waits on frame backpressure, README "Palace speed: UNPACK fast path"). Reproducible captures: flip clock + `untilf:N` steps, not `wait:`. Then partial band barriers (wait only for the last queued user of the conflicting pages; `SUIKODEN_GS_PARTIAL_BARRIER=0` disables) gave a steady 30 fps at the palace with sound and at the Lordlake street (README "Palace speed: partial band barriers").
- **Memory card (README "Memory card saves"):** loading and saving work (the user's 11-19 save loads; it was "corrupt" because `sceMcGetDir` listed a named directory; fixed in `tools/savestate.cmake` with Japan-time entry dates). `SUIKODEN_MC_LOG=1` logs libmc calls. Card dir `private/game/mc0`, backup `mc0.backup-2026-11-22`; never leave test saves in it. State at the save point: `user-lordlake-savepoint`.
- **Display aspect (README "Display aspect and widescreen"):** window now 4:3 (was square pixels, 7% too wide; `SUIKODEN_ASPECT=square` old). Opt-in 16:9 `--widescreen`/`SUIKODEN_WIDESCREEN=1` = PCSX2 pnach widescreen (extent at 0x1B8820 divided by 0.75, not multiplied: fixed 2026-11-23; movies 480x448) via `fix_widescreen` rewrites. 2D at Z=0xFFFF (all draws come from VU1) is narrowed to a centred 4:3 layer in `runtime/suikoden5_widescreen_hud.cpp` (hook in `submitGifPacket`, `SUIKODEN_WIDESCREEN_HUD=0` off; full-width and >=400 px tall tags kept; edge-touching box pieces continued 24 px (`SUIKODEN_WIDESCREEN_FADE_LEN`) with their own edge texture, fading; narrowed x snapped to whole pixels (even text), after rounding the original x up to the pixel so abutting pieces stay joined (README "line across the field menu"); narrowed nearest-filtered 2D packets switched to bilinear around them (TEX1, `SUIKODEN_WIDESCREEN_LINEAR=0` off); WIDESCREEN IS THE DEFAULT since 2026-11-23 (`--4x3` / `SUIKODEN_WIDESCREEN=0`); `SUIKODEN_WIDESCREEN_FADE=0` off). GPU renderer (DEFAULT since 2026-11-23: GPU only, x16; `--cpu`/`SUIKODEN_PGS=cpu` for the CPU rasteriser; `--present-dump` runs shadow mode): README "GPU renderer: paraLLEl-GS", `probe.sh --gpu N` (shown, CPU rasteriser still runs) or `--gpu-only N` (CPU draws off; CPU VRAM refreshed from the GPU at StoreImage, save states, captures; 60 fps street 42-51 vs 28-32). F5 in `--free` runs now writes quick.state into the attempt folder. Captures without `--game` are white (PrintWindow on OpenGL).
- **Sound latency (2026-11-24, README "Sound: output latency"):** the host audio queue sat at ~245 ms (the machine produces ~1.5% more than 48 kHz per host second), so voices trailed the picture. It is now resampled toward `SUIKODEN_AUDIO_LATENCY_MS` (default 60); `SUIKODEN_AUDIO_STATS=1` prints the queue every second. `save:` steps need `--game`.
- **Movie A/V sync (2026-11-24, README "Movie sound behind the picture"):** boat-scene voices are in `MOV1_01.PSS`'s PCM track. The game paces pictures by its own clock and starts sound after a prefill, so the MPEG HLE's demux lead (`kMaxDecodedPicturesAhead`, now `SUIKODEN_MPEG_LEAD_FRAMES`, default 33, was 8) sets the offset: 1/30 s per picture. 33 = text vs movie sound within ~0.06 s of the user's PCSX2 recording (22 only synced the movie picture). Audio resampling ratio limited to ±0.5%. Tools: `SUIKODEN_AV_LOG=1` (`[AVLOG]`), `SUIKODEN_TEXT_INK=1` (`[INK]`), `SUIKODEN_AV_HOST_LOG=1` (`[AVHOST]`), `<audio dump>.sync` (samples vs flips), `[CDLOG] ee ... flip=`. State `private/states/pre-boat.state` (Options screen, X starts the boat).
- **PATH3 window order (2026-11-24, README "Prince's cheek: PATH3 texture after the next VU1 program"):** the game opens the unmask window for the NEXT batch's texture just before MSCAL of the current one; PCSX2 (harbour dump) sends that texture after the program's draws. Ours sent it at once, so a reused slot showed Lyon's texture on the Prince's jaw. The released packet is now held until the next FLUSHA, window, other PATH3 data or the end of the VIF1 batch, so the following batch draws first; the harbour upload/draw order then matches the PCSX2 dump (`SUIKODEN_PATH3_DEFER=0` old). GS records now carry `M MSCAL` and `M 7` (window bytes) markers.
- **Widescreen backdrops (2026-11-24, README "Widescreen: the Sol-Falena backdrop"):** strips sampling a listed backdrop texture (upload hash, `kBackdropHashes` in `runtime/suikoden5_widescreen_backdrop.cpp`) get their edge vertices moved past the 16:9 edges along their own plane. `SUIKODEN_WIDESCREEN_BACKDROP=log` prints candidate hashes, `=0` off. Env vars set with `export` do not persist between tool calls: export them in the same command as the probe.
- **Upscaling (2026-11-24, README "Upscaling: FSR 1"):** paraLLEl-GS tops out at 2x (1280x896, x16 SSAA); the window upscales it with FSR 1 (EASU + RCAS, `runtime/suikoden5_upscale.cpp`) when larger. `SUIKODEN_UPSCALE=bilinear`, `SUIKODEN_SHARPEN=STOPS`, F6 toggles; `SUIKODEN_UPSCALE_SHOT_AT=FLIP` writes 4K comparison PNGs (window captures are white). DLSS/FSR2+ impossible (no motion vectors/depth).
- **VBlank now 59.94 Hz (2026-11-24):** the scheduler used 16,667 us (60 Hz); NTSC fields are 1001/60000 s. Routes/timings measured before may shift by 0.1%.
- **60 fps performance (2026-11-24, README "60 fps: performance"):** street at `SUIKODEN_FPS60=1` 40 -> ~52 flips/s: scanout image pool, no band threads in GPU-only mode (they spun ~35% each), drain fast path, no CPU presentation frame, 8 Granite frame contexts (`SUIKODEN_PGS_FRAME_CONTEXTS`). Benchmark script pattern: walk from `lordlake-street-spu2` 36 s, mean flips/s after 6 s; spread ±2.
- **Geometric frame interpolation (experimental, README "Frame interpolation from GS packets"):** `SUIKODEN_FRAMEGEN=geometry` draws in-between pictures from frame B's GS packets with vertices blended toward frame A's (`runtime/suikoden5_interp.cpp`, second paraLLEl-GS instance in `suikoden5_pgs.cpp`). Frames end at the game's DISPFB1 writes (no added latency); characters pair vertices by texture coordinate; the real frame is redrawn after each in-between picture (the game blends the previous frame). Runs on its own thread AND its own Vulkan device (one shared Granite device deadlocked or leaked GPU memory to 16 GB), x4 by default (`SUIKODEN_INTERP_SS`); game speed now unchanged (bridge 55.5 vs 56.9, street 56.7 vs 57.0). The thread keeps a CPU VRAM copy for the HD hook (`SUIKODEN_INTERP_MIRROR_CHECK=N` verifies it). `SUIKODEN_INTERP_TEST=N`, `SUIKODEN_INTERP_LOG=1`. The real-frame redraw is opt-in (`SUIKODEN_INTERP_REDRAW=1`): it doubled the thread's work and made the game stutter. The window polls for each in-between picture during its frame; F3 shows "Shown" pictures/s. Up to 3 in-between pictures per frame at 240 Hz when the thread can afford them (`SUIKODEN_INTERP_MAX`, default 3; menus ~214 pictures/s, street/bridge 1 per frame); the window picks the nearest slot (truncating lost half the pictures on the refresh grid). User's first session (2026-11-24): smoother, but graphics/sound glitches (before these fixes; sound glitches not reproduced).
- **Boat movie end freeze (2026-11-25, README "Boat movie end: no Nodata after the sequence end"):** `sceMpegGetPicture` no longer calls the game's Nodata callback after the sequence end code (the callback polls for stream data forever past the end); a race seen once with fast-forward, not reproduced in 5 runs. `SUIKODEN_FAST_FORWARD=1` starts with F4 on. Frame interpolation draws no in-between picture over movie frames while movie pictures are served (README "Frame interpolation: none over movies"; `SUIKODEN_INTERP_MOVIE=1` old).
- **Boat movie end freeze, second form + movie sound noise (2026-11-25, README "Boat movie end: demux past the program end", "Movie sound: callbacks read a reused buffer"):** a Nodata call started before the end codes looped forever (the HLE dropped bytes after the program end without callbacks); now `sceMpegDemuxPss`/`Ring` consume 0 bytes after it, the game's "End of stream presumed" exit. Stream callbacks ran later on a buffer the game had already refilled from disc: white-noise bursts in movie sound after fast-forward; audio events now carry their own guest copy. Repro: `pre-boat` + `SUIKODEN_FAST_FORWARD=1` (+ `SUIKODEN_FAST_FORWARD_OFF=FLIP`), `SUIKODEN_AV_LOG=1`; `[CDSTALL]` reports 200,000 empty `sceCdStRead` polls (2000 is normal).
- **Bridge cracks (2026-11-25, README "Frame interpolation: bridge cracks and catching up"):** the game re-cuts near-camera geometry every frame, so the whole near bridge was unmatched/rejected and stayed at frame B (cracks). Fixed: rejected/resized packets are paired by texture coordinate too, and pairing is allowed for textures with a fixed mapping (<=1 in 5 sampled matched vertices change (u, v); scrolling water excluded). Faint lines remain in a few pictures. Also: in-between pictures only with no thread backlog. Diagnosis: `SUIKODEN_INTERP_TINT=1`, `SUIKODEN_INTERP_TINT_TEX=TBP`, `SUIKODEN_INTERP_TEXLOG=1`. Opt-in, not better: `SUIKODEN_INTERP_SNAP=1`, `SUIKODEN_INTERP_PARTIAL=1`. State `user-bridge-3`.
- **Bridge water lines (2026-11-25, README "Frame interpolation: the bridge's water and near quads"):** texture-coordinate pairing now tolerates one key of scroll (`SUIKODEN_INTERP_UV_TOL`), samples textures of rejected packets, works on large/off-screen packets of fixed-mapping textures (neighbour check, clipped corners follow neighbours), and repeated layers share results (`SUIKODEN_INTERP_LAYERS`). Faint lines remain. Use `SUIKODEN_INTERP_TEST=N` (full-size pictures) or `SUIKODEN_SHOW_DUMP_CROP=X,Y,W,H` (full-resolution region of every shown picture) to see thin lines; SHOW_DUMP's 640-wide pictures hide them. Key tolerance only for really scrolling textures (water); large-piece rules for all fixed-mapping textures (README "Wedges on the bridge deck"). NEXT (user, 2026-11-25): in-game options menu and battle-only speed-up x2/x3 on L2 (fast-forward becomes debug-only); ROADMAP.
- **In-between pictures half a line low (2026-11-25, README "in-between pictures half a line low"):** the 2x second-instance scanout sat one row (of 896) below the 4x real frames in every scene; drawn shifted up by `SUIKODEN_INTERP_SHIFT_Y` (PS2 lines, 0.5). Check alignment by comparing real frames (2x2-averaged) with in-between pictures from `SUIKODEN_SHOW_DUMP_CROP` (`SUIKODEN_SHOW_DUMP_AS_SHOWN=1` applies the shift and overlay). Static 2D overlay: the window redraws the real frame over cells of flat Z-65535 2D after each in-between picture (`SUIKODEN_INTERP_STATIC_2D=0` off), so HD UI does not alternate sharp/soft; still frames (<3% moving, `SUIKODEN_INTERP_MIN_MOTION`) get no in-between picture.
- **Battle speed (2026-11-25, README "Battle speed"):** L2 in battle cycles x1/x2/x3 (settings.ini `SUIKODEN_BATTLE_SPEED`); in battle = overlay id 0x11 called within 30 frames. While raised, the IOP (sound) gets EE cycles / measured speed so music and sound driver run at real time (`suikodenIopCycleDivisorQ16`; `SUIKODEN_BATTLE_SOUND_SYNC=1` old). Battle hint (user mockup) = a mirrored selected command row (brown row + gold highlight, own element template via 0xA59720) at the bottom right running past the edge like the HP boxes, "Speed xN" plus a Kenney button icon drawn by the window by device (`suikodenPromptDevice`; PC Settings "Button prompts", `SUIKODEN_BUTTON_PROMPTS`) (wrapper of overlay function 0xAA3A10 via the overlay lookup, `runtime/suikoden5_battle_hint.cpp`; window size = 3rd arg of 0xA598A0; draw priority = piece field 8 / text desc field 4, lower on top). `SUIKODEN_WINDOW_SHOT=FLIP:...` saves window PNGs (overlays included); `SUIKODEN_BATTLE_UI_TRACE=1` logs battle window helpers; overlay functions can only be wrapped there (the replaceable table ends at 0x6D2070). Battle state: `user-battle` (command menu). Scripted presses bypass input filters (L2/menu). Fast-forward (F4/Space) and the F1 overlay need `SUIKODEN_DEBUG=1` (probe.sh sets it).
- **In-game options (2026-11-25, README "In-game options menu"):** R1 on the game's Options screen opens a "PC Settings" page built from the screen's own widgets (`runtime/suikoden5_options_page.cpp`, override of 0x3D4200; notes and decompilations in `private/notes/options/`); writes settings.ini through the shared model in `runtime/suikoden5_menu.cpp`. Calling game functions from C++: copy the context, set args (a0-a3, t0), ra = marker, and resume at `pc` until it returns (checkpoints). The F1 overlay is debug-only (`SUIKODEN_DEBUG_MENU=1`). Test with `SUIKODEN_SETTINGS=<temp file>`, never the user's settings.ini.
- **Interpolation confidence fallback (2026-11-25, README "Confidence fallback"):** frames whose re-cut scenery (unmatched/rejected/fixed-mapping-paired packets) covers more than `SUIKODEN_INTERP_RISK_MAX`% of the screen (default 50) get no in-between picture: the bridge panorama now runs at plain 60 fps instead of showing cracks; forest and street keep theirs. Tuning tool: `SUIKODEN_INTERP_TEST=N,COUNT` (`[INTERPTEST]` lines with PSNR and risk; pictures above `SUIKODEN_INTERP_TEST_SAVE`%).
- **Interpolation fixes (2026-11-25, README "Frame interpolation: display circuit 2, sprite cells, tiled water"):** in-between pictures now move DISPFB2 with DISPFB1 (the game blends circuit 2, one line lower, 50% over circuit 1; it had stayed on the old buffer, so every in-between picture was half the previous frame: doubled bridge, jitter); jumping texture coordinates (>1/32, sprite cells) come from the nearer frame (loading-screen runner); texture-coordinate pairing only for textures drawn mostly by unpaired packets (`SUIKODEN_INTERP_UV_TEX=0` off) and only unambiguous pairs (bridge water patches). `SUIKODEN_SHOW_DUMP=START,SECS` dumps every picture the window shows. States `user-loading-bridge`, `user-bridge-2`.
- **Title subtitle (2026-11-26, README "Title subtitle"):** the HD pack's title logo ("HD REMASTER") is redrawn as "FALENA REBORN EDITION" when loaded (`runtime/suikoden5_title_logo.cpp`, hook in the HD loader of `suikoden5_pgs.cpp`; the pack uses PS2 alpha, 0x80 = opaque). `SUIKODEN_TITLE_SUBTITLE=TEXT|0`; tool `suikoden_title_logo IN.dds OUT.png`.
- **Settings file (README "Settings file"):** `%LOCALAPPDATA%\Suikoden5-PC\settings.ini`, `NAME=value` lines applied at startup when the variable is not already set (`runtime/suikoden5_settings.cpp`, `SUIKODEN_SETTINGS=FILE|0`). `tools/probe.sh --interp` = 60 fps + geometric interpolation.
- **Frame generation (opt-in, README "Frame generation"):** `SUIKODEN_FRAMEGEN=1` / F7: GPU block-matching motion + bidirectional warp between game pictures, one picture of latency; `SUIKODEN_FRAMEGEN_TEST=FLIP` compares with the real middle picture in 60 fps mode (interp 41.1 dB vs blend 40.0 vs repeat 35.3 walking).
- **Save-state RPC binds (2026-11-24):** after a state load, restored EE binds to IOP servers are re-marked as placeholders (`suikodenRpcMarkIopPlaceholders`), so a module reload (CRI_ADXI at the end of MOV1_01) no longer lets a call reach a missing server (black screen from `pre-boat.state`). `private/states/pre-boat.state` now plays through to the palace. Known weakness: when the host falls behind, host pacing advances emulated time without EE progress and movie sound can underrun and stay late (only seen under heavy concurrent host load).
- **Fast-forward / cutscene skip (2026-11-24, README "Fast-forward and cutscene skip"):** Space/F4 fast-forward (~1.25x); hold-Start skip (VU1 off, 4x, auto Cross, ~2.5-3x) is OPT-IN `SUIKODEN_SKIP=1` (instant per-command skip: low-priority ROADMAP item); `runtime/suikoden5_turbo.cpp`; the scheduler speed is live via `suikodenCurrentSpeed()`. Above ~4x host pacing breaks down.
- **paraLLEl-GS on the GS worker (2026-11-24, README "60 fps: paraLLEl-GS front end on the GS worker"):** in GPU-only mode the paraLLEl-GS calls are queued on the CPU backend's worker in stream order (+20-25% at 60 fps); `SUIKODEN_PGS_ASYNC=0` old path. Code running on that worker must not drain it or take the GS state lock (`suikodenGsOnWorker()`).
- **4x output (DEFAULT since 2026-11-24, README "4x output"):** with x16 the paraLLEl-GS scanout keeps all 16 ordered samples per PS2 pixel: 2560x1792 (`SUIKODEN_PGS_4X=0` for 2x). Scanout shader `tools/pgs-shaders/sample_circuit_4x.frag`; its compiled header `tools/pgs-shaders/sample_circuit_4x.spv.inc` is tracked (rerun `tools/compile_pgs_shaders.sh`, glslangValidator from the Android SDK emulator, after editing the .frag). Clean-tree recompile from ISO + address lists is byte-identical (README "Building from the ISO alone"). Custom programs reusing a stock reflection layout get no extra specialization constants.
- **HD movies (2026-11-24, README "HD movies"):** boat movie `MOV1_01` AI-upscaled 2x (ComfyUI model `2xNomosUni_esrgan_multijpg`, `tools/upscale_movie.py` in ComfyUI's venv, `tools/hd_movie_index.py`) into `%LOCALAPPDATA%\Suikoden5-PC\movies\` (never commit). `runtime/suikoden5_movie_hd.cpp` swaps frame N in through the paraLLEl-GS replacement hook (picture fingerprints + disc-read movie tracking); `[HDMOVIE]` log. OPT-IN since 2026-11-24 (`SUIKODEN_HD_MOVIES=1`): the user keeps the original movies; upscaling/outpainting are low priority (ROADMAP). Boat movie now 4x (`--passes 2`, 1.35 GB, 2x kept as `MOV1_01.2x.mkv.bak`; README "HD movies at 4x"). Other 31 movies wait for the user's verdict. ComfyUI Desktop API: Windows 127.0.0.1:8188 (reach it via powershell.exe; never use its cloud/API nodes).
- **Movie pictures (2026-11-24, README "Movie pictures: bilinear, per-sample"):** paraLLEl-GS interpolates flat triangles (equal Z and Q, i.e. all 2D) once per PS2 pixel, so x4/x8 adds no detail to 2D. Movies (full-screen 1024x512 CT32 picture draws) now get bilinear + REGION_CLAMP and one unit less Z on a vertex (per-sample interpolation); `SUIKODEN_MOVIE_LINEAR=0` off. Extra A+D writes must go in ONE GIF tag (a second tag after EOP is dropped).
- **HD textures (default since 2026-11-23, README "HD textures"):** the user's PCSX2 pack, extracted to `%LOCALAPPDATA%\Suikoden5-PC\textures\SLUS-21291\replacements` (never commit), replaces paraLLEl-GS cached textures by PCSX2 hash (`suikodenPgsReplacement` in `runtime/suikoden5_pgs.cpp`; paraLLEl-GS build copies in `tools/parallel-gs.cmake`). `--no-hd`/`SUIKODEN_HD_TEXTURES=0` off, `--hd-log` logs uses and misses. `UI/Widescreen_portraits` skipped (double squeeze); the pack's font is used by default since 2026-11-25 (`SUIKODEN_HD_FONT=0` for the game's); the pack's widescreen portraits are unsqueezed on load and used (`SUIKODEN_HD_WIDESCREEN_PORTRAITS=0` off); replaced flat 2D is drawn per sample through a Q tweak so HD detail shows (README "HD 2D detail", `SUIKODEN_HD_2D_DETAIL=0` off). Captures also write `<name>-gpu.png` (GPU picture). Test/tool executables link game-side hooks as no-ops from `tests/runtime-hook-stubs.cpp`: a new hook needs a stub there (README "Test executables link again"); probes build only `ps2EntryRunner`.
- **60 fps (opt-in `SUIKODEN_FPS60=1`, README "60 fps: the frame interval"):** frame interval at gp+0x3EB8/gp+0x3BE8 forced 1 via overrides of 0x2318A0/0x229CC0, walk factor 0x247664 halved via `fix_fps60_walk_speed` (matches the community PCSX2 code). Battle, battle camera, voiced cutscene and dialogue timing verified equal to 30 fps (README "60 fps mode: game speed checked"); menu auto-repeat delay table (gp-0x77F8, pad routine 0x23A0D0) doubled in 60 fps mode.
- **Lordlake speed (README "Lordlake speed: rasteriser hand-offs"):** street 24-27 -> 30
  fps. Uploads wait for the bands only when their pages overlap queued reads/draws
  (`SUIKODEN_GS_UPLOAD_BARRIER=1` for the old behaviour); default bands = CPUs - 4, max
  12. `SUIKODEN_GS_STATS=1` prints worker barrier/idle % and per-band busy %. Offline GS
  benchmark: `suikoden_gs_replay private/attempts/street-gsrec-592/street-replay.gs OUT
  --repeat 4` (bit-exact check via the OUT VRAM, `SUIKODEN_HOST_PROFILE=1,6` profiles it).
- **Play recordings:** every probe writes `pad.txt` (button changes keyed on the game's pad-read count); `--play FILE` replays it at any `--speed`, then hands over to the keyboard; `--free` plays by hand without a time limit (README "Recording and replaying play sessions").
- **Input script:** `key:A+B:MS` (button combos), `key:NAME:#N` (hold for N game pad reads, speed-independent). Waits are emulated seconds, so routes drift with host speed; Lordlake town routes: `route-lordlake-town/canal/dock.steps` (dock scene, then stuck; README "Lordlake town navigation").
- **Fastest Lordlake round (about 7 min):** `tools/probe.sh -n NAME --skip-intro --speed 16 --game 2800 --fast-until 1250 -s "$(cat private/config/route-lordlake-fast.steps)"`; the field is at capture `x180`. Script presses now wait for two game pad reads, and routes timed for one `--speed` drift at another.
- Fastest current round (about 4.3 min to the harbour scene, older timing):
  `tools/probe.sh -n NAME --skip-intro --speed 4 --game 1800 -s "$(cat private/config/route-harbour.steps)"`
  (`--game` runs steps inside the game on emulated time; host-time steps break
  with `--speed`).
- Route to the boat scene and through its dialogue (≈330 s emulated):
  `--skip-intro` then
  `key:X:300,wait:8,key:ENTER:300,wait:4,key:X:300,wait:2,key:X:300,wait:2,key:X:300,wait:18`,
  nine `key:DOWN:200,wait:0.6`, `key:X:300,wait:15`, then about 94 repetitions of
  `key:X:200,wait:2.8`. Each attempt saves its steps in `steps.txt`
  (`private/attempts/dock-after-recover-205/steps.txt`).
- Verified since: walking, forest battles (`battles-polish-716`), memory card load and
  save (`load-game-724`, `save-test-725`). Not yet verified: sequenced music and sound
  effects against a reference, most overlays, other movies' endings, the MPEG
  Background callback (type 4, still never invoked), and the name-entry
  background against a known-good PS2 reference.

## Environment and rules

- WSL (Linux) for analysis/translation; Windows MSVC for the build, driven from
  WSL through `powershell.exe`. Build dir:
  `%LOCALAPPDATA%\Suikoden5-PC\build\windows-runtime`.
- **Never edit `external/PS2Recomp` by hand.** Runtime/IOP changes are checked
  build-copy patches applied by `tools/*.cmake` (`suikoden_replace_once` fails the
  configure if upstream text changes). The checkout itself may only differ from
  `ps2recomp-revision.txt` by the committed series `patches/ps2recomp/*.patch`
  (the CDVDFSV search-file service; `project.py bootstrap` applies it,
  `project.py apply-patches` for an existing checkout); `verify_upstream` and
  `build-windows.ps1` compare the patched files byte for byte and refuse anything
  else (README "PS2Recomp patch series"). Bootstrap also fetches the pinned
  paraLLEl-GS and xxHash. Game-specific behavior goes in
  `runtime/suikoden5_overrides.cpp` (game-override mechanism); opt-in
  diagnostics in `runtime/suikoden5_diagnostics.cpp` and
  `runtime/suikoden5_profiler.cpp`.
- Setup window: `launcher/FalenaSetup/` (WPF over `setup.ps1`'s `FALENA_SETUP_MACHINE=1` lines; locally only the .NET 6 SDK: copy the project to a Windows temp folder, change `net8.0-windows` to `net6.0-windows` in the copy's csproj (`-p:TargetFramework` does not override it), then `dotnet publish -c Release -r win-x64 --self-contained false '-p:PublishSingleFile=true' -o <dir>`; CI builds net8 self-contained, `.github/workflows/setup-exe.yml`. The released exe downloads the project's source archive into `%LOCALAPPDATA%\FalenaReborn` (README "GitHub Actions and the released setup exe"; needs the repository public); test with `FALENA_SETUP_SHOT`/`FALENA_SETUP_AUTO`, README "Setup window").
- Players: `setup.ps1 -Iso ...` (resumable full build from the disc; reads the committed `address-lists/`: after re-exporting ranges from Ghidra, copy `private/config/instruction-ranges.csv` and `private/overlays/ranges/*.csv` there, `tests/test_address_lists.py` checks) and `Play.bat` (README "Setup for players").
- The game executable is `FalenaReborn.exe` (was `Suikoden5.exe`; window title "Falena Reborn"); internal names stay `SUIKODEN_*` / `Suikoden5-PC` (README "Rename: Falena Reborn"). Remote: `origin` = github.com/dreadloke/falena-reborn (public); push only when asked.
- Day to day, `tools/rebuild-windows.ps1` rebuilds the configured build directory
  incrementally; `tools/build-windows.ps1 -Stage Tools|Runtime` configures from
  scratch (recompiler tools / game).
- No game data, ISO, BIOS, generated C++, or binaries may leave the machine or
  be committed. `private/` and `external/` are ignored. `resources/` holds a
  user-supplied PCSX2 widescreen/HD-texture archive (derived game assets): keep
  it local, never commit or upload it.
- Report results faithfully: a capture or a running process is not proof of
  correct behavior. Archive evidence and cite it in README.

## Build, translate, test

```sh
tools/probe.sh ...                       # incremental rebuild + run (see below)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w tools/rebuild-windows.ps1)"
.venv/bin/python tools/project.py recompile --ghidra-csv private/config/instruction-ranges.csv --update
.venv/bin/python -m unittest discover -s tests          # 16 Python tests
cmake --build build/iop-cd-buffer && ctest --test-dir build/iop-cd-buffer   # 7 IOP tests
```

Run `powershell.exe` from a Windows directory (e.g. `cd /mnt/c/Users/<you>/AppData/Local/Temp`),
not from the UNC WSL path. The EE kernel regression test is
`ps2xRuntime\suikoden_priority_test.exe` in the build directory.

Recovering untranslated indirect targets: `RecoverIndirectTargets.java` (Ghidra
headless, see README), re-export with `ExportInstructionRanges.java`, then
`recompile --update`. `tools/scan_code_pointers.py` lists static candidates.

## Probing (one command per round)

```sh
tools/probe.sh -n <name> --skip-intro -s "key:X:300,wait:8,key:ENTER:300,wait:4,key:X:300,wait:2,key:X:300,wait:2,key:X:300,wait:8,cap:after" --ee
```

- `-B` skips the rebuild; `--skip-intro` presses Start during the movie (title
  at ~37 s). Steps: `wait:S`, `cap:NAME`, `key:NAME[:MS]` (ENTER=Start,
  X=Cross, C=Circle, V=Triangle, Z=Square, TAB=Select, arrows). Esc quits.
- Diagnostics: `--ee` (EE sampler), `--iop` (IOP threads), `--ee-watch`,
  `--iop-watch`, `--io-watch` (EE I/O regs, needs `--ee`), `--trace ADDRS`
  (call tracer, use on functions that return), `--vram SECONDS`,
  `--gs SECONDS` (GS event history), `--raw-vram` (full 4 MiB GS VRAM at
  `--vram` times), `--cd-log` (every disc sector request), `--vu1-stats`,
  `--gs-trace S,D` (all GS events, emulated seconds, to gs-trace.txt),
  `--present-dump S,D` (every frame latched for the window, raw RGBA),
  `--vu1-corpus S,N` (N VU1 calls for `suikoden_vu1_replay`),
  `--speed N`, `--game [SECS]` (in-game emulated-time steps; `cap:` dumps the
  framebuffer, `quit` exits),
  `--profile START,DURATION` (host profiler).
- Results go to the next numbered `private/attempts/<name>-<NN>/`; a summary is
  printed. Probes open a real game window on the desktop.
- For temporary instrumentation, edit `private/generated/*.cpp` or the build
  copies (`suikoden_*.cpp` in the build dir), keep a clean copy, and remove it
  afterwards (`touch tools/runtime-integration.cmake` forces build copies to
  regenerate). Verify with `strings ... | grep PROBE`.
