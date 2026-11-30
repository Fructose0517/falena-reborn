# Replaces OLD by NEW in VARIABLE, which must contain OLD exactly once: a build-copy patch of
# PS2Recomp (CONTRIBUTING.md: the checkout itself is never edited). When upstream changes, the configure stops
# here naming the text. With SUIKODEN_PATCH_CHECK=ON (tools/check-upstream.ps1) every mismatch is
# reported and the configure goes on, so one run lists them all.
function(suikoden_replace_once variable old new)
    string(FIND "${${variable}}" "${old}" first)
    string(SUBSTRING "${old}" 0 100 old_start)
    string(REPLACE "\n" " | " old_start "${old_start}")
    if(first EQUAL -1)
        set(problem "expected text not found")
    else()
        string(LENGTH "${old}" old_length)
        math(EXPR remainder_start "${first} + ${old_length}")
        string(SUBSTRING "${${variable}}" ${remainder_start} -1 remainder)
        string(FIND "${remainder}" "${old}" second)
        set(problem "")
        if(NOT second EQUAL -1)
            set(problem "expected text found more than once")
        endif()
    endif()
    if(problem)
        if(SUIKODEN_PATCH_CHECK)
            # (STATUS: one unwrapped line per mismatch, which tools/check-upstream.ps1 reads)
            message(STATUS "[PATCHCHECK] patching ${variable}: ${problem}: \"${old_start}\"")
            string(REPLACE ";" "," old_start_item "${old_start}") # (a ";" would split the list entry)
            set_property(GLOBAL APPEND PROPERTY SUIKODEN_PATCH_FAILURES "${variable}: ${old_start_item}")
            return()
        endif()
        message(FATAL_ERROR "Unexpected upstream source: ${problem}: \"${old_start}\" (patching ${variable})")
    endif()
    string(REPLACE "${old}" "${new}" result "${${variable}}")
    set(${variable} "${result}" PARENT_SCOPE)
endfunction()

