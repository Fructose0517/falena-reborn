// Fast-forward and cutscene skip while playing (DEVLOG "Fast-forward and cutscene skip").
//
// Fast-forward: hold Space, or F4 toggles it. The scheduler's speed multiplier (host-time
// deadlines compressed N times, tools/cmake/runtime-integration.cmake) becomes live:
// SUIKODEN_TURBO_SPEED (default 3) while fast-forwarding, SUIKODEN_SPEED otherwise. The real
// gain is ~1.25x: with the scene still drawn the game thread is the limit (skip-fps*-1021..1023).
//
// Cutscene skip (opt-in, SUIKODEN_SKIP=1): hold Start (Enter or the gamepad's Start) for SUIKODEN_SKIP_HOLD_MS (3 s; the
// window shows "Skip" with a filling ring meanwhile, suikodenSkipHoldProgress).
// The game then runs at SUIKODEN_SKIP_SPEED (default 4) without its VU1 programs (no 3D or 2D is
// drawn; the window shows "Skipping"), ~2.5-3x real speed (skip-s4-1025; 16 broke the pacing),
// and gets Cross pressed (100 ms down, 100 ms up), which advances dialogue, until Start is released.
// Dialogue tied to a movie (the boat scene) advances with the movie's own timing. The game has no skip of its own
// for its real-time story scenes. Start is held back while it is down: a shorter press reaches
// the game on release, as a press of three pad reads. Dialogue choices get their default
// answer while skipping. Sound is muted while either is active (the stream would run N times
// too fast). Scripted probe input does not go through this filter.

#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "suikoden5_i18n.h"
#include <atomic>
#include <algorithm>
#include <cstring>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>
#include <utility>

#include "raylib.h"
#include "rlgl.h"

extern std::atomic<uint64_t> g_suikodenFlipCount;
extern std::atomic<uint64_t> g_suikodenBattleFlip; // runtime/suikoden5_overlays.cpp
extern std::mutex g_suikodenToastMutex;
extern std::string g_suikodenToast;
extern std::atomic<int64_t> g_suikodenToastUntilMs;
bool suikodenWriteSettingValue(const char *name, const char *value); // runtime/suikoden5_menu.cpp

namespace
{
    std::atomic<int> g_speedNow{1};
    std::atomic<bool> g_fastNow{false};
    std::atomic<bool> g_skipNow{false};
    std::atomic<int64_t> g_holdSinceNs{0}; // Start held toward a skip since (steady ns), 0 if not
    // F4 (window thread). SUIKODEN_FAST_FORWARD=1 starts with it on (probes: the same path as F4,
    // host sound muted, unlike --speed).
    std::atomic<bool> g_toggle{[] {
#ifdef FALENA_DEV
        const char *v = suikodenSwitch(suikoden_switch::FAST_FORWARD);
        return v && v[0] == '1';
#else
        return false;
#endif
    }()};

    // Fast-forward (F4, Space) is a debugging tool (user decision 2026-11-25): development builds
    // only; SUIKODEN_FAST_FORWARD=1 (probes) starts with it on.
    bool debugKeys()
    {
#ifdef FALENA_DEV
        return true;
#else
        return false; // player build: no fast-forward keys (FALENA_DEV)
#endif
    }

