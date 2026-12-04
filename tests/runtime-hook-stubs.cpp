// No-op definitions of the game-side hooks that the patched ps2_runtime calls
// (tools/cmake/runtime-integration.cmake and the other build-copy patches). The game
// executable gets the real ones from runtime/suikoden5_*.cpp, which need the
// generated code, paraLLEl-GS and the window; the test and tool executables
// (suikoden_priority_test, suikoden_vu1_replay, suikoden_gs_replay,
// suikoden_gs_rasterization_test) link this file instead. Each stub returns the
// value that means "feature off": speed 1, IOP divisor 1.0 (Q16), no overlay
// code, no GPU renderer, no frame generation.
//
// A new hook in ps2_runtime needs a stub here too, or these targets stop
// linking (they failed for this reason until 2026-11-26).
#include "ps2_runtime.h"

#include "raylib.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class EeScheduler;

// Window, menu and toast (runtime/suikoden5_turbo.cpp, suikoden5_menu.cpp).
std::mutex g_suikodenToastMutex;
std::string g_suikodenToast;
std::atomic<int64_t> g_suikodenToastUntilMs{0};
int g_suikodenWidescreen = 0;

bool &suikodenShowFps()
{
    static bool show = false;
    return show;
}
bool suikodenFastForwarding() { return false; }
bool suikodenSkipActive() { return false; }
float suikodenSkipHoldProgress() { return -1.0f; }
int64_t suikodenCurrentSpeed() { return 1; }
const char *suikodenBattleSpeedLabel() { return nullptr; }
void suikodenBattleHintDraw(float, float, float, float) {}
void suikodenMenuFrame(int, int) {}
void suikodenResumeFrame(int, int) {}
bool suikodenQuitFrame(bool closeEvent) { return closeEvent; }
bool suikodenUiToast(int, int, const std::string &) { return false; }
bool suikodenUiCounter(int, int, const char *) { return false; }
void suikodenTextureOpaque(unsigned int) {}
void suikodenTurboPoll() {}

// Save states and diagnostics (suikoden5_savestate.cpp, suikoden5_diagnostics.cpp).
void suikodenSaveStateHook(EeScheduler &) {}
void suikoden5HotkeySaveState() {}
void suikoden5HotkeyLoadState() {}
void suikoden5FrameCapture(uint64_t, uint64_t) {}
bool suikoden5ReplayVsyncLimit(uint64_t, uint64_t, uint64_t &) { return false; }

// Overlays (suikoden5_overlays.cpp): no overlay tables.
PS2Runtime::RecompiledFunction suikodenOverlayFunction(const uint8_t *, uint32_t) { return nullptr; }

// GPU renderer (suikoden5_pgs.cpp): off, so the CPU rasteriser draws.
bool suikodenPgsGpuOnly() { return false; }
bool suikodenPgsPresenting() { return false; }
void suikodenPgsFlushBatch() {}
void suikodenPgsVblank(void *, const uint64_t *, const uint8_t *, uint64_t, double, bool) {}
void suikodenPgsCopyVram(uint8_t *, uint64_t) {}
void suikodenPgsGif(const uint8_t *, uint32_t) {}
void suikodenPgsImage(uint64_t, uint64_t, uint64_t, uint64_t, const uint8_t *, uint32_t) {}
void suikodenPgsRegister(uint8_t, uint64_t) {}
bool suikodenPgsTakeFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &, uint64_t &) { return false; }
bool suikodenPgsAcquireFrame(const uint8_t *&, const uint8_t *&, uint64_t &, uint32_t &, uint32_t &, uint64_t &) { return false; }
void suikodenPgsReleaseFrame() {}
uint64_t suikodenPgsTakenFlip() { return 0u; }
int suikodenPgsMidSpan() { return 0; }
uint64_t suikodenPgsTakenTick() { return 0u; }
void suikodenPgsSetMidTarget(uint32_t, uint32_t) {}
bool suikodenHdReplacedTex(uint64_t) { return false; }
void suikodenGsDispfbWrite(uint64_t) {}

// Presentation: upscaling and frame generation (suikoden5_upscale.cpp, suikoden5_framegen.cpp).
bool suikodenUpscaleDraw(Texture, Rectangle, Rectangle) { return false; }
#ifndef SUIKODEN_STUBS_WITH_PROFILER // tests/gs-replay.cpp compiles runtime/suikoden5_profiler.cpp, which has these
void suikodenShowWindowNoActivate(void *) {}
void suikodenWindowFrameCap() {}
#endif
void suikodenDebugRoomAtLoopTop(uint8_t *) {}
bool suikodenUpscaleDrawFrame(Texture, Rectangle, Rectangle, uint64_t) { return false; }
void suikodenWindowGpuBegin() {}
void suikodenWindowGpuEnd() {}
void suikodenWindowGpuNoteTake(bool) {}
bool suikodenFramegenDraw(Texture, Rectangle, Rectangle) { return false; }
// Picture in shared GPU memory (suikoden5_pgs_share.cpp): off, the window uploads the picture.
void suikodenPgsShareSettle() {}
int suikodenPgsShareUpload(unsigned int, uint32_t, uint32_t, const uint8_t *) { return 0; }
void suikodenColourDraw(Texture tex, Rectangle src, Rectangle dst) { DrawTexturePro(tex, src, dst, Vector2{0.0f, 0.0f}, 0.0f, WHITE); }
void suikodenFramegenBeforeUpdate(Texture, uint64_t) {}
void suikodenFramegenAfterUpdate(Texture, uint64_t) {}
void suikodenFramegenTest(Texture, uint64_t) {}
float suikodenFramegenShownRate() { return 0.0f; }

// Movies (suikoden5_movie_hd.cpp, suikoden5_interp.cpp).
void suikodenMovieHdCdRead(uint32_t, uint32_t) {}
uint32_t suikodenMovieSwapLbn(uint32_t lbn) { return lbn; }
void suikodenMovieHdDecoded(const void *, const uint8_t *, int, int) {}
void suikodenMovieHdReset(const void *) {}
void suikodenMpegPictureServed() {}

// Controller mappings (suikoden5_gamepad.cpp; called after InitWindow on Linux).
void suikodenLoadGamepadMappings() {}
