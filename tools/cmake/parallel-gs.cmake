# paraLLEl-GS (external/parallel-gs, LGPL-3.0+, ROADMAP "GPU renderer plan") linked into the
# game: runtime/suikoden5_pgs.cpp drives it, opt-in at run time (SUIKODEN_PGS=shadow).
# Skipped with a notice when the checkout is missing (clone it with --recursive).
# The library is added when this file is included (subdirectories cannot be added during
# the deferred call that assembles the game target); suikoden_add_parallel_gs() links it.
# Replaces every occurrence of FROM in the variable VAR, failing unless there are exactly EXPECTED.
function(suikoden_replace_count var from to expected)
    set(text "${${var}}")
    string(LENGTH "${text}" before)
    string(REPLACE "${from}" "" stripped "${text}")
    string(LENGTH "${stripped}" after)
    string(LENGTH "${from}" len)
    math(EXPR found "(${before} - ${after}) / ${len}")
    if(NOT found EQUAL expected)
        message(FATAL_ERROR "replace: expected ${expected} occurrence(s), found ${found}: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" text "${text}")
    set(${var} "${text}" PARENT_SCOPE)
endfunction()

# external/ of this checkout, or of the main checkout in a work lane (tools/worktree.sh passes
# SUIKODEN_EXTERNAL_DIR: a lane's external/ is a Linux link Windows cannot follow).
if(NOT SUIKODEN_EXTERNAL_DIR)
    set(SUIKODEN_EXTERNAL_DIR "${CMAKE_CURRENT_LIST_DIR}/../../external")
