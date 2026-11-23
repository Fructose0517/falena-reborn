# The software GS rasterizer draws on the EE thread. On screens covered by large
# textured triangles (the name-entry background), rasterization took ~90% of that
# thread, the game ran only a few logic frames per second, and short key presses
# fell between pad reads. Rows of one triangle never share pixels: WritePixel only
# reads/writes its own framebuffer and Z values, and SampleTexture only reads. Split
# large triangles into row bands rasterized in parallel; primitives stay ordered.
function(suikoden_patch_gs_parallel_raster runtime_root)
    set(source "${runtime_root}/src/lib/gs/gs_cpu_backend.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_gs_cpu_backend.cpp")
    file(READ "${source}" backend)
    suikoden_replace_once(backend
        "#include <atomic>\n#include <algorithm>\n"
        "#include <atomic>\n#include <algorithm>\n#include <execution>\n#include <numeric>\n#include <thread>\n#include <vector>\n")
    # The texture page cache is a single shared 8 KiB page copy; concurrent rows
    # corrupted it. Use a per-thread cache, cleared when any backend invalidates
    # its cache (global generation) or when a different VRAM buffer is read.
    suikoden_replace_once(backend "using namespace GSInternal;\n"
        "using namespace GSInternal;\n\nnamespace\n{\n    std::atomic<uint64_t> g_texturePageCacheGeneration{0};\n}\n")
    set(invalidation_count 0)
    set(remaining "${backend}")
    string(FIND "${remaining}" "m_texturePageCache.Invalidate();" position)
    while(NOT position EQUAL -1)
        math(EXPR invalidation_count "${invalidation_count} + 1")
        math(EXPR position "${position} + 1")
        string(SUBSTRING "${remaining}" ${position} -1 remaining)
        string(FIND "${remaining}" "m_texturePageCache.Invalidate();" position)
    endwhile()
    if(NOT invalidation_count EQUAL 2)
        message(FATAL_ERROR "Unexpected upstream source: expected 2 texture cache invalidations, found ${invalidation_count}")
    endif()
    string(REPLACE "m_texturePageCache.Invalidate();"
        "m_texturePageCache.Invalidate();\n    g_texturePageCacheGeneration.fetch_add(1, std::memory_order_relaxed);" backend "${backend}")
    suikoden_replace_once(backend
        "    return GSMem::ReadTexture(m_texturePageCache, m_vram, psm, base, bw, x, y);"
        "    thread_local GSMem::TexturePageCache cache;\n    thread_local uint64_t cacheGeneration = UINT64_MAX;\n    thread_local const uint8_t *cacheVram = nullptr;\n    const uint64_t generation = g_texturePageCacheGeneration.load(std::memory_order_relaxed);\n    if (cacheGeneration != generation || cacheVram != m_vram)\n    {\n        cache.Invalidate();\n        cacheGeneration = generation;\n        cacheVram = m_vram;\n    }\n    return GSMem::ReadTexture(cache, m_vram, psm, base, bw, x, y);")
    suikoden_replace_once(backend
        "    constexpr float kEdgeEpsilon = 1.0e-4f;\n\n    for (int y = minY; y <= maxY; ++y)"
        "    const int64_t fixedX0 = static_cast<int64_t>(std::llround(fx0 * 16.0f));\n    const int64_t fixedY0 = static_cast<int64_t>(std::llround(fy0 * 16.0f));\n    const int64_t fixedX1 = static_cast<int64_t>(std::llround(fx1 * 16.0f));\n    const int64_t fixedY1 = static_cast<int64_t>(std::llround(fy1 * 16.0f));\n    const int64_t fixedX2 = static_cast<int64_t>(std::llround(fx2 * 16.0f));\n    const int64_t fixedY2 = static_cast<int64_t>(std::llround(fy2 * 16.0f));\n    const auto edge = [](int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)\n    {\n        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);\n    };\n    const int64_t area = edge(fixedX0, fixedY0, fixedX1, fixedY1, fixedX2, fixedY2);\n    if (area == 0)\n        return;\n    const auto isTopLeft = [](int64_t ax, int64_t ay, int64_t bx, int64_t by)\n    {\n        const int64_t dx = bx - ax;\n        const int64_t dy = by - ay;\n        return dy < 0 || (dy == 0 && dx > 0);\n    };\n    const bool positiveWinding = area > 0;\n    const bool edge0TopLeft = positiveWinding ? isTopLeft(fixedX1, fixedY1, fixedX2, fixedY2) : isTopLeft(fixedX2, fixedY2, fixedX1, fixedY1);\n    const bool edge1TopLeft = positiveWinding ? isTopLeft(fixedX2, fixedY2, fixedX0, fixedY0) : isTopLeft(fixedX0, fixedY0, fixedX2, fixedY2);\n    const bool edge2TopLeft = positiveWinding ? isTopLeft(fixedX0, fixedY0, fixedX1, fixedY1) : isTopLeft(fixedX1, fixedY1, fixedX0, fixedY0);\n    const auto coversEdge = [area](int64_t value, bool topLeft)\n    {\n        return area > 0 ? (value > 0 || (value == 0 && topLeft)) : (value < 0 || (value == 0 && topLeft));\n    };\n\n    for (int y = minY; y <= maxY; ++y)")
    suikoden_replace_once(backend
        "            if (w0 < -kEdgeEpsilon || w1 < -kEdgeEpsilon || w2 < -kEdgeEpsilon)\n                continue;"
        "            const int64_t pixelX = static_cast<int64_t>(x) * 16 + 8;\n            const int64_t pixelY = static_cast<int64_t>(y) * 16 + 8;\n            const int64_t edge0 = edge(fixedX1, fixedY1, fixedX2, fixedY2, pixelX, pixelY);\n            const int64_t edge1 = edge(fixedX2, fixedY2, fixedX0, fixedY0, pixelX, pixelY);\n            const int64_t edge2 = edge(fixedX0, fixedY0, fixedX1, fixedY1, pixelX, pixelY);\n            if (!coversEdge(edge0, edge0TopLeft) || !coversEdge(edge1, edge1TopLeft) || !coversEdge(edge2, edge2TopLeft))\n                continue;")
    suikoden_replace_once(backend
        "    for (int y = minY; y <= maxY; ++y)\n    {\n        float py = static_cast<float>(y) + 0.5f;\n        for (int x = minX; x <= maxX; ++x)\n        {\n            float px = static_cast<float>(x) + 0.5f;\n\n            float w0 = (((fy1 - fy2)"
        "    auto rasterRows = [&](int rowBegin, int rowEnd)\n    {\n    for (int y = rowBegin; y <= rowEnd; ++y)\n    {\n        float py = static_cast<float>(y);\n        for (int x = minX; x <= maxX; ++x)\n        {\n            float px = static_cast<float>(x);\n\n            float w0 = (((fy1 - fy2)")
    suikoden_replace_once(backend
        "            WritePixel(state, x, y, static_cast<u32>(z + 0.5), r, g, b, a, fog);\n        }\n    }\n}\n\nvoid GSCpuBackend::DrawLine"
        [=[            WritePixel(state, x, y, static_cast<u32>(z + 0.5), r, g, b, a, fog);
        }
    }
    };

    const int rows = maxY - minY + 1;
    const int columns = maxX - minX + 1;
    if (rows < 16 || static_cast<int64_t>(rows) * columns < 32768)
    {
        rasterRows(minY, maxY);
        return;
    }
    const int workers = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    const int bands = std::max(1, std::min(rows / 8, workers));
    std::vector<int> bandIds(static_cast<size_t>(bands));
    std::iota(bandIds.begin(), bandIds.end(), 0);
    std::for_each(std::execution::par, bandIds.begin(), bandIds.end(), [&](int band)
                  {
                      const int first = minY + rows * band / bands;
                      const int last = minY + rows * (band + 1) / bands - 1;
                      if (last >= first)
                          rasterRows(first, last);
                  });
}