    // Battle speed (DEVLOG "Battle speed", "Battle speed from the game's own clock"): x1, x2 or x3
    // in battles, changed with L2 there, remembered in settings.ini (SUIKODEN_BATTLE_SPEED). It
    // scales the game's battle clock (runtime/suikoden5_overrides.cpp, frame-time getter 0x2318C0),
    // not the emulation speed.
    std::atomic<int> g_battleSpeed{[] {
        const char *v = suikodenSwitch(suikoden_switch::BATTLE_SPEED);
        const int n = v && v[0] ? std::atoi(v) : 1;
        return n < 1 ? 1 : (n > 3 ? 3 : n);
    }()};
    bool inBattle()
    {
        const uint64_t seen = g_suikodenBattleFlip.load(std::memory_order_relaxed);
        return seen != 0u && g_suikodenFlipCount.load(std::memory_order_relaxed) < seen + 30u;
    }
    void toast(const std::string &text)
    {
        {
            std::lock_guard<std::mutex> lock(g_suikodenToastMutex);
            g_suikodenToast = text;
        }
        g_suikodenToastUntilMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count() + 2000,
                                     std::memory_order_release);
    }

    int baseSpeed()
    {
        static const int v = suikodenSwitchInt(suikoden_switch::SPEED, 1, 1, 16);
        return v;
    }

    struct SkipState
    {
        bool startDown = false;
        bool skipping = false;
        std::chrono::steady_clock::time_point since{};
        int releasePresses = 0; // short press: Start delivered for at least this many reads
        std::chrono::steady_clock::time_point releaseUntil{}; // ... and until this time
        uint64_t reads = 0;
    };
    SkipState g_skip;

    bool startHeld()
    {
        if (!IsWindowReady())
            return false;
        if (IsKeyDown(KEY_ENTER))
            return true;
        for (int pad = 0; pad < 4; ++pad)
            if (IsGamepadAvailable(pad) && IsGamepadButtonDown(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT))
                return true;
        return false;
    }

    void updateSpeed()
    {
        static const int turbo = suikodenSwitchInt(suikoden_switch::TURBO_SPEED, 3, 1, 16);
        static const int skip = suikodenSwitchInt(suikoden_switch::SKIP_SPEED, 4, 1, 16);
        bool fast = false;
        int speed = baseSpeed();
        if (IsWindowReady())
        {
            if (g_toggle || (debugKeys() && IsKeyDown(KEY_SPACE)))
            {
                fast = true;
                speed = speed > turbo ? speed : turbo;
            }
        }
        if (g_skip.skipping)
        {
            fast = true;
            speed = speed > skip ? speed : skip;
        }
        g_skipNow.store(g_skip.skipping, std::memory_order_relaxed);
        g_speedNow.store(speed, std::memory_order_relaxed);
        g_fastNow.store(fast, std::memory_order_relaxed);
    }
}

// Current emulated-speed multiplier (the EE scheduler, every deadline it schedules).
int64_t suikodenCurrentSpeed()
{
    const int now = g_speedNow.load(std::memory_order_relaxed);
    return now > baseSpeed() ? now : baseSpeed();
}

// 0..1 while Start is held toward a skip (window indicator), -1 otherwise.
float suikodenSkipHoldProgress()
{
    const int64_t sinceNs = g_holdSinceNs.load(std::memory_order_relaxed);
    if (sinceNs == 0)
        return -1.0f;
    static const int holdMs = suikodenSwitchInt(suikoden_switch::SKIP_HOLD_MS, 3000, 0, 10000);
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t ms = (nowNs - sinceNs) / 1000000;
    return holdMs > 0 ? std::min(1.0f, float(ms) / float(holdMs)) : 1.0f;
}

// True while the cutscene skip runs (VU1 programs skipped, tools/cmake/runtime-integration.cmake).
bool suikodenSkipActive()
{
    return g_skipNow.load(std::memory_order_relaxed);
}

// True while fast-forwarding or skipping (host audio mutes).
bool suikodenFastForwarding()
{
    return g_fastNow.load(std::memory_order_relaxed);
}

// Debug room (DEVLOG "Debug room: the developers' menu"): the US release still contains the
// developers' debug menu (map, character, battle, movie and sound tests, mini-games), unreachable:
// the main loop 0x23D7C0 runs it as state 0xB of its state machine (gp+0x3F28 = 0x6E9218; gp is
// 0x6E52F0, set at 0x1001C0), and no retail path sets that state. Development builds only: F8 at
// the title screen (state 6, which waits for the state to change) switches to state 0xB;
// SUIKODEN_DEBUG_ROOM=1 does it as soon as the title is reached (probes). Leaving a test returns
// to the menu (the main loop sets 0xB again).
extern uint8_t *g_suikodenWatchRdram; // EE RAM, set by runtime/suikoden5_diagnostics.cpp
namespace
{
    constexpr uint32_t kMainState = s5disc::A(0x6E9218u);
    constexpr uint32_t kStateTitle = 6u, kStateDebugMenu = 0xBu;

