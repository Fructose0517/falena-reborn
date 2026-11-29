// Widescreen backdrop extension (DEVLOG "Widescreen: the Sol-Falena backdrop").
//
// On the bridge to the palace the distant mountains are a flat billboard in the world:
// four quads (mountains and sky, left and right halves) textured with one repeating
// 128x128 texture. The 4:3 camera never sees their outer edges; the 16:9 camera does, and
// the bare sky colour showed at both sides (user report, bridge-q2-1125). The same holds
// for PCSX2's widescreen patch; the user's PCSX2 recording is 4:3 stretched.
//
// Fix: when a triangle strip samples a known backdrop texture, the vertices near the left
// or right screen edge are moved past it. S, T, Q, Z and fog are affine in screen space on
// a planar triangle, so they are re-evaluated on the plane of a triangle the vertex
// belongs to (its original positions): the billboard continues along its own plane, and
// the texture repeats (CLAMP REPEAT). Backdrop textures are recognised by a hash of their
// upload, tracked where packets reach the GS (suikodenTrackGsUploads, GIF arbiter output),
// keyed by the destination block address and dropped when another upload overlaps it.
// SUIKODEN_WIDESCREEN_BACKDROP=0 turns it off; =log prints the hash of every texture a
// wide textured strip samples (to add other backdrops).
#include "suikoden5_switch.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <atomic>
#include <mutex>
#include <vector>

extern int g_suikodenWidescreen; // runtime/suikoden5_overrides.cpp

namespace
{
    // True when one of the tag's NREG register descriptors equals one of the given values.
    bool tagHasReg(uint64_t hi, uint64_t nreg, uint32_t a, uint32_t b = 0x10u, uint32_t c = 0x10u)
    {
        for (uint64_t r = 0; r < nreg; ++r)
        {
            const uint32_t d = static_cast<uint32_t>((hi >> (4u * r)) & 0xFu);
            if (d == a || d == b || d == c)
                return true;
        }
        return false;
    }

    // Hashes of backdrop texture uploads (suikodenTrackGsUploads' hash).
    constexpr uint64_t kBackdropHashes[] = {
        0x5977057CB58AB89Eull, // Sol-Falena mountains, bridge to the palace (bridge-gs-1126, md5 245ba5e02054)
    };

    int mode()
    {
        static const int m = [] {
            const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_BACKDROP);
            if (v && v[0] == '0')
                return 0;
            if (v && v[0] == 'l')
                return 2;
            return 1;
        }();
        return m;
    }

    std::mutex g_uploadLock;
    std::map<uint32_t, std::pair<uint32_t, uint64_t>> g_uploads; // dbp -> (blocks, hash)
    // Number of tracked slots currently holding a backdrop texture: strips are checked
    // only while it is non-zero (every 3D strip has the backdrop's register layout).
    std::atomic<int> g_backdropSlots{0};

    uint64_t hashImage(const uint8_t *data, size_t bytes)
    {
        uint64_t h = 0xCBF29CE484222325ull;
        const size_t words = std::min<size_t>(bytes / 8u, 512u);
        for (size_t i = 0; i < words; ++i)
        {
            uint64_t w;
            std::memcpy(&w, data + i * 8u, 8);
            h ^= w;
            h *= 0x100000001B3ull;
        }
        h ^= static_cast<uint64_t>(bytes);
        h *= 0x100000001B3ull;
        return h;
    }

    bool isBackdropHash(uint64_t h)
    {
        for (uint64_t k : kBackdropHashes)
            if (k == h)
                return true;
        return false;
    }

    // Per-path TEX0 seen in PATH1 packets (the backdrop's TEX0 comes in a setup packet
    // just before its vertex packets).
    uint64_t g_tex0[2] = {};

    struct Vtx
    {
        size_t stAt = 0, xyzAt = 0;
        bool hasSt = false;
        float s = 0, t = 0, q = 0;
        double x = 0, y = 0, z = 0, f = 0;
    };
}

