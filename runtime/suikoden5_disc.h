#pragma once

#include <array>
#include <cstdint>

namespace s5disc
{
    namespace detail
    {
        struct Mapping { uint32_t us, target; };
#include "suikoden5_disc_map.inc"

        consteval uint32_t map(uint32_t us, const auto &entries)
        {
            for (const Mapping &entry : entries)
                if (entry.us == us)
                    return entry.target;
            throw "Missing guest address in the selected disc's runtime map";
        }
    }

    inline constexpr const char *kBootElf = detail::kBootElf;
    inline constexpr bool kUs = SUIKODEN_DISC_US != 0;
    // Disc layout: sectors the voice archive (DATA.PAK COMMON/GEN5_ADX.AFS) and the movies
    // (MOVIE/*.PSS) lie after the US disc's; the files themselves are identical (tools/discs.py
    // voices_shift / movies_shift; DEVLOG "Japanese voices on the European disc").
    inline constexpr uint32_t kVoicesShift = kUs ? 0u : 273u;
    inline constexpr uint32_t kMoviesShift = kUs ? 0u : 244u;
    // The European disc's text language (0 English, 1 French, 2 Italian, 3 German, 4 Spanish):
    // the byte its language getter (US 0x36D410, a constant 0 there) reads at gp+0x4FFC (DEVLOG
    // "Our text in five languages"). Unused on the US disc.
    inline constexpr uint32_t kLanguageByte = kUs ? 0u : 0x0070306Cu;

    // US addresses are the source keys. No fallbacks on another disc.
    consteval uint32_t A(uint32_t us) { return kUs ? us : detail::map(us, detail::kAddresses); }
    // Offsets are signed 16-bit guest immediates, represented here as uint32_t addends.
    consteval uint32_t G(uint32_t usGpOffset) { return kUs ? usGpOffset : detail::map(usGpOffset, detail::kGpOffsets); }
}
