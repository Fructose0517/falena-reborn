// Game-specific runtime bindings. Addresses in comments refer to the US SLUS_212.91 ELF.
//
// The analyzer identifies sceSifStopModule and sceSifUnloadModule in this ELF,
// but the pinned runtime has no handlers under those SCE names, so the guest
// SDK code ran instead. That code binds the IOP LOADFILE RPC server (SID
// 0x80000006), which the emulated IOP never registers, and retries forever
// (observed after the Konami logo, when 0x0026CB90 stops and unloads the CRI ADX
// driver). Module loading is already handled by runtime bindings; these route
// stop/unload to the same runtime module state instead of an absent RPC server.

#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "runtime/ps2_pad.h"
#include "savestate/state_stream.h"

#include <algorithm>
#include <array>
#include <vector>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>

// Buttons pressed by the opt-in in-game input script (suikoden5_diagnostics.cpp).
uint16_t suikoden5ScriptButtons();
uint16_t suikodenSkipFilter(uint16_t buttons); // runtime/suikoden5_turbo.cpp
uint16_t suikodenMenuFilter(uint16_t buttons); // runtime/suikoden5_menu.cpp: no input while the menu is open
uint16_t suikodenTitleFilter(uint8_t *rdram, uint16_t buttons); // runtime/suikoden5_options_page.cpp: Return to title
uint16_t suikodenAutoAdvanceFilter(uint8_t *rdram, uint16_t buttons); // runtime/suikoden5_text.cpp: Auto-advance text
bool suikodenMenuBlocking();
void suikoden5NotePadRead(uint64_t vsyncTick);
void suikoden5RecordPad(uint16_t pressed);
void suikoden5CountPadRead(uint64_t vsyncTick);
void suikoden5PadAxes(uint8_t *axes);
void suikodenLatencyNote(char kind, uint64_t tick); // runtime/suikoden5_diagnostics.cpp

// Defined in other files. Declared here, at file scope: a declaration inside a function of the
// anonymous namespace below names a function with internal linkage, which GCC and Clang do not
// link to the real one (MSVC did).
void suikoden5OptionsPageApply(PS2Runtime &runtime); // runtime/suikoden5_options_page.cpp
void suikoden5BattleHintApply(PS2Runtime &runtime);  // runtime/suikoden5_battle_hint.cpp
void suikoden5TextApply(PS2Runtime &runtime);        // runtime/suikoden5_text.cpp
void suikodenDebugRoomAtLoopTop(uint8_t *ram);       // runtime/suikoden5_turbo.cpp
void suikodenTitleAtLoopTop(uint8_t *ram);           // runtime/suikoden5_options_page.cpp

namespace ps2x::iop::detail
{
    bool suikodenSpu2Enabled(); // runtime/suikoden5_spu2_glue.cpp
}

// Opt-in 60 fps (SUIKODEN_FPS60=1): read by the generated walk-speed constant at
// 0x247664 (tools/project.py fix_fps60_walk_speed).
int g_suikodenFps60 = 0;
extern std::atomic<uint64_t> g_suikodenBattleFlip; // runtime/suikoden5_overlays.cpp (battle overlay last called)
extern std::atomic<uint64_t> g_suikodenFlipCount;  // game frames shown
int suikodenBattleSpeed();                          // runtime/suikoden5_turbo.cpp: 1, 2 or 3
// Start level of a screen fade-out (generated code at 0x2388D4, tools/project.py fix_fade_restart;
// DEVLOG "Black flashes at scene changes"). The game stores 0 (clear); when the screen is already
// fully faded out (level 255.0f at 0x799348) by a previous fade-out (step at 0x799358 positive),
// keep it black, so a second fade-out does not redraw the old scene. SUIKODEN_FADE_FIX=0: the game's 0.
uint32_t suikodenFadeOutStart(uint8_t *rdram)
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::FADE_FIX); return !(v && v[0] == '0'); }();
    if (!on)
        return 0u;
    uint32_t level = 0, step = 0;
    std::memcpy(&level, rdram + s5disc::A(0x799348u), 4);
    std::memcpy(&step, rdram + s5disc::A(0x799358u), 4);
    const bool stepPositive = (step & 0x80000000u) == 0u && (step & 0x7FFFFFFFu) != 0u;
    return level == 0x437F0000u && stepPositive ? 0x437F0000u : 0u;
}
// 16:9 (default; SUIKODEN_WIDESCREEN=0 for 4:3): read by the generated code at 0x1B8820 and
// 0x256E08 (tools/project.py fix_widescreen) and by the window's display aspect.
// Default on since 2026-11-23 (user decision); SUIKODEN_WIDESCREEN=0 gives the original 4:3.
int g_suikodenWidescreen = [] { const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN); return v && v[0] == '0' ? 0 : 1; }();

