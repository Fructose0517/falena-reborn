# IopMemory::allocate searched next-fit from a cursor that never moves back, so
# freeAllocation released blocks that were never reused. The game frees and
# reallocates its CRI buffers when it reloads CRI_ADXI.IRX after the intro movie;
# the second sceSifAllocIopHeap(0x41040) then ran past the 2 MiB IOP RAM.
# Search first-fit from the heap base instead (IOP sysmem allocates bottom-up).
# Also paces SPU2 AutoDMA completions; see below.
function(suikoden_patch_iop_memory iop_root)
    set(source "${iop_root}/src/emulator/core/iop_memory.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_iop_memory.cpp")
    file(READ "${source}" memory)
    suikoden_replace_once(memory
        "        uint32_t candidate = alignUp(m_heapCursor, alignment);"
        "        uint32_t candidate = alignUp(HeapBase, alignment);")
    # SPU2 AutoDMA (core ADMAS at 0x1F9001B0 / 0x1F9005B0 non-zero) is consumed at
    # playback rate: 48 kHz stereo 16-bit = 192,000 bytes/s, i.e. 192 IOP cycles per
    # byte. Completing each 2,048-byte CRI ADX transfer after words*2 cycles raised
    # an interrupt storm that kept ADX thread #18 (priority 39) running and starved
    # SSM's startup thread. Ordinary SPU2 RAM transfers keep the short delay.
    suikoden_replace_once(memory
        "        m_dmaStart = DmaStart{\n            secondCore ? kDmaSpu1Irq : kDmaSpu0Irq,\n            std::max<uint64_t>(transferWords * 2u, 64u),\n        };"
        "        uint32_t autoDmaStatus = 0u;\n        if (const auto admas = m_hardware.find(secondCore ? 0x1F9005B0u : 0x1F9001B0u); admas != m_hardware.end())\n            autoDmaStatus = admas->second & 0xFFFFu;\n        constexpr uint64_t kIopCyclesPerAutoDmaByte = 192u;\n        m_dmaStart = DmaStart{\n            secondCore ? kDmaSpu1Irq : kDmaSpu0Irq,\n            autoDmaStatus != 0u ? transferWords * 4u * kIopCyclesPerAutoDmaByte\n                                : std::max<uint64_t>(transferWords * 2u, 64u),\n        };")
    # Opt-in SPU2 access log (SUIKODEN_SPU_LOG=1): every 2 host seconds, the
    # number of SPU2 DMA starts per core (AutoDMA or not) and the most-read SPU2
    # register addresses with their current value, to see whether audio
    # streaming keeps running when the game waits on a voiced line.
    suikoden_replace_once(memory "    uint32_t IopMemory::readHardware32(uint32_t address) const\n    {\n"
        [=[    uint32_t IopMemory::readHardware32(uint32_t address) const
    {
        if (address >= Spu2Base && address < Spu2End)
            suikodenSpuLog(address, false, false, m_hardware);
        // Stopgap until SPU2 voices are emulated: the voice end flags (ENDX,
        // 0x340 per core) never set, and the game waited forever on a voiced
        // palace line (private/attempts/palace-stall-381..383). Report every
        // voice as ended (DEVLOG "Palace freeze: SPU2 voice end flags");
        // SUIKODEN_SPU_ENDX_ALL=0 restores the stored value.
        static const bool endxAll = [] { const char *v = suikodenSwitch(suikoden_switch::SPU_ENDX_ALL); return !(v && v[0] == '0'); }();
        if (endxAll && (address == 0x1F900340u || address == 0x1F900740u))
        {
            const auto stored = m_hardware.find(address);
            return (stored != m_hardware.end() ? stored->second : 0u) | 0x00FFFFFFu;
        }
]=])
    suikoden_replace_once(memory "        const bool secondCore = address == kDmaSpu1Chcr;\n"
        [=[        const bool secondCore = address == kDmaSpu1Chcr;
        {
            const auto admas = m_hardware.find(secondCore ? 0x1F9005B0u : 0x1F9001B0u);
            suikodenSpuLog(0u, true, secondCore, m_hardware, admas != m_hardware.end() && (admas->second & 0xFFFFu) != 0u);
        }
]=])
    suikoden_replace_once(memory "namespace ps2x::iop::detail\n{\n"
        [=[#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <unordered_map>

namespace
{
    template <typename Map>
    void suikodenSpuLog(uint32_t address, bool dmaStart, bool secondCore, const Map &hardware, bool autoDma = false)
    {
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::SPU_LOG); return v && v[0] == '1'; }();
        if (!enabled)
            return;
        static std::unordered_map<uint32_t, uint64_t> reads;
        static uint64_t dma[2][2] = {};
        static auto last = std::chrono::steady_clock::now();
        if (dmaStart)
            ++dma[secondCore ? 1 : 0][autoDma ? 1 : 0];
        else
            ++reads[address & ~3u];
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(2))
            return;
        last = now;
        std::multimap<uint64_t, uint32_t, std::greater<uint64_t>> ranked;
        for (const auto &[addr, count] : reads)
            ranked.emplace(count, addr);
        std::fprintf(stderr, "[SPULOG] dma core0 plain=%llu auto=%llu core1 plain=%llu auto=%llu; top reads:",
                     static_cast<unsigned long long>(dma[0][0]), static_cast<unsigned long long>(dma[0][1]),
                     static_cast<unsigned long long>(dma[1][0]), static_cast<unsigned long long>(dma[1][1]));
        int shown = 0;
        for (const auto &[count, addr] : ranked)
        {
            if (shown++ == 8)
                break;
            const auto value = hardware.find(addr);
            std::fprintf(stderr, " %08X x%llu=%08X", addr, static_cast<unsigned long long>(count),
                         value != hardware.end() ? value->second : 0u);
        }
        std::fprintf(stderr, "\n");
        reads.clear();
        std::memset(dma, 0, sizeof(dma));
    }
}

namespace ps2x::iop::detail
{
]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL memory)
        file(WRITE "${output}" "${memory}")
    endif()
    get_target_property(sources ps2_iop SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/core/iop_memory\\.cpp$")
    set_property(TARGET ps2_iop PROPERTY SOURCES "${sources}")
    target_sources(ps2_iop PRIVATE "${output}")
    target_include_directories(ps2_iop PRIVATE "${iop_root}/src/emulator/core")
endfunction()
