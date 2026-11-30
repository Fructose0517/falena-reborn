# Opt-in DMA chain log (SUIKODEN_DMA_LOG=1): one line per VIF1/GIF source-chain
# walk with the start tag address, final TADR, tag count, total payload bytes and
# the last tag (id, IRQ bit), so skipped chain segments can be identified.
#
# The source-chain walker also stopped after 4096 tags. Suikoden V's harbour
# frames send VIF1 chains of 4782 tags (281k qwords, ending on END), so the tail
# of every frame (including the quay texture upload) was dropped
# (private/attempts/dma-log-246). The hardware has no tag limit; keep only a
# generous guard against runaway chains.
function(suikoden_patch_dma_chain_log runtime_root)
    set(source "${runtime_root}/src/lib/ps2_memory.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ps2_memory.cpp")
    file(READ "${source}" memory)
    suikoden_replace_once(memory
        "                    const int kMaxChainTags = 4096;\n"
        "                    const int kMaxChainTags = 1 << 20;\n")
    suikoden_replace_once(memory "#include <atomic>\n" "#include <atomic>\n#include <cstdio>\n#include <cstdlib>\nvoid suikodenGsDispfbWrite(uint64_t value); // runtime/suikoden5_pgs.cpp (frame interpolation)\n")
    # The game's DISPFB1 writes end a frame for frame interpolation (DEVLOG "Frame
    # interpolation from GS packets"): in program order with the frame's GS packets.
    suikoden_replace_once(memory
        "        else if (uint64_t *reg = gsRegPtr(gs_regs, address))\n        {\n            *reg = value;\n        }\n        return;\n"
        "        else if (uint64_t *reg = gsRegPtr(gs_regs, address))\n        {\n            *reg = value;\n            if (regOff == 0x70u)\n                suikodenGsDispfbWrite(value);\n        }\n        return;\n")
    suikoden_replace_once(memory
        "            uint64_t newVal = (*reg & ~mask) | ((uint64_t)value << (off * 8));\n            *reg = newVal;\n"
        "            uint64_t newVal = (*reg & ~mask) | ((uint64_t)value << (off * 8));\n            *reg = newVal;\n            if (regOff == 0x70u && off == 0u)\n                suikodenGsDispfbWrite(newVal);\n")
    suikoden_replace_once(memory
        "                    int tagsProcessed = 0;\n"
        "                    int tagsProcessed = 0;\n                    const uint32_t suikodenChainStart = tagAddr;\n                    uint64_t suikodenLastTag = 0;\n")
    suikoden_replace_once(memory
        "                        lastTagUpper = static_cast<uint32_t>((tag >> 16) & 0xFFFFu);\n"
        "                        lastTagUpper = static_cast<uint32_t>((tag >> 16) & 0xFFFFu);\n                        suikodenLastTag = tag;\n")
    suikoden_replace_once(memory
        "                    m_ioRegisters[channelBase + 0x30] = tagAddr;\n"
        [=[                    {
                        static const bool logChains = [] { const char *v = suikodenSwitch(suikoden_switch::DMA_LOG); return v && v[0] == '1'; }();
                        if (logChains && channelBase != 0x10008000u)
                            std::fprintf(stderr, "[DMALOG] ch=%s start=%08X end=%08X tags=%d bytes=%zu last=%016llX id=%u irq=%u tie=%u asp=%u\n",
                                         channelBase == 0x10009000u ? "VIF1" : "GIF", suikodenChainStart, tagAddr, tagsProcessed,
                                         chainBuf.size(), static_cast<unsigned long long>(suikodenLastTag),
                                         static_cast<unsigned>((suikodenLastTag >> 28) & 7u), static_cast<unsigned>((suikodenLastTag >> 31) & 1u),
                                         tieEnabled ? 1u : 0u, asp);
                    }
                    m_ioRegisters[channelBase + 0x30] = tagAddr;
]=])
    suikoden_replace_once(memory
        "    const uint32_t mode = (chcr >> 2u) & 0x3u;\n    if (mode == 1u && channelBase == kSprToChannel)\n"
        [=[    const uint32_t mode = (chcr >> 2u) & 0x3u;
    {
        static const bool logSpr = [] { const char *v = suikodenSwitch(suikoden_switch::DMA_LOG); return v && v[0] == '1'; }();
        if (logSpr)
            std::fprintf(stderr, "[DMALOG] ch=%s mode=%u madr=%08X sadr=%04X qwc=%u tadr=%08X%s\n",
                         channelBase == kSprFromChannel ? "fromSPR" : "toSPR", mode,
                         m_ioRegisters[channelBase + 0x10u], m_ioRegisters[channelBase + 0x80u] & 0x3FF0u,
                         m_ioRegisters[channelBase + 0x20u] & 0xFFFFu, m_ioRegisters[channelBase + 0x30u],
                         mode != 0u && !(mode == 1u && channelBase == kSprToChannel) ? " UNSUPPORTED-MODE" : "");
    }
    if (mode == 1u && channelBase == kSprToChannel)
]=])
    # GS-record ordering markers (tools/cmake/gs-packet-record.cmake).
    suikoden_replace_once(memory "#include <atomic>\n#include <cstdio>\n"
        "#include <atomic>\n#include <cstdio>\nvoid suikodenGsRecordMarker(uint8_t code, uint32_t value);\n")
    # Masked PATH3 data is queued as one entry per EOP-terminated GIF packet (DEVLOG "60 fps:
    # the PATH3 queue"): each unmask window releases one packet (tools/cmake/vif-unpack-log.cmake),
    # and with a frame's whole texture chain in one entry every release moved the rest of the
    # chain forward (std::vector::erase), ~25% of the game thread in the throne room.
    suikoden_replace_once(memory
        "            m_path3MaskedFifo.emplace_back(data, data + sizeBytes);\n"
        [=[            for (uint32_t at = 0; at < sizeBytes;)
            {
                uint32_t end = at;
                bool eop = false;
                while (end + 16u <= sizeBytes && !eop)
                {
                    uint64_t tag = 0;
                    std::memcpy(&tag, data + end, sizeof(tag));
                    const uint64_t nloop = tag & 0x7FFFu;
                    const uint64_t flg = (tag >> 58) & 3u;
                    const uint64_t nreg = ((tag >> 60) & 0xFu) ? ((tag >> 60) & 0xFu) : 16u;
                    const uint64_t qwords = (flg == 0u) ? nloop * nreg : (flg == 1u) ? (nloop * nreg + 1u) / 2u : nloop;
                    end = static_cast<uint32_t>(std::min<uint64_t>(sizeBytes, end + 16u + qwords * 16u));
                    eop = ((tag >> 15) & 1u) != 0u;
                }
                if (!eop || end <= at)
                    end = sizeBytes;
                m_path3MaskedFifo.emplace_back(data + at, data + end);
                at = end;
            }
            suikodenGsRecordMarker(5u, sizeBytes);
]=])
    suikoden_replace_once(memory
        "    for (const auto &packet : m_path3MaskedFifo)\n"
        "    suikodenGsRecordMarker(6u, static_cast<uint32_t>(m_path3MaskedFifo.size()));\n    for (const auto &packet : m_path3MaskedFifo)\n")
    # PATH3 packet held back after an unmask window (tools/cmake/vif-unpack-log.cmake,
    # DEVLOG "Prince's cheek: PATH3 texture after the next VU1 program"): it goes out
    # before any later PATH3 data and at the end of each VIF1 DMA batch.
    suikoden_replace_once(memory "#include <atomic>\n#include <cstdio>\n"
        "#include <atomic>\n#include <cstdio>\nvoid suikodenFlushDeferredPath3();\n")
    suikoden_replace_once(memory
        "        flushMaskedPath3Packets(false);\n"
        "        suikodenFlushDeferredPath3();\n        flushMaskedPath3Packets(false);\n")
    suikoden_replace_once(memory
        "    m_pendingVif1Transfers.clear();\n\n    if (m_gifArbiter)\n        m_gifArbiter->drain();\n"
        "    m_pendingVif1Transfers.clear();\n    suikodenFlushDeferredPath3();\n\n    if (m_gifArbiter)\n        m_gifArbiter->drain();\n")
    # Opt-in VIF1 kick timing (SUIKODEN_VU1_STATS=1): every two host seconds,
    # the number of VIF1 DMA kicks and the wall time spent inside them (VIF1
    # processing, VU1 programs, XGKICK) versus outside, to size what running
    # VIF1/VU1 on a worker thread could overlap.
    suikoden_replace_once(memory
        [=[                if (autoProcessTransfers)
                {
                    processPendingTransfers();
                }]=]
        [=[                if (autoProcessTransfers)
                {
                    static const bool kickStats = [] { const char *v = suikodenSwitch(suikoden_switch::VU1_STATS); return v && v[0] == '1'; }();
                    if (kickStats && channelBase == 0x10009000u)
                    {
                        static auto windowStart = std::chrono::steady_clock::now();
                        static double insideSeconds = 0.0;
                        static uint64_t kicks = 0, largest = 0;
                        const auto begin = std::chrono::steady_clock::now();
                        processPendingTransfers();
                        const auto end = std::chrono::steady_clock::now();
                        const double inside = std::chrono::duration<double>(end - begin).count();
                        insideSeconds += inside;
                        largest = std::max<uint64_t>(largest, static_cast<uint64_t>(inside * 1e6));
                        ++kicks;
                        const double window = std::chrono::duration<double>(end - windowStart).count();
                        if (window >= 2.0)
                        {
                            std::fprintf(stderr, "[VIF1KICK] kicks=%llu inside=%.3fs outside=%.3fs largest=%lluus\n",
                                         static_cast<unsigned long long>(kicks), insideSeconds, window - insideSeconds,
                                         static_cast<unsigned long long>(largest));
                            windowStart = end;
                            insideSeconds = 0.0;
                            kicks = 0;
                            largest = 0;
                        }
                    }
                    else
                    {
                        processPendingTransfers();
                    }
                }]=])
    set(memory "#include <chrono>\n${memory}")
    # Kick follow-up (same switch): after each VIF1 kick, the first EE access
    # to a register a VIF1/VU1 worker thread would have to wait for, by class
    # and delay. Printed with [VIF1KICK].
    suikoden_replace_once(memory "uint32_t PS2Memory::readIORegister(uint32_t address)\n{\n"
        "uint32_t PS2Memory::readIORegister(uint32_t address)\n{\n    suikodenKickFollowUp(address, false);\n")
    suikoden_replace_once(memory "bool PS2Memory::writeIORegister(uint32_t address, uint32_t value)\n{\n"
        "bool PS2Memory::writeIORegister(uint32_t address, uint32_t value)\n{\n    suikodenKickFollowUp(address, true);\n")
    suikoden_replace_once(memory "#include <chrono>\n"
        [=[#include <chrono>
#include <map>
#include <string>

namespace
{
    bool g_suikodenKickArmed = false;
    std::chrono::steady_clock::time_point g_suikodenKickTime;
    std::map<std::string, std::pair<uint64_t, double>> g_suikodenKickFollow; // class -> (count, seconds)

    void suikodenKickFollowUp(uint32_t address, bool write)
    {
        if (!g_suikodenKickArmed)
            return;
        const char *kind = nullptr;
        if (address >= 0x10009000u && address < 0x10009100u)
            kind = write ? "w VIF1 channel" : "r VIF1 channel";
        else if (address == 0x1000E010u)
            kind = write ? "w D_STAT" : "r D_STAT";
        else if (address >= 0x1000A000u && address < 0x1000A100u)
            kind = write ? "w GIF channel" : "r GIF channel";
        else if (address >= 0x10008000u && address < 0x10008100u)
            kind = write ? "w VIF0 channel" : "r VIF0 channel";
        else if (address >= 0x10003C00u && address < 0x10003E00u)
            kind = write ? "w VIF1 regs" : "r VIF1 regs";
        else if (address >= 0x10003000u && address < 0x10003800u)
            kind = write ? "w GIF regs" : "r GIF regs";
        else if (address >= 0x12000000u && address < 0x12002000u)
            kind = write ? "w GS priv" : "r GS priv";
        char other[48];
        if (!kind)
        {
            std::snprintf(other, sizeof(other), "%s other %08X", write ? "w" : "r", address & 0xFFFFFFF0u);
            kind = other;
        }
        g_suikodenKickArmed = false;
        auto &entry = g_suikodenKickFollow[kind];
        ++entry.first;
        entry.second += std::chrono::duration<double>(std::chrono::steady_clock::now() - g_suikodenKickTime).count();
    }
}
]=])
    string(REPLACE [=[                        const auto end = std::chrono::steady_clock::now();
                        const double inside = std::chrono::duration<double>(end - begin).count();]=]
        [=[                        const auto end = std::chrono::steady_clock::now();
                        g_suikodenKickArmed = true;
                        g_suikodenKickTime = end;
                        const double inside = std::chrono::duration<double>(end - begin).count();]=] memory "${memory}")
    string(REPLACE [=[                            windowStart = end;
                            insideSeconds = 0.0;]=]
        [=[                            for (const auto &[kind, value] : g_suikodenKickFollow)
                                std::fprintf(stderr, "[VIF1KICK]   first after kick: %s x%llu avg %.2f ms\n", kind.c_str(),
                                             static_cast<unsigned long long>(value.first), 1000.0 * value.second / std::max<uint64_t>(1, value.first));
                            g_suikodenKickFollow.clear();
                            windowStart = end;
                            insideSeconds = 0.0;]=] memory "${memory}")
    # Reuse the source-chain buffer (DEVLOG "Palace speed: chain buffer reuse"). Each
    # VIF1/GIF chain kick copied the chain into a new vector that grew by reallocation
    # (megabytes per frame at the palace) and was freed after processing; memcpy and
    # NtFreeVirtualMemory were ~9% of the game thread (prof-palace-long-651). The
    # largest processed buffer is now kept per thread and reused, so its capacity and
    # its committed pages stay.
    suikoden_replace_once(memory
        "    bool g_suikodenKickArmed = false;\n"
        "    thread_local std::vector<uint8_t> g_suikodenChainSpare;\n    bool g_suikodenKickArmed = false;\n")
    suikoden_replace_once(memory
        "                    std::vector<uint8_t> chainBuf;\n"
        "                    std::vector<uint8_t> chainBuf = std::exchange(g_suikodenChainSpare, std::vector<uint8_t>{});\n                    chainBuf.clear();\n")
    foreach(list IN ITEMS Gif Vif0 Vif1)
        suikoden_replace_once(memory
            "    m_pending${list}Transfers.clear();\n"
            "    for (auto &suikodenDone : m_pending${list}Transfers)\n        if (suikodenDone.chainData.capacity() > g_suikodenChainSpare.capacity())\n            g_suikodenChainSpare = std::move(suikodenDone.chainData);\n    m_pending${list}Transfers.clear();\n")
    endforeach()
    suikoden_replace_once(memory "#include <map>\n#include <string>\n" "#include <map>\n#include <string>\n#include <utility>\n#include <vector>\n")
    # Widescreen 2D layer (runtime/suikoden5_widescreen_hud.cpp): VU1 packets are
    # narrowed before they reach the GIF arbiter.
    suikoden_replace_once(memory
        "    if (!data || sizeBytes < 16)\n        return;\n\n    if (pathId == GifPathId::Path3)\n"
        [=[    if (!data || sizeBytes < 16)
        return;

    static thread_local bool suikodenHudBusy = false;
    if (!suikodenHudBusy)
    {
        const std::vector<uint8_t> &suikodenExtra = suikodenWidescreenHud(const_cast<uint8_t *>(data), sizeBytes, pathId == GifPathId::Path1);
        const std::vector<uint8_t> &suikodenPreRef = suikodenWidescreenHudPre();
        if (!suikodenExtra.empty() || !suikodenPreRef.empty())
        {
            const std::vector<uint8_t> suikodenAfter = suikodenExtra; // side fades, TEX1 restore
            const std::vector<uint8_t> suikodenBefore = suikodenPreRef; // TEX1 to bilinear
            suikodenHudBusy = true;
            if (!suikodenBefore.empty())
                submitGifPacket(pathId, suikodenBefore.data(), static_cast<uint32_t>(suikodenBefore.size()), drainImmediately, false);
            submitGifPacket(pathId, data, sizeBytes, drainImmediately, path2DirectHl);
            if (!suikodenAfter.empty())
                submitGifPacket(pathId, suikodenAfter.data(), static_cast<uint32_t>(suikodenAfter.size()), drainImmediately, false);
            suikodenHudBusy = false;
            return;
        }
    }

    if (pathId == GifPathId::Path3)
]=])
    suikoden_replace_once(memory "#include <map>\n#include <string>\n"
        "#include <map>\n#include <string>\n#include <vector>\nconst std::vector<uint8_t> &suikodenWidescreenHud(uint8_t *data, uint32_t sizeBytes, bool path1);\nconst std::vector<uint8_t> &suikodenWidescreenHudPre();\n")
    target_sources(ps2_runtime PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_widescreen_hud.cpp")
    target_sources(ps2_runtime PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_widescreen_backdrop.cpp")
    # EE timers advance at every scheduler checkpoint (~3M calls/s; DEVLOG "60 fps: batched
    # EE timers"). Cycles are batched until they reach the exact distance to the next
    # enabled timer interrupt (cyclesUntilNextEeTimerInterrupt), so every interrupt is
    # raised at the same checkpoint as before and a flush below the horizon never raises
    # one; tick counts, remainders and zero-return wraps are additive, so one large step
    # leaves the same state as many small ones. Timer reads/writes, the scheduler's wait
    # and save states flush first (advanceEeTimers(0)). GIF_STAT's FQC field is still
    # cleared at the first advance after it was set, through a flag instead of a map
    # lookup per call (the cached pointer this replaces dangled after state loads, whose
    # podMap rebuilds the register map). The whole-second split is skipped for the usual
    # short intervals.
    suikoden_replace_once(memory "void PS2Memory::resetEeTimers() noexcept\n{\n    m_eeTimers = {};\n}\n"
        [=[namespace
{
    uint64_t g_suikodenTimerPending = 0u;
    uint64_t g_suikodenTimerHorizon = 0u; // 0: recompute at the next advance
    bool g_suikodenGifFqcSet = true;
}

void suikodenEeTimerBatchReset() noexcept
{
    g_suikodenTimerPending = 0u;
    g_suikodenTimerHorizon = 0u;
    g_suikodenGifFqcSet = true;
}

void PS2Memory::resetEeTimers() noexcept
{
    m_eeTimers = {};
    suikodenEeTimerBatchReset();
}
]=])
    suikoden_replace_once(memory
        [=[uint32_t PS2Memory::advanceEeTimers(uint64_t eeCycles) noexcept
{
    if (eeCycles == 0u)
    {
        return 0u;
    }
    try
    {
        m_ipu.advance(eeCycles);
        serviceIpuDma();
    }
    catch (...)
    {
    }

    constexpr uint32_t kGifStat = 0x10003020u;
    constexpr uint32_t kGifFqcMask = 0x1F000000u;
    auto gifStatIt = m_ioRegisters.find(kGifStat);
    if (gifStatIt != m_ioRegisters.end())
        gifStatIt->second &= ~kGifFqcMask;
]=]
        [=[uint32_t PS2Memory::advanceEeTimers(uint64_t eeCycles) noexcept
{
    // Upstream's IPU (hardware MPEG decoder) steps with every call, outside the timer batch
    // below: its output latency is counted in EE cycles (DEVLOG "Upstream move: EE runtime").
    if (eeCycles != 0u)
    {
        try
        {
            m_ipu.advance(eeCycles);
            if (m_ipu.outputBytes() != 0u) // (a map lookup per call otherwise; Suikoden V's movies use the
                serviceIpuDma();           // MPEG HLE, not the IPU: a zero-length fromIPU transfer waits for output)
        }
        catch (...)
        {
        }
    }
    constexpr uint32_t kGifStat = 0x10003020u;
    constexpr uint32_t kGifFqcMask = 0x1F000000u;
    if (eeCycles != 0u && g_suikodenGifFqcSet)
    {
        g_suikodenGifFqcSet = false;
        auto gifStatIt = m_ioRegisters.find(kGifStat);
        if (gifStatIt != m_ioRegisters.end())
            gifStatIt->second &= ~kGifFqcMask;
    }
    static const bool suikodenBatch = [] { const char *v = suikodenSwitch(suikoden_switch::EE_TIMER_BATCH); return !v || v[0] != '0'; }();
    if (eeCycles == 0u)
    {
        if (g_suikodenTimerPending == 0u)
            return 0u;
    }
    else
    {
        g_suikodenTimerPending += eeCycles;
        if (suikodenBatch && g_suikodenTimerPending < g_suikodenTimerHorizon)
            return 0u;
    }
    eeCycles = g_suikodenTimerPending;
    g_suikodenTimerPending = 0u;
    struct SuikodenHorizon
    {
        PS2Memory *memory;
        ~SuikodenHorizon()
        {
            g_suikodenTimerHorizon = std::min<uint64_t>(memory->cyclesUntilNextEeTimerInterrupt(), 1ull << 24);
        }
    } suikodenHorizon{this};
]=])
    suikoden_replace_once(memory
        "uint64_t PS2Memory::cyclesUntilNextEeTimerInterrupt() const noexcept\n{\n"
        "uint64_t PS2Memory::cyclesUntilNextEeTimerInterrupt() const noexcept\n{\n    const_cast<PS2Memory *>(this)->advanceEeTimers(0u);\n")
    suikoden_replace_once(memory
        "        EeTimer &timer = m_eeTimers[timerIndex];\n        switch (timerOffset)\n"
        "        advanceEeTimers(0u);\n        g_suikodenTimerHorizon = 0u;\n        EeTimer &timer = m_eeTimers[timerIndex];\n        switch (timerOffset)\n")
    suikoden_replace_once(memory
        "        const EeTimer &timer = m_eeTimers[timerIndex];\n        switch (timerOffset)\n"
        "        advanceEeTimers(0u);\n        const EeTimer &timer = m_eeTimers[timerIndex];\n        switch (timerOffset)\n")
    suikoden_replace_once(memory
        "    suikodenKickFollowUp(address, true);\n"
        "    suikodenKickFollowUp(address, true);\n    if (address == 0x10003020u)\n        g_suikodenGifFqcSet = true;\n")
    suikoden_replace_once(memory
        "        gifStat = (gifStat & ~kGifFqcMask) | (observedGifQwc << 24u);\n"
        "        gifStat = (gifStat & ~kGifFqcMask) | (observedGifQwc << 24u);\n        g_suikodenGifFqcSet = true;\n")
    suikoden_replace_once(memory
        "        const uint64_t wholeSeconds = eeCycles / kEeClockHz;\n        const uint64_t remainingCycles = eeCycles % kEeClockHz;\n"
        "        const uint64_t wholeSeconds = eeCycles < kEeClockHz ? 0u : eeCycles / kEeClockHz;\n        const uint64_t remainingCycles = eeCycles < kEeClockHz ? eeCycles : eeCycles % kEeClockHz;\n")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL memory)
        file(WRITE "${output}" "${memory}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/ps2_memory\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()

# GIF arbiter packet buffers (DEVLOG "60 fps: batched paraLLEl-GS packets"): every packet
# was copied into a freshly allocated vector; the vectors are now kept in a small
# thread-local pool and reused (heap allocations were ~4% of the game thread at the
# harbour, f60-harb-callers2-1153).
function(suikoden_patch_gif_arbiter runtime_root)
    set(source "${runtime_root}/src/lib/gs/ps2_gif_arbiter.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ps2_gif_arbiter.cpp")
    file(READ "${source}" arbiter)
    suikoden_replace_once(arbiter "#include <cstring>\n"
        "#include <cstring>\n#include <vector>\n\nnamespace\n{\n    thread_local std::vector<std::vector<uint8_t>> t_suikodenPacketPool;\n}\n")
    suikoden_replace_once(arbiter
        "    pkt.data.resize(sizeBytes);\n    std::memcpy(pkt.data.data(), data, sizeBytes);\n"
        "    if (!t_suikodenPacketPool.empty())\n    {\n        pkt.data = std::move(t_suikodenPacketPool.back());\n        t_suikodenPacketPool.pop_back();\n    }\n    pkt.data.assign(data, data + sizeBytes);\n")
    suikoden_replace_once(arbiter
        "    m_queue.clear();\n}"
        "    for (auto &pkt : m_queue)\n        if (t_suikodenPacketPool.size() < 64u && pkt.data.capacity() <= (1u << 20))\n            t_suikodenPacketPool.push_back(std::move(pkt.data));\n    m_queue.clear();\n}")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL arbiter)
        file(WRITE "${output}" "${arbiter}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/gs/ps2_gif_arbiter\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