void GSCpuBackend::DrawLine]=])
    # The GS interpolates vertex attributes (texture coordinates, colour, Z)
    # at integer pixel coordinates, not at pixel centres: games set texel-centre
    # UVs (n + 0.5) for that. Suikoden V's 9-slice dialogue boxes map each row
    # to v = 32.5 + k; sampled at y + 0.5 every row fell between two texels and
    # the last row of each piece filtered in the next piece of the atlas, a 1px
    # grey line across boxes and portraits (private/attempts/dlg-line-331).
    # Coverage (the fixed-point edge test above) is unchanged.
    suikoden_replace_once(backend
        "            float ty = (static_cast<float>(y - unclippedY0) + 0.5f) / spriteH;"
        "            float ty = static_cast<float>(y - unclippedY0) / spriteH;")
    suikoden_replace_once(backend
        "                float tx = (static_cast<float>(x - unclippedX0) + 0.5f) / spriteW;"
        "                float tx = static_cast<float>(x - unclippedX0) / spriteW;")
    # Band-parallel rasterisation (runtime/suikoden5_gs_async.cpp): each band thread
    # walks every primitive in order and draws only the rows it owns (8-row bands
    # dealt out in turn), so a pixel is always drawn by the same thread in
    # submission order, without locks (the scheme of transformers-armada-recomp's
    # GS renderer). Band threads call Submit without the backend lock; the async
    # worker keeps everything else (CLUT loads, transfers, flushes, snapshots,
    # lines and points) behind barriers.
    suikoden_replace_once(backend "using namespace GSInternal;\n"
        "using namespace GSInternal;\n\nthread_local int g_suikodenBandIndex = 0;\nthread_local int g_suikodenBandCount = 1;\nstatic inline bool suikodenOwnsRow(int y) { return g_suikodenBandCount <= 1 || ((y >> 3) % g_suikodenBandCount) == g_suikodenBandIndex; }\n")
    suikoden_replace_once(backend
        "void GSCpuBackend::Submit(const GSPrimitiveBatch &batch)\n{\n    std::lock_guard<std::mutex> lock(m_mutex);"
        "void GSCpuBackend::Submit(const GSPrimitiveBatch &batch)\n{\n    if (g_suikodenBandCount > 1)\n    {\n        if (m_vram && batch.vertexCount != 0u)\n            DrawPrimitive(batch);\n        return;\n    }\n    std::lock_guard<std::mutex> lock(m_mutex);")
    suikoden_replace_once(backend
        "        for (int y = drawY0; y <= drawY1; ++y)\n        {\n            float ty"
        "        for (int y = drawY0; y <= drawY1; ++y)\n        {\n            if (!suikodenOwnsRow(y))\n                continue;\n            float ty")
    suikoden_replace_once(backend
        "        for (int y = drawY0; y <= drawY1; ++y)\n            for (int x = drawX0; x <= drawX1; ++x)\n                WritePixel(state, x, y, z1, r, g, b, a, v1.fog);"
        "        for (int y = drawY0; y <= drawY1; ++y)\n            if (suikodenOwnsRow(y))\n                for (int x = drawX0; x <= drawX1; ++x)\n                    WritePixel(state, x, y, z1, r, g, b, a, v1.fog);")
    suikoden_replace_once(backend
        "    for (int y = rowBegin; y <= rowEnd; ++y)\n    {\n        float py = static_cast<float>(y);"
        "    for (int y = rowBegin; y <= rowEnd; ++y)\n    {\n        if (!suikodenOwnsRow(y))\n            continue;\n        float py = static_cast<float>(y);")
    # CLUT loads in band order: on band threads the palette (and its CBP cache) is a
    # thread-local copy, and each band applies CLUT loads from the ring in queue order,
    # so a CLUT load is no longer a barrier. It was the most frequent one, about 3,300 a
    # second at the harbour (private/attempts/harbour-bands-kinds-439). The worker keeps
    # loading m_clut for the primitives it draws itself (lines, points).
    suikoden_replace_once(backend "static inline bool suikodenOwnsRow(int y)"
        "thread_local std::array<uint16_t, 512> g_suikodenBandClut{};\nthread_local std::array<uint32_t, 2> g_suikodenBandClutCbp{};\n#define SUIKODEN_CLUT (g_suikodenBandCount > 1 ? g_suikodenBandClut : m_clut)\n#define SUIKODEN_CLUT_CBP (g_suikodenBandCount > 1 ? g_suikodenBandClutCbp : m_clutCbp)\nstatic inline bool suikodenOwnsRow(int y)")
    string(REPLACE "m_clut[" "SUIKODEN_CLUT[" backend "${backend}")
    string(REPLACE "m_clutCbp[" "SUIKODEN_CLUT_CBP[" backend "${backend}")
    suikoden_replace_once(backend
        "void GSCpuBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)\n{\n    std::lock_guard<std::mutex> lock(m_mutex);"
        "void GSCpuBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)\n{\n    std::unique_lock<std::mutex> lock(m_mutex, std::defer_lock);\n    if (g_suikodenBandCount <= 1)\n        lock.lock();")
    suikoden_replace_once(backend
        "    if (rows < 16 || static_cast<int64_t>(rows) * columns < 32768)\n"
        "    if (g_suikodenBandCount > 1 || rows < 16 || static_cast<int64_t>(rows) * columns < 32768)\n")
    # Exact speed-ups of the triangle loop (README "Lordlake speed: rasteriser").
    # The edge functions are linear in x: step them by integers instead of three
    # 64-bit products per pixel, and leave a row once it has left the triangle (the
    # covered pixels of a row are one run: each edge test is a half-line in x).
    # The barycentric weights are computed exactly as before, only for covered pixels.
    suikoden_replace_once(backend
        "        float py = static_cast<float>(y);\n        for (int x = minX; x <= maxX; ++x)\n        {\n            float px = static_cast<float>(x);\n\n            float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * winding) * invAbsDenom;\n            float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * winding) * invAbsDenom;\n            float w2 = 1.0f - w0 - w1;\n\n            const int64_t pixelX = static_cast<int64_t>(x) * 16 + 8;\n            const int64_t pixelY = static_cast<int64_t>(y) * 16 + 8;\n            const int64_t edge0 = edge(fixedX1, fixedY1, fixedX2, fixedY2, pixelX, pixelY);\n            const int64_t edge1 = edge(fixedX2, fixedY2, fixedX0, fixedY0, pixelX, pixelY);\n            const int64_t edge2 = edge(fixedX0, fixedY0, fixedX1, fixedY1, pixelX, pixelY);\n            if (!coversEdge(edge0, edge0TopLeft) || !coversEdge(edge1, edge1TopLeft) || !coversEdge(edge2, edge2TopLeft))\n                continue;\n"
        "        float py = static_cast<float>(y);\n        const int64_t pixelY = static_cast<int64_t>(y) * 16 + 8;\n        const int64_t firstX = static_cast<int64_t>(minX) * 16 + 8;\n        int64_t edge0 = edge(fixedX1, fixedY1, fixedX2, fixedY2, firstX, pixelY);\n        int64_t edge1 = edge(fixedX2, fixedY2, fixedX0, fixedY0, firstX, pixelY);\n        int64_t edge2 = edge(fixedX0, fixedY0, fixedX1, fixedY1, firstX, pixelY);\n        const int64_t step0 = -(fixedY2 - fixedY1) * 16;\n        const int64_t step1 = -(fixedY0 - fixedY2) * 16;\n        const int64_t step2 = -(fixedY1 - fixedY0) * 16;\n        bool inside = false;\n        for (int x = minX; x <= maxX; ++x, edge0 += step0, edge1 += step1, edge2 += step2)\n        {\n            if (!coversEdge(edge0, edge0TopLeft) || !coversEdge(edge1, edge1TopLeft) || !coversEdge(edge2, edge2TopLeft))\n            {\n                if (inside)\n                    break;\n                continue;\n            }\n            inside = true;\n            float px = static_cast<float>(x);\n\n            float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * winding) * invAbsDenom;\n            float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * winding) * invAbsDenom;\n            float w2 = 1.0f - w0 - w1;\n")
    # A band leaves a triangle at once when none of its 8-row stripes meets the
    # triangle's rows. Every band walks every primitive, so the setup below (six
    # llround calls, edge setup) ran 8 times for each of the ~23,000 small triangles
    # of a Lordlake frame: 8 bands were only 2.6x faster than one in replay.
    suikoden_replace_once(backend "static inline bool suikodenOwnsRow(int y)"
        "static inline bool suikodenOwnsAnyRow(int minY, int maxY)\n{\n    if (g_suikodenBandCount <= 1)\n        return true;\n    if (maxY < minY)\n        return false;\n    const int first = minY >> 3;\n    const int last = maxY >> 3;\n    if (last - first + 1 >= g_suikodenBandCount)\n        return true;\n    for (int stripe = first; stripe <= last; ++stripe)\n        if (stripe % g_suikodenBandCount == g_suikodenBandIndex)\n            return true;\n    return false;\n}\nstatic inline bool suikodenOwnsRow(int y)")
    suikoden_replace_once(backend
        "    maxY = clampInt(maxY, ctx.scissor.y0, ctx.scissor.y1);\n\n    float denom"
        "    maxY = clampInt(maxY, ctx.scissor.y0, ctx.scissor.y1);\n    if (!suikodenOwnsAnyRow(minY, maxY))\n        return;\n\n    float denom")
    # std::lround on a non-negative float equals truncating (double)x + 0.5 (exact in
    # double); values in (-0.5, 0) give 0 both ways. Bilinear filtering rounds four
    # channels per pixel, and the library call showed in the profile.
    suikoden_replace_once(backend
        "        return clampU8(static_cast<int>(std::lround(top + (bottom - top) * fy)));"
        "        const float value = top + (bottom - top) * fy;\n        return clampU8(value >= 0.0f ? static_cast<int>(static_cast<double>(value) + 0.5) : static_cast<int>(std::lround(value)));")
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
