# How the top PS2 PC ports reach 60 fps, and how they build (survey, 2026-12-05)

## Which ten

recomplauncher.com/all has no ratings. The site loads its list from `https://recomplauncher.com/pc-catalog.json`
(2,391 entries; each has `origin`, `stars`, `downloads`, `players`, `systems`). Below are the 146 entries with
`origin: ps2`, sorted by GitHub stars. The OpenGOAL launcher is left out because it is a duplicate of the Jak project.
God of War is added as an 11th entry because it is the only highly ranked project built on **PS2Recomp, as ours is**.
Falena Reborn ranks 126th of 146 (5 stars, 635 downloads, 21 players).

| # | Project (repo) | Game | Kind | Stars / downloads / players |
|---|---|---|---|---|
| 1 | open-goal/jak-project | Jak 1-3 | decompiled to GOAL, recompiled for x86-64 | 3681 / 581k / 121 |
| 2 | gothamor/gta-vcs-recomp | GTA Vice City Stories | **static recomp** (own fork of PS2Recomp) | 826 / 38k / 659 |
| 3 | z3xox/Tenkaichi3Decomp | DBZ Budokai Tenkaichi 3 | decompilation | 812 / 255k / 1615 |
| 4 | moesuito/gt4-staticrecomp | Gran Turismo 4 | **static recomp** (ps2-web-recomp donor) | 694 / 55k / 686 |
| 5 | nathanialf/ico-pc | ICO | decompilation | 608 / 71k / 415 |
| 6 | matt-pulsipher/GT3-revisited | Gran Turismo 3 | clean rewrite (exact simulation) | 430 / 74k / 459 |
| 7 | theclub654/ProjectCane | Sly Cooper 1 | decompilation / rewrite | 413 / 6k / 158 |
| 8 | crowded-street/3sx | Street Fighter III 3rd Strike | matching decompilation | 384 / 3k / 48 |
| 9 | AsobiCodes/rac-rs | Ratchet & Clank | **static recomp** to Rust | 307 / 20k / 443 |
| 10 | Silentwarior112/GT3-PC-ENHANCED | Gran Turismo 3 | decompilation | 302 / 10k / 39 |
| + | Vnnc1/gow-native-pc | God of War | **static recomp, PS2Recomp + 75 patches** | 298 / 27k / 951 |

Only four of these are recompilations like ours: GTA VCS, GT4, rac-rs and God of War. The decompilations own their C
source, so they can change the game loop directly. That route is not open to us. Their presentation and pacing
ideas still apply.

## How each one reaches 60 fps or more

