// Reading SUIKODEN_* switches (DEVLOG "Switch registry", ROADMAP section 5). Every switch is
// declared in runtime/switches.json; tools/switches.py turns that into one constant per switch
// (suikoden5_switch_list.inc), so reading an undeclared switch does not compile:
//
//   if (suikodenSwitchIs(suikoden_switch::FPS60, "1")) ...
//   const int ms = suikodenSwitchInt(suikoden_switch::AUDIO_LATENCY_MS, 60, 0, 500);
//
// Values come from the environment, which runtime/suikoden5_settings.cpp fills from settings.ini at
// startup. Header-only: the build-copy patches of PS2Recomp include it too.
#pragma once

#include <cstdlib>
#include <cstring>

namespace suikoden_switch
{
    // player: PC Settings, settings.ini and RecompLauncher; experimental: settings.ini only;
    // system: set by the setup, the launcher, play.ps1 or tests; debug: developer diagnostics.
    enum class Tier
    {
        Player,
        Experimental,
        System,
        Debug,
    };
    struct Switch
    {
        const char *name;
        Tier tier;
    };
    struct Alias
    {
        const char *oldName; // a renamed switch's former name
        const char *name;
    };
#include "suikoden5_switch_list.inc"
}

// Debug switches count only in development builds (FALENA_DEV, tools/build-windows.ps1 -Dev);
// player builds read them as unset, so a stray settings.ini line or variable cannot change them.
#ifdef FALENA_DEV
inline constexpr bool kSuikodenDevBuild = true;
#else
inline constexpr bool kSuikodenDevBuild = false;
#endif

// The switch's value, or "" when it is not set.
inline const char *suikodenSwitch(const suikoden_switch::Switch &s)
{
    if (!kSuikodenDevBuild && s.tier == suikoden_switch::Tier::Debug)
        return "";
    const char *v = std::getenv(s.name);
    return v ? v : "";
}
// Set to anything non-empty.
inline bool suikodenSwitchSet(const suikoden_switch::Switch &s)
{
    return suikodenSwitch(s)[0] != 0;
}
// Set to exactly this value.
inline bool suikodenSwitchIs(const suikoden_switch::Switch &s, const char *value)
{
    return std::strcmp(suikodenSwitch(s), value) == 0;
}
// An integer within [lo, hi]; fallback when unset or not a number.
inline int suikodenSwitchInt(const suikoden_switch::Switch &s, int fallback, int lo, int hi)
{
    const char *v = suikodenSwitch(s);
    char *end = nullptr;
    const long n = std::strtol(v, &end, 10);
    if (!v[0] || end == v)
        return fallback;
    return n < lo ? lo : (n > hi ? hi : int(n));
}
// A number; fallback when unset or not a number.
inline float suikodenSwitchFloat(const suikoden_switch::Switch &s, float fallback)
{
    const char *v = suikodenSwitch(s);
    char *end = nullptr;
    const float f = std::strtof(v, &end);
    return !v[0] || end == v ? fallback : f;
}
