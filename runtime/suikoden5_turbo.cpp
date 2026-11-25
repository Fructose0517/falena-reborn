// Fast-forward and cutscene skip while playing (README "Fast-forward and cutscene skip").
//
// Fast-forward: hold Space, or F4 toggles it. The scheduler's speed multiplier (host-time
// deadlines compressed N times, tools/runtime-integration.cmake) becomes live:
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

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "raylib.h"

extern std::atomic<uint64_t> g_suikodenFlipCount;

namespace
{
    std::atomic<int> g_speedNow{1};
    std::atomic<bool> g_fastNow{false};
    std::atomic<bool> g_skipNow{false};
    std::atomic<int64_t> g_holdSinceNs{0}; // Start held toward a skip since (steady ns), 0 if not
    // F4 (window thread). SUIKODEN_FAST_FORWARD=1 starts with it on (probes: the same path as F4,
    // host sound muted, unlike --speed).
    std::atomic<bool> g_toggle{[] { const char *v = std::getenv("SUIKODEN_FAST_FORWARD"); return v && v[0] == '1'; }()};

    int envInt(const char *name, int fallback, int lo, int hi)
    {
        const char *v = std::getenv(name);
        const long value = v && v[0] ? std::strtol(v, nullptr, 10) : fallback;
        return static_cast<int>(value < lo ? lo : (value > hi ? hi : value));
    }

    int baseSpeed()
    {
        static const int v = envInt("SUIKODEN_SPEED", 1, 1, 16);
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
        static const int turbo = envInt("SUIKODEN_TURBO_SPEED", 3, 1, 16);
        static const int skip = envInt("SUIKODEN_SKIP_SPEED", 4, 1, 16);
        bool fast = false;
        int speed = baseSpeed();
        if (IsWindowReady())
        {
            if (g_toggle || IsKeyDown(KEY_SPACE))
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
    static const int holdMs = envInt("SUIKODEN_SKIP_HOLD_MS", 3000, 0, 10000);
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t ms = (nowNs - sinceNs) / 1000000;
    return holdMs > 0 ? std::min(1.0f, float(ms) / float(holdMs)) : 1.0f;
}

// True while the cutscene skip runs (VU1 programs skipped, tools/runtime-integration.cmake).
bool suikodenSkipActive()
{
    return g_skipNow.load(std::memory_order_relaxed);
}

// True while fast-forwarding or skipping (host audio mutes).
bool suikodenFastForwarding()
{
    return g_fastNow.load(std::memory_order_relaxed);
}

// Window thread, once per drawn frame: hotkeys (IsKeyPressed needs the thread that polls).
void suikodenTurboPoll()
{
    if (IsWindowReady() && IsKeyPressed(KEY_F4))
    {
        g_toggle = !g_toggle;
        std::fprintf(stderr, "[TURBO] fast-forward %s (F4)\n", g_toggle ? "on" : "off");
    }
    // SUIKODEN_FAST_FORWARD_OFF=FLIP (probes): F4 released at game frame FLIP, as a player would.
    static const uint64_t offAt = [] {
        const char *v = std::getenv("SUIKODEN_FAST_FORWARD_OFF");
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
    // Off by default since 2026-11-24 (user decision: an instant per-command skip is a later
    // item, ROADMAP); Start then reaches the game directly. SUIKODEN_SKIP=1 (or a
    // SUIKODEN_SKIP_TEST) turns the hold-Start skip on.
    static const bool enabled = [] {
        const char *v = std::getenv("SUIKODEN_SKIP");
        const char *t = std::getenv("SUIKODEN_SKIP_TEST");
        return (v && v[0] == '1') || (t && t[0]);
    }();
    if (!enabled)
        return buttons;
    constexpr uint16_t kStart = 0x0008u, kCross = 0x4000u;
    static const int holdMs = envInt("SUIKODEN_SKIP_HOLD_MS", 3000, 0, 10000);
    // SUIKODEN_SKIP_TEST=FIRST,COUNT (probes): Start held from filter call FIRST for COUNT calls
    // (the filter runs ~6 times per game pad read).
    static const std::pair<uint64_t, uint64_t> test = [] {
        const char *v = std::getenv("SUIKODEN_SKIP_TEST");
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
            static const bool log = [] { const char *v = std::getenv("SUIKODEN_SKIP_LOG"); return v && v[0] == '1'; }();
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
    updateSpeed();
    return buttons;
}