| Project | Game logic rate | How they get 60+ | Pacing / presentation | Main CPU-side speed work |
|---|---|---|---|---|
| Jak (OpenGOAL) | Native 60 Hz. The engine already scales by `time-ratio` | A "custom" video mode sets `seconds-per-frame = 1/target_fps` and `time-factor = 300/target_fps`. The engine's own time scaling then runs at 60/100/150 fps | `FrameLimiter`: `timeBeginPeriod(1)`, `Sleep(remaining-1 ms)`, then spin for the last ms. Optional "accurate lag" rounds the frame to whole 60 Hz frames | Not applicable: native compiled GOAL |
| GTA VCS | 30 (original) or real-time dt | "Frame-rate independent timing": everything the game counts per frame (vehicle physics, timers, meters) is moved to real time. One branch the PS2 never took was patched so the time step can go below 1/100 s. Up to 240 fps | The main thread paces the game thread (`ps2HostTick`). A queue of 1 shows every rendered frame. A **frame lead** wakes the game before the next refresh by the 95th-percentile build time + 1.5 ms. Input-to-GPU latency fell from 44.5 to 34 ms | Memory access in one compare; ctx->pc stored only where it is read; `R5900Context* __restrict`; clang `preserve_none` on guest functions; EE cycle charge /4; the GS CSR read skips the render-worker fence; VU0 helpers working on ctx in place; render worker split over 2 threads; PGO + ThinLTO. Result: 100 to 220 fps (docs/PERFORMANCE.md) |
| Tenkaichi 3 | 30 Hz (fights) | "Smooth motion": the renderer draws in-between pictures for 60/120/240, adding 17-29 ms of delay. None at camera cuts | **Frame skip**: when the game is more than one vblank behind, the next tick's drawing (VU1 + GS) is left out, up to 4 in a row, so game speed is kept. **Interp cost cap**: in-between pictures are allowed only while they fit in 70% of the tick | Native C. VU1 runs as the game's own programs in an interpreter, then natively |
| GT4 | 60 Hz | All EE, VU0 and VU1 code compiled ahead of time, with no interpreter on the normal path. VU1 on a worker thread (MTVU) | One wall-clock VBlank grid (QPC + high-resolution waitable timer + 0.5 ms spin). The audio queue no longer clocks the game; it is resampled ±0.5% instead. A histogram of VBlank intervals is shown in the F8 overlay | VU1 AOT (VU1 was 62% of the frame), VU1 flags computed only where read, async GS submission, GSdx in its own process |
| ICO | 30 Hz | In-between steps (Original / Uncapped / 60 / 120 / 144 / 240) | Measures the **real** refresh rate instead of the number Windows reports, and treats 143/239 Hz as 144/240. D3D12 waits on the swap chain before drawing (lowest latency). Each step is judged by its own usual time | Decompiled native code |
| GT3 Revisited | 60 Hz exact simulation | Classic fixed-tick accumulator (`src/race/interp.h`) with state interpolated for high refresh rates. `limit_60fps` draws every Nth refresh | SDL_GPU (Vulkan/Metal), GLES fallback | Full rewrite |
| Sly (ProjectCane) | Variable: the engine already uses `g_clock.dt` | The original engine is dt-based, so a native renderer is enough | OpenGL | Rewrite |
| 3SX | 59.6 Hz (arcade) | Fixed rate; the aim is rollback, not high fps | Vsync off; `SDL_DelayNS` to a deadline that is reset after a frame more than one period late | Native C |
| rac-rs | 60 Hz (US) | "Frame smoothing" (on by default) draws in-between pictures above 60 Hz. FPS limit defaults to the display rate | Frame pacing fixed for 120-240 Hz (issues #28, #57). HUD uploaded by a helper thread | Game logic: "30-50% less CPU" by rewriting hot functions in Rust (checked frame by frame against the original). **A PGO profile per disc region in the repo** |
| GT3-PC-ENHANCED | 60 Hz | "True high frame rate", some multi-threading | Vsync with 1-3 buffered frames, or a frame-time limiter | Decompiled native code |
| God of War | 60 Hz | Kept at 60 Hz. Its README says a steady 60 fps is not reached yet (about 55 average; VU1 is the limit) | Original 60 Hz pacing | **75 patches on PS2Recomp**: register-locals codegen (EE thread **-22%**), direct JAL/JALR calls (9.5 to 6.3 ns per call), memory fast path, ThinLTO, Early FINISH (**+20% in combat**), lock-free GS stage ring (150k fewer wake-ups/s), VU1 x64 JIT, **pre-trained PGO profile shipped with the setup** |

### Patterns

1. **Each port first finds what limits it, then removes it.** The limit is either the game thread (EE codegen) or
   VU1. Their docs show the same steps we use: profile, change one thing, A/B with alternating runs.
2. **Code-generation changes in the recompiler give the largest CPU gains.** Two forks implement them separately:
   GTA VCS, and God of War (adapted from KillzoneRecomp). Both measured 20-50% on the game thread.
3. **High refresh rates come from in-between pictures, not from a faster game.** Tenkaichi 3, ICO, rac-rs and GT3
   all keep the original logic rate and interpolate, as our frame interpolation does. Only GTA VCS (whose game
   has a real-time `CTimer`) and Jak (whose engine has `time-ratio`) truly decouple game time.
4. **Pacing is owned by one clock**: a sleep followed by a ~0.5-1 ms spin on QPC, never one clock per thread.
   Speed is kept by dropping pictures, never by slowing the game.

## How they build for other systems

| Project | Ships | Windows | Linux | macOS / other |
|---|---|---|---|---|
| Jak | Prebuilt binaries (its code is not copyrighted) | CI: MSVC and clang-cl | CI: gcc and clang | CI: x86 and arm64 |
| **GTA VCS** | **Launcher only; the game is built on the player's PC from the ISO** (as ours is) | **llvm-mingw downloaded on the first build (~190 MB), no Visual Studio.** CMake/Ninja found or downloaded. clang-cl optional (same speed after libc++ fixes) | **AppImage launcher** (glibc 2.35+). Distro clang ≥19, added from apt.llvm.org on older Ubuntu/Debian. Vulkan | **dmg launcher** (Apple Silicon); Apple Command Line Tools; Metal. Own RHI: D3D11 / Vulkan / Metal over SDL3 |
| Tenkaichi 3 | Prebuilt (data tables have no values; read from the disc at start) | Docker cross-build from the repo alone | Docker; Vulkan + GL 3.3 fallback | macOS arm64 built from source (Homebrew llvm, SPIRV-Cross to Metal) |
| GT4 | Prebuilt translated exe + launcher (legally a grey area; we decided against this) | clang-cl, Windows only | Plan only | - |
| ICO | Prebuilt | CI windows-2022 (D3D11/D3D12/Vulkan/GL) | CI x64 and **aarch64 AppImage** | macOS, iOS, Android |
| GT3 Revisited | Prebuilt | CI matrix: one CMake tree, SDL 3 fetched by CMake | same | macOS, iOS (Xcode), Android APK, Quest |
| ProjectCane | Prebuilt | MSVC .sln / CMakePresets | **AppImage built in Docker on Ubuntu 22.04 (glibc 2.35, SteamOS-compatible) with linuxdeploy** | - |
| 3SX | Prebuilt | CI clang + `build-deps.sh` | CI | macOS, even PSP |
| **rac-rs** | **Built on the player's PC from the disc** | Setup.cmd | **`setup.sh` downloads a private, pinned Rust + Python + zig (as C linker) into `./toolchain` (~250 MB download), no sudo, no -dev packages; works on SteamOS.** `--system-toolchain` for the old way | - |
| **God of War** | **Built on the player's PC (PS2Recomp)** | **Git, Python, CMake, Ninja and llvm-mingw downloaded into `data/_tools`; "Visual Studio is not required"** | `build.sh` + CI `linux.yml` | - |

## What we could do (ordered by expected gain for our limits)

Our limits now (ROADMAP): the 60 fps mode is bound by the game thread (palace audience 47-53 fps; "no single item
over ~8%"), and 60 fps mode needs about 85% of a 9800X3D. The items that act on the game thread come first.

| # | Idea | Source | Why it fits us | Effort / risk |
|---|---|---|---|---|
| 1 | **Register-locals codegen**: guest GPRs in C++ locals, flushed to ctx only around calls and checkpoints | GoW patch 08 (from KillzoneRecomp 0017) | Same PS2Recomp. Measured -22% EE thread. Our "dead PC stores" attempt measured nothing alone; locals is the bigger version of it | Medium-high. A recompiler patch; functions it cannot handle stay classic. A/B with the flip clock |
| 2 | **Direct JAL/JALR** (`callGuestFunction`) instead of the full `dispatchGuestBranch` | GoW patches 28-29 | Every guest call pays the dispatch | Low-medium; a small patch to carry |
| 3 | **`ctx` as `__restrict`** (and, if we move to clang, **`preserve_none`** on guest functions) | GTA VCS sections 3 and 8 | Busiest function 72.8k to 25.7k asm lines; -3-7% more with preserve_none. MSVC supports `__restrict` | Low for restrict; preserve_none needs clang |
| 4 | **Early FINISH**: raise FINISH when the VIF1 packet is submitted, so the EE prepares the next frame while VU1/GS draw | GoW patch 40 (+20% in combat) | We run VU1 JIT + paraLLEl-GS on threads. Check whether the EE waits for the drain at each frame end (GTA VCS saw the same, via its CSR FIELD read) | Medium; the game's FINISH handler must be checked as GoW did |
| 5 | **clang (llvm-mingw or clang-cl) + ThinLTO + a shipped PGO profile** | GTA VCS, GoW, rac-rs | Our whole-program `/GL` did not finish in 90 min. ThinLTO runs in parallel. A pinned compiler means a profile trained by us can ship with the setup (GoW, rac-rs: one per disc region). Our MSVC PGO gave ~+1 flip/s | Medium: a second toolchain to test; the fp-contract/rounding flags must match (`-ffp-contract=off`) |
| 6 | **Frame skip when behind** (keep game speed, leave out drawing) | Tenkaichi 3 | Helps weak GPUs (the Radeon iGPU tier at 14 flips/s), not the CPU limit | Medium; only skip GS/VU1 output that nothing reads back |
| 7 | **Interpolation budget**: only as many in-between pictures as fit in ~70% of the frame | Tenkaichi 3, ICO | Our interpolation thread hits 99-100% in heavy scenes (ROADMAP) | Low |
| 8 | **Measure the real refresh rate**, and treat 143/239/243 as 144/240/244 | ICO | We read `GetMonitorRefreshRate` (an integer from GLFW). Your 244 Hz screen is the case to check | Low |
| 9 | **One pacing clock + frame lead** for lower input delay; `ps2x::hostNow` / rounded-up waits if we use libc++ on Windows | GTA VCS sections 19 and 29 | Only after a latency measurement shows a gap | Medium |
| 10 | **IOP sound mix in blocks / skip silent voices** (byte-identical output) | GoW research finding 2 (~14% EE thread for them) | Our IOP + SPU2 is ~7-8.5% of the game thread | Medium |
| 11 | `mfc0 Count` reads the EE clock | GoW finding 1 | Check whether Suikoden V reads Count (spreads loading work as on the PS2) | Low |
| 12 | `register_functions.cpp` at -O1, on its own | GoW patch 41 (331 s to 9.8 s) | Build time for players | Low; check our equivalent first |

### Builds for other systems

- **Windows without Visual Studio:** download a pinned llvm-mingw (~190 MB) on the first build, as GTA VCS and God
  of War do. This removes the 6 GB Build Tools step from setup. It needs a speed A/B (GTA VCS found libc++'s
  timed waits and `steady_clock` slow on Windows and fixed them in `ps2_host_std.h`).
- **Linux, SteamOS and RecompLauncher's Flatpak (our issue #15):** rac-rs solves this: a pinned portable toolchain
  downloaded into the game folder, no sudo. For C++, that means a portable clang (for example an llvm-mingw-style
  Linux release or zig cc) plus CMake/Ninja and the python-build-standalone we already use on Windows.
- **AppImage for the launcher (PR #9 comment):** build it in Docker on Ubuntu 22.04 (glibc 2.35, SteamOS-compatible)
  with linuxdeploy, as ProjectCane does. GTA VCS ships an AppImage of the same kind.
- **macOS:** GTA VCS shows that a recomp can be built from the ISO on an M1 (Apple Command Line Tools, Metal).
  paraLLEl-GS would need MoltenVK there. This is low priority.

## Sources

Shallow clones in the session scratchpad, read on 2026-12-05. Main documents: gta-vcs-recomp `docs/PERFORMANCE.md`,
`docs/LINUX.md`, `docs/MACOS.md`; gt4-staticrecomp `docs/HIGH-FPS-STUDY.md`, `docs/OPTIMIZATION-PLAN.md`,
`docs/MTVU-PLAN.md`; gow-native-pc `engine/patches/*.patch`, `docs/research/ps2-ports-review-2026-10-25.md`;
Tenkaichi3Decomp `docs/port/README.md` ("Frame skipping", "Smooth motion"); ico-pc `docs/OPTIONS.md`;
GT3-revisited `.github/workflows/build.yml`; ProjectCane `packaging/linux/`; 3sx `src/platform/app/sdl/sdl_app.c`;
rac-rs `setup.sh`, `CHANGELOG.md`, `pgo/`; jak-project `common/util/FrameLimiter.cpp`,
`goal_src/jak1/engine/gfx/hw/display.gc`.