    // Mode byte (0x89A6D1) and sub-mode byte (0x89A6D8) the menu sets, and the main loop state
    // each mode runs as (its switch in state 0xB).
    constexpr uint32_t kDebugMode = s5disc::A(0x89A6D1u), kDebugSub = s5disc::A(0x89A6D8u);
    uint32_t debugStateOfMode(int mode)
    {
        switch (mode)
        {
        case 0: return 0xDu;
        case 1: return 0xEu;
        case 2: return 0xFu;
        case 5: return 0x11u;
        case 6: return 0x12u;
        case 7: return 0x13u;
        case 8: return 0x14u;
        case 9: return 0x15u;
        case 10: return 0x16u;
        case 11: return 0x17u;
        case 12: return 0x18u;
        case 13: return 0x19u;
        case 14: return 0x1Au;
        case 15: return 0x1Bu;
        default: return 0u;
        }
    }

#if defined(FALENA_DEV) && SUIKODEN_DISC_US
    // The debug room translation tables are specific to the US disc.
    // English names in the MAP test (DEVLOG "Debug room: English map names"): its area and map names
    // are Shift-JIS, which the US build's debug font draws as Latin-1 letters. The menu formats each
    // line from a name pointer (word 0 of each area entry at 0x4ADBD0, word 1 of each map-list pair),
    // so those words are pointed at English strings written into the Japanese strings' own space,
    // which only this menu reads. Done once, when the debug room opens; the table words must still
    // hold the original pointers (another executable: nothing is changed).
#include "suikoden5_debugroom_names.inc"
    void debugRoomEnglishNames(uint8_t *ram)
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        for (const DebugRoomNamePointer &p : kDebugRoomNamePointers)
        {
            uint32_t word = 0;
            std::memcpy(&word, ram + p.word, 4);
            if (word != p.original)
            {
                std::fprintf(stderr, "[DEBUGROOM] map names left in Japanese: table word 0x%06X holds 0x%08X, not 0x%06X\n", p.word, word, p.original);
                return;
            }
        }
        for (const DebugRoomNameSlot &s : kDebugRoomNameSlots)
            std::memset(ram + s.addr, 0, s.size);
        for (const DebugRoomNameString &s : kDebugRoomNameStrings)
            std::memcpy(ram + s.addr, s.text, std::strlen(s.text) + 1);
        for (const DebugRoomNamePointer &p : kDebugRoomNamePointers)
            std::memcpy(ram + p.word, &p.english, 4);
        std::fprintf(stderr, "[DEBUGROOM] map names in English (%zu names)\n", sizeof(kDebugRoomNamePointers) / sizeof(kDebugRoomNamePointers[0]));
    }
    // Debug room labels and help in English (DEVLOG "Debug room: English labels",
    // tools/debugroom_strings.py): each listed Japanese string is overwritten in place, when its bytes
    // still hash to the original (another disc, a half-loaded overlay: left alone). The executable's
    // when the room opens; an overlay's whenever it is loaded (checked once per frame while the room is
    // in use: an overlay reloaded from the disc comes back in Japanese).
    struct DebugRoomString
    {
        uint8_t overlay; // 0 = the executable, else the overlay id
        uint32_t addr;
        uint32_t size;   // bytes with the terminator
        uint32_t hash;   // FNV-1a of the original bytes
        const char *text;
    };
    const DebugRoomString kDebugRoomStrings[] = {
#include "suikoden5_debugroom_strings.inc"
    };
    bool g_debugRoomOpen = false;
    uint32_t fnv1a(const uint8_t *data, uint32_t size)
    {
        uint32_t h = 0x811C9DC5u;
        for (uint32_t i = 0; i < size; ++i)
            h = (h ^ data[i]) * 0x01000193u;
        return h;
    }
    void debugRoomEnglishStrings(uint8_t *ram, uint8_t overlay)
    {
        int written = 0;
        for (const DebugRoomString &s : kDebugRoomStrings)
        {
            if (s.overlay != overlay || fnv1a(ram + s.addr, s.size) != s.hash)
                continue;
            std::memset(ram + s.addr, 0, s.size);
            std::memcpy(ram + s.addr, s.text, std::strlen(s.text));
            ++written;
        }
        if (written)
            std::fprintf(stderr, "[DEBUGROOM] %d labels in English (%s 0x%02X)\n", written, overlay ? "overlay" : "executable", overlay);
    }
    // The CHARA(Town) list's area 001 (the Sun Palace) has no name in the game's data: its pointer
    // (area entry word at 0x4B1380) leads to "　001" at 0x6DEA68. Point it at the area list string
    // the table above turns into "001 Palace" (DEVLOG "Debug room: the long lists in English"), only
    // when both are as expected.
    void debugRoomTownArea001(uint8_t *ram)
    {
        static const char kPalace[] = "001 Palace";
        uint32_t word = 0;
        std::memcpy(&word, ram + 0x4B1380u, 4);
        if (word != 0x006DEA68u || std::memcmp(ram + 0x4A6350u, kPalace, sizeof(kPalace)) != 0)
            return;
        const uint32_t english = 0x004A6350u;
        std::memcpy(ram + 0x4B1380u, &english, 4);
    }
    // Once per frame while the debug room is in use: the loaded overlay's strings, if still Japanese.
    void debugRoomOverlayStrings(uint8_t *ram)
    {
        constexpr uint32_t kOverlayLoad = s5disc::A(0x00A51600u);
        uint32_t magic = 0, id = 0;
        std::memcpy(&magic, ram + kOverlayLoad, 4);
        std::memcpy(&id, ram + kOverlayLoad + 4u, 4);
        if (magic != 0x336F574Du || id == 0u || id > 0xFFu) // "MWo3"
            return;
        for (const DebugRoomString &s : kDebugRoomStrings)
            if (s.overlay == id)
            {
                if (fnv1a(ram + s.addr, s.size) == s.hash)
                    debugRoomEnglishStrings(ram, static_cast<uint8_t>(id));
                return; // the first string of this overlay decides
            }
    }
