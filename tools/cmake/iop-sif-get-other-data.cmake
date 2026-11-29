# sifcmd export 23 is sceSifGetOtherData(rd, eeSource, iopDest, size, mode): the
# IOP pulls `size` bytes from EE RAM into IOP RAM. The pinned emulator returned 0
# without copying, so SSM.IRX "read" its 0xC500-byte startup resource from EE
# 0x0133EE80 as zeros, failed initialization, and exited its startup thread;
# every later sound-bank load then stayed pending and the title fade-in waited
# on it forever. Copy the data synchronously.
function(suikoden_patch_iop_sif_get_other_data iop_root)
    set(source "${iop_root}/src/emulator/services/iop_rpc.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_iop_rpc.cpp")
    file(READ "${source}" rpc)
    suikoden_replace_once(rpc
        "#include \"iop_rpc.h\"\n\n#include \"../core/iop_cpu.h\"\n#include \"../core/iop_kernel.h\"\n#include \"../core/iop_memory.h\""
        "#include \"iop_rpc.h\"\n\n#include <cstdio>\n#include <cstdlib>\n#include \"core/iop_cpu.h\"\n#include \"core/iop_kernel.h\"\n#include \"core/iop_memory.h\"")
    # Opt-in RPC server log (SUIKODEN_RPC_LOG=1): registrations and removals by module stop.
    suikoden_replace_once(rpc
        "            m_servers[server.sid] = server;\n"
        "            m_servers[server.sid] = server;\n            if (const char *v = suikodenSwitch(suikoden_switch::RPC_LOG); v && v[0] == '1')\n                std::fprintf(stderr, \"[RPCLOG] register sid 0x%x function 0x%x\\n\", server.sid, server.function);\n")
    suikoden_replace_once(rpc
        "            if (function >= base && function < base + size)\n                server = m_servers.erase(server);\n"
        "            if (function >= base && function < base + size)\n            {\n                if (const char *v = suikodenSwitch(suikoden_switch::RPC_LOG); v && v[0] == '1')\n                    std::fprintf(stderr, \"[RPCLOG] remove sid 0x%x function 0x%x (module 0x%x+0x%x)\\n\", server->second.sid, server->second.function, base, size);\n                server = m_servers.erase(server);\n            }\n")
    suikoden_replace_once(rpc
        "        case 23:\n            setV0(0);\n            return true;\n"
        [=[        case 23: // sceSifGetOtherData(rd, eeSource, iopDest, size, mode)
        {
            const uint32_t descriptor = cpu.gpr[4];
            const uint32_t source = cpu.gpr[5];
            const uint32_t destination = cpu.gpr[6];
            const uint32_t size = cpu.gpr[7];
            const uint32_t physical = IopMemory::physicalAddress(destination);
            if (size > IopMemory::RamSize || physical > IopMemory::RamSize - size)
            {
                setV0(static_cast<uint32_t>(-1));
                return true;
            }
            std::vector<uint8_t> data(size);
            if (size != 0u && (!m_host.readGuest(source, data.data(), data.size()) ||
                               !m_memory.writeRam(physical, data.data(), data.size())))
            {
                setV0(static_cast<uint32_t>(-1));
                return true;
            }
            // The copy completes synchronously, so the receive descriptor's RPC
            // header (packet, id, semaphore, mode) needs no completion update.
            (void)descriptor;
            setV0(0);
            return true;
        }
]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL rpc)
        file(WRITE "${output}" "${rpc}")
    endif()
    get_target_property(sources ps2_iop SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/services/iop_rpc\\.cpp$")
    set_property(TARGET ps2_iop PROPERTY SOURCES "${sources}")
    target_sources(ps2_iop PRIVATE "${output}")
    target_include_directories(ps2_iop PRIVATE "${iop_root}/src/emulator/services" "${iop_root}/src/emulator")
endfunction()
