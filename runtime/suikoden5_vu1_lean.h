// Shared pieces of the lean VU1 run loop (tools/cmake/vu1-lean.cmake) and of the
// generated VU1 blocks (tools/vu1/vu1_blocks.py, DEVLOG "VU1 block translation").
//
// The lean loop and every generated block use these functions for timing
// (due cycles, commits, advancing), for the generic instruction paths and for
// the end-of-pair bookkeeping (VF0/VI0, PC and branch delay, E/D/T bits), so
// both follow exactly the interpreter's rules. Requires the patched
// runtime/ps2_vu1.h that befriends SuikodenVu1Lean.
#pragma once

#include "suikoden5_vu1_upper.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#if defined(_MSC_VER)
#define SUIKODEN_VU1_FORCEINLINE __forceinline
#else
#define SUIKODEN_VU1_FORCEINLINE inline __attribute__((always_inline))
#endif

class GS;
class PS2Memory;

extern std::unordered_map<uint64_t, uint64_t> *g_suikodenVu1Fallbacks;
// Diagnostics (suikoden_vu1_replay --fallbacks): pairs executed and cycles
// visited by advanceTo, when set.
extern uint64_t *g_suikodenVu1PairCount;

struct SuikodenVu1Lean
{
    struct Ctx
    {
        uint8_t *vuData = nullptr;
        uint32_t dataSize = 0;
        GS *gs = nullptr;
        PS2Memory *memory = nullptr;
        uint64_t budgetEnd = 0;
    };

    // Block results: continue at the new PC, program ended, or stop the run
    // (budget reached, stop requested).
    enum Result : int
    {
        Continue = 0,
        Ended = 1,
        Stop = 2
    };
    using BlockFn = int (*)(VU1Interpreter &, Ctx &);

    // The interpreter's decoding of one pair (describePair), as constants for
    // the generated blocks.
    struct PairInfo
    {
        uint8_t eBit, dBit, tBit, branch, shadow;
        uint8_t vfCount;
        uint8_t vfReg[4], vfLanes[4];
        uint16_t viRead;
        uint8_t accRead;
        uint8_t waitFdiv, efu, waitP, xgkick;
        uint8_t lowerVfReg, lowerVfLanes, lowerVfLatency;
        uint8_t upperVfReg, upperVfLanes, upperVfLatency;
        uint16_t viWrite;
        uint8_t viLatency;
        uint8_t accWrite;
        uint8_t firstVi;
        uint8_t delaysBranch;
    };

    // Generated block bodies (private/generated/vu1/suikoden_vu1_blocks.cpp).
    template <uint32_t Id>
    static int block(VU1Interpreter &v, Ctx &c);

    static inline int unitIndex(const VU1Interpreter &v) { return v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0; }

    // Earliest cycle after m_cycle at which a queued flag/Q/P/store entry
    // commits (cached minDue); every cycle while XGKICK transfers.
    static inline uint64_t nextDueCycle(VU1Interpreter &v, uint64_t limit)
    {
        if (v.m_xgkick.active)
            return v.m_cycle + 1u;
        return std::min(limit, std::max(g_suikodenVu1Queues[unitIndex(v)].minDue, v.m_cycle + 1u));
    }

    // commitReadyPipelines() restricted to the queues the lean loop uses (the
    // VF/VI/ACC write queues stay empty); same order and effects. Flag and store
    // entries are taken from the push-order rings (ready order; slot order within
    // a cycle). Nothing to do before minDue.
    static inline void commit(VU1Interpreter &v)
    {
        const int unit = unitIndex(v);
        SuikodenVu1Queues &q = g_suikodenVu1Queues[unit];
        if (v.m_cycle < q.minDue)
            return;
        VU1State &s = v.m_state;
        uint8_t &flagMask = g_suikodenVu1FlagMask[unit];
        while (q.flagCount)
        {
            const uint8_t slot = q.flagRing[q.flagHead];
            auto &entry = v.m_flagPipeline[slot];
            if (entry.readyCycle > v.m_cycle)
                break;
            q.flagHead = static_cast<uint8_t>((q.flagHead + 1u) & 7u);
            --q.flagCount;
            flagMask = static_cast<uint8_t>(flagMask & ~(1u << slot));
            if (entry.writesMac)
                s.mac = entry.mac;
            if (entry.writesStatus)
            {
                const uint32_t current = entry.status & 0xFu;
                s.status = (s.status & 0xFF0u) | current | ((current | entry.extraSticky) << 6);
            }
            if (entry.writesSticky)
                s.status = (s.status & 0x03Fu) | (entry.status & 0xFC0u);
            if (entry.writesClip)
                s.clip = entry.clip;
            entry = {};
        }
        if (v.m_fdiv.valid && v.m_fdiv.readyCycle <= v.m_cycle)
        {
            s.q = v.m_fdiv.value;
            const uint32_t currentDi = v.m_fdiv.statusDi & 0x30u;
            s.status = (s.status & 0xFCFu) | currentDi | (currentDi << 6);
            v.m_fdiv = {};
        }
        for (auto &entry : v.m_efu)
        {
            if (entry.valid && entry.readyCycle <= v.m_cycle)
            {
                s.p = entry.value;
                entry = {};
            }
        }
        uint8_t &storeMask = g_suikodenVu1StoreMask[unit];
        while (q.storeCount)
        {
            const uint8_t slot = q.storeRing[q.storeHead];
            auto &store = v.m_storePipeline[slot];
            if (store.readyCycle > v.m_cycle)
                break;
            q.storeHead = static_cast<uint8_t>((q.storeHead + 1u) & 7u);
            --q.storeCount;
            storeMask = static_cast<uint8_t>(storeMask & ~(1u << slot));
            if (v.m_activeVuData && store.address + 16u <= v.m_activeVuDataSize)
            {
                uint32_t oldWords[4]{};
                std::memcpy(oldWords, v.m_activeVuData + store.address, sizeof(oldWords));
                for (uint32_t component = 0; component < 4u; ++component)
                {
                    if ((store.laneMask & (1u << (3u - component))) != 0u)
                        oldWords[component] = store.words[component];
                }
                std::memcpy(v.m_activeVuData + store.address, oldWords, sizeof(oldWords));
            }
            store = {};
        }
        SuikodenVu1Upper::recomputeMinDue(v);
    }