#endif

#ifdef FALENA_DEV
    // (Development builds only, like everything it calls: player builds have no debug room.)
    // SUIKODEN_DEBUG_ROOM=1: the menu at the title; =MODE:SUB: that test directly (e.g. 6:5 the
    // movie test), without the menu.
    int g_directMode = -1, g_directSub = 0;
    // Read once, on the game thread's first main-loop pass (not at static initialisation).
    bool bootRequested()
    {
        static const bool requested = [] {
            const char *v = suikodenSwitch(suikoden_switch::DEBUG_ROOM);
            if (!v || !v[0] || v[0] == '0')
                return false;
            if (const char *colon = std::strchr(v, ':'))
            {
                g_directMode = std::atoi(v);
                g_directSub = std::atoi(colon + 1);
            }
            return true;
        }();
        return requested;
    }
    bool g_bootTaken = false;

    // Switches the main loop from the title (state 6) to the debug menu or a test.
    void debugRoomSwitch(uint8_t *ram, int directMode, int directSub)
    {
#if SUIKODEN_DISC_US
        debugRoomEnglishNames(ram);
        debugRoomEnglishStrings(ram, 0);
        debugRoomTownArea001(ram);
        g_debugRoomOpen = true;
#endif
        if (directMode >= 0 && debugStateOfMode(directMode) != 0u)
        {
            const uint32_t target = debugStateOfMode(directMode);
            ram[kDebugMode] = static_cast<uint8_t>(directMode);
            ram[kDebugSub] = static_cast<uint8_t>(directSub);
            std::memcpy(ram + kMainState, &target, 4);
            std::fprintf(stderr, "[DEBUGROOM] main loop state 6 (title) -> 0x%X (mode %d, sub %d)\n", target, directMode, directSub);
            return;
        }
        std::memcpy(ram + kMainState, &kStateDebugMenu, 4);
        std::fprintf(stderr, "[DEBUGROOM] main loop state 6 (title) -> 0xB (debug menu)\n");
    }
#endif

    void debugRoomPoll()
    {
#ifdef FALENA_DEV
        // SUIKODEN_DEBUG_ROOM is taken by suikodenDebugRoomAtLoopTop (game thread); here F8 only.
        static bool requested = false;
        static const int directMode = -1, directSub = 0;
        if (debugKeys() && IsWindowReady() && IsKeyPressed(KEY_F8))
        {
            requested = true;
            std::fprintf(stderr, "[DEBUGROOM] requested (F8): opens at the title screen\n");
        }
#if SUIKODEN_DISC_US
        if (g_debugRoomOpen && g_suikodenWatchRdram)
            debugRoomOverlayStrings(g_suikodenWatchRdram);
#endif
        if (!requested || !g_suikodenWatchRdram)
            return;
        uint32_t state = 0;
        std::memcpy(&state, g_suikodenWatchRdram + kMainState, 4);
        if (state != kStateTitle)
            return;
        requested = false;
        debugRoomSwitch(g_suikodenWatchRdram, directMode, directSub);
#endif
    }
}

