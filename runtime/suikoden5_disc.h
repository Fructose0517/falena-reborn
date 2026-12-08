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

    // US addresses are the source keys. No fallbacks on another disc.
    consteval uint32_t A(uint32_t us) { return kUs ? us : detail::map(us, detail::kAddresses); }
    // Offsets are signed 16-bit guest immediates, represented here as uint32_t addends.
    consteval uint32_t G(uint32_t usGpOffset) { return kUs ? usGpOffset : detail::map(usGpOffset, detail::kGpOffsets); }
}