    // Same effect as advanceOneCycle() up to target, visiting only cycles
    // where something commits or XGKICK transfers.
    static inline void advanceTo(VU1Interpreter &v, uint64_t target)
    {
        while (v.m_cycle < target)
        {
            // nextDueCycle() always lies in [m_cycle + 1, target].
            v.m_cycle = target == v.m_cycle + 1u ? target : nextDueCycle(v, target);
            if (g_suikodenVu1PairCount)
            {
                ++g_suikodenVu1PairCount[1];
                if (v.m_xgkick.active)
                    ++g_suikodenVu1PairCount[2];
            }
            commit(v);
            if (v.m_xgkick.active)
                v.progressXgkick();
        }
        v.m_state.cycles = v.m_cycle;
    }

    static inline void upperGeneric(VU1Interpreter &v, uint32_t upper)
    {
        if (g_suikodenVu1Fallbacks)
            ++(*g_suikodenVu1Fallbacks)[upper];
        v.execUpper(upper);
        SuikodenVu1Upper::resyncFlagMask(v);
    }

    static inline void lowerGeneric(VU1Interpreter &v, Ctx &c, uint32_t lower, uint32_t upper)
    {
        if (g_suikodenVu1Fallbacks)
            ++(*g_suikodenVu1Fallbacks)[0x100000000ull | lower];
        v.execLower(lower, c.vuData, c.dataSize, *c.gs, c.memory, upper);
        SuikodenVu1Upper::resyncFlagMask(v);
    }

    // End of a pair: VF0/VI0, PC and branch delay, E/D/T bits, one cycle.
    // Returns true when the program ended.
    static SUIKODEN_VU1_FORCEINLINE bool pairTail(VU1Interpreter &v, uint32_t codeSize, bool dBit, bool tBit, bool branchPipeline, bool eBit)
    {
        VU1State &s = v.m_state;
        if (g_suikodenVu1PairCount)
            ++g_suikodenVu1PairCount[0];
        s.vf[0][0] = 0.0f;
        s.vf[0][1] = 0.0f;
        s.vf[0][2] = 0.0f;
        s.vf[0][3] = 1.0f;
        s.vi[0] = 0;

        uint32_t nextPc = s.pc + 8u;
        if (nextPc >= codeSize)
            nextPc = 0u;
        s.pc = nextPc;
        if (s.branchPending)
        {
            if (s.branchDelay == 0u)
            {
                s.pc = s.branchTarget & v.microAddressMask();
                s.branchPending = false;
            }
            else
            {
                --s.branchDelay;
            }
        }

        bool programEnded = false;
        const bool dHalt = dBit && s.dBitEnabled;
        const bool tHalt = tBit && s.tBitEnabled;
        const bool haltBit = dHalt || tHalt;
        const bool haltBranch = haltBit && branchPipeline;
        if (s.haltAfterDelaySlot)
        {
            s.stoppedByD = v.m_pendingHaltD;
            s.stoppedByT = v.m_pendingHaltT;
            programEnded = true;
        }
        else if (s.ebit)
            programEnded = true;
        else if (haltBit && !haltBranch)
        {
            s.stoppedByD = dHalt;
            s.stoppedByT = tHalt;
            programEnded = true;
        }
        else if (eBit)
            s.ebit = true;
        else if (haltBranch)
        {
            s.haltAfterDelaySlot = true;
            v.m_pendingHaltD = dHalt;
            v.m_pendingHaltT = tHalt;
        }

        advanceTo(v, v.m_cycle + 1u);
        return programEnded;
    }