// Game thread, from the game's "sleep N ticks" (0x229BD0) called at the top of the main loop
// (runtime/suikoden5_overrides.cpp): SUIKODEN_DEBUG_ROOM switches there, the first time the state
// is 6, before the title starts. Switching from the window thread once the title showed raced
// the title's own read of the state (it then waited on our value for good) or pulled the state
// from under its running task (frozen): 4 of 7 runs at 60 fps (DEVLOG "Debug room at boot").
void suikodenDebugRoomAtLoopTop(uint8_t *ram)
{
#ifdef FALENA_DEV
    if (g_bootTaken || !bootRequested())
        return;
    uint32_t state = 0;
    std::memcpy(&state, ram + kMainState, 4);
    if (state != kStateTitle)
        return;
    g_bootTaken = true;
    debugRoomSwitch(ram, g_directMode, g_directSub);
#else
    (void)ram;
#endif
}

// Window thread, once per drawn frame: hotkeys (IsKeyPressed needs the thread that polls).
void suikodenTurboPoll()
{
    debugRoomPoll();
    if (debugKeys() && IsWindowReady() && IsKeyPressed(KEY_F4))
    {
        g_toggle = !g_toggle;
        std::fprintf(stderr, "[TURBO] fast-forward %s (F4)\n", g_toggle ? "on" : "off");
    }
    // SUIKODEN_FAST_FORWARD_OFF=FLIP (probes): F4 released at game frame FLIP, as a player would.
    static const uint64_t offAt = [] {
        const char *v = suikodenSwitch(suikoden_switch::FAST_FORWARD_OFF);
        return v && v[0] ? std::strtoull(v, nullptr, 10) : 0ull;
    }();
    static bool offDone = false;
    if (offAt != 0u && !offDone && g_suikodenFlipCount.load(std::memory_order_relaxed) >= offAt)
    {
        offDone = true;
        g_toggle = false;
        std::fprintf(stderr, "[TURBO] fast-forward off (SUIKODEN_FAST_FORWARD_OFF)\n");
    }
    updateSpeed();
}

