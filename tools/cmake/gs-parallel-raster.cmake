# The CPU GS renderer (fallback: SUIKODEN_PGS=cpu, and the analysis tools; players' default draws on
# the GPU, runtime/suikoden5_pgs.cpp). Upstream PS2Recomp ccc1655 rewrote it with its own band
# workers (RasterWorkers) and faster loops, so our band-parallel rasterisation, per-thread texture
# cache and palette, band early-out and exact loop speed-ups were dropped with the move (DEVLOG
# "Upstream move: GS"); runtime/suikoden5_gs_async.cpp still moves drawing off the game thread and
# draws with one band, upstream's workers splitting each draw. One correctness fix remains.
function(suikoden_patch_gs_parallel_raster runtime_root)
    set(source "${runtime_root}/src/lib/gs/gs_cpu_backend.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_gs_cpu_backend.cpp")
    file(READ "${source}" backend)
    # The GS interpolates vertex attributes (texture coordinates, colour, Z) at integer pixel
    # coordinates, not at pixel centres: games set texel-centre UVs (n + 0.5) for that. Suikoden V's
    # 9-slice dialogue boxes are sprites that map each row to v = 32.5 + k; sampled at y + 0.5 every
    # row fell between two texels and the last row of each piece filtered in the next piece of the
    # atlas, a 1px grey line across boxes and portraits (private/attempts/dlg-line-331).
    suikoden_replace_once(backend
        "            float tx = (static_cast<float>(x - unclippedX0) + 0.5f) / spriteW;"
        "            float tx = static_cast<float>(x - unclippedX0) / spriteW;")
    suikoden_replace_once(backend
        "            float ty = (static_cast<float>(y - unclippedY0) + 0.5f) / spriteH;"
        "            float ty = static_cast<float>(y - unclippedY0) / spriteH;")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL backend)
        file(WRITE "${output}" "${backend}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/gs/gs_cpu_backend\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