    // One pair of a generated block: the lean loop's pair body with the
    // decoding fixed at compile time (L, U and the constant PairInfo). Same
    // steps in the same order: budget/stop check, stall until ready, execute
    // (I bit, shadowed upper result, or upper then lower), VI truncation,
    // ready marking, branch VI backup, pair tail.
    template <uint32_t L, uint32_t U>
    static SUIKODEN_VU1_FORCEINLINE int step(VU1Interpreter &v, Ctx &c, const PairInfo &p)
    {
        if (v.m_cycle >= c.budgetEnd || v.m_stopRequested)
            return Stop;
        VU1State &s = v.m_state;
        for (;;)
        {
            uint64_t r = v.m_cycle;
            for (uint32_t index = 0; index < p.vfCount; ++index)
            {
                const auto &laneReady = v.m_vfReady[p.vfReg[index]];
                if (p.vfLanes[index] & 0x8u) r = std::max(r, laneReady[0]);
                if (p.vfLanes[index] & 0x4u) r = std::max(r, laneReady[1]);
                if (p.vfLanes[index] & 0x2u) r = std::max(r, laneReady[2]);
                if (p.vfLanes[index] & 0x1u) r = std::max(r, laneReady[3]);
            }
            for (uint32_t reg = 1; reg < 16u; ++reg)
                if (p.viRead & (1u << reg))
                    r = std::max(r, v.m_viReady[reg]);
            for (uint32_t lane = 0; lane < 4u; ++lane)
                if (p.accRead & (1u << (3u - lane)))
                    r = std::max(r, v.m_accReady[lane]);
            if (p.waitFdiv && v.m_fdiv.valid)
                r = std::max(r, v.m_fdiv.readyCycle);
            if (p.efu)
                r = std::max(r, v.m_efuResourceReady);
            if (p.waitP)
                for (const auto &entry : v.m_efu)
                    if (entry.valid)
                        r = std::max(r, entry.readyCycle);
            if (p.xgkick && v.m_xgkick.active)
                r = std::max(r, v.m_cycle + 1u);
            if (r <= v.m_cycle)
                break;
            if (r >= c.budgetEnd)
            {
                advanceTo(v, c.budgetEnd);
                return Stop;
            }
            advanceTo(v, r);
        }

        int32_t oldVi = 0;
        if (p.firstVi != 0u && p.delaysBranch)
            oldVi = s.vi[p.firstVi];

        auto upper = [&] {
            if (!SuikodenVu1Upper::exec<U>(v))
                upperGeneric(v, U);
        };
        auto lower = [&] {
            if (!SuikodenVu1Lower::exec<L>(v, c.vuData, c.dataSize))
                lowerGeneric(v, c, L, U);
        };
        if constexpr ((U & 0x80000000u) != 0u)
        {
            upper();
            float immediate = 0.0f;
            constexpr uint32_t bits = L;
            std::memcpy(&immediate, &bits, sizeof(immediate));
            s.i = SuikodenVu1Upper::operand(immediate);
        }
        else
        {
            if (p.shadow != 0u)
            {
                float oldVf[4]{};
                float upperVf[4]{};
                std::memcpy(oldVf, s.vf[p.shadow], sizeof(oldVf));
                upper();
                std::memcpy(upperVf, s.vf[p.shadow], sizeof(upperVf));
                std::memcpy(s.vf[p.shadow], oldVf, sizeof(oldVf));
                lower();
                std::memcpy(s.vf[p.shadow], upperVf, sizeof(upperVf));
            }
            else
            {
                upper();
                lower();
            }
        }

        v.m_viBranchBackupValid = false;
        if (p.firstVi != 0u)
            s.vi[p.firstVi] = static_cast<int16_t>(s.vi[p.firstVi]);
        if (p.lowerVfReg != 0u)
        {
            auto &laneReady = v.m_vfReady[p.lowerVfReg];
            const uint64_t at = v.m_cycle + p.lowerVfLatency;
            if (p.lowerVfLanes & 0x8u) laneReady[0] = at;
            if (p.lowerVfLanes & 0x4u) laneReady[1] = at;
            if (p.lowerVfLanes & 0x2u) laneReady[2] = at;
            if (p.lowerVfLanes & 0x1u) laneReady[3] = at;
        }
        if (p.upperVfReg != 0u)
        {
            auto &laneReady = v.m_vfReady[p.upperVfReg];
            const uint64_t at = v.m_cycle + p.upperVfLatency;
            if (p.upperVfLanes & 0x8u) laneReady[0] = at;
            if (p.upperVfLanes & 0x4u) laneReady[1] = at;
            if (p.upperVfLanes & 0x2u) laneReady[2] = at;
            if (p.upperVfLanes & 0x1u) laneReady[3] = at;
        }
        for (uint32_t reg = 1; reg < 16u; ++reg)
            if (p.viWrite & (1u << reg))
                v.m_viReady[reg] = v.m_cycle + p.viLatency;
        for (uint32_t lane = 0; lane < 4u; ++lane)
            if (p.accWrite & (1u << (3u - lane)))
                v.m_accReady[lane] = v.m_cycle + VU1Interpreter::kAccForwardLatency;
        if (p.firstVi != 0u && p.delaysBranch)
            v.recordViWriteForBranch(p.firstVi, oldVi);

        return pairTail(v, 0x4000u, p.dBit, p.tBit, p.branch, p.eBit) ? Ended : Continue;
    }