// Each game pad read (runtime/suikoden5_overrides.cpp): `buttons` is the real input,
// active-high in libpad2 bit order (START 0x0008, CROSS 0x4000). Returns what the game sees.
uint16_t suikodenSkipFilter(uint16_t buttons)
{
    // Battle speed: L2 (0x0100) cycles x1, x2, x3 in battles and does not reach the game there.
    {
        constexpr uint16_t kL2 = 0x0100u;
        static bool l2Down = false;
        const bool l2 = (buttons & kL2) != 0u;
        if (inBattle())
        {
            if (l2 && !l2Down)
            {
                const int next = g_battleSpeed.load(std::memory_order_relaxed) % 3 + 1;
                g_battleSpeed.store(next, std::memory_order_relaxed);
                // The battle menu's own row shows the speed (runtime/suikoden5_battle_hint.cpp); the
                // window message (the user took it for a debug message) only without that row.
                static const bool rowOn = [] {
                    const char *v = suikodenSwitch(suikoden_switch::BATTLE_HINT);
                    return !(v && (v[0] == '0' || v[0] == 'w'));
                }();
                if (!rowOn)
                    toast(suikodenTr(next == 1 ? "Battle speed: normal" : (next == 2 ? "Battle speed: x2" : "Battle speed: x3")));
                std::fprintf(stderr, "[BATTLE] speed x%d (buttons %04x)\n", next, unsigned(buttons));
                const char value[2] = {char('0' + next), 0};
                suikodenWriteSettingValue(suikoden_switch::BATTLE_SPEED.name, next == 1 ? "" : value);
            }
            buttons = static_cast<uint16_t>(buttons & ~kL2);
        }
        l2Down = l2;
    }
    // Off by default since 2026-11-24 (user decision: an instant per-command skip is a later
    // item, ROADMAP); Start then reaches the game directly. SUIKODEN_SKIP=1 (or a
    // SUIKODEN_SKIP_TEST) turns the hold-Start skip on.
    static const bool enabled = [] {
        const char *v = suikodenSwitch(suikoden_switch::SKIP);
        const char *t = suikodenSwitch(suikoden_switch::SKIP_TEST);
        return (v && v[0] == '1') || (t && t[0]);
    }();
    if (!enabled)
        return buttons;
    constexpr uint16_t kStart = 0x0008u, kCross = 0x4000u;
    static const int holdMs = suikodenSwitchInt(suikoden_switch::SKIP_HOLD_MS, 3000, 0, 10000);
    // SUIKODEN_SKIP_TEST=FIRST,COUNT (probes): Start held from filter call FIRST for COUNT calls
    // (the filter runs ~6 times per game pad read).
    static const std::pair<uint64_t, uint64_t> test = [] {
        const char *v = suikodenSwitch(suikoden_switch::SKIP_TEST);
        if (!v || !v[0])
            return std::pair<uint64_t, uint64_t>{0, 0};
        char *end = nullptr;
        const uint64_t first = std::strtoull(v, &end, 10);
        const uint64_t count = (end && *end == ',') ? std::strtoull(end + 1, nullptr, 10) : 0;
        return std::pair<uint64_t, uint64_t>{first, count};
    }();
    const bool testHeld = test.second != 0u && g_skip.reads >= test.first && g_skip.reads < test.first + test.second;
    const bool held = startHeld() || (buttons & kStart) != 0u || testHeld;
    const auto now = std::chrono::steady_clock::now();
    buttons = static_cast<uint16_t>(buttons & ~kStart);
    ++g_skip.reads;
    if (held && !g_skip.startDown)
    {
        g_skip.startDown = true;
        g_skip.since = now;
    }
    else if (!held && g_skip.startDown)
    {
        g_skip.startDown = false;
        if (g_skip.skipping)
        {
            g_skip.skipping = false;
            std::fprintf(stderr, "[SKIP] off\n");
        }
        else
        {
            // A short press: deliver Start now, long enough for the game to see it. The filter
            // runs more often than the game samples the pad; 3 reads were missed (start-tap-1031).
            g_skip.releasePresses = 8;
            g_skip.releaseUntil = now + std::chrono::milliseconds(150);
            static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::SKIP_LOG); return v && v[0] == '1'; }();
            if (log)
                std::fprintf(stderr, "[SKIP] short Start press delivered at filter read %llu\n", (unsigned long long)g_skip.reads);
        }
    }
    if (g_skip.startDown && !g_skip.skipping && now - g_skip.since >= std::chrono::milliseconds(holdMs))
    {
        g_skip.skipping = true;
        std::fprintf(stderr, "[SKIP] on: fast-forward and Cross on every other pad read\n");
    }
    if (g_skip.releasePresses > 0 || now < g_skip.releaseUntil)
    {
        if (g_skip.releasePresses > 0)
            --g_skip.releasePresses;
        buttons = static_cast<uint16_t>(buttons | kStart);
    }
    // Cross 100 ms down, 100 ms up (host time): the game samples the pad about once per frame
    // while this filter runs ~6 times per sample, so read-counted pulses were too short.
    if (g_skip.skipping)
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_skip.since).count();
        if ((ms / 100) % 2 == 0)
            buttons = static_cast<uint16_t>(buttons | kCross);
    }
    g_holdSinceNs.store(g_skip.startDown && !g_skip.skipping
                            ? std::chrono::duration_cast<std::chrono::nanoseconds>(g_skip.since.time_since_epoch()).count()
                            : 0,
                        std::memory_order_relaxed);
    // Last input device, for the battle hint's button name (runtime/suikoden5_battle_hint.cpp).
    {
        extern std::atomic<int> g_suikodenInputDevice;
        if (GetKeyPressed() != 0)
            g_suikodenInputDevice.store(0, std::memory_order_relaxed);
        if (IsGamepadAvailable(0))
        {
            bool used = GetGamepadButtonPressed() != GAMEPAD_BUTTON_UNKNOWN;
            for (int axis = 0; axis < 4 && !used; ++axis)
                used = std::fabs(GetGamepadAxisMovement(0, axis)) > 0.5f;
            if (used)
            {
                std::string name = GetGamepadName(0) ? GetGamepadName(0) : "";
                for (char &c : name)
                    c = char(std::tolower(static_cast<unsigned char>(c)));
                const bool playstation = name.find("dualsense") != std::string::npos || name.find("dualshock") != std::string::npos ||
                                         name.find("ps4") != std::string::npos || name.find("ps5") != std::string::npos ||
                                         name.find("playstation") != std::string::npos || name.find("sony") != std::string::npos ||
                                         name.find("wireless controller") != std::string::npos;
                g_suikodenInputDevice.store(playstation ? 2 : 1, std::memory_order_relaxed);
            }
        }
    }
    updateSpeed();
    return buttons;
}

// The top-right speed label (runtime-integration.cmake): none for the battle speed, which has
// its own hint box (suikodenBattleHintDraw).
const char *suikodenBattleSpeedLabel()
{
    return nullptr;
}