function(suikoden_patch_iop_cd_buffer iop_root)
    file(READ "${iop_root}/src/emulator/imports/iop_cdvd.cpp" cdvd)
    suikoden_replace_once(cdvd
        "#include \"iop_cdvd.h\""
        "#include \"iop_cdvd.h\"\n#include \"iop-iso-search.h\"\n#include \"disc-voices.h\"")
    # Japanese voices (disc-voices.h): the rebuilt voice archive's sectors replace the US one's.
    suikoden_replace_once(cdvd
        "            if (!read || !memory.writeRam(destination, bytes.data(), bytes.size()))"
        "            if (read)\n                suikoden::discVoicesPatchRead(lsn, bytes.data(), bytes.size());\n            if (!read || !memory.writeRam(destination, bytes.data(), bytes.size()))")
    suikoden_replace_once(cdvd
        "        ~Impl()\n        {\n            closeFiles();\n        }"
        "        ~Impl()\n        {\n            closeFiles();\n            if (fsvBuffer != 0u)\n                (void)memory.freeAllocation(fsvBuffer);\n        }")
    suikoden_replace_once(cdvd
        "                cpu.gpr[2] = searchFile(a0, a1) ? 1u : 0u;"
        "                cpu.gpr[2] = (host.hostPath(HostPathKind::CdImage).empty()\n                                  ? searchFile(a0, a1)\n                                  : suikoden::searchDiscFile(host, memory, a0, a1, 0u, 32u)) ? 1u : 0u;")
    # Opt-in disc read log (SUIKODEN_CD_LOG=1): one line per IOP sector request.
    suikoden_replace_once(cdvd
        "        bool readSectors(uint32_t lsn, uint32_t sectors, uint32_t destination)\n        {\n"
        "        bool readSectors(uint32_t lsn, uint32_t sectors, uint32_t destination)\n        {\n            static const bool logReads = [] { const char *v = suikodenSwitch(suikoden_switch::CD_LOG); return v && v[0] == '1'; }();\n            if (logReads)\n                std::fprintf(stderr, \"[CDLOG] iop lsn=0x%X sectors=%u dst=0x%X\\n\", lsn, sectors, destination);\n")
    suikoden_replace_once(cdvd
        "#include <algorithm>\n"
        "#include <algorithm>\n#include <cstdio>\n#include <cstdlib>\n")
    suikoden_replace_once(cdvd
        "            if (!read && buildVirtualIso())"
        "            if (!read && imagePath.empty() && buildVirtualIso())")
    suikoden_replace_once(cdvd
        "        void reset()\n        {\n            closeFiles();"
        "        void reset()\n        {\n            closeFiles();\n            if (fsvBuffer != 0u)\n                (void)memory.freeAllocation(fsvBuffer);\n            fsvBuffer = 0u;")
    suikoden_replace_once(cdvd
        "            case 50: // sceCdSC"
        "            case 47: // sceGetFsvRbuf\n            {\n                constexpr uint32_t bufferSize = 42128u;\n                if (fsvBuffer == 0u)\n                {\n                    fsvBuffer = memory.allocate(bufferSize, 16u);\n                    if (fsvBuffer == 0u || !memory.zeroRam(fsvBuffer, bufferSize))\n                    {\n                        if (fsvBuffer != 0u)\n                            (void)memory.freeAllocation(fsvBuffer);\n                        fsvBuffer = 0u;\n                        host.log(LogLevel::Error, \"[IOP] unable to allocate CD service buffer\");\n                    }\n                }\n                cpu.gpr[2] = fsvBuffer;\n                return true;\n            }\n\n            case 50: // sceCdSC")
    suikoden_replace_once(cdvd
        "            case 75: // sceCdMmode"
        "            case 84: // sceCdLayerSearchFile\n                cpu.gpr[2] = suikoden::searchDiscFile(host, memory, a0, a1, a2) ? 1u : 0u;\n                return true;\n\n            case 75: // sceCdMmode")
    suikoden_replace_once(cdvd
        "        int interruptEventFlagId = 0;"
        "        int interruptEventFlagId = 0;\n        uint32_t fsvBuffer = 0u;")

    file(READ "${iop_root}/src/emulator/iop_emulator.cpp" emulator)
    suikoden_replace_once(emulator
        "            memory.reset();\n            kernel.reset();"
        "            cdvd.reset();\n            memory.reset();\n            kernel.reset();")
    suikoden_replace_once(emulator
        "            rpc.reset();\n            cdvd.reset();"
        "            rpc.reset();")
    suikoden_replace_once(emulator
        "#include \"iop_emulator.h\""
        "#include \"iop_emulator.h\"\n#include \"iop-iso-search.h\"")
    suikoden_replace_once(emulator
        "        return m_impl->cdvd.searchFileInfo(guestPath, layer, fileInfo);"
        [=[        if (m_impl->host.hostPath(HostPathKind::CdImage).empty())
            return m_impl->cdvd.searchFileInfo(guestPath, layer, fileInfo);

        const auto result = suikoden::searchDiscFileInfo(m_impl->host, guestPath, layer);
        if (result.status != suikoden::IsoSearchStatus::Found)
        {
            if (result.status != suikoden::IsoSearchStatus::NotFound)
                m_impl->host.log(LogLevel::Error, "[IOP] CDVD HLE search failed for configured ISO");
            return false;
        }
        std::copy_n(result.data.begin(), fileInfo.size(), fileInfo.begin());
        return true;]=])

    # EeScheduler::accountCycles advances the IOP for every few EE cycles (~3M calls/s),
    # and each call runs the IOP's full service loop for about one IOP cycle; that
    # overhead took ~44% of host time and held the game near 8 vsyncs/s. Run the IOP
    # once at least 512 IOP cycles (4096 EE cycles, ~14 us) are pending. RPC handling
    # is synchronous and unaffected; the IOP trails the EE by at most one batch.
    suikoden_replace_once(emulator
        "        const uint64_t total = m_impl->eeCycleCarry + eeCycles;\n        const uint64_t iopCycles = total / 8u;"
        "        const uint64_t total = m_impl->eeCycleCarry + eeCycles;\n        constexpr uint64_t kBatchEeCycles = 512u * 8u;\n        if (total < kBatchEeCycles)\n        {\n            m_impl->eeCycleCarry = total;\n            return;\n        }\n        const uint64_t iopCycles = total / 8u;")

    # The IOP module arena is a bump allocator: stopping a module released its
    # threads, RPC servers and imports but never its image space. Suikoden V
    # loads and stops CRI_ADXI.IRX (~0x16600 bytes) repeatedly; after a 7th load
    # the arena was exhausted, the game retried forever and the screen stayed
    # black (private/attempts/foam-snap-296). On stop, lower the cursor to the
    # end of the highest module still loaded (never raise it).
    suikoden_replace_once(emulator
        "            modules.erase(it);\n            kernel.cleanupDeadThreads();"
        [=[            modules.erase(it);
            {
                uint32_t end = kModuleLoadBase;
                for (const auto &[otherId, other] : modules)
                    if (other.base >= kModuleLoadBase && other.base < IopMemory::HeapBase)
                        end = std::max(end, other.base + other.size);
                moduleCursor = std::min(moduleCursor, end);
            }
            kernel.cleanupDeadThreads();]=])

    # thvpool (IOP variable-length memory pools) was not implemented, so SSM.IRX's
    # CreateVpl/pAllocateVpl returned 0 and its startup failed with status 0x62210.
    # Pools hand out blocks from the IOP heap allocator, bounded by the pool size.
    suikoden_replace_once(emulator
        "        std::map<int, uint64_t> pendingDmaInterrupts;"
        "        std::map<int, uint64_t> pendingDmaInterrupts;\n        struct SuikodenVpl\n        {\n            uint32_t attr = 0u;\n            uint32_t option = 0u;\n            uint32_t size = 0u;\n            uint32_t used = 0u;\n            std::map<uint32_t, uint32_t> blocks;\n        };\n        std::map<int, SuikodenVpl> vpls;\n        int nextVplId = 1;")
    suikoden_replace_once(emulator
        "            pendingDmaInterrupts.clear();"
        "            pendingDmaInterrupts.clear();\n            for (auto &[vplId, vpl] : vpls)\n                for (const auto &[block, blockSize] : vpl.blocks)\n                    (void)memory.freeAllocation(block);\n            vpls.clear();\n            nextVplId = 1;")
    suikoden_replace_once(emulator
        "            if (iequals(call.library, \"modload\") && call.ordinal == 13u)"
        [=[            if (iequals(call.library, "thvpool"))
            {
                constexpr uint32_t kNoMemory = static_cast<uint32_t>(-400);
                constexpr uint32_t kUnknownVpl = static_cast<uint32_t>(-411);
                const auto pool = vpls.find(static_cast<int>(a0));
                switch (call.ordinal)
                {
                case 4: // CreateVpl(param: attr, option, size)
                {
                    const int id = nextVplId++;
                    vpls[id] = SuikodenVpl{memory.read32(a0), memory.read32(a0 + 4u), memory.read32(a0 + 8u), 0u, {}};
                    setV0(static_cast<uint32_t>(id));
                    return ImportDisposition::Handled;
                }
                case 5: // DeleteVpl(id)
                    if (pool == vpls.end())
                    {
                        setV0(kUnknownVpl);
                        return ImportDisposition::Handled;
                    }
                    for (const auto &[block, blockSize] : pool->second.blocks)
                        (void)memory.freeAllocation(block);
                    vpls.erase(pool);
                    setV0(0u);
                    return ImportDisposition::Handled;
                case 6: // AllocateVpl(id, size)
                case 7: // pAllocateVpl(id, size)
                case 8: // ipAllocateVpl(id, size)
                {
                    if (pool == vpls.end())
                    {
                        setV0(kUnknownVpl);
                        return ImportDisposition::Handled;
                    }
                    const uint32_t size = (std::max(cpu.gpr[5], 1u) + 15u) & ~15u;
                    SuikodenVpl &vpl = pool->second;
                    const uint32_t block = vpl.used + size <= vpl.size ? memory.allocate(size, 16u) : 0u;
                    if (block == 0u)
                    {
                        setV0(kNoMemory);
                        return ImportDisposition::Handled;
                    }
                    vpl.used += size;
                    vpl.blocks[block] = size;
                    setV0(block);
                    return ImportDisposition::Handled;
                }
                case 9: // FreeVpl(id, block)
                {
                    if (pool == vpls.end())
                    {
                        setV0(kUnknownVpl);
                        return ImportDisposition::Handled;
                    }
                    const auto block = pool->second.blocks.find(cpu.gpr[5]);
                    if (block == pool->second.blocks.end())
                    {
                        setV0(static_cast<uint32_t>(-414)); // KE_ILLEGAL_MEMBLOCK
                        return ImportDisposition::Handled;
                    }
                    (void)memory.freeAllocation(block->first);
                    pool->second.used -= block->second;
                    pool->second.blocks.erase(block);
                    setV0(0u);
                    return ImportDisposition::Handled;
                }
                case 11: // ReferVplStatus(id, info)
                case 12: // iReferVplStatus(id, info)
                {
                    if (pool == vpls.end())
                    {
                        setV0(kUnknownVpl);
                        return ImportDisposition::Handled;
                    }
                    const uint32_t info = cpu.gpr[5];
                    const SuikodenVpl &vpl = pool->second;
                    memory.write32(info + 0u, vpl.attr);
                    memory.write32(info + 4u, vpl.option);
                    memory.write32(info + 8u, vpl.size);
                    memory.write32(info + 12u, vpl.size - vpl.used);
                    memory.write32(info + 16u, 0u);
                    setV0(0u);
                    return ImportDisposition::Handled;
                }
                default:
                    break;
                }
            }
            if (iequals(call.library, "modload") && call.ordinal == 13u)]=])

    # Fix (not diagnostics): CpuSuspendIntr critical sections (DEVLOG "Palace
    # freeze: IOP critical sections"). Upstream ran HLE interrupt handlers and
    # scheduled callbacks after any instruction, re-picked the IOP thread
    # after every 256-instruction slice, and returned to the EE (whose SIF RPC
    # calls run IOP server functions directly) mid-slice, all regardless of
    # the intrman interrupt state. On the IOP nothing preempts a thread whose
    # interrupts are suspended. CRI ADX guards its request lists with
    # CpuSuspendIntr; an interleaved update made one list circular and its
    # tail walk (CRI_ADXI .text+0x8248) spun forever, freezing the story at a
    # palace dialogue line (private/attempts/palace-stall-382, IOP thread 27).
    # Now the current thread keeps running until it resumes interrupts or
    # blocks; a thread that blocks with interrupts suspended gets that state
    # back when it runs again, and other threads run with interrupts enabled.
    suikoden_replace_once(emulator "#include <optional>\n" "#include <optional>\n#include <cstdio>\n#include <set>\n")
    suikoden_replace_once(emulator
        "                if (!servicingDmaInterrupts && !pendingDmaInterrupts.empty())\n                    servicePendingDmaInterrupts();\n                if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty())\n                    servicePendingGuestCallbacks();\n"
        "                if (memory.interruptControl() != 0u && !servicingDmaInterrupts && !pendingDmaInterrupts.empty())\n                    servicePendingDmaInterrupts();\n                if (memory.interruptControl() != 0u && !servicingGuestCallbacks && !pendingGuestCallbacks.empty())\n                    servicePendingGuestCallbacks();\n")
    suikoden_replace_once(emulator
        "                    runCpu(next->cpu, static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, target - totalCycles)));\n                    kernel.endTimeslice(*next, kThreadReturnSentinel);\n"
        [=[                    if (suspendedBlockedThreads.erase(next->id) != 0u)
                        memory.setInterruptControl(0u);
                    runCpu(next->cpu, static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, target - totalCycles)));
                    constexpr uint32_t kSuspendedSliceLimit = 4096u;
                    uint32_t suspendedSlices = 0u;
                    while (memory.interruptControl() == 0u && !next->cpu.stopped && !next->cpu.yielded &&
                           next->cpu.pc != kThreadReturnSentinel && suspendedSlices < kSuspendedSliceLimit)
                    {
                        runCpu(next->cpu, kDefaultSlice);
                        ++suspendedSlices;
                    }
                    if (suspendedSlices == kSuspendedSliceLimit && !reportedSuspendedSpin)
                    {
                        reportedSuspendedSpin = true;
                        char text[128];
                        std::snprintf(text, sizeof(text), "[IOP] thread %d ran %u slices with interrupts suspended (pc=0x%x)",
                                      next->id, kSuspendedSliceLimit, next->cpu.pc);
                        log(LogLevel::Warning, text);
                    }
                    if (memory.interruptControl() == 0u && next->cpu.yielded && !next->cpu.stopped)
                    {
                        suspendedBlockedThreads.insert(next->id);
                        memory.setInterruptControl(1u);
                    }
                    kernel.endTimeslice(*next, kThreadReturnSentinel);
]=])
    suikoden_replace_once(emulator
        "            pendingDmaInterrupts.clear();\n"
        "            pendingDmaInterrupts.clear();\n            suspendedBlockedThreads.clear();\n            reportedSuspendedSpin = false;\n")
    suikoden_replace_once(emulator
        "        std::map<int, uint64_t> pendingDmaInterrupts;\n"
        "        std::map<int, uint64_t> pendingDmaInterrupts;\n        std::set<int> suspendedBlockedThreads;\n        bool reportedSuspendedSpin = false;\n")

    # Fix (not diagnostics): SIF RPC servers run at their thread's priority (DEVLOG
    # "Palace freeze: RPC server priority"). The bridge ran an RPC server function as
    # soon as the EE called it, in the middle of whatever IOP thread had been running.
    # On the IOP the server is a thread (sceSifRpcLoop) and the request waits until no
    # higher-priority thread is ready. CRI_ADXI's server (thread at .text+0x7D4) has
    # priority 48, its stream threads (.text+0x88, .text+0x5580) 39: a stop/destroy
    # request could free a stream's ring buffer while a stream thread was still between
    # two uses of it, and the next SJRBF call stopped the driver with "E2004090216 :
    # Specified handle is invalid." (attempts 380, 461, 473). Each server now records
    # the priority of the thread that registered it (sifcmd 17), and before a request
    # runs, ready threads of higher priority run until they block (budget 2 ms of IOP
    # time). SUIKODEN_IOP_RPC_PRIORITY=0 restores the immediate call.
    suikoden_replace_once(emulator
        "                    IopThread *next = kernel.beginNextReady(totalCycles);\n                    if (!next)\n                    {\n"
        [=[                    IopThread *next = kernel.beginNextReady(totalCycles);
                    if (rpcPriorityCeiling != 0u && (!next || next->priority >= rpcPriorityCeiling))
                    {
                        if (next)
                            kernel.endTimeslice(*next, kThreadReturnSentinel);
                        rpcCeilingDrained = true;
                        break;
                    }
                    if (!next)
                    {
]=])
    suikoden_replace_once(emulator
        "                    const uint64_t before = totalCycles;\n"
        "                    const uint64_t before = totalCycles;\n                    runningThreadPriority = next->priority;\n")
    suikoden_replace_once(emulator
        "            if (iequals(call.library, \"sifcmd\"))\n            {\n"
        [=[            if (iequals(call.library, "sifcmd"))
            {
                if (call.ordinal == 17u) // sceSifRegisterRpc(sd, sid, ...): the registering thread serves it
                    rpcServerPriority[cpu.gpr[5]] = runningThreadPriority;
]=])
    suikoden_replace_once(emulator
        "        std::set<int> suspendedBlockedThreads;\n"
        [=[        std::set<int> suspendedBlockedThreads;
        std::map<uint32_t, uint32_t> rpcServerPriority; // sid -> priority of its server thread
        uint32_t runningThreadPriority = 0u;
        uint32_t rpcPriorityCeiling = 0u;
        bool rpcCeilingDrained = false;
        uint64_t rpcBudgetHits = 0u;

        // Runs the ready threads of higher priority than an RPC server thread until they
        // all block, as the IOP would before the server thread gets the request.
        void runAboveRpcServer(uint32_t sid)
        {
            static const bool enabled = [] {
                const char *v = suikodenSwitch(suikoden_switch::IOP_RPC_PRIORITY);
                return !(v && v[0] == '0');
            }();
            if (!enabled || rpcPriorityCeiling != 0u)
                return;
            const auto found = rpcServerPriority.find(sid);
            if (found == rpcServerPriority.end() || found->second == 0u)
                return;
            constexpr uint64_t kBudget = 36864u * 2u; // 2 ms of IOP time
            rpcPriorityCeiling = found->second;
            rpcCeilingDrained = false;
            runCycles(kBudget);
            rpcPriorityCeiling = 0u;
            if (!rpcCeilingDrained && ++rpcBudgetHits <= 8u)
            {
                char text[128];
                std::snprintf(text, sizeof(text), "[IOP] RPC sid 0x%x: higher-priority threads still ready after %llu cycles",
                              sid, static_cast<unsigned long long>(kBudget));
                log(LogLevel::Warning, text);
            }
        }
]=])
    suikoden_replace_once(emulator
        "    RpcResult IopEmulator::handleRpc(const RpcRequest &request)\n    {\n"
        "    RpcResult IopEmulator::handleRpc(const RpcRequest &request)\n    {\n        m_impl->runAboveRpcServer(request.sid);\n")
    if(NOT emulator MATCHES "#include <cstdlib>")
        string(REPLACE "#include <cstdio>\n#include <set>\n" "#include <cstdio>\n#include <cstdlib>\n#include <set>\n" emulator "${emulator}")
    endif()

    set(cd_file "${CMAKE_BINARY_DIR}/suikoden_iop_cdvd.cpp")
    set(emulator_file "${CMAKE_BINARY_DIR}/suikoden_iop_emulator.cpp")
    foreach(pair IN ITEMS cdvd emulator)
        if(pair STREQUAL "cdvd")
            set(output "${cd_file}")
        else()
            set(output "${emulator_file}")
        endif()
        if(EXISTS "${output}")
            file(READ "${output}" previous)
        else()
            unset(previous)
        endif()
        if(NOT DEFINED previous OR NOT previous STREQUAL "${${pair}}")
            file(WRITE "${output}" "${${pair}}")
        endif()
    endforeach()

    get_target_property(sources ps2_iop SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/imports/iop_cdvd\\.cpp$")
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/iop_emulator\\.cpp$")
    set_property(TARGET ps2_iop PROPERTY SOURCES "${sources}")
    target_sources(ps2_iop PRIVATE "${cd_file}" "${emulator_file}")
    target_include_directories(ps2_iop PRIVATE
        "${iop_root}/src/emulator"
        "${iop_root}/src/emulator/imports"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime") # disc-voices.h reads switches (runtime/suikoden5_switch.h)
    # The switch reader (runtime/suikoden5_switch.h, DEVLOG "Switch registry") in every C++ file of
    # ps2_iop: the build-copy patches insert code that reads switches into many upstream files.
    get_filename_component(switch_header "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_switch.h" ABSOLUTE)
    if(MSVC)
        file(TO_NATIVE_PATH "${switch_header}" switch_header_native) # (cl misreads /FI//server/...)
        target_compile_options(ps2_iop PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${switch_header_native}>")
    else()
        target_compile_options(ps2_iop PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${switch_header}>")
    endif()
endfunction()
