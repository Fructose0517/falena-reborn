# The CPU GS renderer (fallback: SUIKODEN_PGS=cpu, and the analysis tools; players' default draws on
# the GPU, runtime/suikoden5_pgs.cpp). Upstream PS2Recomp ccc1655 rewrote it with its own band
# workers (RasterWorkers) and faster loops, so our band-parallel rasterisation, per-thread texture
# cache and palette, band early-out and exact loop speed-ups were dropped with the move (DEVLOG
# "Upstream move: GS"); runtime/suikoden5_gs_async.cpp still moves drawing off the game thread and
# draws with one band, upstream's workers splitting each draw. Two correctness fixes remain.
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
    # Triangle coverage by the GS's own rule (from the pinned renderer's patches, dropped by mistake at
    # first; DEVLOG "Upstream move: GS"): vertices in 1/16-pixel fixed point, pixel centres tested
    # exactly with the top-left rule, so a pixel on an edge two triangles share is drawn by exactly
    # one of them. Upstream tests float weights with a tolerance, which lets both draw it: the
    # semi-transparent dialogue boxes (triangle pairs) were blended twice along their seams, thin grey
    # lines across boxes and portraits (cpu-upstream-2215). Its row clipping stays (it only narrows
    # the columns tested). Attributes are interpolated at integer pixel positions, as for sprites.
    suikoden_replace_once(backend
        "    constexpr float kEdgeEpsilon = 1.0e-4f;\n\n    // Each weight is linear in px along a row."
        [=[    constexpr float kEdgeEpsilon = 1.0e-4f;
    const int64_t suikodenFx0 = static_cast<int64_t>(std::llround(fx0 * 16.0f));
    const int64_t suikodenFy0 = static_cast<int64_t>(std::llround(fy0 * 16.0f));
    const int64_t suikodenFx1 = static_cast<int64_t>(std::llround(fx1 * 16.0f));
    const int64_t suikodenFy1 = static_cast<int64_t>(std::llround(fy1 * 16.0f));
    const int64_t suikodenFx2 = static_cast<int64_t>(std::llround(fx2 * 16.0f));
    const int64_t suikodenFy2 = static_cast<int64_t>(std::llround(fy2 * 16.0f));
    const auto suikodenEdge = [](int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
    {
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    };
    const int64_t suikodenArea = suikodenEdge(suikodenFx0, suikodenFy0, suikodenFx1, suikodenFy1, suikodenFx2, suikodenFy2);
    if (suikodenArea == 0)
        return;
    const auto suikodenTopLeft = [](int64_t ax, int64_t ay, int64_t bx, int64_t by)
    {
        const int64_t dx = bx - ax;
        const int64_t dy = by - ay;
        return dy < 0 || (dy == 0 && dx > 0);
    };
    const bool suikodenPositive = suikodenArea > 0;
    const bool suikodenTl0 = suikodenPositive ? suikodenTopLeft(suikodenFx1, suikodenFy1, suikodenFx2, suikodenFy2) : suikodenTopLeft(suikodenFx2, suikodenFy2, suikodenFx1, suikodenFy1);
    const bool suikodenTl1 = suikodenPositive ? suikodenTopLeft(suikodenFx2, suikodenFy2, suikodenFx0, suikodenFy0) : suikodenTopLeft(suikodenFx0, suikodenFy0, suikodenFx2, suikodenFy2);
    const bool suikodenTl2 = suikodenPositive ? suikodenTopLeft(suikodenFx0, suikodenFy0, suikodenFx1, suikodenFy1) : suikodenTopLeft(suikodenFx1, suikodenFy1, suikodenFx0, suikodenFy0);
    const auto suikodenCoversEdge = [suikodenPositive](int64_t value, bool topLeft)
    {
        return suikodenPositive ? (value > 0 || (value == 0 && topLeft)) : (value < 0 || (value == 0 && topLeft));
    };
    const auto suikodenCovers = [&](int x, int64_t pixelY)
    {
        const int64_t pixelX = static_cast<int64_t>(x) * 16 + 8;
        return suikodenCoversEdge(suikodenEdge(suikodenFx1, suikodenFy1, suikodenFx2, suikodenFy2, pixelX, pixelY), suikodenTl0) &&
               suikodenCoversEdge(suikodenEdge(suikodenFx2, suikodenFy2, suikodenFx0, suikodenFy0, pixelX, pixelY), suikodenTl1) &&
               suikodenCoversEdge(suikodenEdge(suikodenFx0, suikodenFy0, suikodenFx1, suikodenFy1, pixelX, pixelY), suikodenTl2);
    };

    // Each weight is linear in px along a row.]=])
    suikoden_replace_once(backend
        "        float py = static_cast<float>(y) + 0.5f;\n        int spanX0 = minX;\n"
        "        float py = static_cast<float>(y) + 0.5f;\n        const float pyw = static_cast<float>(y); // attributes at integer pixel positions\n        const int64_t suikodenPixelY = static_cast<int64_t>(y) * 16 + 8;\n        int spanX0 = minX;\n")
    suikoden_replace_once(backend
        [=[                    float px = static_cast<float>(x) + 0.5f;
                    float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * winding) * invAbsDenom;
                    float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * winding) * invAbsDenom;
                    float w2 = 1.0f - w0 - w1;
                    xs[count] = x;
                    w0s[count] = w0;
                    w1s[count] = w1;
                    w2s[count] = w2;
                    count += (w0 < -kEdgeEpsilon || w1 < -kEdgeEpsilon || w2 < -kEdgeEpsilon) ? 0 : 1;
]=]
        [=[                    float px = static_cast<float>(x);
                    float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (pyw - fy2)) * winding) * invAbsDenom;
                    float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (pyw - fy2)) * winding) * invAbsDenom;
                    float w2 = 1.0f - w0 - w1;
                    xs[count] = x;
                    w0s[count] = w0;
                    w1s[count] = w1;
                    w2s[count] = w2;
                    count += suikodenCovers(x, suikodenPixelY) ? 1 : 0;
]=])
    suikoden_replace_once(backend
        [=[            float px = static_cast<float>(x) + 0.5f;

            float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * winding) * invAbsDenom;
            float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * winding) * invAbsDenom;
            float w2 = 1.0f - w0 - w1;

            if (w0 < -kEdgeEpsilon || w1 < -kEdgeEpsilon || w2 < -kEdgeEpsilon)
                continue;
]=]
        [=[            if (!suikodenCovers(x, suikodenPixelY))
                continue;
            float px = static_cast<float>(x);

            float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (pyw - fy2)) * winding) * invAbsDenom;
            float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (pyw - fy2)) * winding) * invAbsDenom;
            float w2 = 1.0f - w0 - w1;
]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()

    # Image uploads (60 fps cutscenes, DEVLOG "60 fps: the audience cutscene"): each uploaded pixel
    # went through WriteVramUnlocked, which tests the pixel against the texture cache's live page
    # (pageSpan) before the format's swizzle write. In the queen's audience the GS worker was 84% busy,
    # over half of it in that path (audience-prof-2996). The live page is now tested once for the
    # upload's whole rectangle (a snapshot before the first write keeps the page as it was, as the
    # per-pixel test did at the first pixel on it), then each pixel is written by the swizzle
    # function directly.
    suikoden_replace_once(backend
        [=[        auto writeDirectPixel = [&](const uint8_t *bytes)
        {
            uint32_t value = 0u;
            std::memcpy(&value, bytes, bytesPerPixel);
            WriteVramUnlocked(dpsm, dbp, dbw, m_transferState.x, m_transferState.y, value);
            advancePixel(1u);
        };]=]
        [=[        {
            uint32_t livePage = 0u;
            if (m_texturePageCache.LivePage(livePage))
            {
                const uint32_t dsay = m_transfer.trxpos.dsay;
                const uint32_t rrh = m_transfer.trxreg.rrh;
                if (spanHasPage(pageSpan(dbp, dbw, dpsm, dsax, dsay, dsax + rrw - 1u, dsay + rrh - 1u),
                                livePage / GSMem::TexturePageCache::kPageSize))
                    m_texturePageCache.Snapshot(m_vram);
            }
        }
        const auto suikodenWritePixel = m_writeVramFuncs[dpsm & 0x3Fu];
        auto writeDirectPixel = [&](const uint8_t *bytes)
        {
            uint32_t value = 0u;
            std::memcpy(&value, bytes, bytesPerPixel);
            suikodenWritePixel(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, value);
            advancePixel(1u);
        };]=])
    # Then whole runs of a row at a time: the per-pixel position update (advancePixel) was most of
    # what remained (audience-prof-2997). Pixels of one row are written in a tight loop and the
    # position is advanced once per run.
    suikoden_replace_once(backend
        [=[        while (m_transferState.direction == 0u && sizeBytes - offset >= bytesPerPixel)
        {
            writeDirectPixel(data + offset);
            offset += bytesPerPixel;
        }]=]
        [=[        while (m_transferState.direction == 0u && sizeBytes - offset >= bytesPerPixel)
        {
            const uint32_t avail = (sizeBytes - offset) / bytesPerPixel;
            const uint32_t left = m_transferState.totalPixels - m_transferState.copiedPixels;
            const uint32_t run = std::min(std::min(rrw - column, avail), left);
            const uint32_t y = m_transfer.trxpos.dsay + row;
            uint32_t x = dsax + column;
            for (uint32_t k = 0u; k < run; ++k, ++x, offset += bytesPerPixel)
            {
                uint32_t value = 0u;
                std::memcpy(&value, data + offset, bytesPerPixel);
                suikodenWritePixel(m_vram, dbp, dbw, x, y, value);
            }
            advancePixel(run);
        }]=])
    if(NOT DEFINED previous OR NOT previous STREQUAL backend)
        file(WRITE "${output}" "${backend}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/gs/gs_cpu_backend\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
