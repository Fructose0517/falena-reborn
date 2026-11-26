# libgraph's sceGsLoadImage/sceGsStoreImage hold vram_addr as a GS block address
# (word address / 64, the unit of BITBLTBUF DBP/SBP). The runtime HLE of
# sceGsExecLoadImage/sceGsExecStoreImage multiplied it by 8 as if it were a page
# number. Suikoden V's battle transition reads the last frame back with
# sceGsExecStoreImage(vram_addr 0x1180 = FRAME FBP 0x8C): the HLE read from block
# 0x8C00 & 0x3FFF = 0x0C00 (page 96, inside the other buffer), so the warped
# picture showed the field shifted by 384 pixels and wrapped in 32-row pages
# (private/attempts/trans-gs-559, DEVLOG "Battle transition: StoreImage address").
function(suikoden_patch_ee_gs_image runtime_root)
    set(stubs "${runtime_root}/src/lib/Kernel/Stubs")
    file(READ "${stubs}/GS.cpp" gs)
    suikoden_replace_once(gs
        "        uint32_t dbp = (static_cast<uint32_t>(img.vram_addr) * 2048u) / 256u;"
        "        uint32_t dbp = static_cast<uint32_t>(img.vram_addr); // block address (word / 64)")
    suikoden_replace_once(gs
        "        uint32_t sbp = (static_cast<uint32_t>(img.vram_addr) * 2048u) / 256u;"
        "        uint32_t sbp = static_cast<uint32_t>(img.vram_addr); // block address (word / 64)")
    # Frame interpolation's frame boundary (DEVLOG "Frame interpolation from GS packets"): the
    # game swaps display buffers through sceGsSwapDBuffDc; each swap ends a frame.
    string(FIND "${gs}" "        applyGsDispEnv(runtime, db.disp[which]);\n" swap_at)
    if(swap_at EQUAL -1)
        message(FATAL_ERROR "ee-gs-image: sceGsSwapDBuff display write not found")
    endif()
    string(REPLACE "        applyGsDispEnv(runtime, db.disp[which]);\n"
                   "        applyGsDispEnv(runtime, db.disp[which]);\n        suikodenGsDispfbWrite(db.disp[which].dispfb);\n" gs "${gs}")
    suikoden_replace_once(gs "        applyGsDispEnv(runtime, env);\n"
                             "        applyGsDispEnv(runtime, env);\n        suikodenGsDispfbWrite(env.dispfb);\n")
    string(PREPEND gs "#include <cstdint>\nvoid suikodenGsDispfbWrite(uint64_t value); // runtime/suikoden5_pgs.cpp\n")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ee_gs.cpp")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL gs)
        file(WRITE "${output}" "${gs}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Stubs/GS\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
    set_property(SOURCE "${output}" TARGET_DIRECTORY ps2_runtime APPEND PROPERTY INCLUDE_DIRECTORIES "${stubs}")
endfunction()