    // One line describing a pair as the interpreter decodes it (usage, latencies,
    // special cases), consumed by tools/vu1_blocks.py.
    static inline std::string describePair(VU1Interpreter &v, const uint8_t *code, uint32_t pc)
    {
        const auto d = v.decodeInstructionPair(code, pc);
        std::string out;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%08X %08X ibit=%d ebit=%d dbit=%d tbit=%d reserved=%d branch=%d shadow=%u",
                      d.lower, d.upper, d.iBit, d.eBit, d.dBit, d.tBit,
                      (d.upperUsage.reserved || d.lowerUsage.reserved) ? 1 : 0,
                      d.lowerUsage.pipeline == VU1Interpreter::PipelineBranch ? 1 : 0, d.upperVfShadowReg);
        out += buf;
        out += " vfread=";
        bool first = true;
        uint32_t reads = 0;
        uint16_t viRead = 0;
        uint8_t accRead = 0;
        for (const auto *usage : {&d.upperUsage, &d.lowerUsage})
        {
            for (uint32_t index = 0; index < usage->vfReadCount && reads < 4u; ++index, ++reads)
            {
                std::snprintf(buf, sizeof(buf), "%s%u:%u", first ? "" : ",", usage->vfRead[index].reg, usage->vfRead[index].lanes);
                out += buf;
                first = false;
            }
            viRead = static_cast<uint16_t>(viRead | (usage->viRead & 0xFFFEu));
            accRead = static_cast<uint8_t>(accRead | usage->accRead);
        }
        if (first)
            out += "-";
        const auto &lw = d.lowerUsage;
        const auto &uw = d.upperUsage;
        const bool lowerVf = lw.vfWrite.reg != 0u && d.suppressedLowerVf != lw.vfWrite.reg;
        uint32_t firstVi = 0;
        for (uint32_t reg = 1; reg < 16u; ++reg)
            if ((lw.viWrite & (1u << reg)) != 0u)
            {
                firstVi = reg;
                break;
            }
        std::snprintf(buf, sizeof(buf),
                      " viread=%X accread=%X waitfdiv=%d efu=%d waitp=%d xgkick=%d lowervf=%u:%u:%u uppervf=%u:%u:%u",
                      viRead, accRead, (lw.pipeline == VU1Interpreter::PipelineFdiv || lw.waitQ) ? 1 : 0,
                      lw.pipeline == VU1Interpreter::PipelineEfu ? 1 : 0, lw.waitP ? 1 : 0,
                      lw.pipeline == VU1Interpreter::PipelineXgkick ? 1 : 0,
                      lowerVf ? lw.vfWrite.reg : 0u, lowerVf ? lw.vfWrite.lanes : 0u,
                      lowerVf ? (lw.vfLatency != 0u ? lw.vfLatency : lw.latency) : 0u,
                      uw.vfWrite.reg, uw.vfWrite.lanes, uw.vfWrite.reg != 0u ? (uw.vfLatency != 0u ? uw.vfLatency : uw.latency) : 0u);
        out += buf;
        std::snprintf(buf, sizeof(buf), " viwrite=%X:%u accwrite=%X firstvi=%u delaysbranch=%d",
                      lw.viWrite & 0xFFFEu, lw.viLatency != 0u ? lw.viLatency : lw.latency, uw.accWrite, firstVi,
                      lw.delaysNextBranchRead ? 1 : 0);
        out += buf;
        return out;
    }
};

// Generated by tools/vu1/vu1_blocks.py (private/generated/vu1); returns the
// candidate blocks that start at pc with these first words (null when none).
struct SuikodenVu1Block
{
    uint32_t pc;
    uint32_t pairs;
    const uint32_t *words; // lower, upper of every pair
    SuikodenVu1Lean::BlockFn fn;
};
const SuikodenVu1Block *suikodenFindVu1Blocks(uint32_t pc, uint32_t lower, uint32_t upper, uint32_t &count);
