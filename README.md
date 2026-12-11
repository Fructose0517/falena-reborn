# Falena Reborn

**Suikoden V, rebuilt as a native Windows, Linux and macOS game from your own disc.**

<p align="center">
  <a href="https://recomplauncher.com/game/falena-reborn"><img src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" alt="Get it on RecompLauncher" height="48"></a>
</p>

Falena Reborn is a static recompilation of the PlayStation 2 game *Suikoden V* (US release
SLUS-21291 or European release SLES-54087). The game's MIPS code is translated to C++ and compiled for Windows or Linux x64 on your PC.
It runs with a Vulkan renderer, widescreen, HD textures, 60 fps and settings that the original
never had.

![Sol-Falena in 16:9 with HD textures](docs/images/sol-falena.jpg)

> [!IMPORTANT]
> **No game is included.** You need your own copy of the US or European disc as an image (.iso).
> Setup builds the game from it on your PC. Nothing made from the disc ever leaves your machine, and this
> project does not distribute any of Konami's code, data or assets.

> [!NOTE]
> **This project is AI-coded.** Almost all of its code, tools and documentation were written by an
> AI coding assistant (Anthropic's Claude, through Claude Code), directed, tested in game and
> reviewed by the maintainer. Every fix is traced and documented with the evidence that motivated
> it in the [development log](docs/DEVLOG.md). Expect rough edges, and please report what you find.

## Status

Early, but playable: the story runs from the opening through the first towns, with walking,
dialogue, cutscenes, movies, battles, sound and memory card saves. The whole game has not been
played through on this port yet, so later chapters may hit untranslated code or other problems.
See [ROADMAP.md](ROADMAP.md) for what is planned.

## Features

- **Native x64 executable** built from the game's own code; no emulator core runs the game.
- **Vulkan renderer** ([paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs)): up to 4×
  internal resolution with 16× supersampling, sharpened FSR 1 upscaling to your window.
- **Widescreen 16:9** with a wider camera, menus and dialogue kept at their 4:3 proportions, and
  4:3 movies pillarboxed. The original 4:3 picture is one setting away.
- **HD textures**: PCSX2-format texture packs are used when present. Without them, the PC
  dialogs (dialogue log, quit dialog, frame rate) still use the game's own window art, read from your disc.
- **60 fps** option, with the game's walking and timing corrected for it, and experimental frame
  interpolation.
- **Japanese voices** from your own Japanese disc (Gensou Suikoden V), movies included, with the
  English text.
- **Battle speed-up**: L2 cycles ×1, ×2 and ×3 during battles. The battle itself runs faster, not the
  whole console, so it is the same on any PC, and music stays at normal speed.
- **Pauses in the background**: the game stops while another window is active, and goes on where it
  was when you come back (a PC Settings option).
- **Auto-advance text** (PC Settings): dialogue goes on by itself after the voice, or after time to
  read the line.
- **Dialogue log** of the last 1,000 lines, with speakers (press L or R3).
- **Text-to-speech** (preview): dialogue lines that have no voice clip can be read aloud with a Windows
  voice (PC Settings > Accessibility > Read dialogue aloud).
- **Colour options**: a more vivid Vibrant mode and colour-blind modes (protanopia, deuteranopia,
  tritanopia).
- **Screen shading**: the capital's maps (the palace, Sol-Falena) shade the screen with a light from
  the top and a dark gradient from the bottom. With HD textures the pack's versions are used, which
  have a hard edge; *Original* keeps the game's own, and *No dark layer* leaves the dark one out.
- **PC Settings** page inside the game's own Options screen (press R1 there).
- **In your language on the European disc**: PC Settings, the quit, return-to-title and pause
  dialogs, the dialogue log and the battle speed row follow the language you pick at the game's
  start (English, French, Italian, German, Spanish). Setup and the launcher stay in English for
  now.
- **Memory card saves** in a plain folder, and import of your saves from a PCSX2 memory card.
- **Controller and keyboard**, with button prompts matching your device.

<table>
  <tr>
    <td><img src="docs/images/palace.jpg" alt="Dialogue in the palace"></td>
    <td><img src="docs/images/battle.jpg" alt="A battle, with the speed hint at the bottom right"></td>
  </tr>
  <tr>
    <td><img src="docs/images/bridge.jpg" alt="The bridge to Sol-Falena"></td>
    <td><img src="docs/images/setup.jpg" alt="The setup window checking the disc"></td>
  </tr>
</table>

*Window captures at 1920×1080 with the default settings (16:9, 4× resolution) and a PCSX2 HD texture
pack.*

## Requirements

- Windows 10 or 11, 64-bit, or a 64-bit Linux desktop (X11 or Wayland; see [On Linux](#on-linux)).
- A graphics card with Vulkan support (the setup checks that it has what the renderer needs).
- About 16 GB of free disk space, and an internet connection during setup.
- Your Suikoden V disc image: **US (SLUS-21291) or European (SLES-54087) release**. Other regions
  are refused because the code addresses differ. On the European disc, choose NTSC (60Hz) on the
  game's TV mode screen; PAL (50Hz) is not tested yet.

| | Minimum (30 fps, the default) | Recommended (60 fps mode) |
| --- | --- | --- |
| Processor | 4 cores, fast per core: about a Ryzen 5 3600 or Core i5-10400 | Ryzen 5 7600, Core i5-13600K or faster |
| Graphics | A dedicated card, about a GeForce RTX 3060 or Radeon RX 6600 | GeForce RTX 4070 / Radeon RX 7800 XT or faster |

These are estimates: the game was measured only on one PC (Ryzen 7 9800X3D, RTX 5070 Ti) slowed
down on purpose, not yet on the PCs named above. What counts is the speed of each processor core,
not their number: more than 4 cores change nothing. Integrated graphics (in the processor) are too
slow for the default picture: setup sets *Picture quality* to Medium when it finds only those (PC
Settings > Graphics; Low if it is still slow). If your PC is near the minimum, keep 30 fps and send
us how it runs (*PC Settings > Display > Show frame rate* shows the frame rate).

Setup installs the free developer tools the build needs if they are missing: Visual Studio Build
Tools 2026 with its C++ tools and its Clang compiler (about 9 GB). Python comes as a portable copy in the game's folder
(about 22 MB), always the same version and used only by the build: a Python already on the PC is
left alone. Every PC builds the game with the same
C++ compiler, the one the game is tested with: Visual Studio's Clang (clang-cl) with the MSVC 14.51
libraries. If you already have Visual Studio 2026 (Build Tools or Community/Professional/Enterprise),
setup only adds those, the CMake tools and the Windows SDK to it, and finishes an install that was interrupted. Git comes as a portable copy in the game's
folder, used only by the build. It asks first.

## Installing

1. Download `FalenaRebornSetup.exe` from the [Releases](../../releases) page and run it.
2. Choose your disc image. Setup checks that it is the right game and release.
3. Let it check the build tools, and install the missing ones.
4. Pick a picture preset (Original 4:3, Enhanced, Smooth 60 fps; running setup again starts on
   the one you use, and keeps picture settings you changed in the game), whether to install the HD
   texture pack, and optionally the PCSX2 memory card to import saves from and your Japanese disc image
   for Japanese voices.
5. Build. The first build takes about 25 minutes on an 8-core PC; you can stop and resume it.
6. Press **Play**.

The setup downloads this project's files into `%LOCALAPPDATA%\Falena-Reborn\game` and builds the
game there. Run it again at any time to rebuild, change the disc or collect logs. Its *Report a
problem* button saves the logs (and the newest crash reports) to a zip on your Desktop and opens a
bug report on this project's page with your version and PC filled in; drag the zip into the report.

**With RecompLauncher instead:** Falena Reborn is listed on
[RecompLauncher](https://recomplauncher.com/game/falena-reborn). Add it there, pick your disc image
(and optionally your Japanese one) and set it up: the launcher runs the same setup and build, with
the HD texture pack as an option, and its settings page has the same settings as PC Settings.

**From a clone instead:** with Git installed, run
`.\setup.ps1 -Iso "path\to\Suikoden V.iso" -InstallPrerequisites` in PowerShell (it installs or
completes Visual Studio Build Tools 2026 with the MSVC 14.51 toolset and Clang), then `Play.bat`.

### On Linux

Linux has no setup window yet: the build runs from a terminal. Install the build tools and
libraries first (`./setup.sh --check-only` lists what is missing and prints the package names for
Fedora, Debian/Ubuntu and Arch), then, from a clone of this project:

```bash
./setup.sh --iso "path/to/Suikoden V (USA).iso"
```

```bash
./play.sh
```

`setup.sh` takes the same options as `setup.ps1` (`--import-card`, `--hd-pack`, `--japanese-iso`,
`--jobs`; `./setup.sh --help`) and, like it, keeps finished steps when run again. `--hd-pack` unpacks
the pack's .7z archive with the `7z` command (package `7zip`, or `p7zip-full` on Debian/Ubuntu). The first build
takes about 10 minutes on a 24-thread PC with GCC. Your settings, HD textures and voices live in
`~/.local/share/Falena-Reborn` (`$XDG_DATA_HOME/Falena-Reborn`), game logs in `logs/`. A controller
that does nothing on Linux has no gamepad mapping: put its line from
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) (or the whole
`gamecontrollerdb.txt`) in that folder as `gamecontrollerdb.txt`; Steam's controller settings also
reach the game. The Linux
build is newer and less tested than the Windows one: please report what you find.

### On macOS (Apple silicon, experimental)

The Linux build scripts also run on an arm64 Mac. The game's x86 SSE code goes through
[sse2neon](https://github.com/DLTcollab/sse2neon), the VU1 x86-64 JIT is off, so the VU1 fast engine runs
as a pre-decoded interpreter, and the GPU renderer reaches the GPU through MoltenVK. Install the tools, then
from a clone:

```bash
brew install cmake ninja pkgconf python ffmpeg molten-vk vulkan-loader
./setup.sh --iso "path/to/Suikoden V (USA).iso"
./play.sh
```

Settings, HD textures and voices live in `~/Library/Application Support/Falena-Reborn`, game logs in
`logs/`. Not available on macOS: the read-aloud preview, the JIT, and the GPU-memory picture sharing
(macOS OpenGL has no external memory, so each picture goes through host memory).
Tested on an M3 Max (macOS, MoltenVK): the game builds, boots and runs through the GPU renderer. Later chapters and performance are untested: please report what you find.

## Playing

| Keyboard | PS2 button |
| --- | --- |
| Arrow keys / W A S D | D-pad |
| X or Space | Cross (confirm) |
| C or Esc | Circle (cancel) |
| V | Triangle |
| Z | Square |
| Q / E | L1 / R1 |
| Left Shift / Right Shift | L2 / R2 |
| Enter | Start |
| Tab | Select |

A connected controller (Xbox or PlayStation layout) works alongside the keyboard. F11 toggles
full screen. The Pause key pauses the game and its sound, and resumes it. *Show frame rate* (PC Settings > Display) shows the frame rate at the top right: the
number of pictures reaching the screen each second, in-between pictures included when frame
interpolation is on. Closing the window
(its X button, Alt+F4 or Esc) asks before quitting; on a controller, *Quit game* at the bottom of
*PC Settings* (below) asks the same. *Return to title*, just above it, goes back to the title
screen to load another save (it asks first, like *Quit game*). Save at the game's save points as
on the PS2: progress since your last save is lost when you quit or return to the title.

**Dialogue log:** press **L** (or click the right stick, R3) to read the last 1,000 lines of
dialogue again; the game pauses meanwhile. Scroll with the arrow keys, Page Up/Down or the mouse
wheel (D-pad, stick or L1/R1 on a controller); L, Esc or Circle closes it.

**Text-to-speech (preview):** with *Read dialogue aloud* on (PC Settings > Accessibility), dialogue the game does not voice
is read with a Windows voice in the game's language (on the European disc, the language you pick at
the start; English on the US disc), the speaker's name first when it changes. *Unvoiced scenes*
reads only scenes without any voice acting; *Every unvoiced line* also reads the silent lines
between voiced ones in cutscenes. Voiced lines are left to the game's voices, and so are lines shown
over a movie (the boat scene: its voices are in the movie's soundtrack); the next line, or a movie
starting, stops the one being read. Without a voice for the game's language the English one reads
and a message says so once; add one in Windows: Settings > Time & language > Speech > Add voices.

**Settings:** open the game's Options screen and press **R1** for *PC Settings*. It has five tabs;
L1 and R1 go from one to the next, and past the first or the last back to the game's Options
screen (Triangle goes back too):
- **Gameplay:** battle speed, button prompts, pause in background (on by default: the game and its
  sound stop while another window is active).
- **Display:** window mode and size, aspect ratio, upscaling, variable refresh, frame-rate counter.
- **Graphics:** a graphics preset (Original, Enhanced or Smooth, the setup window's presets: it sets
  aspect ratio, rendering resolution, HD textures and frame rate together, and shows Custom when you
  change one of them yourself), rendering resolution, picture quality, HD textures, screen shading (the capital's light and dark gradients: HD, Original or No dark
  layer), frame rate, frame interpolation, colours (Original or a more vivid Vibrant).
- **Sound:** the voice language.
- **Accessibility:** colour-blind modes (protanopia, deuteranopia, tritanopia), auto-advance text
  (Off, Normal or Fast: a dialogue box goes on by itself after its voice clip, or after time to read
  it), reading unvoiced dialogue aloud and the speech speed.

The music volume, effects volume and voice volume stay on the game's own Options screen (its BGM,
SFX and Voice bars); the launcher shows them too, and they replace the level a memory card
brings. Everything is saved in `%LOCALAPPDATA%\Falena-Reborn\settings.ini`.

**Frame interpolation (experimental):** on screens faster than 60 Hz it draws extra pictures
between the game's frames, made from the game's own drawing. It is off by default. It can show
glitches the PS2 never had, such as faint lines on some scenery. Water moves at the game's own
rate while the rest is interpolated: its extra pictures there cracked into black lines. In heavy scenes
(the palace hall) the extra pictures drop to a lower quality so they keep coming. Its extra pictures are drawn at the same picture quality as the game's frames, so thin grass
no longer blinks at High; on a 240 Hz screen that costs some extra pictures in light scenes. Turn
it off in *PC Settings* if something looks wrong, and tell us where.

**Variable refresh (G-SYNC / FreeSync):** with a screen that supports it, turn on *Variable
refresh* in *PC Settings* (Display) and restart the game: the window then shows each game picture
as soon as it is ready, without waiting for the screen's next fixed refresh, and the screen
refreshes with the game (59.94 times a second), so motion is even on 144 or 244 Hz screens too and
a little delay is gone. In full screen (F11) it works as it is. In a window, an NVIDIA card needs
two settings: G-SYNC "enabled for full screen and windowed mode", and, in the NVIDIA App's program
settings for `FalenaReborn.exe`, *Vulkan/OpenGL present method* set to *Prefer layered on DXGI
Swapchain* (without it the window stays at a fixed refresh: NVIDIA's G-SYNC indicator then shows
"NORMAL"). On a screen without variable refresh the picture tears: leave it off. Frame
interpolation is not used while it is on. Windows only for now.

**HD textures:** the setup window installs Panda_Venom's PCSX2 HD texture pack for SLUS-21291,
either from its author's own download link or from the archive (.7z or .zip) if you already have
it. This project does not host the pack. You can also unpack any PCSX2 pack for SLUS-21291 into
`%LOCALAPPDATA%\Falena-Reborn\textures\SLUS-21291\replacements` yourself. The pack serves the
European disc too: in English it covers the same textures; in French, German, Italian and Spanish,
art with words drawn on it (the title menu, some menu headings, map names, minigame labels) keeps
its original resolution, and everything else, the font included, is HD.

**Japanese voices:** with an image of your own Japanese disc (Gensou Suikoden V, SLPM-66286),
setup builds a Japanese voice archive in `%LOCALAPPDATA%\Falena-Reborn\voices\ja` (on its Options
page, or later from the *Japanese voices* card next to Play, without rebuilding). Only its voices
are used, in dialogue and in movies (about 1.4 GB); the text stays as before. *PC Settings > Voices*
switches the language at the next start. Works with the US and the European disc alike (one build
serves both).

**Saves:** the memory card is a folder, `private\game\mc0` in the game folder (the setup window's
*Saves* card opens it). Back it up like any save folder.

## How it works

The game's boot executable and its 17 code overlays are analysed with Ghidra, and their function
ranges are committed in [`address-lists/`](address-lists/) (addresses only). On your PC,
[PS2Recomp](https://github.com/ran-j/PS2Recomp) translates the code from your disc into C++ using
those lists. The result is compiled together with a runtime that provides what the PS2 hardware did:
the Graphics Synthesizer (drawn by paraLLEl-GS on Vulkan), VU1 vector units, the I/O processor
with its sound and disc drivers, DMA, timers and the memory card. Most of the work in this
project went into making that runtime behave exactly like the console; the
[development log](docs/DEVLOG.md) records each problem and how it was found.

## Contributing

Bug reports and fixes are welcome. Read [CONTRIBUTING.md](CONTRIBUTING.md) first: it explains the
layout, the build and the rules (most importantly, never commit anything from the game).
[docs/](docs/README.md) lists the rest of the documentation.

## Credits

- [PS2Recomp](https://github.com/ran-j/PS2Recomp), the recompiler and runtime this port is built on.
- [transformers-armada-recomp](https://github.com/kayliox/transformers-armada-recomp), whose VU1
  JIT, SPU2 sound model and fixes were adopted here.
- [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs), the Vulkan GS renderer.
- [PCSX2](https://pcsx2.net), the reference everything was compared against.
- Panda_Venom for the [Suikoden V HD Remaster widescreen texture pack](https://gbatemp.net/threads/suikoden-v-usa-hd-remaster-widescreen-texture-pack.609820/)
  (PCSX2), which setup can install from their download link.
- [Kenney](https://kenney.nl/assets/input-prompts) for the button prompt icons.
- All other components are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Licence

Falena Reborn's own code is free software under the GNU General Public License, version 3 or (at
your option) any later version ([LICENSE](LICENSE)). It builds on PS2Recomp (GPL-3.0) and the other
components listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

*Suikoden* is a trademark of Konami Digital Entertainment. This project is not affiliated with or
endorsed by Konami. Use only game copies you own, and follow the law where you live.
