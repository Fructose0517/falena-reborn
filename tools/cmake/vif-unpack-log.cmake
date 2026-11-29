# Also carries the V2/V3 UNPACK lane fix below (always active).
# Opt-in VIF1 UNPACK statistics (SUIKODEN_VIF_LOG=1): every two host seconds,
# print each distinct UNPACK form (vn/vl, USN, mask, STMOD mode, CL/WL, FLG)
# with its count, NUM and VU address range, plus the current ROW registers and
# the first source words of the last unpack of that form. Diagnosis only.
function(suikoden_patch_vif_unpack_log runtime_root)
    set(source "${runtime_root}/src/lib/ps2_vif1_interpreter.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_vif1_interpreter.cpp")
    file(READ "${source}" vif)
    suikoden_replace_once(vif "#include <cstring>\n"
        [=[#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

namespace
{
    struct SuikodenUnpackStat
    {
        uint64_t count = 0;
        uint32_t minNum = 0xFFFFFFFFu, maxNum = 0;
        uint32_t minAddr = 0xFFFFFFFFu, maxAddr = 0;
        uint32_t row[4] = {};
        uint32_t mask = 0;
        uint32_t src[4] = {};
    };

    void suikodenLogUnpack(uint8_t opcode, uint16_t imm, uint32_t num, uint32_t mode, uint32_t cycle,
                           uint32_t mask, const uint32_t row[4], uint32_t vuAddr, const uint8_t *src, uint32_t srcBytes)
    {
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::VIF_LOG); return v && v[0] == '1'; }();
        if (!enabled)
            return;
        static std::mutex lock;
        static std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, SuikodenUnpackStat> stats;
        static auto last = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> guard(lock);
        const uint32_t usn = (imm >> 14) & 1u, flg = (imm >> 15) & 1u;
        SuikodenUnpackStat &stat = stats[{opcode & 0x7Fu, usn | (flg << 1), mode & 3u, cycle & 0xFFFFu}];
        ++stat.count;
        stat.minNum = std::min(stat.minNum, num);
        stat.maxNum = std::max(stat.maxNum, num);
        stat.minAddr = std::min(stat.minAddr, vuAddr);
        stat.maxAddr = std::max(stat.maxAddr, vuAddr);
        std::memcpy(stat.row, row, sizeof(stat.row));
        stat.mask = mask;
        std::memset(stat.src, 0, sizeof(stat.src));
        std::memcpy(stat.src, src, std::min<uint32_t>(srcBytes, 16u));
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(2))
            return;
        last = now;
        for (const auto &[key, s] : stats)
        {
            const uint32_t op = std::get<0>(key);
            std::fprintf(stderr,
                         "[VIFLOG] unpack vn=%u vl=%u m=%u usn=%u flg=%u mode=%u cl=%u wl=%u count=%llu num=%u..%u addr=%03X..%03X mask=%08X row=%08X,%08X,%08X,%08X src=%08X %08X %08X %08X\n",
                         (op >> 2) & 3u, op & 3u, (op >> 4) & 1u, std::get<1>(key) & 1u, std::get<1>(key) >> 1,
                         std::get<2>(key), std::get<3>(key) & 0xFFu, std::get<3>(key) >> 8,
                         static_cast<unsigned long long>(s.count), s.minNum, s.maxNum, s.minAddr, s.maxAddr, s.mask,
                         s.row[0], s.row[1], s.row[2], s.row[3], s.src[0], s.src[1], s.src[2], s.src[3]);
        }
        stats.clear();
    }
}
]=])
    suikoden_replace_once(vif
        "            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)\n            {\n                const uint8_t *srcBase = data + pos;"
        "            if (pos + totalBytes <= sizeBytes)\n                suikodenLogUnpack(opcode, imm, writeVectorCount, vif1_regs.mode, vif1_regs.cycle, vif1_regs.mask, vif1_regs.row, vuAddr, data + pos, totalBytes);\n            else\n                std::fprintf(stderr, \"[VIFLOG] truncated unpack opcode=%02X num=%u needs=%u have=%u\\n\", opcode, writeVectorCount, totalBytes, sizeBytes - pos);\n            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)\n            {\n                const uint8_t *srcBase = data + pos;")
    # Fix (not diagnostics): V2 unpacks also write Z=X and W=Y (PCSX2's
    # UNPACK_V2), and V3 unpacks write W as PCSX2's memory shows in the harbour
    # save state (V3-8/16: 0; V3-32: next source word on even vectors, 0 on odd).
    # Upstream left those lanes unchanged. Suikoden V's harbour floor uploads its UVs with V2-32 and its
    # second (overlay) texture pass reads them back from Z/W, so it read stale
    # VU memory and tiled the overlay texture ~127 times
    # (private/attempts/harbour-vu1-snap-265, snapshot 42).
    suikoden_replace_once(vif
        "                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.\n"
        [=[                    if (handledFormat && vn == 1u && vl != 3u)
                    {
                        decompressed[2] = decompressed[0];
                        decompressed[3] = decompressed[1];
                    }
                    else if (handledFormat && vn == 2u && vl != 3u)
                    {
                        // PCSX2 reference memory (harbour save state): V3-8/V3-16
                        // leave W = 0; V3-32 gives even vectors of an unpack the
                        // next source word and odd vectors 0.
                        decompressed[3] = 0u;
                        const uint8_t *next = srcVec + 12u;
                        if (vl == 0u && ((srcIndex - 1u) & 1u) == 0u && next + 4u <= data + sizeBytes)
                            std::memcpy(&decompressed[3], next, 4u);
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
]=])
    # Fix (not diagnostics): V4-5 unpacks widen each 5:5:5:1 field to 8 bits
    # (5-bit fields << 3, the alpha bit << 7) as the hardware and PCSX2 do;
    # upstream left raw 5- and 1-bit values (transformers-armada-recomp 0038).
    suikoden_replace_once(vif
        [=[                        decompressed[0] = packed & 0x1Fu;
                        decompressed[1] = (packed >> 5) & 0x1Fu;
                        decompressed[2] = (packed >> 10) & 0x1Fu;
                        decompressed[3] = (packed >> 15) & 0x01u;]=]
        [=[                        decompressed[0] = (packed & 0x1Fu) << 3;
                        decompressed[1] = ((packed >> 5) & 0x1Fu) << 3;
                        decompressed[2] = ((packed >> 10) & 0x1Fu) << 3;
                        decompressed[3] = ((packed >> 15) & 0x01u) << 7;]=])
    # Fix (not diagnostics): PATH3 masking granularity. Upstream flushed the
    # whole masked PATH3 queue at the first MSKPATH3 0. On hardware a later
    # MSKPATH3 1 takes effect at the end of the GIF packet in progress (the tag
    # with EOP=1). Suikoden V queues all of a frame's texture uploads in one
    # GIF chain of EOP packets and opens one unmask window per draw batch
    # (MSKPATH3 0 immediately followed by MSKPATH3 1), so every window must
    # release exactly one packet; flushing everything let later uploads
    # overwrite reused VRAM slots before the draws that sample them (portrait
    # textures on the harbour floor, private/attempts/harbour-path3-order-268).
    # FLUSHA while unmasked waits for PATH3, so it releases the rest.
    suikoden_replace_once(vif "#include <map>\n" "#include <map>\n#include <algorithm>\n#include <cstdlib>\n#include <functional>\n#include <vector>\n#include \"runtime/gs/ps2_gif_arbiter.h\"\n")
    suikoden_replace_once(vif
        "            if (wasMasked && !m_path3Masked)\n                flushMaskedPath3Packets();\n"
        [=[            if (wasMasked && !m_path3Masked)
            {
                std::vector<uint8_t> released;
                bool reachedEop = false;
                while (!m_path3MaskedFifo.empty() && !reachedEop)
                {
                    std::vector<uint8_t> &front = m_path3MaskedFifo.front();
                    size_t offset = 0;
                    while (offset + 16u <= front.size() && !reachedEop)
                    {
                        uint64_t tag = 0;
                        std::memcpy(&tag, front.data() + offset, sizeof(tag));
                        const uint64_t nloop = tag & 0x7FFFu;
                        const uint64_t flg = (tag >> 58) & 3u;
                        const uint64_t nreg = ((tag >> 60) & 0xFu) ? ((tag >> 60) & 0xFu) : 16u;
                        const uint64_t qwords = (flg == 0u) ? nloop * nreg : (flg == 1u) ? (nloop * nreg + 1u) / 2u : nloop;
                        offset = static_cast<size_t>(std::min<uint64_t>(front.size(), offset + 16u + qwords * 16u));
                        reachedEop = ((tag >> 15) & 1u) != 0u;
                    }
                    if (!reachedEop)
                        offset = front.size();
                    released.insert(released.end(), front.begin(), front.begin() + static_cast<std::ptrdiff_t>(offset));
                    if (offset >= front.size())
                        m_path3MaskedFifo.erase(m_path3MaskedFifo.begin());
                    else
                        front.erase(front.begin(), front.begin() + static_cast<std::ptrdiff_t>(offset));
                }
                suikodenGsRecordMarker(7u, static_cast<uint32_t>(released.size()));
                if (!g_suikodenPath3Submit)
                    g_suikodenPath3Submit = [this](const uint8_t *bytes, uint32_t count)
                    {
                        if (m_gifArbiter)
                        {
                            m_gifArbiter->submit(GifPathId::Path3, bytes, count, false);
                            m_gifArbiter->drain();
                        }
                        else if (m_gifPacketCallback)
                            m_gifPacketCallback(bytes, count);
                    };
                suikodenFlushDeferredPath3();
                if (released.size() >= 16u)
                {
                    if (suikodenPath3DeferEnabled())
                        g_suikodenDeferredPath3 = std::move(released);
                    else
                        g_suikodenPath3Submit(released.data(), static_cast<uint32_t>(released.size()));
                }
            }
]=])
    suikoden_replace_once(vif
        "            vif1_regs.mark = imm;\n            vif1_regs.stat |= (1u << 6); // MRK\n            continue;\n        }\n        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)\n        {\n"
        "            vif1_regs.mark = imm;\n            vif1_regs.stat |= (1u << 6); // MRK\n            continue;\n        }\n        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)\n        {\n            if (opcode == VIF_FLUSHA && !m_path3Masked)\n                flushMaskedPath3Packets();\n")
    suikoden_replace_once(vif
        "            if (opcode == VIF_FLUSHA && !m_path3Masked)\n"
        "            if (opcode == VIF_FLUSHA)\n                suikodenFlushDeferredPath3();\n            if (opcode == VIF_FLUSHA && !m_path3Masked)\n")
    # GS-record markers for VU1 program starts (code 3: MSCAL start PC, MSCNT ~0).
    suikoden_replace_once(vif
        "            if (m_vu1MscalCallback)\n                m_vu1MscalCallback(startPC, runTop, runItop);\n"
        "            suikodenGsRecordMarker(3u, startPC);\n            if (m_vu1MscalCallback)\n                m_vu1MscalCallback(startPC, runTop, runItop);\n")
    suikoden_replace_once(vif
        "            if (m_vu1MscntCallback)\n                m_vu1MscntCallback(runTop, runItop);\n"
        "            suikodenGsRecordMarker(3u, 0xFFFFFFFFu);\n            if (m_vu1MscntCallback)\n                m_vu1MscntCallback(runTop, runItop);\n")
    # GS-record ordering markers (tools/cmake/gs-packet-record.cmake).
    suikoden_replace_once(vif "namespace\n{\n    struct SuikodenUnpackStat"
        [=[void suikodenGsRecordMarker(uint8_t code, uint32_t value);

// Fix (not diagnostics): PATH3 arbitration after an unmask window (DEVLOG "Prince's
// cheek: PATH3 texture after the next VU1 program"). Suikoden V opens the window for
// the NEXT batch's texture just before MSCAL of the current batch. On hardware the
// texture's IMAGE transfer yields to that program's XGKICKs (PATH1 priority,
// intermittent mode), and PCSX2's GS dumps show the draws first; releasing it at
// once let a texture overwrite a slot the following draws still sample (Lyon's
// texture on the Prince's jaw at Lordlake). The released packet is held until the
// next FLUSHA (which waits for PATH3), the next window, another PATH3 submit or the
// end of the VIF1 DMA batch, so the whole batch (MSCAL and its MSCNT continuations)
// draws first, as in PCSX2's dump. SUIKODEN_PATH3_DEFER=0 restores the old order.
std::vector<uint8_t> g_suikodenDeferredPath3;
std::function<void(const uint8_t *, uint32_t)> g_suikodenPath3Submit;
bool suikodenPath3DeferEnabled()
{
    static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::PATH3_DEFER); return !(v && v[0] == '0'); }();
    return enabled;
}
void suikodenFlushDeferredPath3()
{
    if (g_suikodenDeferredPath3.empty() || !g_suikodenPath3Submit)
        return;
    std::vector<uint8_t> data;
    data.swap(g_suikodenDeferredPath3);
    g_suikodenPath3Submit(data.data(), static_cast<uint32_t>(data.size()));
}

namespace
{
    struct SuikodenUnpackStat]=])
    suikoden_replace_once(vif
        "            m_path3Masked = (imm & 0x8000u) != 0u;\n"
        "            m_path3Masked = (imm & 0x8000u) != 0u;\n            suikodenGsRecordMarker(1u, m_path3Masked ? 1u : 0u);\n")
    suikoden_replace_once(vif
        "            vif1_regs.mark = imm;\n            vif1_regs.stat |= (1u << 6); // MRK\n            continue;\n        }\n        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)\n        {\n"
        "            vif1_regs.mark = imm;\n            vif1_regs.stat |= (1u << 6); // MRK\n            continue;\n        }\n        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)\n        {\n            suikodenGsRecordMarker(2u, opcode);\n")
    # Fast UNPACK path (DEVLOG "Palace speed: UNPACK fast path"). Most palace unpacks
    # are unmasked, MODE 0, CL >= WL (skipping writes, CL 4-5 / WL 1) in V2/V3/V4-32
    # and V3/V4-8 (palace-viflog-663). There every write takes the next source vector
    # and replaces all four lanes, so the old destination, the row/column registers and
    # the per-field mask loop play no part; the generic loop still did all of that per
    # vector. Same results as the generic path, including the V3 W rule above;
    # SUIKODEN_VIF_FAST=0 turns it off.
    suikoden_replace_once(vif "void suikodenGsRecordMarker(uint8_t code, uint32_t value);\n"
        [=[void suikodenGsRecordMarker(uint8_t code, uint32_t value);

namespace
{
    template <uint32_t VN, uint32_t VL, bool ZeroExtend>
    void suikodenUnpackFast(uint8_t *vu, const uint8_t *src, const uint8_t *dataEnd, uint32_t count, uint32_t vuAddr,
                            uint32_t cl, uint32_t wl)
    {
        constexpr uint32_t components = VN + 1u;
        constexpr uint32_t bytes = VL == 0u ? 4u : (VL == 1u ? 2u : 1u);
        constexpr uint32_t stride = components * bytes;
        uint32_t block = 0u, cyclePos = 0u;
        for (uint32_t i = 0; i < count; ++i, src += stride)
        {
            uint32_t v[4];
            for (uint32_t c = 0; c < components; ++c)
            {
                if constexpr (VL == 0u)
                    std::memcpy(&v[c], src + 4u * c, 4u);
                else if constexpr (VL == 1u)
                {
                    uint16_t raw;
                    std::memcpy(&raw, src + 2u * c, 2u);
                    v[c] = ZeroExtend ? raw : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                }
                else
                    v[c] = ZeroExtend ? src[c] : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(src[c])));
            }
            if constexpr (VN == 0u)
                v[1] = v[2] = v[3] = v[0];
            else if constexpr (VN == 1u)
            {
                v[2] = v[0];
                v[3] = v[1];
            }
            else if constexpr (VN == 2u)
            {
                v[3] = 0u;
                if constexpr (VL == 0u)
                    if ((i & 1u) == 0u && src + 16u <= dataEnd)
                        std::memcpy(&v[3], src + 12u, 4u);
            }
            const uint32_t dest = (vuAddr + block * cl + cyclePos) & 0x3FFu;
            std::memcpy(vu + dest * 16u, v, 16u);
            if (++cyclePos == wl)
            {
                cyclePos = 0u;
                ++block;
            }
        }
    }

    template <uint32_t VN, uint32_t VL>
    bool suikodenUnpackFastSign(bool zeroExtend, uint8_t *vu, const uint8_t *src, const uint8_t *end, uint32_t count,
                                uint32_t vuAddr, uint32_t cl, uint32_t wl)
    {
        if (zeroExtend)
            suikodenUnpackFast<VN, VL, true>(vu, src, end, count, vuAddr, cl, wl);
        else
            suikodenUnpackFast<VN, VL, false>(vu, src, end, count, vuAddr, cl, wl);
        return true;
    }

    template <uint32_t VN>
    bool suikodenUnpackFastVl(uint32_t vl, bool zx, uint8_t *vu, const uint8_t *src, const uint8_t *end, uint32_t count,
                              uint32_t vuAddr, uint32_t cl, uint32_t wl)
    {
        switch (vl)
        {
        case 0u: return suikodenUnpackFastSign<VN, 0u>(zx, vu, src, end, count, vuAddr, cl, wl);
        case 1u: return suikodenUnpackFastSign<VN, 1u>(zx, vu, src, end, count, vuAddr, cl, wl);
        case 2u: return suikodenUnpackFastSign<VN, 2u>(zx, vu, src, end, count, vuAddr, cl, wl);
        default: return false;
        }
    }

    // Unmasked MODE 0 unpacks with CL >= WL in formats other than V4-5.
    bool suikodenUnpackFastPath(uint32_t vn, uint32_t vl, bool zx, uint8_t *vu, const uint8_t *src, const uint8_t *end,
                                uint32_t count, uint32_t vuAddr, uint32_t cl, uint32_t wl)
    {
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::VIF_FAST); return !(v && v[0] == '0'); }();
        if (!enabled)
            return false;
        switch (vn)
        {
        case 0u: return suikodenUnpackFastVl<0u>(vl, zx, vu, src, end, count, vuAddr, cl, wl);
        case 1u: return suikodenUnpackFastVl<1u>(vl, zx, vu, src, end, count, vuAddr, cl, wl);
        case 2u: return suikodenUnpackFastVl<2u>(vl, zx, vu, src, end, count, vuAddr, cl, wl);
        case 3u: return suikodenUnpackFastVl<3u>(vl, zx, vu, src, end, count, vuAddr, cl, wl);
        default: return false;
        }
    }
}
]=])
    suikoden_replace_once(vif
        "            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)\n            {\n                const uint8_t *srcBase = data + pos;"
        "            const bool suikodenFastDone = m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes && !maskEnable &&\n                                          (vif1_regs.mode & 3u) == 0u && cl >= wl &&\n                                          suikodenUnpackFastPath(vn, vl, zeroExtend, m_vu1Data, data + pos, data + sizeBytes,\n                                                                 writeVectorCount, vuAddr, cl, wl);\n            if (!suikodenFastDone && m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)\n            {\n                const uint8_t *srcBase = data + pos;")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL vif)
        file(WRITE "${output}" "${vif}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/ps2_vif1_interpreter\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
