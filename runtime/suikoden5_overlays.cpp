// Dispatch into Suikoden V's code overlays (OVL/*.ROM, README "Overlays").
//
// All 17 overlays load at 0x00A51600 and start with a Metrowerks "MWo3" header
// (magic at 0x00A51600 itself) whose word +0x04 is the overlay's id (tools/overlays.py). Each translated
// overlay has its own function table (private/generated-ovl/<stem>, from
// tools/project.py recompile-overlay). The patched PS2Runtime::hasFunction and
// lookupFunction (tools/runtime-integration.cmake) ask this file for addresses the
// main table does not cover; the table is chosen by the id in guest RAM, so the
// code that runs is always the code of the overlay currently loaded.
#include "ps2_runtime.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct SuikodenOverlayTable
{
    uint32_t id;
    const uint32_t *base;
    const uint32_t *end;
    PS2Runtime::RecompiledFunction *table;
    const char *name;
};

// File scope: externs inside an anonymous namespace get internal linkage (C7631).
#include "overlay_tables.inc"

namespace
{
    constexpr uint32_t kOverlayLoad = 0x00A51600u;
    constexpr uint32_t kOverlayLimit = 0x00AE4080u; // main ELF "heap" section
    constexpr uint32_t kMagic = 0x336F574Du;        // "MWo3"

    std::atomic<uint32_t> g_lastReported{0xFFFFFFFFu};
}

PS2Runtime::RecompiledFunction suikodenOverlayFunction(const uint8_t *rdram, uint32_t address)
{
    if (address < kOverlayLoad || address >= kOverlayLimit || (address & 3u) != 0u || rdram == nullptr)
        return nullptr;
    uint32_t magic = 0;
    uint32_t id = 0;
    std::memcpy(&magic, rdram + kOverlayLoad, 4);
    std::memcpy(&id, rdram + kOverlayLoad + 4u, 4);
    const uint32_t key = magic == kMagic ? id : 0xFFFFFFFEu;
    if (g_lastReported.exchange(key, std::memory_order_relaxed) != key)
    {
        if (magic != kMagic)
        {
            std::fprintf(stderr, "[OVERLAY] call into 0x%08X but no MWo3 header at 0x%08X (word %08X)\n", address,
                         kOverlayLoad, magic);
            uint32_t words[16] = {};
            std::memcpy(words, rdram + kOverlayLoad - 0x10u, sizeof(words));
            std::fprintf(stderr, "[OVERLAY] words from 0x%08X:", kOverlayLoad - 0x10u);
            for (uint32_t word : words)
                std::fprintf(stderr, " %08X", word);
            uint32_t base = 0;
            std::memcpy(&base, rdram + 0x006DD2F4u, 4);
            std::fprintf(stderr, "\n[OVERLAY] *(0x006DD2F4)=0x%08X\n", base);
        }
        else
            std::fprintf(stderr, "[OVERLAY] overlay id 0x%02X loaded (first call 0x%08X)\n", id, address);
    }
    if (magic != kMagic)
        return nullptr;
    for (const SuikodenOverlayTable &overlay : g_suikodenOverlayTables)
    {
        if (overlay.table == nullptr || overlay.id != id)
            continue;
        if (address < *overlay.base || address >= *overlay.end)
            return nullptr;
        return overlay.table[(address - *overlay.base) / 4u];
    }
    return nullptr;
}
