# Opt-in IOP thread sampler for diagnosis. With SUIKODEN_IOP_SAMPLE=1 the IOP
# kernel prints every thread's state, entry, PC/RA and wait object, plus
# semaphore and event-flag values, roughly every two emulated seconds, plus the
# words at SUIKODEN_IOP_WATCH addresses. It only
# reads kernel state and does not change scheduling.
function(suikoden_patch_iop_thread_sample iop_root)
    set(source "${iop_root}/src/emulator/core/iop_kernel.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_iop_kernel.cpp")
    file(READ "${source}" kernel)
    suikoden_replace_once(kernel
        "#include \"iop_kernel.h\"\n\n#include \"iop_memory.h\"\n#include \"../iop_emulator_const.h\""
        "#include \"iop_kernel.h\"\n\n#include \"iop_memory.h\"\n#include \"iop_emulator_const.h\"\n#include <cstdio>\n#include <cstdlib>")
    suikoden_replace_once(kernel
        "    IopThread *IopKernel::beginNextReady(uint64_t currentCycle)\n    {\n"
        [=[    IopThread *IopKernel::beginNextReady(uint64_t currentCycle)
    {
        {
            static const bool sampling = [] {
                const char *value = suikodenSwitch(suikoden_switch::IOP_SAMPLE);
                return value && value[0] == '1';
            }();
            static uint64_t nextSample = 0;
            if (sampling && currentCycle >= nextSample)
            {
                nextSample = currentCycle + 2ull * 36864000ull;
                std::fprintf(stderr, "[IOPSAMPLE] cycle=%llu threads=%zu\n",
                             static_cast<unsigned long long>(currentCycle), m_threads.size());
                for (const auto &[tid, t] : m_threads)
                    std::fprintf(stderr,
                                 "[IOPSAMPLE]   th=%d state=%u entry=%08X pc=%08X ra=%08X sp=%08X prio=%u wait=%d bits=%08X wake=%llu\n",
                                 tid, static_cast<unsigned>(t.state), t.entry, t.cpu.pc, t.cpu.gpr[31], t.cpu.gpr[29],
                                 t.priority, t.waitId, t.waitBits, static_cast<unsigned long long>(t.wakeCycle));
                for (const auto &[sid, s] : m_semaphores)
                    std::fprintf(stderr, "[IOPSAMPLE]   sema=%d current=%d max=%d\n", sid, s.current, s.maximum);
                for (const auto &[eid, e] : m_eventFlags)
                    std::fprintf(stderr, "[IOPSAMPLE]   event=%d bits=%08X\n", eid, e.bits);
                // SUIKODEN_IOP_WATCH="0x8D66C,0x..." prints IOP words at those addresses.
                if (const char *watch = suikodenSwitch(suikoden_switch::IOP_WATCH); watch[0])
                {
                    for (const char *p = watch; *p;)
                    {
                        char *end = nullptr;
                        const unsigned long address = std::strtoul(p, &end, 0);
                        if (end == p)
                            break;
                        std::fprintf(stderr, "[IOPSAMPLE]   watch %08lX=%08X\n", address,
                                     m_memory.read32(static_cast<uint32_t>(address)));
                        p = (*end == ',') ? end + 1 : end;
                    }
                }
                std::fflush(stderr);
            }
        }
]=])
    # DelayThread latency of the real IOP kernel (DEVLOG "Sound: DelayThread latency"):
    # run instruction by instruction on the IOP RAM of both PCSX2 save states, the
    # kernel's DelayThread reads the clock for its alarm 558 instructions after the
    # call, and the alarm interrupt takes 908 more to return into the thread, so the
    # thread resumes 1466 cycles after the requested delay. The HLE resumed it at
    # once. SUIKODEN_IOP_DELAY_LATENCY=0 restores that.
    suikoden_replace_once(kernel
        "                delayCurrentUntil(currentCycle + std::max<uint64_t>(delayCycles, 1u), cpu);"
        [=[                static const uint64_t latency = [] {
                    const char *value = suikodenSwitch(suikoden_switch::IOP_DELAY_LATENCY);
                    return value && value[0] ? std::strtoull(value, nullptr, 0) : 1466ull;
                }();
                delayCurrentUntil(currentCycle + std::max<uint64_t>(delayCycles, 1u) + latency, cpu);]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL kernel)
        file(WRITE "${output}" "${kernel}")
    endif()
    get_target_property(sources ps2_iop SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/core/iop_kernel\\.cpp$")
    set_property(TARGET ps2_iop PROPERTY SOURCES "${sources}")
    target_sources(ps2_iop PRIVATE "${output}")
    target_include_directories(ps2_iop PRIVATE "${iop_root}/src/emulator/core" "${iop_root}/src/emulator")
endfunction()