// Battle hint (user request): in battles, a small box showing "L2  Speed x1" (x2, x3). Placed
// at the right edge of the game's 4:3 UI layer (centred in widescreen), just above the bottom
// message bar: the command menu is top left, the party top right, the enemies bottom left, and the
// victory screen's message bar runs along the bottom (play-battle-1509 recording: the first version
// sat on that bar). Drawn like the game's windows: translucent brown with a vertical gradient, a
// dark outline and a gold double frame. dst is the game picture's rectangle in the window.
// SUIKODEN_BATTLE_HINT=0 hides it.
// Battle speed hint icon (user mockup, 2026-11-26): the hint box is a row of the battle's own
// menu (runtime/suikoden5_battle_hint.cpp), which publishes its position in the game's 4:3 layout
// every frame it is updated; the window draws the device's button glyph (Kenney Input Prompts,
// CC0, runtime/suikoden5_prompt_icons.inc) on the box's left part, mapped like the 2D layer
// (narrowed in widescreen, suikodenHudLayoutX). Hidden when no update came for 3 game frames.
std::atomic<uint32_t> g_suikodenHintIconX{0}, g_suikodenHintIconY{0}; // float bits, layout coords
std::atomic<uint64_t> g_suikodenHintIconFlip{0};                       // frame of the last update

namespace
{
#include "suikoden5_prompt_icons.inc"
}

float suikodenHudLayoutX(float x); // runtime/suikoden5_widescreen_hud.cpp
int suikodenPromptDevice();

namespace
{
    void drawHintIcon(float x, float y, float width, float height)
    {
        const uint64_t last = g_suikodenHintIconFlip.load(std::memory_order_relaxed);
        if (last == 0u || g_suikodenFlipCount.load(std::memory_order_relaxed) > last + 3u || width <= 0.0f || height <= 0.0f)
            return;
        // Icons cropped to their visible pixels (the glyphs sit in padded 128x128 canvases).
        static Texture2D icons[3] = {};
        static Rectangle crops[3] = {};
        static bool loaded = false;
        if (!loaded)
        {
            loaded = true;
            const struct
            {
                const unsigned char *data;
                int size;
            } files[3] = {{kPromptKeyboardShift, int(sizeof(kPromptKeyboardShift))},
                          {kPromptXboxLt, int(sizeof(kPromptXboxLt))},
                          {kPromptPlayStationL2, int(sizeof(kPromptPlayStationL2))}};
            for (int i = 0; i < 3; ++i)
            {
                Image image = LoadImageFromMemory(".png", files[i].data, files[i].size);
                if (!image.data)
                    continue;
                ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
                const auto *px = static_cast<const unsigned char *>(image.data);
                int x0 = image.width, y0 = image.height, x1 = -1, y1 = -1;
                for (int py = 0; py < image.height; ++py)
                    for (int qx = 0; qx < image.width; ++qx)
                        if (px[(py * image.width + qx) * 4 + 3] > 8)
                            x0 = std::min(x0, qx), y0 = std::min(y0, py), x1 = std::max(x1, qx), y1 = std::max(y1, py);
                crops[i] = x1 >= x0 ? Rectangle{float(x0), float(y0), float(x1 - x0 + 1), float(y1 - y0 + 1)}
                                    : Rectangle{0, 0, float(image.width), float(image.height)};
                icons[i] = LoadTextureFromImage(image);
                GenTextureMipmaps(&icons[i]);
                SetTextureFilter(icons[i], TEXTURE_FILTER_TRILINEAR);
                UnloadImage(image);
            }
        }
        const int device = std::clamp(suikodenPromptDevice(), 0, 2);
        const Texture2D &icon = icons[device];
        if (icon.id == 0)
            return;
        float lx, ly;
        const uint32_t bx = g_suikodenHintIconX.load(std::memory_order_relaxed), by = g_suikodenHintIconY.load(std::memory_order_relaxed);
        std::memcpy(&lx, &bx, 4);
        std::memcpy(&ly, &by, 4);
        // Box: 32 layout lines high, text from x 54 (runtime/suikoden5_battle_hint.cpp). The
        // glyph ends 5 before the text, centred on the box; the wide Shift key a little lower
        // than the pad triggers (SUIKODEN_HINT_ICON=RIGHT,H overrides both for tuning).
        float iconRight = 49.0f, h = device == 0 ? 15.0f : 19.0f;
        if (const char *v = suikodenSwitch(suikoden_switch::HINT_ICON); v[0])
            std::sscanf(v, "%f,%f", &iconRight, &h);
        const Rectangle &src = crops[device];
        const float w = h * src.width / src.height;
        const float sx = width / 640.0f, sy = height / 448.0f;
        const float left = suikodenHudLayoutX(lx + iconRight - w), right = suikodenHudLayoutX(lx + iconRight);
        const Rectangle dst{x + left * sx, y + (ly + 16.0f - h * 0.5f) * sy, (right - left) * sx, h * sy};
        DrawTexturePro(icon, src, dst, Vector2{0, 0}, 0.0f, WHITE);
    }