void suikodenTrackGsUploads(const uint8_t *data, uint32_t size)
{
    if (!g_suikodenWidescreen || mode() == 0 || !data || size < 16u)
        return;
    static uint32_t pendingDbp = 0xFFFFFFFFu;
    static uint64_t bitblt = 0;
    size_t pos = 0;
    while (pos + 16u <= size)
    {
        uint64_t lo, hi;
        std::memcpy(&lo, data + pos, 8);
        std::memcpy(&hi, data + pos + 8, 8);
        pos += 16;
        const uint64_t nloop = lo & 0x7FFFu;
        const uint64_t flg = (lo >> 58) & 3u;
        const uint64_t nreg = ((lo >> 60) & 0xFu) ? ((lo >> 60) & 0xFu) : 16u;
        if (flg == 0u && !tagHasReg(hi, nreg, 0xEu))
            pos += static_cast<size_t>(nloop * nreg) * 16u; // no A+D: nothing to track
        else if (flg == 0u)
        {
            for (uint64_t i = 0; i < nloop * nreg && pos + 16u <= size; ++i, pos += 16)
            {
                if (((hi >> (4u * (i % nreg))) & 0xFu) != 0xEu)
                    continue;
                uint64_t a, b;
                std::memcpy(&a, data + pos, 8);
                std::memcpy(&b, data + pos + 8, 8);
                const uint32_t address = static_cast<uint32_t>(b & 0xFFu);
                if (address == 0x50u)
                    bitblt = a;
                else if (address == 0x53u && (a & 3u) == 0u)
                    pendingDbp = static_cast<uint32_t>((bitblt >> 32) & 0x3FFFu);
            }
        }
        else if (flg == 1u)
            pos += ((nloop * nreg + 1u) / 2u) * 16u;
        else
        {
            const size_t bytes = std::min<size_t>(static_cast<size_t>(nloop) * 16u, size - pos);
            if (pendingDbp != 0xFFFFFFFFu && bytes > 0u)
            {
                const uint32_t blocks = static_cast<uint32_t>((bytes + 255u) / 256u);
                const uint64_t h = hashImage(data + pos, bytes);
                std::lock_guard<std::mutex> lock(g_uploadLock);
                // Drop entries this upload overlaps (a texture streamed into a reused slot).
                for (auto it = g_uploads.begin(); it != g_uploads.end();)
                {
                    const uint32_t s0 = it->first, s1 = it->first + it->second.first;
                    if (s0 < pendingDbp + blocks && pendingDbp < s1)
                    {
                        if (isBackdropHash(it->second.second))
                            g_backdropSlots.fetch_sub(1, std::memory_order_relaxed);
                        it = g_uploads.erase(it);
                    }
                    else
                        ++it;
                }
                g_uploads[pendingDbp] = {blocks, h};
                if (isBackdropHash(h))
                    g_backdropSlots.fetch_add(1, std::memory_order_relaxed);
                pendingDbp = 0xFFFFFFFFu;
            }
            pos += static_cast<size_t>(nloop) * 16u;
        }
    }
}

