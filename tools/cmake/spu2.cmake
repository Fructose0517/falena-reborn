# SPU2 emulation, on by default at run time (SUIKODEN_SPU2=0 off): DEVLOG "Sound: SPU2 model".
# Adds the transformers-armada-recomp SPU2 model (third_party/transformers-armada-recomp/
# spu2) to the IOP and routes the SPU2 registers and DMA channels 4/7 of our IOP memory
# build copy to it. With the variable unset the build copies behave as before (register
# map, AutoDMA pacing, ENDX stopgap). Must run before tools/cmake/savestate.cmake's appendices.

# Replace the source of TARGET matching REGEX by NAME (a build copy of it, on top of any
# earlier copy) after the replacement pairs OLD NEW ... given in ARGN.
function(suikoden_spu2_patch target regex name)
    get_target_property(sources ${target} SOURCES)
    set(match "")
    foreach(source IN LISTS sources)
        if(source MATCHES "${regex}")
            set(match "${source}")
        endif()
    endforeach()
    if(NOT match)
        message(FATAL_ERROR "spu2: no source of ${target} matches ${regex}")
    endif()
    set(listed "${match}")
    if(NOT IS_ABSOLUTE "${match}")
        get_target_property(dir ${target} SOURCE_DIR)
        set(match "${dir}/${match}")
    endif()
    file(READ "${match}" text)
    string(REPLACE "\r\n" "\n" text "${text}") # build copies on disk have CRLF line ends
    # Arguments are read one by one through ARGV<n>: the C++ texts contain ';', which
    # CMake list handling would split on.
    math(EXPR last "${ARGC} - 1")
    foreach(i RANGE 3 ${last} 2)
        math(EXPR j "${i} + 1")
        set(old "${ARGV${i}}")
        set(new "${ARGV${j}}")
        # (suikoden_replace_once names a missing text; in check mode it reports and goes on)
        set(spu2 "${text}")
        suikoden_replace_once(spu2 "${old}" "${new}")
        set(text "${spu2}")
    endforeach()
    set(output "${CMAKE_BINARY_DIR}/${name}")
    set(previous "")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT previous STREQUAL text)
        file(WRITE "${output}" "${text}")
    endif()
    list(REMOVE_ITEM sources "${listed}")
    list(APPEND sources "${output}")
    set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
endfunction()

