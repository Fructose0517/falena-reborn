# Lean VU1 run loop (DEVLOG "VU1 lean run loop"). The interpreter models every
# cycle: each vector/integer/ACC result goes through a write queue and every
# cycle scans all queues, about 110 ns per emulated cycle at the harbour.
# VF/VI/ACC reads are interlocked (calculatePairReadyCycle stalls until the
# latest write is ready), so their values equal in-order execution. The lean
# loop therefore writes those results immediately and jumps over stalls to the
# next cycle where something is due. Timing-visible state keeps the
# interpreter's own queues and commit code: MAC/status/clip flags, Q (FDIV),
# P (EFU), stores (visible to XGKICK's progressive reads) and XGKICK progress,
# stepped per cycle while a kick is active. Instruction semantics are the
# interpreter's execUpper/execLower. tests/vu1-replay.cpp checks the loop
# against the reference loop call by call (data, registers, cycle counts).
#
# g_suikodenVu1Lean selects the loop; SUIKODEN_VU1_ENGINE=reference forces the
# original one.
function(suikoden_patch_vu1_lean runtime_root)
    set(source "${runtime_root}/src/lib/vu/ps2_vu1_core.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ps2_vu1_core.cpp")
    file(READ "${source}" core)
    suikoden_replace_once(core "#include <ps2_log.h>\n"
        [=[#include <ps2_log.h>

#include "suikoden5_vu1_upper.h"
#include "suikoden5_vu1_lean.h"
#include <unordered_map>

bool g_suikodenVu1Lean = [] {
    const char *engine = suikodenSwitch(suikoden_switch::VU1_ENGINE);
    return !(engine && std::strcmp(engine, "reference") == 0);
}();
// Specialised upper instructions (runtime/suikoden5_vu1_upper.h) inside the
// lean loop; SUIKODEN_VU1_ENGINE=lean-generic keeps execUpper.
// Generated VU1 blocks (tools/vu1/vu1_blocks.py) inside the lean loop;
// SUIKODEN_VU1_BLOCKS=0 runs pair by pair.
bool g_suikodenVu1Blocks = [] {
    const char *setting = suikodenSwitch(suikoden_switch::VU1_BLOCKS);
    return !(setting && std::strcmp(setting, "0") == 0);
}();
bool g_suikodenVu1Simd = [] {
    const char *setting = suikodenSwitch(suikoden_switch::VU1_SIMD);
    return !(setting && std::strcmp(setting, "0") == 0);
}();
uint64_t *g_suikodenVu1PairCount = nullptr;
uint8_t g_suikodenVu1FlagMask[2] = {};
uint8_t g_suikodenVu1StoreMask[2] = {};
SuikodenVu1Queues g_suikodenVu1Queues[2] = {};
// Diagnostics: when set, counts upper/lower words that fell back to
// execUpper/execLower (key: 0x1'00000000 | word for lower).
std::unordered_map<uint64_t, uint64_t> *g_suikodenVu1Fallbacks = nullptr;
bool g_suikodenVu1Translated = [] {
    const char *engine = suikodenSwitch(suikoden_switch::VU1_ENGINE);
    return !(engine && std::strcmp(engine, "lean-generic") == 0);
}();
]=])
    suikoden_replace_once(core
        [=[    const uint64_t budgetEnd = m_cycle + maxCycles;
    bool programEnded = false;
    while (m_cycle < budgetEnd && !m_stopRequested)
    {
        commitReadyPipelines();]=]
        [=[    const uint64_t budgetEnd = m_cycle + maxCycles;
    bool programEnded = false;
    if (g_suikodenVu1Lean)
    {
        auto nextDueCycle = [this](uint64_t limit) { return SuikodenVu1Lean::nextDueCycle(*this, limit); };
        // Shared with the generated blocks (runtime/suikoden5_vu1_lean.h).
        SuikodenVu1Upper::resyncFlagMask(*this);
        auto leanAdvanceTo = [this](uint64_t target) { SuikodenVu1Lean::advanceTo(*this, target); };
        SuikodenVu1Lean::Ctx blockCtx;
        blockCtx.vuData = vuData;
        blockCtx.dataSize = dataSize;
        blockCtx.gs = &gs;
        blockCtx.memory = memory;
        blockCtx.budgetEnd = budgetEnd;
        // Per-pair cache keyed by (unit, pc, lower word, upper word): decoding
        // is local to the pair (decodeInstructionPair), so the entry holds the
        // decoded pair, its specialised upper function and compact read/write
        // lists for calculatePairReadyCycle/markPairWrites.
        struct LeanPair
        {
            DecodedInstructionPair d{};
            SuikodenVu1UpperFn upperFn = nullptr;
            SuikodenVu1LowerFn lowerFn = nullptr;
            const SuikodenVu1Block *blocks = nullptr; // generated blocks starting here
            uint32_t blockCount = 0;
            uint32_t lower = 0, upper = 0;
            bool valid = false;
            uint8_t vfReadCount = 0;
            uint8_t vfReadReg[4]{};
            uint8_t vfReadLanes[4]{};
            uint16_t viRead = 0;
            uint8_t accRead = 0;
            bool waitFdiv = false;  // FDIV pipeline or WAITQ
            bool efuResource = false;
            bool waitP = false;
            bool xgkick = false;
            uint8_t lowerVfReg = 0, lowerVfLanes = 0, lowerVfLatency = 0;
            uint8_t upperVfReg = 0, upperVfLanes = 0, upperVfLatency = 0;
            uint16_t viWrite = 0;
            uint8_t viLatency = 0;
            uint8_t accWrite = 0;
            uint8_t firstViWrite = 0; // first written VI (int16 truncation, branch backup)
        };
        // Plain static: the VU loop runs on the EE thread only, and a
        // thread_local array cost a TLS lookup and init guard on every pair.
        static LeanPair pairCache[2][0x4000u / 8u];
        auto lookupPair = [&](uint32_t pc) -> const LeanPair & {
            uint32_t lowerWord = 0, upperWord = 0;
            std::memcpy(&lowerWord, vuCode + pc, 4);
            std::memcpy(&upperWord, vuCode + pc + 4, 4);
            LeanPair &p = pairCache[m_unit == Unit::VU1 ? 1 : 0][(pc >> 3) & (0x4000u / 8u - 1u)];
            if (p.valid && p.lower == lowerWord && p.upper == upperWord && (pc & 7u) == 0u)
                return p;
            p = LeanPair{};
            p.d = decodeInstructionPair(vuCode, pc);
            p.lower = lowerWord;
            p.upper = upperWord;
            p.valid = (pc & 7u) == 0u;
            p.upperFn = g_suikodenVu1Translated ? suikodenFindVu1Upper(upperWord) : nullptr;
            p.lowerFn = g_suikodenVu1Translated && !p.d.iBit ? suikodenFindVu1Lower(lowerWord) : nullptr;
            if (g_suikodenVu1Translated && g_suikodenVu1Blocks && m_unit == Unit::VU1)
                p.blocks = suikodenFindVu1Blocks(pc, lowerWord, upperWord, p.blockCount);
            const InstructionUsage *usages[2] = {&p.d.upperUsage, &p.d.lowerUsage};
            for (const InstructionUsage *usage : usages)
            {
                for (uint32_t index = 0; index < usage->vfReadCount && p.vfReadCount < 4u; ++index)
                {
                    p.vfReadReg[p.vfReadCount] = usage->vfRead[index].reg;
                    p.vfReadLanes[p.vfReadCount] = usage->vfRead[index].lanes;
                    ++p.vfReadCount;
                }
                p.viRead = static_cast<uint16_t>(p.viRead | (usage->viRead & 0xFFFEu));
                p.accRead = static_cast<uint8_t>(p.accRead | usage->accRead);
            }
            p.waitFdiv = p.d.lowerUsage.pipeline == PipelineFdiv || p.d.lowerUsage.waitQ;
            p.efuResource = p.d.lowerUsage.pipeline == PipelineEfu;
            p.waitP = p.d.lowerUsage.waitP;
            p.xgkick = p.d.lowerUsage.pipeline == PipelineXgkick;
            const VfAccess lowerWrite = p.d.lowerUsage.vfWrite;
            if (lowerWrite.reg != 0u && p.d.suppressedLowerVf != lowerWrite.reg)
            {
                p.lowerVfReg = lowerWrite.reg;
                p.lowerVfLanes = lowerWrite.lanes;
                p.lowerVfLatency = static_cast<uint8_t>(p.d.lowerUsage.vfLatency != 0u ? p.d.lowerUsage.vfLatency : p.d.lowerUsage.latency);
            }
            const VfAccess upperWrite = p.d.upperUsage.vfWrite;
            if (upperWrite.reg != 0u)
            {
                p.upperVfReg = upperWrite.reg;
                p.upperVfLanes = upperWrite.lanes;
                p.upperVfLatency = static_cast<uint8_t>(p.d.upperUsage.vfLatency != 0u ? p.d.upperUsage.vfLatency : p.d.upperUsage.latency);
            }
            p.viWrite = static_cast<uint16_t>(p.d.lowerUsage.viWrite & 0xFFFEu);
            p.viLatency = static_cast<uint8_t>(p.d.lowerUsage.viLatency != 0u ? p.d.lowerUsage.viLatency : p.d.lowerUsage.latency);
            p.accWrite = p.d.upperUsage.accWrite;
            for (uint32_t reg = 1; reg < 16u; ++reg)
            {
                if ((p.d.lowerUsage.viWrite & (1u << reg)) != 0u)
                {
                    p.firstViWrite = static_cast<uint8_t>(reg);
                    break;
                }
            }
            return p;
        };
        // calculatePairReadyCycle over the compact lists.
        auto pairReadyCycle = [&](const LeanPair &p) {
            uint64_t ready = m_cycle;
            for (uint32_t index = 0; index < p.vfReadCount; ++index)
            {
                const auto &laneReady = m_vfReady[p.vfReadReg[index]];
                const uint8_t lanes = p.vfReadLanes[index];
                if (lanes & 0x8u) ready = std::max(ready, laneReady[0]);
                if (lanes & 0x4u) ready = std::max(ready, laneReady[1]);
                if (lanes & 0x2u) ready = std::max(ready, laneReady[2]);
                if (lanes & 0x1u) ready = std::max(ready, laneReady[3]);
            }
            for (uint32_t bits = p.viRead; bits != 0u; bits &= bits - 1u)
            {
                unsigned long reg = 0;
                for (uint32_t probe = bits; (probe & 1u) == 0u; probe >>= 1)
                    ++reg;
                ready = std::max(ready, m_viReady[reg]);
            }
            if (p.accRead & 0x8u) ready = std::max(ready, m_accReady[0]);
            if (p.accRead & 0x4u) ready = std::max(ready, m_accReady[1]);
            if (p.accRead & 0x2u) ready = std::max(ready, m_accReady[2]);
            if (p.accRead & 0x1u) ready = std::max(ready, m_accReady[3]);
            if (p.waitFdiv && m_fdiv.valid)
                ready = std::max(ready, m_fdiv.readyCycle);
            if (p.efuResource)
                ready = std::max(ready, m_efuResourceReady);
            if (p.waitP)
            {
                for (const ScalarPipelineEntry &entry : m_efu)
                    if (entry.valid)
                        ready = std::max(ready, entry.readyCycle);
            }
            if (p.xgkick && m_xgkick.active)
                ready = std::max(ready, m_cycle + 1u);
            return ready;
        };
        // markPairWrites over the compact lists (lower VF first, then upper).
        auto pairMarkWrites = [&](const LeanPair &p) {
            if (p.lowerVfReg != 0u)
            {
                auto &laneReady = m_vfReady[p.lowerVfReg];
                const uint64_t at = m_cycle + p.lowerVfLatency;
                if (p.lowerVfLanes & 0x8u) laneReady[0] = at;
                if (p.lowerVfLanes & 0x4u) laneReady[1] = at;
                if (p.lowerVfLanes & 0x2u) laneReady[2] = at;
                if (p.lowerVfLanes & 0x1u) laneReady[3] = at;
            }
            if (p.upperVfReg != 0u)
            {
                auto &laneReady = m_vfReady[p.upperVfReg];
                const uint64_t at = m_cycle + p.upperVfLatency;
                if (p.upperVfLanes & 0x8u) laneReady[0] = at;
                if (p.upperVfLanes & 0x4u) laneReady[1] = at;
                if (p.upperVfLanes & 0x2u) laneReady[2] = at;
                if (p.upperVfLanes & 0x1u) laneReady[3] = at;
            }
            for (uint32_t bits = p.viWrite; bits != 0u; bits &= bits - 1u)
            {
                unsigned long reg = 0;
                for (uint32_t probe = bits; (probe & 1u) == 0u; probe >>= 1)
                    ++reg;
                m_viReady[reg] = m_cycle + p.viLatency;
            }
            if (p.accWrite & 0x8u) m_accReady[0] = m_cycle + kAccForwardLatency;
            if (p.accWrite & 0x4u) m_accReady[1] = m_cycle + kAccForwardLatency;
            if (p.accWrite & 0x2u) m_accReady[2] = m_cycle + kAccForwardLatency;
            if (p.accWrite & 0x1u) m_accReady[3] = m_cycle + kAccForwardLatency;
        };
        auto runUpper = [&](const LeanPair &p) {
            if (p.upperFn && p.upperFn(*this))
                return;
            SuikodenVu1Lean::upperGeneric(*this, p.d.upper);
        };
        auto runLower = [&](const LeanPair &p) {
            if (p.lowerFn && p.lowerFn(*this, vuData, dataSize))
                return;
            SuikodenVu1Lean::lowerGeneric(*this, blockCtx, p.d.lower, p.d.upper);
        };
        while (m_cycle < budgetEnd && !m_stopRequested)
        {
            if (m_state.pc + 8u > codeSize)
                break;
            const LeanPair &pair = lookupPair(m_state.pc);
            const DecodedInstructionPair &decoded = pair.d;
            if (decoded.upperUsage.reserved || decoded.lowerUsage.reserved)
            {
                reportReservedInstruction(decoded.upperUsage.reserved, decoded.upperUsage.reserved ? decoded.upper : decoded.lower);
                break;
            }
            if (pair.blocks && !m_state.branchPending && !m_state.ebit && !m_state.haltAfterDelaySlot)
            {
                const SuikodenVu1Block *block = nullptr;
                for (uint32_t index = 0; index < pair.blockCount && !block; ++index)
                {
                    const SuikodenVu1Block &candidate = pair.blocks[index];
                    if (m_state.pc + candidate.pairs * 8u <= codeSize &&
                        std::memcmp(vuCode + m_state.pc, candidate.words, candidate.pairs * 8u) == 0)
                        block = &candidate;
                }
                if (block)
                {
                    const int result = block->fn(*this, blockCtx);
                    if (result == SuikodenVu1Lean::Ended)
                    {
                        programEnded = true;
                        break;
                    }
                    if (result == SuikodenVu1Lean::Stop)
                        break;
                    continue;
                }
            }
            uint64_t readyCycle = pairReadyCycle(pair);
            while (readyCycle > m_cycle)
            {
                if (readyCycle >= budgetEnd)
                {
                    leanAdvanceTo(budgetEnd);
                    break;
                }
                leanAdvanceTo(readyCycle);
                readyCycle = pairReadyCycle(pair);
            }
            if (m_cycle >= budgetEnd)
                break;

            uint8_t writtenVi = 0u;
            int32_t oldVi = 0;
            if (pair.firstViWrite != 0u && decoded.lowerUsage.delaysNextBranchRead)
            {
                writtenVi = pair.firstViWrite;
                oldVi = m_state.vi[writtenVi];
            }

            if (decoded.iBit)
            {
                runUpper(pair);
                float immediate = 0.0f;
                std::memcpy(&immediate, &decoded.lower, sizeof(immediate));
                m_state.i = normalizeOperand(immediate);
            }
            else if (decoded.upperVfShadowReg != 0u)
            {
                float oldVf[4]{};
                float upperVf[4]{};
                std::memcpy(oldVf, m_state.vf[decoded.upperVfShadowReg], sizeof(oldVf));
                runUpper(pair);
                std::memcpy(upperVf, m_state.vf[decoded.upperVfShadowReg], sizeof(upperVf));
                std::memcpy(m_state.vf[decoded.upperVfShadowReg], oldVf, sizeof(oldVf));
                runLower(pair);
                std::memcpy(m_state.vf[decoded.upperVfShadowReg], upperVf, sizeof(upperVf));
            }
            else
            {
                runUpper(pair);
                runLower(pair);
            }

            m_viBranchBackupValid = false;
            // The reference loop commits the (first) written VI register as
            // int16_t; apply the same truncation to the immediate write.
            if (pair.firstViWrite != 0u)
                m_state.vi[pair.firstViWrite] = static_cast<int16_t>(m_state.vi[pair.firstViWrite]);
            pairMarkWrites(pair);
            if (writtenVi != 0u)
                recordViWriteForBranch(writtenVi, oldVi);

            programEnded = SuikodenVu1Lean::pairTail(*this, codeSize, decoded.dBit, decoded.tBit,
                                                     decoded.lowerUsage.pipeline == PipelineBranch, decoded.eBit);
            if (programEnded)
                break;
        }
        if (programEnded)
        {
            while (pipelinesPending())
                leanAdvanceTo(nextDueCycle(~0ull));
            m_state.ebit = false;
            m_state.haltAfterDelaySlot = false;
            m_pendingHaltD = false;
            m_pendingHaltT = false;
        }
        m_state.cycles = m_cycle;
        if (useVuRounding && previousRoundingMode != -1)
            std::fesetround(previousRoundingMode);
        return;
    }
    while (m_cycle < budgetEnd && !m_stopRequested)
    {
        commitReadyPipelines();]=])
    # progressXgkick copied each transferred qword byte by byte with a modulo per
    # byte; copy it in one memcpy when it does not wrap (same bytes).
    suikoden_replace_once(core
        [=[        const uint32_t qwordOffset = m_xgkick.copiedBytes;
        for (uint32_t i = 0; i < 16u; ++i)
        {
            const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
            m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
        }]=]
        [=[        const uint32_t qwordOffset = m_xgkick.copiedBytes;
        const uint32_t firstSource = (m_xgkick.sourceAddress + m_xgkick.copiedBytes) % m_activeVuDataSize;
        if (firstSource + 16u <= m_activeVuDataSize)
        {
            std::memcpy(m_xgkick.packet.data() + m_xgkick.copiedBytes, m_activeVuData + firstSource, 16u);
        }
        else
        {
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
                m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
            }
        }]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL core)
        file(WRITE "${output}" "${core}")
    endif()
    # ps2_vu1.h copy that befriends SuikodenVu1Upper; the suikoden_include
    # directory precedes the upstream include directory (tools/cmake/mmi-macros.cmake).
    file(READ "${runtime_root}/include/runtime/ps2_vu1.h" vu1_header)
    suikoden_replace_once(vu1_header "class VU1Interpreter\n{\npublic:\n"
        "class VU1Interpreter\n{\n    friend struct SuikodenVu1Upper;\n    friend struct SuikodenVu1Lower;\n    friend struct SuikodenVu1Lean;\n\npublic:\n")
    set(header_output "${CMAKE_BINARY_DIR}/suikoden_include/runtime/ps2_vu1.h")
    if(EXISTS "${header_output}")
        file(READ "${header_output}" previous_header)
    endif()
    if(NOT DEFINED previous_header OR NOT previous_header STREQUAL vu1_header)
        file(WRITE "${header_output}" "${vu1_header}")
    endif()
    set(project_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../..")
    set(upper_table "${project_root}/private/generated/vu1/suikoden_vu1_upper_table.cpp")
    if(EXISTS "${upper_table}")
        target_sources(ps2_runtime PRIVATE "${upper_table}")
    else()
        target_sources(ps2_runtime PRIVATE "${project_root}/runtime/suikoden5_vu1_upper_stub.cpp")
    endif()
    set(block_table "${project_root}/private/generated/vu1/suikoden_vu1_blocks.cpp")
    if(EXISTS "${block_table}")
        target_sources(ps2_runtime PRIVATE "${block_table}")
        if(MSVC)
            # thousands of template instances exceed the default section limit
            set_source_files_properties("${block_table}" "${upper_table}" TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_OPTIONS "/bigobj")
        endif()
    else()
        target_sources(ps2_runtime PRIVATE "${project_root}/runtime/suikoden5_vu1_blocks_stub.cpp")
    endif()
    target_include_directories(ps2_runtime PRIVATE "${project_root}/runtime")
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/vu/ps2_vu1_core\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
    target_include_directories(ps2_runtime PRIVATE "${runtime_root}/src/lib/vu")
endfunction()