// PATH1 packets: track TEX0 and extend backdrop strips. Changes the packet in place.
void suikodenWidescreenBackdrop(uint8_t *data, uint32_t size)
{
    if (!g_suikodenWidescreen || mode() == 0 || !data || size < 16u)
        return;
    size_t pos = 0;
    while (pos + 16u <= size)
    {
        uint64_t lo, hi;
        std::memcpy(&lo, data + pos, 8);
        std::memcpy(&hi, data + pos + 8, 8);
        pos += 16;
        const uint64_t nloop = lo & 0x7FFFu;
        const uint64_t flg = (lo >> 58) & 3u;
        const uint64_t nreg = ((lo >> 60) & 0xFu) ? ((lo >> 60) & 0xFu) : 16u;
        const bool pre = ((lo >> 46) & 1u) != 0u;
        const uint64_t prim = (lo >> 47) & 0x7FFu;
        if (flg == 1u)
        {
            pos += ((nloop * nreg + 1u) / 2u) * 16u;
            continue;
        }
        if (flg != 0u)
        {
            pos += static_cast<size_t>(nloop) * 16u;
            continue;
        }
        const size_t tagStart = pos;
        const size_t tagEnd = std::min<size_t>(size, pos + static_cast<size_t>(nloop * nreg) * 16u);
        // Only the backdrop's layout: PRE, triangle strip, textured, regs ST/RGBAQ/XYZF2.
        const bool strip = pre && (prim & 7u) == 4u && (prim & (1u << 4)) != 0u && (prim & (1u << 8)) == 0u &&
                           nreg == 3u && (hi & 0xFFFu) == 0x412u;
        if (!strip && !tagHasReg(hi, nreg, 0xEu, 0x6u, 0x7u))
        {
            pos = tagEnd;
            continue;
        }
        if (!strip)
        {
            for (uint64_t i = 0; i < nloop * nreg && pos + 16u <= size; ++i, pos += 16)
            {
                if (((hi >> (4u * (i % nreg))) & 0xFu) == 0xEu)
                {
                    uint64_t a, b;
                    std::memcpy(&a, data + pos, 8);
                    std::memcpy(&b, data + pos + 8, 8);
                    const uint32_t address = static_cast<uint32_t>(b & 0xFFu);
                    if (address == 0x06u || address == 0x07u)
                        g_tex0[address - 0x06u] = a;
                }
                else if (((hi >> (4u * (i % nreg))) & 0xFu) == 0x6u || ((hi >> (4u * (i % nreg))) & 0xFu) == 0x7u)
                {
                    uint64_t a;
                    std::memcpy(&a, data + pos, 8);
                    g_tex0[((hi >> (4u * (i % nreg))) & 0xFu) - 0x6u] = a;
                }
            }
            pos = tagEnd;
            continue;
        }
        pos = tagEnd;
        if (mode() != 2 && g_backdropSlots.load(std::memory_order_relaxed) == 0)
            continue; // no backdrop texture in VRAM: nothing to check
        const int ctx = static_cast<int>((prim >> 9) & 1u);
        const uint32_t tbp = static_cast<uint32_t>(g_tex0[ctx] & 0x3FFFu);
        uint64_t h = 0;
        {
            std::lock_guard<std::mutex> lock(g_uploadLock);
            const auto it = g_uploads.find(tbp);
            if (it == g_uploads.end())
            {
                if (mode() == 2)
                {
                    static int shown = 0;
                    if (shown++ < 40)
                        std::fprintf(stderr, "[BACKDROP] strip tbp=%04X: no tracked upload\n", tbp);
                }
                continue;
            }
            h = it->second.second;
        }
        if (mode() != 2 && !isBackdropHash(h))
            continue;
        // Read the strip.
        std::vector<Vtx> v(static_cast<size_t>(nloop));
        double minX = 1e9, maxX = -1e9;
        for (size_t k = 0; k < v.size(); ++k)
        {
            const size_t at = tagStart + k * 48u;
            if (at + 48u > tagEnd)
            {
                v.resize(k);
                break;
            }
            uint32_t w[4];
            std::memcpy(w, data + at, 16);
            std::memcpy(&v[k].s, &w[0], 4);
            std::memcpy(&v[k].t, &w[1], 4);
            std::memcpy(&v[k].q, &w[2], 4);
            v[k].stAt = at;
            v[k].xyzAt = at + 32u;
            uint64_t a, b;
            std::memcpy(&a, data + at + 32u, 8);
            std::memcpy(&b, data + at + 40u, 8);
            v[k].x = static_cast<double>(a & 0xFFFFu);
            v[k].y = static_cast<double>((a >> 32) & 0xFFFFu);
            v[k].z = static_cast<double>((b >> 4) & 0xFFFFFFu);
            v[k].f = static_cast<double>((b >> 36) & 0xFFu);
            minX = std::min(minX, v[k].x);
            maxX = std::max(maxX, v[k].x);
        }
        if (v.size() < 3u)
            continue;
        if (mode() == 2)
        {
            static std::map<uint64_t, int> seen;
            if (maxX - minX >= 200.0 * 16.0 && seen[h]++ == 0)
                std::fprintf(stderr, "[BACKDROP] strip tbp=%04X hash=%016llX verts=%zu x=%.0f..%.0f\n", tbp,
                             static_cast<unsigned long long>(h), v.size(), minX / 16.0 - 1728.0, maxX / 16.0 - 1728.0);
        }
        if (!isBackdropHash(h))
            continue;
        // Screen edges in GS units (XYOFFSET puts the 640-pixel frame at 1728..2368).
        constexpr double kLeft = 1728.0 * 16.0, kRight = 2368.0 * 16.0, kMargin = 96.0 * 16.0, kPast = 64.0 * 16.0;
        const std::vector<Vtx> orig = v;
        for (size_t k = 0; k < v.size(); ++k)
        {
            double target;
            if (orig[k].x < kLeft + kMargin)
                target = kLeft - kPast;
            else if (orig[k].x > kRight - kMargin)
                target = kRight + kPast;
            else
                continue;
            if ((target < kLeft) ? orig[k].x <= target : orig[k].x >= target)
                continue; // already past the edge
            // The largest original triangle of the strip containing vertex k.
            double best = 0.0;
            int bi = -1;
            for (int start = static_cast<int>(k) - 2; start <= static_cast<int>(k); ++start)
            {
                if (start < 0 || start + 2 >= static_cast<int>(orig.size()))
                    continue;
                const Vtx &a = orig[start], &b = orig[start + 1], &c = orig[start + 2];
                const double area = std::abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y));
                if (area > best)
                {
                    best = area;
                    bi = start;
                }
            }
            if (bi < 0 || best < 16.0 * 16.0 * 4.0)
                continue;
            const Vtx &a = orig[bi], &b = orig[bi + 1], &c = orig[bi + 2];
            const double d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
            const double px = target, py = orig[k].y;
            const double wa = ((b.y - c.y) * (px - c.x) + (c.x - b.x) * (py - c.y)) / d;
            const double wb = ((c.y - a.y) * (px - c.x) + (a.x - c.x) * (py - c.y)) / d;
            const double wc = 1.0 - wa - wb;
            auto lerp = [&](double va, double vb, double vc) { return wa * va + wb * vb + wc * vc; };
            const double q = lerp(a.q, b.q, c.q);
            if (!(q > 0.0))
                continue;
            const float st[3] = {static_cast<float>(lerp(a.s, b.s, c.s)), static_cast<float>(lerp(a.t, b.t, c.t)),
                                 static_cast<float>(q)};
            std::memcpy(data + v[k].stAt, st, 12);
            const double z = std::clamp(lerp(a.z, b.z, c.z), 0.0, 16777215.0);
            const double f = std::clamp(lerp(a.f, b.f, c.f), 0.0, 255.0);
            uint64_t xa, xb;
            std::memcpy(&xa, data + v[k].xyzAt, 8);
            std::memcpy(&xb, data + v[k].xyzAt + 8, 8);
            xa = (xa & ~0xFFFFull) | (static_cast<uint64_t>(target) & 0xFFFFu);
            xb = (xb & ~(0xFFFFFFull << 4) & ~(0xFFull << 36)) | (static_cast<uint64_t>(z + 0.5) << 4) |
                 (static_cast<uint64_t>(f + 0.5) << 36);
            std::memcpy(data + v[k].xyzAt, &xa, 8);
            std::memcpy(data + v[k].xyzAt + 8, &xb, 8);
        }
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            std::fprintf(stderr, "[BACKDROP] extending backdrop strips past the 16:9 edges (SUIKODEN_WIDESCREEN_BACKDROP=0 off)\n");
        }
    }
}