namespace
{
    constexpr uint32_t kSceSifStopModule = s5disc::A(0x001F7DB0u);
    constexpr uint32_t kSceSifUnloadModule = s5disc::A(0x001F7FB8u);
    constexpr int32_t kUnknownModule = -202; // KE_UNKNOWN_MODULE

    std::mutex g_stoppedMutex;
    std::unordered_set<int32_t> g_stoppedModules;

    // int sceSifStopModule(int modid, int arglen, const char *args, int *result)
    void sceSifStopModuleOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t moduleId = static_cast<int32_t>(getRegU32(ctx, 4));
        ctx->pc = getRegU32(ctx, 31); // return like a generated runtime binding
        ps2_syscalls::SifStopModule(rdram, ctx, runtime);
        const int32_t status = static_cast<int32_t>(getRegU32(ctx, 2));
        if (status >= 0)
        {
            {
                std::lock_guard<std::mutex> lock(g_stoppedMutex);
                g_stoppedModules.insert(moduleId);
            }
            // IOP StopModule reports the stopped module's ID on success.
            setReturnS32(ctx, moduleId);
        }
    }

    // int sceSifUnloadModule(int modid)
    // The emulated IOP does not reclaim module memory; this only completes the
    // request for modules this runtime has stopped.
    void sceSifUnloadModuleOverride(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        const int32_t moduleId = static_cast<int32_t>(getRegU32(ctx, 4));
        bool stopped = false;
        {
            std::lock_guard<std::mutex> lock(g_stoppedMutex);
            stopped = g_stoppedModules.erase(moduleId) != 0;
        }
        ctx->pc = getRegU32(ctx, 31);
        setReturnS32(ctx, stopped ? moduleId : kUnknownModule);
    }

    // int sceSifFreeIopHeap(void *addr): the analyzer binds sceSifAllocIopHeap
    // to the runtime allocator but did not name this routine (IOP heap RPC
    // function 2; sceSifFreeSysMemory at 0x001F7680 calls it). Left as guest
    // code, frees never reached the allocator, so the CRI PS2RNA buffer leaked
    // when the game stopped and reloaded CRI_ADXI.IRX, and the next
    // sceSifAllocIopHeap(0x41040) failed ("E01112903" at 0x002BCC08).
    constexpr uint32_t kSceSifFreeIopHeap = s5disc::A(0x001F7608u);

    void sceSifFreeIopHeapOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = getRegU32(ctx, 31);
        ps2_stubs::sceSifFreeIopHeap(rdram, ctx, runtime);
    }

    // int sceMpegIsEnd(sceMpeg *mp) is statically linked as guest code
    // (return mp->sys->isEnd). The runtime's MPEG HLE never sets that internal
    // flag, so the boat-scene movie loop never left MOV1_01.PSS and showed black
    // (private/attempts/mpeg-nodata-202). Route it to the HLE implementation.
    constexpr uint32_t kSceMpegIsEnd = s5disc::A(0x00202968u);

    void sceMpegIsEndOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = getRegU32(ctx, 31);
        ps2_stubs::sceMpegIsEnd(rdram, ctx, runtime);
    }

    // ---------------------------------------------------------------------
    // libpad2 input. The game reads its controller through libpad2 (scePad2*)
    // on top of libdbc. On hardware, the IOP DBCMAN/DS2U_D drivers DMA each
    // socket's state into a double buffer the game supplies; here those
    // drivers are only load-emulated, so sceDbcGetDepNumber fails and the
    // socket never links. These overrides replace the two lowest libpad2
    // helpers that touch that buffer, filling it from the host pad backend.
    // Everything above them (GetState, Read, GetButtonProfile, button-order
    // parsing, and the game's input code) remains translated guest code.
    //
    // Socket record: 0x006FA200 + socket * 0x334; +0x04 linked flag,
    // +0x0C dependency number, +0x10 guest address of two 0x80-byte halves.
    // Half: +0x00 state, +0x02 data length, +0x03 profile length,
    // +0x04 valid flag, +0x1C data then profile, +0x7C sequence (newest wins).
    constexpr uint32_t kPad2LinkDriver = s5disc::A(0x00207870u);
    constexpr uint32_t kPad2GetSide = s5disc::A(0x002078C8u);
    constexpr uint32_t kPad2GetSideForProfile = s5disc::A(0x00207930u);
    constexpr uint32_t kPad2SocketTable = s5disc::A(0x006FA200u);
    constexpr uint32_t kPad2SocketStride = 0x334u;
    constexpr int kPad2Sockets = 16;
    constexpr uint8_t kPad2StateConnected = 1u; // the game waits for GetState() == 1

    // DualShock 2 profile: bits 0-15 digital buttons, bits 16-31 8-bit analog
    // values (sticks RX RY LX LY, then 12 button pressures).
    constexpr std::array<uint8_t, 5> kPad2Profile{0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
    constexpr uint8_t kPad2DataLength = 18u;

    std::array<uint32_t, kPad2Sockets> g_pad2Sequence{};

    uint8_t *guestPtr(uint8_t *rdram, uint32_t address)
    {
        return rdram + (address & 0x01FFFFFFu);
    }

    uint32_t readGuest32(uint8_t *rdram, uint32_t address)
    {
        uint32_t value = 0;
        std::memcpy(&value, guestPtr(rdram, address), sizeof(value));
        return value;
    }

    void writeGuest32(uint8_t *rdram, uint32_t address, uint32_t value)
    {
        std::memcpy(guestPtr(rdram, address), &value, sizeof(value));
    }

    // int scePad2LinkDriver(int socket): records the dependency number and
    // marks the socket linked. The host pad backend is always available.
    void pad2LinkDriverOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t socket = getRegU32(ctx, 4);
        ctx->pc = getRegU32(ctx, 31);
        if (socket >= static_cast<uint32_t>(kPad2Sockets))
        {
            setReturnS32(ctx, -1);
            return;
        }
        const uint32_t record = kPad2SocketTable + socket * kPad2SocketStride;
        writeGuest32(rdram, record + 0x0Cu, 0u);
        writeGuest32(rdram, record + 0x04u, 1u);
        setReturnS32(ctx, 0);
    }

    // Returns the newest half after refreshing it with the current pad state.
    void pad2GetSideOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t socket = getRegU32(ctx, 4);
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t record = kPad2SocketTable + (socket % kPad2Sockets) * kPad2SocketStride;
        const uint32_t buffer = readGuest32(rdram, record + 0x10u);
        if (socket >= static_cast<uint32_t>(kPad2Sockets) || buffer == 0u)
        {
            setReturnS32(ctx, 0);
            return;
        }

        const uint32_t sequence = ++g_pad2Sequence[socket];
        const uint32_t half = buffer + ((sequence & 1u) ? 0x80u : 0u);
        uint8_t *out = guestPtr(rdram, half);
        std::memset(out, 0, 0x80);

        // Only port 0 has a controller; other sockets report no device.
        std::array<uint8_t, 32> pad{};
        const bool present = socket == 0u && runtime &&
                             runtime->padBackend().readState(0, 0, pad.data(), pad.size());
        if (present)
        {
            out[0x00] = kPad2StateConnected;
            out[0x02] = kPad2DataLength;
            out[0x03] = static_cast<uint8_t>(kPad2Profile.size());
            writeGuest32(rdram, half + 0x04u, 1u);
            uint8_t *data = out + 0x1C;
            suikoden5NotePadRead(runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed));
            suikoden5CountPadRead(runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed));
            suikodenLatencyNote('r', runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed));
            {
                // Cutscene skip (runtime/suikoden5_turbo.cpp): hold Start; real input only.
                const uint16_t real = static_cast<uint16_t>(~(pad[2] | (pad[3] << 8)));
                const uint16_t seen = suikodenAutoAdvanceFilter(rdram, suikodenTitleFilter(rdram, suikodenMenuFilter(suikodenSkipFilter(real))));
                pad[2] = static_cast<uint8_t>(~seen & 0xFFu);
                pad[3] = static_cast<uint8_t>(~(seen >> 8) & 0xFFu);
                if (suikodenMenuBlocking())
                    for (int a = 4; a < 8; ++a)
                        pad[a] = 0x80u; // analog sticks centred while the menu is open
            }
            const uint16_t scripted = suikoden5ScriptButtons();
            pad[2] = static_cast<uint8_t>(pad[2] & ~(scripted & 0xFFu));
            pad[3] = static_cast<uint8_t>(pad[3] & ~(scripted >> 8));
            suikoden5RecordPad(static_cast<uint16_t>(~(pad[2] | (pad[3] << 8))));
            suikoden5PadAxes(pad.data() + 4);
            data[0] = pad[2]; // SELECT L3 R3 START UP RIGHT DOWN LEFT (active low)
            data[1] = pad[3]; // L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE (active low)
            data[2] = pad[4]; // RX
            data[3] = pad[5]; // RY
            data[4] = pad[6]; // LX
            data[5] = pad[7]; // LY
            // Pressures: RIGHT LEFT UP DOWN TRIANGLE CIRCLE CROSS SQUARE L1 R1 L2 R2.
            const uint16_t buttons = static_cast<uint16_t>(pad[2] | (pad[3] << 8));
            constexpr std::array<uint16_t, 12> pressureBits{
                0x0020u, 0x0080u, 0x0010u, 0x0040u, 0x1000u, 0x2000u,
                0x4000u, 0x8000u, 0x0400u, 0x0800u, 0x0100u, 0x0200u};
            for (size_t i = 0; i < pressureBits.size(); ++i)
                data[6 + i] = (buttons & pressureBits[i]) ? 0x00u : 0xFFu;
            std::memcpy(data + kPad2DataLength, kPad2Profile.data(), kPad2Profile.size());
        }
        writeGuest32(rdram, half + 0x7Cu, sequence);
        setReturnS32(ctx, static_cast<int32_t>(half));
    }

    // Frame interval (DEVLOG "60 fps: the frame interval"). 0x2318A0 is the game's
    // "set frame interval in VBlanks": it stores a0 at gp+0x3EB8 (the main loop at
    // 0x2317C0 waits until that many VBlanks have passed) and, through 0x1C3770, as
    // a byte at gp+0x3BE8 (the VBlank handler 0x1C3500 swaps buffers only after that
    // many VBlanks). The game sets 2 (30 fps). Opt-in SUIKODEN_FPS60=1 turns 2 into 1.
    constexpr uint32_t kSetFrameInterval = s5disc::A(0x002318A0u);

    bool fps60Enabled()
    {
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::FPS60); return v && v[0] == '1'; }();
        return enabled;
    }

    void setFrameIntervalOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        uint32_t interval = getRegU32(ctx, 4);
        if (interval == 2u)
            interval = 1u;
        const uint32_t gp = getRegU32(ctx, 28);
        writeGuest32(rdram, gp + s5disc::G(0x3EB8u), interval);
        *guestPtr(rdram, gp + s5disc::G(0x3BE8u)) = static_cast<uint8_t>(interval);
        ctx->pc = getRegU32(ctx, 31);
    }

    // 0x229CC0 returns the VBlank counter (gp+0x3E7C); the main loop calls it while
    // it waits out the interval. With SUIKODEN_FPS60=1 it also turns an interval of 2
    // that is already in memory (a save state made at 30 fps) into 1.
    constexpr uint32_t kVBlankCount = s5disc::A(0x00229CC0u);

    void vblankCountOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t gp = getRegU32(ctx, 28);
        if (readGuest32(rdram, gp + s5disc::G(0x3EB8u)) == 2u)
        {
            writeGuest32(rdram, gp + s5disc::G(0x3EB8u), 1u);
            *guestPtr(rdram, gp + s5disc::G(0x3BE8u)) = 1u;
        }
        // Pad auto-repeat (DEVLOG "60 fps mode: game speed checked"): the pad routine 0x23A0D0
        // counts updates since the last repeat (pad + 0x111) against a delay table at
        // gp - 0x77F8: 15, 8, 4, 2 updates, shorter the longer the button is held. At one
        // update per VBlank those delays are half as long, so menus scrolled twice as fast;
        // doubled here (only this routine reads the table).
        uint8_t *repeat = guestPtr(rdram, gp + s5disc::G(-0x77F8u));
        if (repeat[0] == 15u && repeat[1] == 8u && repeat[2] == 4u && repeat[3] == 2u)
        {
            repeat[0] = 30u;
            repeat[1] = 16u;
            repeat[2] = 8u;
            repeat[3] = 4u;
        }
        setReturnS32(ctx, static_cast<int32_t>(readGuest32(rdram, gp + s5disc::G(0x3E7Cu))));
        ctx->pc = getRegU32(ctx, 31);
    }

    // Character animations (DEVLOG "60 fps: animations twice as fast"): 0x176128 is RenderWare's
    // add-animation-time (interpolator time at +4 += f12, wrapped at the duration at +0x14, then
    // the keyframe callbacks). The game's per-update callers (0x21F160, 0x298664, 0x209360 and
    // others) pass a fixed 1/30 s, so at one update per VBlank idle animations, clothes and hair
    // ran twice as fast. In 60 fps mode a step of exactly 1/30 from outside the function becomes
    // 1/60; the function's own recursive calls (its callbacks, returning inside it) are left alone.
    // 0x21F720 ends in a tail jump to 0x176128, which the translator emits as a direct C++ call
    // (not through the function table), so it gets the same treatment at its own entry (it
    // passes f12 through untouched). Seen in the opening's cutscenes, caller 0x228A70.
    constexpr uint32_t kAnimAddTime = s5disc::A(0x00176128u), kAnimAddTimeEnd = s5disc::A(0x001764A8u);
    constexpr uint32_t kAnimTailAddTime = s5disc::A(0x0021F720u);
    PS2Runtime::RecompiledFunction g_animAddTimeOriginal = nullptr;
    PS2Runtime::RecompiledFunction g_animTailAddTimeOriginal = nullptr;

    // Battle speed (DEVLOG "Battle speed from the game's own clock"; Battle speed setting, L2 in
    // battle): during a battle the game's frame-time getter 0x2318C0 (the measured time of the last
    // frame, gp+0x3EC8, or 1/30 when the byte at 0x923196 is set; the only reader of gp+0x3EC8
    // besides the main loop 0x2317C0 that writes it) returns x2 or x3 that, so everything the
    // battle times by it runs that much faster while the emulated PS2 keeps its normal speed: the
    // same speed-up on any PC, sound at its normal speed.
    bool inBattleNow()
    {
        const uint64_t seen = g_suikodenBattleFlip.load(std::memory_order_relaxed);
        return seen != 0u && g_suikodenFlipCount.load(std::memory_order_relaxed) < seen + 30u;
    }
    constexpr uint32_t kFrameTimeGetter = s5disc::A(0x002318C0u);
    void frameTimeGetterOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        float dt = 1.0f / 30.0f;
        if (rdram[s5disc::A(0x923196u)] == 0u)
            std::memcpy(&dt, rdram + getRegU32(ctx, 28) + s5disc::G(0x3EC8u), sizeof(dt));
        if (inBattleNow())
        {
            const int speed = suikodenBattleSpeed();
            if (speed > 1)
                dt *= float(speed > 3 ? 3 : speed);
        }
        ctx->f[0] = dt;
        ctx->pc = getRegU32(ctx, 31);
    }

    bool halveThirtiethStep(R5900Context *ctx)
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &ctx->f[12], sizeof(bits));
        if (bits != 0x3D088889u) // exactly 1/30
            return false;
        ctx->f[12] = 1.0f / 60.0f;
        return true;
    }

    void animAddTimeOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (ra < kAnimAddTime || ra >= kAnimAddTimeEnd)
            halveThirtiethStep(ctx);
        g_animAddTimeOriginal(rdram, ctx, runtime);
    }

    void animTailAddTimeOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        halveThirtiethStep(ctx);
        g_animTailAddTimeOriginal(rdram, ctx, runtime);
    }

    // Diagnosis (SUIKODEN_NO_FRUSTUM_CULL=1): the per-object frustum test 0x1B8660 (bounding
    // sphere against the six camera planes at camera+0x94; 0 outside, 1 crossing, 2 inside)
    // reports every object as crossing, so nothing is culled by it and VU1 clips.
    constexpr uint32_t kFrustumTest = s5disc::A(0x001B8660u);

    void frustumTestOverride(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        setReturnS32(ctx, 1);
        ctx->pc = getRegU32(ctx, 31);
    }

    // Movie volume (DEVLOG "Movie sound and the BGM volume", user decision 2026-11-28): the movie
    // sound set-up 0x2ED060 sets both cores' master volume (MVOL, which carries every sound) to
    // BGM level x 0x800 - 1, read through the Options getter 0x3D4080(2) (values at 0xA49170). With
    // the BGM bar at its lowest, movies and their voices were silent (as on a PS2). Movies now get
    // the default level (6: MVOL 0x2FFF) whatever the BGM bar says; every other caller of the
    // getter sees the real values. SUIKODEN_MOVIE_VOLUME_FIX=0 keeps the game's behaviour.
    constexpr uint32_t kOptionGetter = s5disc::A(0x003D4080u);
    constexpr uint32_t kOptionValues = s5disc::A(0x00A49170u);
    constexpr uint32_t kMovieVolumeReturn = s5disc::A(0x002ED120u); // after jal 0x3D4080 with a0 = 2 in 0x2ED060
    constexpr uint32_t kDefaultBgmLevel = 6u;

    void optionGetterOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t index = getRegU32(ctx, 4);
        uint32_t value = readGuest32(rdram, kOptionValues + index * 4u);
        if (index == 2u && getRegU32(ctx, 31) == kMovieVolumeReturn)
            value = kDefaultBgmLevel;
        setReturnS32(ctx, static_cast<int32_t>(value));
        ctx->pc = getRegU32(ctx, 31);
    }

    // Text language (DEVLOG "Text format"): 0x36D410 returns the language index used by the
    // game's string tables (system texts in the executable) and by the event files' message
    // sections. The US build hard-codes 0 (English); the executable also holds French (1),
    // Italian (2), German (3) and Spanish (4) system texts, while the event files' other
    // language sections are placeholders ("Nothing!! F"). Experimental: SUIKODEN_TEXT_LANGUAGE=N.
    constexpr uint32_t kLanguage = s5disc::A(0x0036D410u);
    int32_t g_textLanguage = 0;

    void languageOverride(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        setReturnS32(ctx, g_textLanguage);
        ctx->pc = getRegU32(ctx, 31);
    }

    // The game's "sleep N ticks" (0x229BD0): called from the top of the main loop (return address
    // 0x23D808) once per pass, before the loop switches on its state. Return to title goes
    // straight to the title there (runtime/suikoden5_options_page.cpp, suikodenTitleAtLoopTop);
    // in development builds the debug room switches there too (runtime/suikoden5_turbo.cpp).
    constexpr uint32_t kSleepTicks = s5disc::A(0x00229BD0u), kMainLoopTopReturn = s5disc::A(0x0023D808u);
    PS2Runtime::RecompiledFunction g_sleepTicksOriginal = nullptr;

    void sleepTicksOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (getRegU32(ctx, 31) == kMainLoopTopReturn)
        {
            suikodenTitleAtLoopTop(rdram);
#ifdef FALENA_DEV
            suikodenDebugRoomAtLoopTop(rdram);
#endif
        }
        g_sleepTicksOriginal(rdram, ctx, runtime);
    }

    void applySuikoden5Overrides(PS2Runtime &runtime)
    {
        if ((g_sleepTicksOriginal = runtime.lookupFunction(kSleepTicks)))
            runtime.replaceFunction(kSleepTicks, &sleepTicksOverride);
        suikoden5OptionsPageApply(runtime);
        suikoden5BattleHintApply(runtime);
        suikoden5TextApply(runtime);
        if (const char *v = suikodenSwitch(suikoden_switch::TEXT_LANGUAGE); v && v[0] >= '1' && v[0] <= '4' && v[1] == 0)
        {
            g_textLanguage = v[0] - '0';
            runtime.replaceFunction(kLanguage, &languageOverride);
        }
        if (const char *v = suikodenSwitch(suikoden_switch::MOVIE_VOLUME_FIX); !v || v[0] != '0')
            runtime.replaceFunction(kOptionGetter, &optionGetterOverride);
        if (const char *v = suikodenSwitch(suikoden_switch::NO_FRUSTUM_CULL); v && v[0] == '1')
            runtime.replaceFunction(kFrustumTest, &frustumTestOverride);
        g_suikodenFps60 = fps60Enabled() ? 1 : 0;
        if (fps60Enabled())
        {
            runtime.replaceFunction(kSetFrameInterval, &setFrameIntervalOverride);
            runtime.replaceFunction(kVBlankCount, &vblankCountOverride);
        }
        runtime.replaceFunction(kFrameTimeGetter, &frameTimeGetterOverride); // battle speed
        if (fps60Enabled())
        {
            if (!g_animAddTimeOriginal)
                g_animAddTimeOriginal = runtime.lookupFunction(kAnimAddTime);
            if (g_animAddTimeOriginal)
                runtime.replaceFunction(kAnimAddTime, &animAddTimeOverride);
            if (!g_animTailAddTimeOriginal)
                g_animTailAddTimeOriginal = runtime.lookupFunction(kAnimTailAddTime);
            if (g_animTailAddTimeOriginal)
                runtime.replaceFunction(kAnimTailAddTime, &animTailAddTimeOverride);
        }
        {
            std::lock_guard<std::mutex> lock(g_stoppedMutex);
            g_stoppedModules.clear();
        }
        runtime.replaceFunction(kSceSifStopModule, &sceSifStopModuleOverride);
        runtime.replaceFunction(kSceSifUnloadModule, &sceSifUnloadModuleOverride);
        runtime.replaceFunction(kSceSifFreeIopHeap, &sceSifFreeIopHeapOverride);
        runtime.replaceFunction(kSceMpegIsEnd, &sceMpegIsEndOverride);
        g_pad2Sequence.fill(0u);
        runtime.replaceFunction(kPad2LinkDriver, &pad2LinkDriverOverride);
        runtime.replaceFunction(kPad2GetSide, &pad2GetSideOverride);
        runtime.replaceFunction(kPad2GetSideForProfile, &pad2GetSideOverride);
        // The libsd remote functions are translated from the game (tools/project.py
        // GUEST_SEMANTICS) so that, with the SPU2 model, the IOP's SDRDRV gets the
        // game's sound commands (movie audio). Without the model, keep the HLE stubs.
        // SUIKODEN_SPU2_SDREMOTE=0 keeps the stubs with the model too (diagnosis).
        const char *sdRemote = suikodenSwitch(suikoden_switch::SPU2_SDREMOTE);
        if (!ps2x::iop::detail::suikodenSpu2Enabled() || (sdRemote && sdRemote[0] == '0'))
        {
            runtime.replaceFunction(s5disc::A(0x00433CA0u), &ps2_stubs::sceSdRemoteInit);
            runtime.replaceFunction(s5disc::A(0x00433D50u), &ps2_stubs::sceSdTransToIOP);
            runtime.replaceFunction(s5disc::A(0x00433DF8u), &ps2_stubs::sceSdRemote);
        }
    }
}