    // SUIKODEN_WINDOW_SHOT=FLIP[:FLIP...]: PNG of the whole window (game picture and window
    // overlays) at those game frames, into SUIKODEN_VRAM_DUMP_DIR (probe captures only hold the
    // game's picture; PrintWindow cannot read the OpenGL window).
    void windowShot()
    {
        static std::vector<uint64_t> flips = [] {
            std::vector<uint64_t> out;
            if (const char *v = suikodenSwitch(suikoden_switch::WINDOW_SHOT); v[0])
                for (const char *p = v; *p;)
                {
                    out.push_back(std::strtoull(p, nullptr, 10));
                    while (*p && *p != ':')
                        ++p;
                    if (*p == ':')
                        ++p;
                }
            return out;
        }();
        if (flips.empty())
            return;
        const uint64_t now = g_suikodenFlipCount.load(std::memory_order_relaxed);
        if (now < flips.front())
            return;
        const uint64_t at = flips.front();
        flips.erase(flips.begin());
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        const std::string path = std::string(dir && *dir ? dir : ".") + "/window-" + std::to_string(at) + ".png";
        rlDrawRenderBatchActive(); // queued draws reach the back buffer first (black otherwise)
        Image image = LoadImageFromScreen();
        ExportImage(image, path.c_str());
        UnloadImage(image);
        std::fprintf(stderr, "[WINDOWSHOT] frame %llu -> %s\n", static_cast<unsigned long long>(now), path.c_str());
    }
}

void suikodenBattleHintDraw(float x, float y, float width, float height)
{
    drawHintIcon(x, y, width, height);
    windowShot();
}

// Settings model (runtime/suikoden5_menu.cpp: the PC Settings page and the debug overlay).
int suikodenBattleSpeed()
{
    return g_battleSpeed.load(std::memory_order_relaxed);
}
void suikodenSetBattleSpeed(int speed)
{
    g_battleSpeed.store(speed < 1 ? 1 : (speed > 3 ? 3 : speed), std::memory_order_relaxed);
}

// Input device last used: 0 keyboard, 1 gamepad (Xbox-style names), 2 PlayStation gamepad. Before
// any input: a connected gamepad counts as used (its type by name), else the keyboard.
std::atomic<int> g_suikodenInputDevice{-1};
std::atomic<int> g_suikodenPromptStyle{[] {
    const char *v = suikodenSwitch(suikoden_switch::BUTTON_PROMPTS);
    if (!v || !v[0])
        return -1;
    return v[0] == 'k' ? 0 : (v[0] == 'p' ? 2 : (v[0] == 'x' ? 1 : -1));
}()};
void suikodenSetPromptStyle(int style)
{
    g_suikodenPromptStyle.store(style, std::memory_order_relaxed);
}
// The device whose button names and icons are shown: 0 keyboard, 1 Xbox/other pad, 2
// PlayStation pad. SUIKODEN_BUTTON_PROMPTS (PC Settings "Button prompts"): xbox, playstation or
// keyboard forces it; empty (Auto) follows the last device used, else the first pad's name.
int suikodenPromptDevice()
{
    const int forced = g_suikodenPromptStyle.load(std::memory_order_relaxed);
    int device = forced >= 0 ? forced : g_suikodenInputDevice.load(std::memory_order_relaxed);
    if (device < 0)
    {
        device = 0;
        if (IsWindowReady() && IsGamepadAvailable(0))
        {
            std::string name = GetGamepadName(0) ? GetGamepadName(0) : "";
            for (char &c : name)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            device = name.find("dualsense") != std::string::npos || name.find("dualshock") != std::string::npos ||
                             name.find("wireless controller") != std::string::npos || name.find("sony") != std::string::npos
                         ? 2
                         : 1;
        }
    }
    return device;
}

const char *suikodenL2Name()
{
    const int device = suikodenPromptDevice();
    return device == 2 ? "L2" : (device == 1 ? "LT" : "Shift");
}
