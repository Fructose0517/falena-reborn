# Third-party notices

This project's own code is licensed GPL-3.0-or-later (`LICENSE`).

Falena Reborn (Suikoden5-PC) is built on the player's PC from source: nothing below is shipped as
a binary by this project, and no game code or data is part of it. This file lists the third-party
components the build uses, where they come from and their licences (checked 2026-11-26; DEVLOG
"Licence audit").

## In the game executable (`FalenaReborn.exe`)

| Component | Version | Licence | How it is used |
| --- | --- | --- | --- |
| [PS2Recomp](https://github.com/ran-j/PS2Recomp) (ps2xRuntime, ps2xIOP) | `ps2recomp-revision.txt` | GPL-3.0 | Fetched by `tools/project.py bootstrap`; patched by `patches/ps2recomp/` and the build-copy patches in `tools/cmake/*.cmake` |
| [transformers-armada-recomp](https://github.com/kayliox/transformers-armada-recomp): VU1 fast engine and JIT, SPU2 model | commit `f3957b9` | GPL-3.0 | Vendored in `third_party/transformers-armada-recomp/` (see its DEVLOG); other fixes adapted from it into `tools/project.py` and `tools/cmake/*.cmake` |
| [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) | `cc6184a` | LGPL-3.0-or-later | GPU renderer; fetched by bootstrap, statically linked. `tools/pgs-shaders/sample_circuit_4x.frag` (and its compiled `.spv.inc`) is derived from its scanout shader, same licence |
| [Granite](https://github.com/Themaister/Granite) (math, util, vulkan) | paraLLEl-GS submodule | MIT | Vulkan backend of paraLLEl-GS |
| [volk](https://github.com/zeux/volk) | Granite submodule | MIT | Vulkan loader |
| [raylib](https://github.com/raysan5/raylib) | 5.5 | zlib | Window, input, audio output (includes GLFW, zlib; miniaudio, public domain / MIT-0; stb, public domain / MIT) |
| [Dear ImGui](https://github.com/ocornut/imgui) | v1.92.7-docking | MIT | Debug overlay (PS2Recomp's "Runtime Debugger"), development builds only |
| [rlImGui](https://github.com/raylib-extras/rlImGui) | Raylib_5_5 | zlib | ImGui on raylib, development builds only |
| [FFmpeg](https://ffmpeg.org) | n7.1, [ffmpeg-msvc-prebuilt](https://github.com/System233/ffmpeg-msvc-prebuilt) `n7.1-241205`, LGPL build | LGPL-2.1-or-later | Movie decoding; shared DLLs downloaded at configure time and linked dynamically |
| [xbyak](https://github.com/herumi/xbyak) | v7.42 | BSD-3-Clause | Header-only x86-64 code generator of the VU1 JIT |
| [xxHash](https://github.com/Cyan4973/xxHash) | v0.8.2 | BSD-2-Clause | Texture hashes (HD texture lookup); fetched by bootstrap, checksum-checked |
| AMD FidelityFX Super Resolution 1 (`ffx_fsr1.h`) | 1.0 | MIT, Copyright (c) 2021 Advanced Micro Devices, Inc. | Ported to GLSL in `runtime/suikoden5_upscale.cpp` |
| [Kenney Input Prompts](https://kenney.nl/assets/input-prompts) | 1.5A | CC0-1.0 | Button icons, `assets/prompts/` (licence file included) |

## Build tools only (built on the player's PC, never shipped)

| Component | Licence |
| --- | --- |
| PS2Recomp's ps2_recomp and ps2_analyzer | GPL-3.0 |
| [CPython](https://www.python.org) from [python-build-standalone](https://github.com/astral-sh/python-build-standalone) (downloaded by `setup.ps1` into `.tools\python`; version in `tools/toolchain.ps1`) | PSF-2.0 (CPython); the bundled libraries' licences are in its `LICENSE.txt` |
| [ELFIO](https://github.com/serge1/ELFIO) | MIT |
| [{fmt}](https://github.com/fmtlib/fmt) | MIT |
| [libdwarf](https://github.com/davea42/libdwarf-code) | LGPL-2.1 |
| [rabbitizer](https://github.com/Decompollaborate/rabbitizer) | MIT |
| [toml11](https://github.com/ToruNiina/toml11) | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | MIT |
| [pycdlib](https://github.com/clalancette/pycdlib) (Python, installed by pip) | LGPL-2 (package metadata: "LGPLv2") |
| [py7zr](https://github.com/miurahr/py7zr) (Python, installed by pip; unpacks the HD texture pack) | LGPL-2.1-or-later |

## Setup window (`launcher/FalenaSetup/`)

Uses the .NET runtime and WPF (MIT), installed on the PC; it bundles no third-party code.

## Cross-platform setup window (`launcher/FalenaSetup.Avalonia/`)

Built with these NuGet packages, bundled into its published program:

- [Avalonia](https://github.com/AvaloniaUI/Avalonia) 12 (Avalonia, Avalonia.Desktop,
  Avalonia.Themes.Fluent and their platform packages): MIT License.
- [Inter](https://github.com/rsms/inter) font (Avalonia.Fonts.Inter): SIL Open Font License 1.1.
- [SkiaSharp](https://github.com/mono/SkiaSharp) and [HarfBuzzSharp](https://github.com/mono/SkiaSharp)
  with their native Skia and HarfBuzz libraries: MIT License (Skia: BSD 3-Clause; HarfBuzz: Old MIT).
- [Tmds.DBus.Protocol](https://github.com/tmds/Tmds.DBus) (Linux desktop integration): MIT License.
- The .NET runtime (MIT), when published self-contained.

## Not part of this project

- Suikoden V and its code and data belong to Konami. The player supplies their own disc; the
  recompiled code and everything extracted from the disc stay on their PC.
- `address-lists/` holds function addresses recovered from the game (no code or data from it).
- The HD texture pack is Panda_Venom's work and is not distributed by this project.
- Fonts: the title subtitle is drawn with the player's own Windows fonts (Candara, or Calibri,
  Segoe UI, Arial); none are shipped.
