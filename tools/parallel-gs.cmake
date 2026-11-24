# paraLLEl-GS (external/parallel-gs, LGPL-3.0+, ROADMAP "GPU renderer plan") linked into the
# game: runtime/suikoden5_pgs.cpp drives it, opt-in at run time (SUIKODEN_PGS=shadow).
# Skipped with a notice when the checkout is missing (clone it with --recursive).
# The library is added when this file is included (subdirectories cannot be added during
# the deferred call that assembles the game target); suikoden_add_parallel_gs() links it.
set(SUIKODEN_PGS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../external/parallel-gs")
if(EXISTS "${SUIKODEN_PGS_ROOT}/gs/gs_interface.hpp" AND EXISTS "${SUIKODEN_PGS_ROOT}/Granite/vulkan/device.hpp")
    set(SUIKODEN_PGS_FOUND ON)
    function(suikoden_add_parallel_gs_library)
        set(PARALLEL_GS_STANDALONE ON CACHE BOOL "" FORCE)
        # Same C runtime as the rest of the build (/MD); paraLLEl-GS defaults to the static one.
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        add_subdirectory("${SUIKODEN_PGS_ROOT}" "${CMAKE_BINARY_DIR}/parallel-gs" EXCLUDE_FROM_ALL)
        suikoden_patch_parallel_gs_hd()
    endfunction()

    # HD texture replacement (README "HD textures"; runtime/suikoden5_pgs.cpp): build copies of
    # paraLLEl-GS's gs_interface.cpp and gs_renderer.cpp. Before a texture is decoded into its
    # cache, suikodenPgsReplacement() may return a replacement image (the full texture in BC7 at
    # N times the size); it is then used as is: no GPU decode, no sampler feedback or CPU
    # promotion, and the shader gets the texture's logical size (1/(1<<TW), 1/(1<<TH)) and a
    # zero offset, so normalised coordinates land in the larger image. Such images (not RGBA8)
    # are never recycled into the RGBA8 image pool.
    function(suikoden_patch_parallel_gs_hd)
        set(iface_out "${CMAKE_BINARY_DIR}/suikoden_pgs_gs_interface.cpp")
        set(rend_out "${CMAKE_BINARY_DIR}/suikoden_pgs_gs_renderer.cpp")
        file(READ "${SUIKODEN_PGS_ROOT}/gs/gs_interface.cpp" iface)
        file(READ "${SUIKODEN_PGS_ROOT}/gs/gs_renderer.cpp" rend)
        suikoden_replace_once(iface "#include \"gs_interface.hpp\"\n"
            "#include \"gs_interface.hpp\"\nnamespace ParallelGS { struct TextureDescriptor; }\nVulkan::ImageHandle suikodenPgsReplacement(const ParallelGS::TextureDescriptor &desc);\nextern uint32_t g_suikodenPgsTexCbp, g_suikodenPgsTexCsm;\n")
        # The descriptor drops CBP/CSM (the palette lives in a palette bank); the HD hash reads
        # the palette from VRAM at the texture's CBP, so keep them for suikodenPgsReplacement.
        suikoden_replace_once(iface
            "\t// Only affects palette upload\n\tdesc.tex0.desc.CBP = 0;\n"
            "\t// Only affects palette upload\n\tg_suikodenPgsTexCbp = uint32_t(desc.tex0.desc.CBP);\n\tg_suikodenPgsTexCsm = uint32_t(desc.tex0.desc.CSM);\n\tdesc.tex0.desc.CBP = 0;\n")
        suikoden_replace_once(iface
            "\t\t\tdesc.hash = hasher.get();\n\t\t\timage = renderer.create_cached_texture(desc);\n"
            "\t\t\tdesc.hash = hasher.get();\n\t\t\tVulkan::ImageHandle suikodenHd = desc.samples == 1 && desc.rect.levels == 1 ? suikodenPgsReplacement(desc) : Vulkan::ImageHandle{};\n\t\t\tif (suikodenHd)\n\t\t\t{\n\t\t\t\timage = suikodenHd;\n\t\t\t\tif (long_term_cache_texture)\n\t\t\t\t\t(void)tracker.register_cached_texture(state_tracker.tex.page_rects, desc.rect.levels, csa_mask, render_pass.clut_instance, hasher.get(), image);\n\t\t\t\telse\n\t\t\t\t\ttracker.register_short_term_cached_texture(state_tracker.tex.page_rects, desc.rect.levels, hasher.get());\n\t\t\t}\n\t\t\telse\n\t\t\t{\n\t\t\timage = renderer.create_cached_texture(desc);\n")
        suikoden_replace_once(iface
            "\t\t\trenderer.commit_cached_texture(render_pass.tex_infos.size(),\n\t\t\t                               desc.rect.levels == 1 && !long_term_cache_texture &&\n\t\t\t                               !debug_mode.disable_sampler_feedback);\n"
            "\t\t\trenderer.commit_cached_texture(render_pass.tex_infos.size(),\n\t\t\t                               desc.rect.levels == 1 && !long_term_cache_texture &&\n\t\t\t                               !debug_mode.disable_sampler_feedback);\n\t\t\t}\n")
        suikoden_replace_once(iface
            "\t\tinfo.info.sizes = vec4(float(width), float(height),\n\t\t\t\t\t\t\t   1.0f / float(info.view->get_view_width()),\n\t\t\t\t\t\t\t   1.0f / float(info.view->get_view_height()));\n"
            "\t\tconst bool suikodenHdImage = image->get_format() != VK_FORMAT_R8G8B8A8_UNORM;\n\t\tconst float suikodenViewW = suikodenHdImage ? float(width) : float(info.view->get_view_width());\n\t\tconst float suikodenViewH = suikodenHdImage ? float(height) : float(info.view->get_view_height());\n\t\tinfo.info.sizes = vec4(float(width), float(height), 1.0f / suikodenViewW, 1.0f / suikodenViewH);\n")
        suikoden_replace_once(iface
            "\t\t\tinfo.info.region.z = float(info.view->get_view_width()) - 1.0f;\n"
            "\t\t\tinfo.info.region.z = suikodenViewW - 1.0f;\n")
        suikoden_replace_once(iface
            "\t\t\tinfo.info.region.w = float(info.view->get_view_height()) - 1.0f;\n"
            "\t\t\tinfo.info.region.w = suikodenViewH - 1.0f;\n")
        suikoden_replace_once(iface
            "\t\tinfo.info.bias.x = -float(desc.rect.x) * info.info.sizes.z;\n\t\tinfo.info.bias.y = -float(desc.rect.y) * info.info.sizes.w;\n"
            "\t\tinfo.info.bias.x = suikodenHdImage ? 0.0f : -float(desc.rect.x) * info.info.sizes.z;\n\t\tinfo.info.bias.y = suikodenHdImage ? 0.0f : -float(desc.rect.y) * info.info.sizes.w;\n")
        # Scanout images (README "60 fps: performance"): vsync() created circuit1/circuit2/merged
        # (about 4.5 MB each at 1280x896) every VBlank; image creation and destruction in the
        # driver were ~4.6% of the game thread at 60 fps. With high-resolution scanout (no
        # field history kept) they now come from a ring of 10 per role, reused once Granite
        # has waited for that frame context (4 contexts by default, at most 8).
        suikoden_replace_once(rend
            "ScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n"
            "static Vulkan::ImageHandle suikodenScanoutImage(Vulkan::Device &device, const Vulkan::ImageCreateInfo &info, unsigned role, bool pooled)\n{\n\tif (!pooled)\n\t\treturn device.create_image(info);\n\tstatic Vulkan::ImageHandle *pool = new Vulkan::ImageHandle[3 * 10]; // never freed: lives until exit\n\tstatic unsigned next[3] = {};\n\tVulkan::ImageHandle &slot = pool[role * 10 + (next[role]++ % 10)];\n\tif (!slot || slot->get_width() != info.width || slot->get_height() != info.height || slot->get_format() != info.format)\n\t\tslot = device.create_image(info);\n\treturn slot;\n}\n\nScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n")
        suikoden_replace_once(rend
            "\t\t\tcircuit1 = device->create_image(image_info);\n"
            "\t\t\tcircuit1 = suikodenScanoutImage(*device, image_info, 0, high_resolution_scanout);\n")
        suikoden_replace_once(rend
            "\t\t\tcircuit2 = device->create_image(image_info);\n"
            "\t\t\tcircuit2 = suikodenScanoutImage(*device, image_info, 1, high_resolution_scanout);\n")
        suikoden_replace_once(rend
            "\tauto merged = device->create_image(image_info);\n"
            "\tauto merged = suikodenScanoutImage(*device, image_info, 2, high_resolution_scanout);\n")
        suikoden_replace_once(rend
            "void GSRenderer::recycle_image_handle(Vulkan::ImageHandle image)\n{\n"
            "void GSRenderer::recycle_image_handle(Vulkan::ImageHandle image)\n{\n\tif (image->get_format() != VK_FORMAT_R8G8B8A8_UNORM)\n\t\treturn; // HD replacement images (runtime/suikoden5_pgs.cpp) stay out of the pool\n")
        foreach(pair IN ITEMS "iface;${iface_out};gs/gs_interface.cpp" "rend;${rend_out};gs/gs_renderer.cpp")
            list(GET pair 0 var)
            list(GET pair 1 out)
            if(EXISTS "${out}")
                file(READ "${out}" previous)
            else()
                set(previous "")
            endif()
            if(NOT previous STREQUAL "${${var}}")
                file(WRITE "${out}" "${${var}}")
            endif()
        endforeach()
        get_target_property(pgs_sources parallel-gs SOURCES)
        list(FILTER pgs_sources EXCLUDE REGEX "(^|/)gs_(interface|renderer)\\.cpp$")
        set_property(TARGET parallel-gs PROPERTY SOURCES ${pgs_sources} "${iface_out}" "${rend_out}")
        target_include_directories(parallel-gs PRIVATE "${SUIKODEN_PGS_ROOT}/gs")
    endfunction()
    suikoden_add_parallel_gs_library()
else()
    set(SUIKODEN_PGS_FOUND OFF)
    message(STATUS "paraLLEl-GS not found in external/parallel-gs: GPU renderer left out")
endif()

function(suikoden_add_parallel_gs target)
    if(SUIKODEN_PGS_FOUND)
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../runtime/suikoden5_pgs.cpp")
        target_link_libraries(${target} PRIVATE parallel-gs parallel-gs-dump)
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../external/xxhash")
    else()
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../runtime/suikoden5_pgs_stub.cpp")
    endif()
endfunction()
