// Our own on-screen text in the game's language (runtime/suikoden5_i18n.h; DEVLOG "Our text in
// five languages").
#include "suikoden5_i18n.h"
#include "suikoden5_disc.h"
#include "suikoden5_switch.h"

#include <cstdint>
#include <cstdio>
#include <string_view>
#include <unordered_map>

extern uint8_t *g_suikodenWatchRdram; // EE RAM, set by runtime/suikoden5_diagnostics.cpp

namespace
{
    struct Row
    {
        const char *english;
        const char *text[4]; // French, Italian, German, Spanish (Latin-1)
    };
    const Row kRows[] = {
#include "suikoden5_i18n.inc"
    };

    const std::unordered_map<std::string_view, const Row *> &rows()
    {
        static const std::unordered_map<std::string_view, const Row *> map = [] {
            std::unordered_map<std::string_view, const Row *> m;
            for (const Row &r : kRows)
                m.emplace(r.english, &r);
            return m;
        }();
        return map;
    }
}

int suikodenLanguage()
{
    // SUIKODEN_TEXT_LANGUAGE=1..4 (experimental) also makes the US game use those system texts.
    static const int forced = [] {
        const char *v = suikodenSwitch(suikoden_switch::TEXT_LANGUAGE);
        return v && v[0] >= '1' && v[0] <= '4' && v[1] == 0 ? v[0] - '0' : -1;
    }();
    if (forced >= 0)
        return forced;
    if constexpr (s5disc::kUs)
        return 0;
    else
    {
        // The European language getter returns this byte (gp+0x4FFC; DEVLOG "Our text in five
        // languages"); 0 until the player picks a language at boot.
        const uint8_t *ram = g_suikodenWatchRdram;
        const int language = ram ? ram[s5disc::kLanguageByte] : 0;
        return language <= 4 ? language : 0;
    }
}

std::string suikodenTr(const std::string &english)
{
    const int language = suikodenLanguage();
    if (language == 0)
        return english;
    const auto it = rows().find(english);
    if (it == rows().end() || !it->second->text[language - 1][0])
        return english;
    return it->second->text[language - 1];
}

std::string suikodenTrf(const char *englishFormat, long long value)
{
    const std::string format = suikodenTr(englishFormat);
    char text[256];
    std::snprintf(text, sizeof(text), format.c_str(), value);
    return text;
}