endif()
set(SUIKODEN_PGS_ROOT "${SUIKODEN_EXTERNAL_DIR}/parallel-gs")
if(EXISTS "${SUIKODEN_PGS_ROOT}/gs/gs_interface.hpp" AND EXISTS "${SUIKODEN_PGS_ROOT}/Granite/vulkan/device.hpp")
    set(SUIKODEN_PGS_FOUND ON)
    function(suikoden_add_parallel_gs_library)
        set(PARALLEL_GS_STANDALONE ON CACHE BOOL "" FORCE)
        # Same C runtime as the rest of the build (/MD); paraLLEl-GS defaults to the static one.
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        add_subdirectory("${SUIKODEN_PGS_ROOT}" "${CMAKE_BINARY_DIR}/parallel-gs" EXCLUDE_FROM_ALL)
        if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            suikoden_pgs_clang_cl_warnings("${SUIKODEN_PGS_ROOT}")
        endif()
        suikoden_patch_parallel_gs_hd()
        if(APPLE)
            # macOS has no clock_nanosleep/TIMER_ABSTIME: Granite's sleep_until_nsecs sleeps the
            # remaining time with nanosleep instead, from a copy of timer.cpp in the build directory.
            file(READ "${SUIKODEN_PGS_ROOT}/Granite/util/timer.cpp" timer_cpp)
            suikoden_replace_once(timer_cpp
                "	constexpr auto timebase = CLOCK_MONOTONIC;\n	struct timespec ts = {};\n	ts.tv_sec = timepoint / 1000000000ll;\n	ts.tv_nsec = timepoint % 1000000000ll;\n	// Linux does not support clock_nanosleep with MONOTONIC_RAW :(\n	int ret;\n	while ((ret = clock_nanosleep(timebase, TIMER_ABSTIME, &ts, nullptr)) == EINTR) {}\n"
                "	int64_t remaining = timepoint - get_current_time_nsecs();\n	while (remaining > 0)\n	{\n		struct timespec ts = {};\n		ts.tv_sec = remaining / 1000000000ll;\n		ts.tv_nsec = remaining % 1000000000ll;\n		if (nanosleep(&ts, nullptr) != 0 && errno != EINTR)\n			break;\n		remaining = timepoint - get_current_time_nsecs();\n	}\n")
            set(timer_out "${CMAKE_BINARY_DIR}/suikoden_granite_timer.cpp")
            file(WRITE "${timer_out}" "${timer_cpp}")
            get_target_property(util_sources granite-util SOURCES)
            list(TRANSFORM util_sources REPLACE "(^|.*/)timer\\.cpp$" "${timer_out}")
            set_property(TARGET granite-util PROPERTY SOURCES "${util_sources}")
        endif()
    endfunction()

    # paraLLEl-GS and Granite add -Wall -Wextra for any Clang. clang-cl reads -Wall as MSVC's /Wall,
    # which it maps to -Weverything: about 27000 warnings (-Wc++98-compat, -Wpadded...) on a clean
    # build, which slowed setup's build window to a crawl (DEVLOG "60 fps: clang-cl for every
    # build", sandbox run 24). /clang:-Wall is Clang's own -Wall.
    function(suikoden_pgs_clang_cl_warnings dir)
        get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(type ${target} TYPE)
            if(type STREQUAL "INTERFACE_LIBRARY")
                continue()
            endif()
            get_target_property(options ${target} COMPILE_OPTIONS)
            if(options AND "-Wall" IN_LIST options)
                list(TRANSFORM options REPLACE "^-Wall$" "/clang:-Wall")
                set_property(TARGET ${target} PROPERTY COMPILE_OPTIONS "${options}")
            endif()
        endforeach()
        get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
        foreach(subdir IN LISTS subdirs)
            suikoden_pgs_clang_cl_warnings("${subdir}")
        endforeach()
    endfunction()

    # HD texture replacement (DEVLOG "HD textures"; runtime/suikoden5_pgs.cpp): build copies of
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
            "#include \"gs_interface.hpp\"\nnamespace ParallelGS { struct TextureDescriptor; }\nVulkan::ImageHandle suikodenPgsReplacement(const ParallelGS::TextureDescriptor &desc);\nextern thread_local uint32_t g_suikodenPgsTexCbp, g_suikodenPgsTexCsm;\n")
        # Rendered textures (DEVLOG "HD textures on rendered pages"): the HD hash reads the CPU copy of
        # VRAM, which in GPU-only mode never sees what the GPU draws. A texture the game renders into
        # (e.g. the palace floor tiles, composed in 64x64 targets each frame) then still hashed as
        # its last upload and got a static HD image. Track per 256-byte block whether VRAM was last
        # written by drawing (or by a local copy of drawn data) rather than by an upload, per
        # instance thread, and never replace a texture that covers such blocks.
        suikoden_replace_once(iface "namespace ParallelGS { struct TextureDescriptor; }\n"
            [=[namespace ParallelGS { struct TextureDescriptor; }
namespace
{
	thread_local uint32_t g_suikodenRenderedBlocks[512]; // per page (32 blocks), bit = drawn since upload
	bool suikodenRenderedOff()
	{
		static const bool off = [] { const char *v = getenv("SUIKODEN_HD_RENDERED"); return v && v[0] == '0'; }();
		return off;
	}
	template <typename Rect>
	void suikodenMarkRendered(const Rect &rect, bool rendered)
	{
		for (unsigned y = 0; y < rect.page_height; y++)
			for (unsigned x = 0; x < rect.page_width; x++)
			{
				uint32_t &bits = g_suikodenRenderedBlocks[(rect.base_page + y * rect.page_stride + x) & 511u];
				bits = rendered ? (bits | rect.block_mask) : (bits & ~rect.block_mask);
			}
	}
	template <typename Rect>
	bool suikodenAnyRendered(const Rect &rect)
	{
		for (unsigned y = 0; y < rect.page_height; y++)
			for (unsigned x = 0; x < rect.page_width; x++)
				if (g_suikodenRenderedBlocks[(rect.base_page + y * rect.page_stride + x) & 511u] & rect.block_mask)
					return true;
		return false;
	}
}
]=])
        suikoden_replace_once(iface "\t\ttracker.mark_fb_write(fb_rect);\n"
            "\t\ttracker.mark_fb_write(fb_rect);\n\t\tsuikodenMarkRendered(fb_rect, true);\n")
        suikoden_replace_once(iface "\t\t\t\ttracker.mark_fb_write(z_rect);\n"
            "\t\t\t\t{ tracker.mark_fb_write(z_rect); suikodenMarkRendered(z_rect, true); }\n")
        suikoden_replace_once(iface "\t\t\t\ttracker.commit_host_write(dst_rect);\n"
            "\t\t\t\t{ tracker.commit_host_write(dst_rect); suikodenMarkRendered(dst_rect, false); }\n")
        suikoden_replace_once(iface "\t\t\ttracker.mark_transfer_write(dst_rect);\n"
            "\t\t\ttracker.mark_transfer_write(dst_rect);\n\t\t\tsuikodenMarkRendered(dst_rect, false);\n")
        suikoden_replace_once(iface "\t\ttransfer_state.copy.needs_shadow_vram = tracker.mark_transfer_copy(dst_rect, src_rect);\n"
            "\t\ttransfer_state.copy.needs_shadow_vram = tracker.mark_transfer_copy(dst_rect, src_rect);\n\t\tsuikodenMarkRendered(dst_rect, suikodenAnyRendered(src_rect));\n")
        # The descriptor drops CBP/CSM (the palette lives in a palette bank); the HD hash reads
        # the palette from VRAM at the texture's CBP, so keep them for suikodenPgsReplacement.
        suikoden_replace_once(iface
            "\t// Only affects palette upload\n\tdesc.tex0.desc.CBP = 0;\n"
            "\t// Only affects palette upload\n\tg_suikodenPgsTexCbp = uint32_t(desc.tex0.desc.CBP);\n\tg_suikodenPgsTexCsm = uint32_t(desc.tex0.desc.CSM);\n\tdesc.tex0.desc.CBP = 0;\n")
        suikoden_replace_once(iface
            "\t\t\tdesc.hash = hasher.get();\n\t\t\timage = renderer.create_cached_texture(desc);\n"
            "\t\t\tdesc.hash = hasher.get();\n\t\t\tconst bool suikodenRendered = !suikodenRenderedOff() && suikodenAnyRendered(compute_page_rect(uint32_t(desc.tex0.desc.TBP0), 0, 0, 1u << uint32_t(desc.tex0.desc.TW), 1u << uint32_t(desc.tex0.desc.TH), uint32_t(desc.tex0.desc.TBW), uint32_t(desc.tex0.desc.PSM)));\n\t\t\tVulkan::ImageHandle suikodenHd = desc.samples == 1 && desc.rect.levels == 1 && !suikodenRendered ? suikodenPgsReplacement(desc) : Vulkan::ImageHandle{};\n\t\t\tif (suikodenHd)\n\t\t\t{\n\t\t\t\timage = suikodenHd;\n\t\t\t\tif (long_term_cache_texture)\n\t\t\t\t\t(void)tracker.register_cached_texture(state_tracker.tex.page_rects, desc.rect.levels, csa_mask, render_pass.clut_instance, hasher.get(), image);\n\t\t\t\telse\n\t\t\t\t\ttracker.register_short_term_cached_texture(state_tracker.tex.page_rects, desc.rect.levels, hasher.get());\n\t\t\t}\n\t\t\telse\n\t\t\t{\n\t\t\timage = renderer.create_cached_texture(desc);\n")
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
        # Scanout images (DEVLOG "60 fps: performance"): vsync() created circuit1/circuit2/merged
        # (about 4.5 MB each at 1280x896) every VBlank; image creation and destruction in the
        # driver were ~4.6% of the game thread at 60 fps. With high-resolution scanout (no
        # field history kept) they now come from a ring of 10 per role, reused once Granite
        # has waited for that frame context (4 contexts by default, at most 8).
        suikoden_replace_once(rend
            "ScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n"
            "static Vulkan::ImageHandle suikodenScanoutImage(Vulkan::Device &device, const Vulkan::ImageCreateInfo &info, unsigned role, bool pooled)\n{\n\tif (!pooled)\n\t\treturn device.create_image(info);\n\tstatic thread_local Vulkan::ImageHandle *pool = new Vulkan::ImageHandle[3 * 10]; // per thread (frame interpolation), never freed\n\tstatic thread_local unsigned next[3] = {};\n\tVulkan::ImageHandle &slot = pool[role * 10 + (next[role]++ % 10)];\n\tif (!slot || slot->get_width() != info.width || slot->get_height() != info.height || slot->get_format() != info.format)\n\t\tslot = device.create_image(info);\n\treturn slot;\n}\n\nScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n")
        suikoden_replace_once(rend
            "\t\t\tcircuit1 = device->create_image(image_info);\n"
            "\t\t\tcircuit1 = suikodenScanoutImage(*device, image_info, 0, high_resolution_scanout);\n")
        suikoden_replace_once(rend
            "\t\t\tcircuit2 = device->create_image(image_info);\n"
            "\t\t\tcircuit2 = suikodenScanoutImage(*device, image_info, 1, high_resolution_scanout);\n")
        suikoden_replace_once(rend
            "\tauto merged = device->create_image(image_info);\n"
            "\tauto merged = suikodenScanoutImage(*device, image_info, 2, high_resolution_scanout);\n")
        # Frame interpolation (DEVLOG "Frame interpolation from GS packets") runs a second
        # instance on its own thread and Vulkan device: the scanout image pool is per thread.
        suikoden_replace_once(rend
            "void GSRenderer::recycle_image_handle(Vulkan::ImageHandle image)\n{\n"
            "void GSRenderer::recycle_image_handle(Vulkan::ImageHandle image)\n{\n\tif (image->get_format() != VK_FORMAT_R8G8B8A8_UNORM)\n\t\treturn; // HD replacement images (runtime/suikoden5_pgs.cpp) stay out of the pool\n")
        # 4x output (DEVLOG "4x output"): with ordered x16 the renderer already computes a 4x4
        # grid of samples per PS2 pixel; the high-resolution scanout averaged them 2x2 into a 2x
        # picture. With g_suikodenPgsOutputScale = 4 (runtime/suikoden5_pgs.cpp) the scanout
        # uses tools/pgs-shaders/sample_circuit_4x.frag (one sample per output pixel, compiled by
        # tools/compile_pgs_shaders.sh) and every 2x factor of the high-resolution path becomes 4.
        set(suikoden_4x_spv "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../pgs-shaders/sample_circuit_4x.spv.inc")
        if(EXISTS "${suikoden_4x_spv}")
            suikoden_replace_once(rend
                "ScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n                                uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,\n                                const Vulkan::Image *promoted1, const Vulkan::Image *promoted2)\n{\n"
                "ScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,\n                                uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,\n                                const Vulkan::Image *promoted1, const Vulkan::Image *promoted2)\n{\n\tconst bool suikodenWant4x = g_suikodenPgsOutputScale == 4 && suikoden4xProgram(device) &&\n\t                            sampling_rate_x_log2 == 2 && sampling_rate_y_log2 == 2 && !promoted1 && !promoted2;\n#define SUIKODEN_SCALE (high_resolution_scanout ? (suikodenWant4x ? 4u : 2u) : 1u)\n")
            suikoden_replace_once(rend
                "#include \"gs_renderer.hpp\"\n"
                "#include \"gs_renderer.hpp\"\nextern int g_suikodenPgsOutputScale; // runtime/suikoden5_pgs.cpp\n// The 4x scanout program per Vulkan device: the main instance's and the interpolation instance's\n// (in-between pictures at the 4x output with SUIKODEN_INTERP_SS=16).\nstatic Vulkan::Device *g_suikoden4xDevice[2] = {};\nstatic Vulkan::Program *g_suikoden4xProgramOf[2] = {};\nstatic Vulkan::Program *suikoden4xProgram(const Vulkan::Device *d)\n{\n\tfor (int i = 0; i < 2; ++i)\n\t\tif (g_suikoden4xDevice[i] == d)\n\t\t\treturn g_suikoden4xProgramOf[i];\n\treturn nullptr;\n}\nstatic thread_local bool g_suikodenCurrent4x = false;\n")
            suikoden_replace_once(rend
                "\tsample_quad[1] = device_->request_program(shaders.quad, shaders.sample_circuit[1]);\n"
                "\tsample_quad[1] = device_->request_program(shaders.quad, shaders.sample_circuit[1]);\n\t{\n\t\tstatic const uint32_t suikodenSpv[] = {\n#include \"${suikoden_4x_spv}\"\n\t\t};\n\t\tVulkan::Shader *suikoden4x = device_->request_shader(suikodenSpv, sizeof(suikodenSpv), &shaders.sample_circuit[0]->get_layout());\n\t\tfor (int i = 0; i < 2; ++i)\n\t\t\tif (!g_suikoden4xDevice[i] || g_suikoden4xDevice[i] == device_)\n\t\t\t{\n\t\t\t\tg_suikoden4xDevice[i] = device_;\n\t\t\t\tg_suikoden4xProgramOf[i] = suikoden4x ? device_->request_program(shaders.quad, suikoden4x) : nullptr;\n\t\t\t\tbreak;\n\t\t\t}\n\t}\n")
            suikoden_replace_once(rend
                "\tcmd.set_program(sample_quad[promoted ? 1 : 0]);\n"
                "\tcmd.set_program(g_suikodenCurrent4x ? suikoden4xProgram(device) : sample_quad[promoted ? 1 : 0]);\n")
            suikoden_replace_once(rend
                "\t\tvalid_extent.width *= 2;\n\t\tvalid_extent.height *= 2;\n"
                "\t\tvalid_extent.width *= g_suikodenCurrent4x ? 4u : 2u;\n\t\tvalid_extent.height *= g_suikodenCurrent4x ? 4u : 2u;\n")
            suikoden_replace_count(rend
                "\t\t\t\timage_info.width *= 2;\n\t\t\t\timage_info.height *= 2;\n"
                "\t\t\t\timage_info.width *= SUIKODEN_SCALE;\n\t\t\t\timage_info.height *= SUIKODEN_SCALE;\n" 2)
            suikoden_replace_count(rend
                "\t\t\thoriz_resolution0 >>= 1;\n\t\t\thoriz_resolution1 >>= 1;\n"
                "\t\t\thoriz_resolution0 /= SUIKODEN_SCALE;\n\t\t\thoriz_resolution1 /= SUIKODEN_SCALE;\n" 1)
            suikoden_replace_count(rend
                "\t\t\teffective_mode_width *= 2;\n\t\t\teffective_mode_height *= 2;\n"
                "\t\t\teffective_mode_width *= SUIKODEN_SCALE;\n\t\t\teffective_mode_height *= SUIKODEN_SCALE;\n" 1)
            suikoden_replace_count(rend
                " >> int(high_resolution_scanout);"
                " / SUIKODEN_SCALE;" 2)
            suikoden_replace_count(rend
                " << int(high_resolution_scanout);"
                " * SUIKODEN_SCALE;" 2)
            suikoden_replace_count(rend
                "\t\t\t\tvp.x *= 2.0f;\n\t\t\t\tvp.y *= 2.0f;\n\t\t\t\tvp.width *= 2.0f;\n\t\t\t\tvp.height *= 2.0f;\n"
                "\t\t\t\tvp.x *= float(SUIKODEN_SCALE);\n\t\t\t\tvp.y *= float(SUIKODEN_SCALE);\n\t\t\t\tvp.width *= float(SUIKODEN_SCALE);\n\t\t\t\tvp.height *= float(SUIKODEN_SCALE);\n" 2)
            suikoden_replace_count(rend
                "\t\t\tsample_crtc_circuit(cmd, *circuit1,"
                "\t\t\tg_suikodenCurrent4x = SUIKODEN_SCALE == 4u;\n\t\t\tsample_crtc_circuit(cmd, *circuit1," 1)
            suikoden_replace_count(rend
                "\t\t\tsample_crtc_circuit(cmd, *circuit2,"
                "\t\t\tg_suikodenCurrent4x = SUIKODEN_SCALE == 4u;\n\t\t\tsample_crtc_circuit(cmd, *circuit2," 1)
        else()
            message(STATUS "paraLLEl-GS 4x output left out: run tools/compile_pgs_shaders.sh")
        endif()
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
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_pgs.cpp"
                                         "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_interp.cpp") # frame interpolation
        target_link_libraries(${target} PRIVATE parallel-gs parallel-gs-dump)
        target_include_directories(${target} PRIVATE "${SUIKODEN_EXTERNAL_DIR}/xxhash")
    else()
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_pgs_stub.cpp")
    endif()
endfunction()