// Save states (runtime/suikoden5_savestate.cpp): stopped IOP modules and libpad2
// buffer sequence numbers.
void suikoden5OverridesSave(ps2x::StateWriter &out)
{
    {
        std::lock_guard<std::mutex> lock(g_stoppedMutex);
        std::vector<int32_t> stopped(g_stoppedModules.begin(), g_stoppedModules.end());
        std::sort(stopped.begin(), stopped.end());
        out.podVector(stopped);
    }
    out.pod(g_pad2Sequence);
    void suikoden5DiagnosticsSave(ps2x::StateWriter &out);
    suikoden5DiagnosticsSave(out);
}

void suikoden5OverridesLoad(ps2x::StateReader &in)
{
    {
        std::lock_guard<std::mutex> lock(g_stoppedMutex);
        std::vector<int32_t> stopped;
        in.podVector(stopped);
        g_stoppedModules = std::unordered_set<int32_t>(stopped.begin(), stopped.end());
    }
    in.pod(g_pad2Sequence);
    void suikoden5DiagnosticsLoad(ps2x::StateReader &in);
    suikoden5DiagnosticsLoad(in);
}

PS2_REGISTER_GAME_OVERRIDE("Suikoden V (SLUS-21291) loadfile, IOP heap and libpad2",
                           s5disc::kBootElf, s5disc::A(0x00100008u), 0u, &applySuikoden5Overrides)