function(suikoden_setup_spu2)
    set(model "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../third_party/transformers-armada-recomp/spu2")
    # Upstream PS2Recomp has an SPU2 of its own with the same class and file names (IopSpu2,
    # iop_spu2.h; DEVLOG "Upstream move: SPU2 comparison"): our model is compiled as a build copy
    # renamed SuikodenSpu2 / suikoden_spu2.h, and upstream's stays in the build, idle.
    set(model_copy "${CMAKE_BINARY_DIR}/suikoden_spu2_model")
    file(MAKE_DIRECTORY "${model_copy}")
    foreach(pair "iop_spu2.h;suikoden_spu2.h" "iop_spu2.cpp;suikoden_spu2.cpp")
        list(GET pair 0 from)
        list(GET pair 1 to)
        file(READ "${model}/${from}" text)
        string(REPLACE "IopSpu2" "SuikodenSpu2" text "${text}")
        string(REPLACE "\"iop_spu2.h\"" "\"suikoden_spu2.h\"" text "${text}")
        # (our own model: its state is public, for the SPU2 statistics log and the save states,
        # instead of compiling the IOP with private made public; DEVLOG "Upstream move: IOP kernel and RPC")
        string(REPLACE "    private:\n" "    public:\n" text "${text}")
        set(previous "")
        if(EXISTS "${model_copy}/${to}")
            file(READ "${model_copy}/${to}" previous)
        endif()
        if(NOT previous STREQUAL text)
            file(WRITE "${model_copy}/${to}" "${text}")
        endif()
    endforeach()
    # (the model's ps2x/state_stream.h forwards to runtime/savestate/state_stream.h by a relative path)
    get_filename_component(state_stream "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/savestate/state_stream.h" ABSOLUTE)
    set(forward "#pragma once\n#include \"${state_stream}\"\n")
    set(previous "")
    if(EXISTS "${model_copy}/ps2x/state_stream.h")
        file(READ "${model_copy}/ps2x/state_stream.h" previous)
    endif()
    if(NOT previous STREQUAL forward)
        file(WRITE "${model_copy}/ps2x/state_stream.h" "${forward}")
    endif()
    target_sources(ps2_iop PRIVATE "${model_copy}/suikoden_spu2.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_spu2_glue.cpp")
    target_include_directories(ps2_iop PRIVATE "${model_copy}")
    # Registered as a game override: compiled into the runner, like the other override files.
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_audio.cpp")
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_upscale.cpp") # window upscaling (FSR 1)
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_pgs_share.cpp") # picture in shared GPU memory
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_colour.cpp") # colour pass (Vibrant)
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_framegen.cpp") # frame generation
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_movie_hd.cpp") # HD movies
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_turbo.cpp") # fast-forward, cutscene skip
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_settings.cpp") # settings.ini
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_menu.cpp") # in-game options menu
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_resume.cpp") # quick resume prompt
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_game_ui.cpp") # game-style dialog windows
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_disc_art.cpp") # the window art from the disc (HD pack off or missing)

    # ---- IOP memory: upstream sends every SPU2 register access to its m_spu2 and starts SPU2
    # DMA in writeHardware32; with our model on, both go to ours instead.
    suikoden_spu2_patch(ps2_iop "(^|/)(suikoden_)?iop_memory\\.cpp$" "suikoden_spu2_iop_memory.cpp"
        "namespace ps2x::iop::detail\n{\n    namespace\n    {\n        constexpr uint32_t kDmaSpu0Chcr"
        "#include \"suikoden_spu2.h\"\n\nnamespace ps2x::iop::detail\n{\n    extern SuikodenSpu2 *g_suikodenSpu2;\n    extern const uint64_t *g_suikodenSpu2Cycle;\n    static inline bool suikodenSpu2Reg(uint32_t phys)\n    {\n        return g_suikodenSpu2 != nullptr && phys >= IopMemory::Spu2Base && phys < IopMemory::Spu2Base + SuikodenSpu2::kRegisterBytes;\n    }\n    // SUIKODEN_SPU2_READLOG=1: SPU2 register reads by offset, the most read printed\n    // every 2 s of IOP time (what the sound drivers poll).\n    static inline void suikodenSpu2NoteRead(uint32_t phys, uint32_t value = 0u)\n    {\n        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2_READLOG); return v && v[0] == '1'; }();\n        if (!enabled)\n            return;\n        static std::map<uint32_t, uint64_t> counts;\n        static std::map<uint32_t, uint32_t> lastValue;\n        static uint64_t next = 0u;\n        ++counts[(phys - IopMemory::Spu2Base) & ~1u];\n        lastValue[(phys - IopMemory::Spu2Base) & ~1u] = value;\n        if (*g_suikodenSpu2Cycle < next)\n            return;\n        next = *g_suikodenSpu2Cycle + 36864000u * 2u;\n        std::vector<std::pair<uint64_t, uint32_t>> top;\n        for (const auto &[offset, count] : counts)\n            top.emplace_back(count, offset);\n        std::sort(top.rbegin(), top.rend());\n        std::fprintf(stderr, \"[SPU2READ]\");\n        for (size_t i = 0; i < top.size() && i < 40u; ++i)\n            std::fprintf(stderr, \" %03x:%llu=%x\", top[i].second, static_cast<unsigned long long>(top[i].first), lastValue[top[i].second]);\n        std::fprintf(stderr, \"\\n\");\n        counts.clear();\n    }\n\n    // Upstream routes every SPU2 register access through m_spu2 (its own model); with ours on,\n    // these send them to ours (DEVLOG \"Upstream move: SPU2 comparison\").\n    static inline uint16_t suikodenSpu2Read16(IopSpu2 &own, uint32_t phys)\n    {\n        if (!suikodenSpu2Reg(phys))\n            return own.read16(phys);\n        uint16_t value = g_suikodenSpu2->read(phys - IopMemory::Spu2Base, *g_suikodenSpu2Cycle);\n        suikodenSpu2NoteRead(phys, value);\n        // SUIKODEN_SPU2_ENDX_ALL=1: the default path's stopgap on top of the model (every voice ended).\n        static const bool endxAll = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2_ENDX_ALL); return v && v[0] == '1'; }();\n        const uint32_t local = (phys - IopMemory::Spu2Base) & 0x3FFu;\n        if (endxAll && (local == 0x340u || local == 0x342u))\n            value = static_cast<uint16_t>(local == 0x340u ? 0xFFFFu : 0x00FFu);\n        return value;\n    }\n    static inline void suikodenSpu2Write16(IopSpu2 &own, uint32_t phys, uint16_t value)\n    {\n        if (!suikodenSpu2Reg(phys))\n            return own.write16(phys, value);\n        g_suikodenSpu2->write(phys - IopMemory::Spu2Base, value, *g_suikodenSpu2Cycle);\n    }\n\n    namespace\n    {\n        constexpr uint32_t kDmaToDevice = 1u; // CHCR: from memory to the device\n        constexpr uint32_t kDmaSpu0Chcr"
        "return static_cast<uint8_t>(m_spu2.read16(phys & ~1u) >> ((phys & 1u) * 8u));"
        "return static_cast<uint8_t>(suikodenSpu2Read16(m_spu2, phys & ~1u) >> ((phys & 1u) * 8u));"
        "return m_spu2.read16(phys);"
        "return suikodenSpu2Read16(m_spu2, phys);"
        "return m_spu2.read16(phys) | (static_cast<uint32_t>(m_spu2.read16(phys + 2u)) << 16u);"
        "return suikodenSpu2Read16(m_spu2, phys) | (static_cast<uint32_t>(suikodenSpu2Read16(m_spu2, phys + 2u)) << 16u);"
        "const uint16_t current = m_spu2.read16(phys & ~1u);"
        "const uint16_t current = suikodenSpu2Read16(m_spu2, phys & ~1u);"
        "m_spu2.write16(phys & ~1u,"
        "suikodenSpu2Write16(m_spu2, phys & ~1u,"
        "m_spu2.write16(phys, value);"
        "suikodenSpu2Write16(m_spu2, phys, value);"
        "m_spu2.write16(phys, static_cast<uint16_t>(value));"
        "suikodenSpu2Write16(m_spu2, phys, static_cast<uint16_t>(value));"
        "m_spu2.write16(phys + 2u, static_cast<uint16_t>(value >> 16u));"
        "suikodenSpu2Write16(m_spu2, phys + 2u, static_cast<uint16_t>(value >> 16u));"
        "    uint32_t IopMemory::readHardware32(uint32_t address) const\n    {\n"
        "    uint32_t IopMemory::readHardware32(uint32_t address) const\n    {\n        if (suikodenSpu2Reg(address))\n        {\n            suikodenSpu2NoteRead(address);\n            static const bool endxAll = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2_ENDX_ALL); return v && v[0] == '1'; }();\n            if (endxAll && ((address - Spu2Base) & 0x3FFu) == 0x340u)\n                return 0x00FFFFFFu;\n            return static_cast<uint32_t>(g_suikodenSpu2->read(address - Spu2Base, *g_suikodenSpu2Cycle)) |\n                   (static_cast<uint32_t>(g_suikodenSpu2->read(address - Spu2Base + 2u, *g_suikodenSpu2Cycle)) << 16u);\n        }\n        if (g_suikodenSpu2 && (address == kDmaSpu0Chcr - 8u || address == kDmaSpu1Chcr - 8u))\n        {\n            const int core = address == kDmaSpu1Chcr - 8u ? 1 : 0;\n            if (g_suikodenSpu2->streaming(core))\n                return g_suikodenSpu2->streamAddress(core);\n        }\n"
        "    void IopMemory::writeHardware32(uint32_t address, uint32_t value)\n    {\n"
        "    void IopMemory::writeHardware32(uint32_t address, uint32_t value)\n    {\n        if (suikodenSpu2Reg(address))\n        {\n            g_suikodenSpu2->write(address - Spu2Base, static_cast<uint16_t>(value), *g_suikodenSpu2Cycle);\n            g_suikodenSpu2->write(address - Spu2Base + 2u, static_cast<uint16_t>(value >> 16u), *g_suikodenSpu2Cycle);\n            return;\n        }\n"
        "        if (address != kDmaSpu0Chcr && address != kDmaSpu1Chcr)\n            return;\n"
        "        if (g_suikodenSpu2 && (address == kDmaSpu0Chcr || address == kDmaSpu1Chcr))\n        {\n            // As the transformers port's IopMemory::writeHardware32: the model takes the transfer.\n            const bool core1 = address == kDmaSpu1Chcr;\n            // SUIKODEN_SPU2_DMALOG=1: every start and stop of SPU2 DMA (DEVLOG \"Sound: SPU2 model\").\n            static const bool dmaLog = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2_DMALOG); return v && v[0] == '1'; }();\n            if ((value & kDmaStart) == 0u)\n            {\n                if (dmaLog)\n                    std::fprintf(stderr, \"[SPU2DMA] core%d stop chcr=%08x streaming=%d cycle=%llu\\n\", core1 ? 1 : 0, value, g_suikodenSpu2->streaming(core1 ? 1 : 0) ? 1 : 0, static_cast<unsigned long long>(*g_suikodenSpu2Cycle));\n                g_suikodenSpu2->stopDma(core1 ? 1 : 0); // a stream of samples ends here\n                return;\n            }\n            const uint32_t blockControl = readHardware32(address - 4u);\n            const uint64_t byteCount = static_cast<uint64_t>(std::max<uint32_t>(blockControl & 0xFFFFu, 1u)) *\n                                       std::max<uint32_t>(blockControl >> 16u, 1u) * 4u;\n            const uint32_t source = physicalAddress(m_hardware[address - 8u]);\n            const uint32_t bytes = source < RamSize ? static_cast<uint32_t>(std::min<uint64_t>(byteCount, RamSize - source)) : 0u;\n            const bool toSpu = (value & kDmaToDevice) != 0u;\n            const uint64_t cycles = g_suikodenSpu2->startDma(core1 ? 1 : 0, toSpu, bytes != 0u ? m_ram.data() + source : nullptr,\n                                                             source, bytes, *g_suikodenSpu2Cycle);\n            if (dmaLog)\n                std::fprintf(stderr, \"[SPU2DMA] core%d start chcr=%08x bcr=%08x madr=%06x bytes=%u toSpu=%d admas=%04x -> %s%llu cycle=%llu\\n\", core1 ? 1 : 0, value, blockControl, source, bytes, toSpu ? 1 : 0,\n                             g_suikodenSpu2->read((core1 ? 0x5B0u : 0x1B0u), *g_suikodenSpu2Cycle), cycles == SuikodenSpu2::kDmaStreams ? \"stream \" : \"\", cycles == SuikodenSpu2::kDmaStreams ? 0ull : static_cast<unsigned long long>(cycles), static_cast<unsigned long long>(*g_suikodenSpu2Cycle));\n            if (cycles == SuikodenSpu2::kDmaStreams)\n                return; // busy until the samples have been played (the emulator ends it)\n            if (!toSpu)\n                markOwned(source, bytes);\n            m_hardware[address] = value & ~kDmaStart;\n            m_hardware[address - 8u] = source + bytes;\n            queueInterrupt(core1 ? kDmaSpu1Irq : kDmaSpu0Irq, cycles);\n            return;\n        }\n        if (address != kDmaSpu0Chcr && address != kDmaSpu1Chcr)\n            return;\n")

    suikoden_spu2_patch(ps2_iop "(^|/)(suikoden_)?iop_emulator\\.cpp$" "suikoden_spu2_iop_emulator.cpp"
        "#include \"iop_emulator_const.h\"\n"
        "#include \"iop_emulator_const.h\"\n#include \"suikoden_spu2.h\"\n\nnamespace ps2x::iop::detail\n{\n    extern SuikodenSpu2 *g_suikodenSpu2;\n    extern const uint64_t *g_suikodenSpu2Cycle;\n    bool suikodenSpu2Enabled();\n}\nextern void (*g_suikodenAudioSink)(const int16_t *samples, size_t frames);\n"
        "        std::map<int, uint64_t> pendingDmaInterrupts;\n        std::set<int> suspendedBlockedThreads;\n"
        "        std::map<int, uint64_t> pendingDmaInterrupts;\n        SuikodenSpu2 spu2;              // used when SUIKODEN_SPU2=1 (tools/cmake/spu2.cmake)\n        uint64_t spu2Due = 0u;\n        std::set<int> suspendedBlockedThreads;\n"
        "              loadcore(memory, imports)\n        {\n            reset();\n        }"
        "              loadcore(memory, imports)\n        {\n            reset();\n            if (suikodenSpu2Enabled())\n            {\n                g_suikodenSpu2 = &spu2;\n                g_suikodenSpu2Cycle = &totalCycles;\n                spu2.setIopRam(memory.ram().data(), memory.ram().size());\n                log(LogLevel::Info, \"[IOP] SPU2 model on (SUIKODEN_SPU2=0 turns it off)\");\n            }\n        }"
        "        void servicePendingDmaInterrupts()\n        {"
        "        // SPU2 model (tools/cmake/spu2.cmake): brought up to the IOP clock, its finished\n        // sample streams end their DMA (interrupt 0x24/0x28), its address interrupt is\n        // IRQ 9, and its samples go to the host (runtime/suikoden5_audio.cpp).\n        void serviceSpu2()\n        {\n            constexpr uint64_t kServiceSamples = 16u;\n            spu2.advance(totalCycles);\n            spu2Due = totalCycles + SuikodenSpu2::kCyclesPerSample * kServiceSamples;\n            if (const uint32_t finished = spu2.takeFinishedStreams())\n            {\n                for (int core = 0; core < 2; ++core)\n                {\n                    if ((finished & (1u << core)) == 0u)\n                        continue;\n                    const uint32_t chcr = core != 0 ? 0x1F801508u : 0x1F8010C8u;\n                    // (through the public register path: clearing STR stops the finished stream, a no-op)\n                    memory.write32(chcr - 8u, spu2.streamAddress(core)); // MADR stays at the end\n                    memory.write32(chcr, memory.read32(chcr) & ~(1u << 24u));\n                    pendingDmaInterrupts[core != 0 ? 0x28 : 0x24] = totalCycles;\n                    earliestDmaInterrupt = std::min(earliestDmaInterrupt, totalCycles);\n                }\n            }\n            if (spu2.takeInterrupt())\n            {\n                pendingDmaInterrupts[9] = totalCycles;\n                earliestDmaInterrupt = std::min(earliestDmaInterrupt, totalCycles);\n            }\n            const std::vector<int16_t> &samples = spu2.output();\n            {\n                // SUIKODEN_SPU2_STATS=1: every 2 s of IOP time, active voices per core\n                // (and those with a non-zero envelope), master volumes and output RMS.\n                static const bool stats = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2_STATS); return v && v[0] == '1'; }();\n                static uint64_t nextReport = 0u;\n                static double sum = 0.0;\n                static uint64_t count = 0u;\n                if (stats)\n                {\n                    for (const int16_t sample : samples)\n                    {\n                        sum += static_cast<double>(sample) * sample;\n                        ++count;\n                    }\n                    if (totalCycles >= nextReport)\n                    {\n                        nextReport = totalCycles + 36864000u * 2u;\n                        int active[2] = {}, audible[2] = {};\n                        for (int c = 0; c < 2; ++c)\n                            for (const auto &voice : spu2.m_cores[c].voices)\n                            {\n                                active[c] += voice.phase != 0u ? 1 : 0;\n                                audible[c] += voice.phase != 0u && voice.envelope != 0 ? 1 : 0;\n                            }\n                        static uint64_t lastKeyOns = 0u;\n                        std::fprintf(stderr, \"[SPU2STAT] key-ons %llu voices core0 %d (%d audible) core1 %d (%d audible) master %d/%d %d/%d rms %.0f\\n\",\n                                     static_cast<unsigned long long>(spu2.keyOnCount - lastKeyOns), active[0], audible[0], active[1], audible[1], spu2.m_cores[0].masterLeft.value, spu2.m_cores[0].masterRight.value,\n                                     spu2.m_cores[1].masterLeft.value, spu2.m_cores[1].masterRight.value, count ? std::sqrt(sum / static_cast<double>(count)) : 0.0);\n                        lastKeyOns = spu2.keyOnCount;\n                        sum = 0.0;\n                        count = 0u;\n                    }\n                }\n            }\n            if (samples.size() >= 2048u)\n            {\n                if (g_suikodenAudioSink)\n                    g_suikodenAudioSink(samples.data(), samples.size() / 2u);\n                spu2.clearOutput();\n            }\n        }\n\n        void servicePendingDmaInterrupts()\n        {"
        "                while (totalCycles < target)\n                {\n                    advanceSpu2();\n"
        "                while (totalCycles < target)\n                {\n                    if (g_suikodenSpu2 && totalCycles >= spu2Due)\n                        serviceSpu2();\n                    advanceSpu2();\n"
        "        void advanceSpu2()\n        {\n"
        "        void advanceSpu2()\n        {\n            if (g_suikodenSpu2) // ours mixes (serviceSpu2); upstream's model stays idle\n            {\n                spu2Cycle = totalCycles;\n                return;\n            }\n"
        "                        nextWake = timrman.nextEventCycle(nextWake);\n"
        "                        nextWake = timrman.nextEventCycle(nextWake);\n                        if (g_suikodenSpu2)\n                            nextWake = std::min(nextWake, std::max(spu2Due, totalCycles + 1u));\n")

    # ---- IOP subsystem: opt-in RPC log (SUIKODEN_RPC_LOG=1): each EE->IOP RPC's SID,
    # function and sizes, with the IOP cycle (to compare sound command sequences).
    suikoden_spu2_patch(ps2_iop "(^|/)(suikoden_[a-z0-9_]*)?iop_subsystem\\.cpp$" "suikoden_spu2_iop_subsystem.cpp"
        "        RpcResult emulated = m_impl->emulator.handleRpc(request);\n"
        "        RpcResult emulated = m_impl->emulator.handleRpc(request);\n        {\n            // SUIKODEN_RPC_LOG=1 with SUIKODEN_RPC_LOG_SID=<hex sid>: arguments and reply words of that server's calls.\n            static const uint32_t detailSid = [] { const char *v = suikodenSwitch(suikoden_switch::RPC_LOG_SID); return v ? static_cast<uint32_t>(std::strtoul(v, nullptr, 16)) : 0u; }();\n            if (detailSid != 0u && request.sid == detailSid)\n            {\n                uint32_t sent[4] = {}, reply[4] = {};\n                (void)m_impl->host.readGuest(request.send.address, sent, sizeof(sent));\n                (void)m_impl->host.readGuest(request.receive.address, reply, sizeof(reply));\n                std::fprintf(stderr, \"[RPCLOG]   fn=%u send %08x %08x %08x %08x reply %08x %08x %08x %08x\\n\", request.function,\n                             sent[0], sent[1], sent[2], sent[3], reply[0], reply[1], reply[2], reply[3]);\n            }\n        }\n"
        "    RpcResult IopSubsystem::handleRpc(const RpcRequest &request)\n    {\n"
        "    RpcResult IopSubsystem::handleRpc(const RpcRequest &request)\n    {\n        {\n            static const bool rpcLog = [] { const char *v = suikodenSwitch(suikoden_switch::RPC_LOG); return v && v[0] == '1'; }();\n            if (rpcLog)\n                std::fprintf(stderr, \"[RPCLOG] sid=%08x fn=%u mode=%u send=%u recv=%u\\n\", request.sid, request.function, request.mode,\n                             static_cast<unsigned>(request.send.size), static_cast<unsigned>(request.receive.size));\n        }\n")
endfunction()
