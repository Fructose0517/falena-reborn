// Geometric frame interpolation (README "Frame interpolation from GS packets").
//
// The game sends paraLLEl-GS one stream of GIF packets per displayed frame. Between two
// consecutive frames nearly every packet has the same structure (same GIF tags, same A+D
// register list, same vertex count): only vertex values change as the camera and the
// characters move (99.7% of the packets at the Lordlake street, interp-street-gs-1165).
// An in-between picture is therefore frame B's stream with each matched packet's vertex
// values (XYZ, Z, fog, STQ, colour) blended toward frame A's, drawn by a second paraLLEl-GS
// instance (runtime/suikoden5_pgs.cpp). Everything else (register writes, texture uploads,
// unmatched packets) is B's. A packet is copied from B unchanged when its register values
// differ or a vertex jumps further than kMaxJump (another object in the same slot, a cut).
//
// This file is the CPU part: capture, matching and blending. It has no Vulkan code.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "suikoden5_interp.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"

namespace
{
    struct Packet
    {
        uint32_t offset = 0, size = 0;
        uint64_t sig = 0;
        bool vertices = false;
    };

    struct Segment
    {
        std::vector<uint8_t> bytes;
        std::vector<Packet> packets;
        std::vector<uint32_t> texBlocks; // TBP0 of every TEX0 written (feedback detection)
        bool movie = false;              // draws a movie picture (1024x512 PSMCT32 texture)
        void clear()
        {
            bytes.clear();
            packets.clear();
            texBlocks.clear();
            movie = false;
        }
    };


    Segment g_prev, g_cur;
    bool g_havePrev = false;

    // Vertices moving further than this between two frames (1/16 pixel units: 128 px)
    // are taken to belong to different objects.
    constexpr int kMaxJump = 128 * 16;

    inline uint64_t mix(uint64_t h, uint64_t v)
    {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        return h * 0xFF51AFD7ED558CCDull;
    }

    inline bool isVertexReg(uint32_t r) { return r == 0x4 || r == 0x5 || r == 0xC || r == 0xD; }

    // Visits every GIF tag of a packet: fn(lo, hi, data, end) with data pointing after the tag
    // and the number of data bytes the tag covers. Returns false on a truncated packet.
    template <typename Fn>
    bool forEachTag(const uint8_t *d, uint32_t n, Fn &&fn)
    {
        uint32_t off = 0;
        while (off + 16u <= n)
        {
            uint64_t lo, hi;
            std::memcpy(&lo, d + off, 8);
            std::memcpy(&hi, d + off + 8, 8);
            off += 16u;
            const uint32_t nloop = uint32_t(lo & 0x7FFFu);
            const uint32_t flg = uint32_t((lo >> 58) & 3u);
            uint32_t nreg = uint32_t((lo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            uint32_t bytes;
            if (flg == 0u)
                bytes = nloop * nreg * 16u;
            else if (flg == 1u)
                bytes = ((nloop * nreg + 1u) / 2u) * 16u;
            else
                bytes = nloop * 16u;
            if (off + bytes > n)
                return false;
            fn(lo, hi, nreg, flg, nloop, d + off, bytes);
            off += bytes;
        }
        return true;
    }

    Packet describe(const uint8_t *d, uint32_t n)
    {
        Packet p;
        p.size = n;
        uint64_t h = 0x1234567ull ^ n;
        forEachTag(d, n, [&](uint64_t lo, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t) {
            h = mix(mix(h, lo), hi);
            if (flg != 0u)
                return;
            for (uint32_t i = 0; i < nloop * nreg; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                if (reg == 0xEu)
                    h = mix(h, data[i * 16u + 8u]); // A+D register address
                else if (isVertexReg(reg))
                    p.vertices = true;
            }
        });
        p.sig = h;
        return p;
    }

    // TEX0_1/TEX0_2 writes of a packet (A+D addresses 6/7 or PACKED registers 6/7).
    void collectTex(const uint8_t *d, uint32_t n, std::vector<uint32_t> &out, bool &movie)
    {
        forEachTag(d, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t) {
            if (flg != 0u)
                return;
            for (uint32_t i = 0; i < nloop * nreg; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                uint64_t lo;
                std::memcpy(&lo, data + i * 16u, 8);
                const bool tex0 = reg == 0x6u || reg == 0x7u || (reg == 0xEu && (data[i * 16u + 8u] == 0x06u || data[i * 16u + 8u] == 0x07u));
                if (!tex0)
                    continue;
                const uint32_t tbp = uint32_t(lo & 0x3FFFu);
                if (((lo >> 20) & 0x3Fu) == 0u && ((lo >> 26) & 0xFu) == 10u && ((lo >> 30) & 0xFu) == 9u)
                    movie = true;
                if (out.empty() || out.back() != tbp)
                    out.push_back(tbp);
            }
        });
    }

    inline int lerpInt(int64_t a, int64_t b, float t) { return int(std::lround(double(a) + double(b - a) * t)); }

    inline uint32_t lerpFloatBits(uint32_t a, uint32_t b, float t)
    {
        float fa, fb;
        std::memcpy(&fa, &a, 4);
        std::memcpy(&fb, &b, 4);
        if (!std::isfinite(fa) || !std::isfinite(fb))
            return b;
        const float r = fa + (fb - fa) * t;
        uint32_t out;
        std::memcpy(&out, &r, 4);
        return out;
    }

    inline uint64_t setBits(uint64_t v, unsigned shift, unsigned width, uint64_t field)
    {
        const uint64_t mask = ((width == 64u) ? ~0ull : ((1ull << width) - 1ull)) << shift;
        return (v & ~mask) | ((field << shift) & mask);
    }

    inline uint64_t bits(uint64_t v, unsigned shift, unsigned width) { return (v >> shift) & ((1ull << width) - 1ull); }

    // Can packets a and b (same signature) be blended? Their register values must match and
    // no vertex may jump further than kMaxJump.
    bool blendable(const uint8_t *a, const uint8_t *b, uint32_t n)
    {
        bool ok = true;
        // Vertex displacements, to check that the packet moves as one surface: at the screen
        // edges the game clips polygons, so the vertex at an index is another point in the next
        // frame (coordinates on the clip limits, drawing bits flipping). Blending those drew
        // spikes (ferid-test-1244, the close-up's bottom edge).
        static thread_local std::vector<int> dxs, dys;
        dxs.clear();
        dys.clear();
        forEachTag(b, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t bytes) {
            const uint8_t *other = a + (data - b);
            if (!ok)
                return;
            if (flg != 0u)
            {
                if (std::memcmp(data, other, bytes) != 0)
                    ok = false; // REGLIST/IMAGE contents changed: take B's
                return;
            }
            for (uint32_t i = 0; i < nloop * nreg && ok; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                const uint8_t *qa = other + i * 16u, *qb = data + i * 16u;
                if (reg == 0xEu || reg == 0x3u || reg == 0x0u || reg == 0x6u || reg == 0x8u || reg == 0xFu ||
                    reg == 0x7u || reg == 0x9u || reg == 0xBu)
                {
                    if (std::memcmp(qa, qb, 16) != 0)
                        ok = false;
                }
                else if (isVertexReg(reg))
                {
                    uint64_t la, lb;
                    std::memcpy(&la, qa, 8);
                    std::memcpy(&lb, qb, 8);
                    const int dx = int(bits(la, 0, 16)) - int(bits(lb, 0, 16));
                    const int dy = int(bits(la, 32, 16)) - int(bits(lb, 32, 16));
                    if (std::abs(dx) > kMaxJump || std::abs(dy) > kMaxJump)
                        ok = false;
                    dxs.push_back(dx);
                    dys.push_back(dy);
                }
            }
        });
        if (!ok || dxs.size() < 3u)
            return ok;
        // Vertices follow each other along strips, and neighbours move alike (perspective changes
        // smoothly). A vertex whose motion differs from both neighbours' by more than 6 px plus
        // half their own motion is another point: the packet is taken as it is.
        auto far = [](int ax, int ay, int bx, int by) {
            const double lim = 6.0 * 16.0 + 0.5 * std::hypot(double(bx), double(by));
            return std::hypot(double(ax - bx), double(ay - by)) > lim;
        };
        for (size_t k = 0; k < dxs.size(); ++k)
        {
            const bool prevFar = k == 0 || far(dxs[k], dys[k], dxs[k - 1], dys[k - 1]);
            const bool nextFar = k + 1 == dxs.size() || far(dxs[k], dys[k], dxs[k + 1], dys[k + 1]);
            if (prevFar && nextFar)
                return false;
        }
        return true;
    }

    // Writes into out (a copy of b) the blend of a and b at t (0 = a, 1 = b).
    //
    // Positions are blended before the perspective division when the vertex has a Q (1/w, from
    // its ST): x*w, y*w, z*w and w are linear in 3D, the screen position is not. A corner far off
    // screen (large water polygons on the bridge, spike-bridge-walk-1248) otherwise put the
    // visible edge in the wrong place. S and T then follow from s = S/Q at the blended Q.
    void blend(const uint8_t *a, const uint8_t *b, uint8_t *out, uint32_t n, float t)
    {
        constexpr double kCentre = 2048.0 * 16.0; // any constant works: (x - c) * w stays linear
        forEachTag(b, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t) {
            if (flg != 0u)
                return;
            const size_t base = size_t(data - b);
            size_t stOff = ~size_t(0); // this vertex's ST qword
            for (uint32_t i = 0; i < nloop * nreg; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                const size_t q = base + size_t(i) * 16u;
                uint64_t la, ha, lb, hb;
                std::memcpy(&la, a + q, 8);
                std::memcpy(&ha, a + q + 8, 8);
                std::memcpy(&lb, b + q, 8);
                std::memcpy(&hb, b + q + 8, 8);
                if (reg == 0x2u)
                    stOff = q;
                const bool vertex = isVertexReg(reg);
                if (la == lb && ha == hb && !(vertex && stOff != ~size_t(0)))
                {
                    if (vertex)
                        stOff = ~size_t(0);
                    continue;
                }
                uint64_t lo = lb, hi2 = hb;
                // Perspective weights of this vertex in A and B (from its ST's Q).
                double wa = 0.0, wb = 0.0;
                bool persp = false;
                if (vertex && stOff != ~size_t(0))
                {
                    float qa, qb;
                    std::memcpy(&qa, a + stOff + 8, 4);
                    std::memcpy(&qb, b + stOff + 8, 4);
                    if (std::isfinite(qa) && std::isfinite(qb) && qa > 1e-12f && qb > 1e-12f)
                    {
                        wa = 1.0 / qa;
                        wb = 1.0 / qb;
                        persp = std::isfinite(wa) && std::isfinite(wb);
                    }
                }
                const double w = wa + (wb - wa) * t;
                auto homog = [&](double va, double vb, double c) {
                    return ((va - c) * wa + ((vb - c) * wb - (va - c) * wa) * t) / w + c;
                };
                switch (reg)
                {
                case 0x1: // RGBAQ: R 0-7, G 32-39, B 64-71, A 96-103
                    lo = setBits(lo, 0, 8, uint64_t(std::clamp(lerpInt(bits(la, 0, 8), bits(lb, 0, 8), t), 0, 255)));
                    lo = setBits(lo, 32, 8, uint64_t(std::clamp(lerpInt(bits(la, 32, 8), bits(lb, 32, 8), t), 0, 255)));
                    hi2 = setBits(hi2, 0, 8, uint64_t(std::clamp(lerpInt(bits(ha, 0, 8), bits(hb, 0, 8), t), 0, 255)));
                    hi2 = setBits(hi2, 32, 8, uint64_t(std::clamp(lerpInt(bits(ha, 32, 8), bits(hb, 32, 8), t), 0, 255)));
                    break;
                case 0x2: // ST: S 0-31, T 32-63, Q 64-95 (floats); rewritten with its vertex if perspective
                    lo = setBits(lo, 0, 32, lerpFloatBits(uint32_t(la), uint32_t(lb), t));
                    lo = setBits(lo, 32, 32, lerpFloatBits(uint32_t(la >> 32), uint32_t(lb >> 32), t));
                    hi2 = setBits(hi2, 0, 32, lerpFloatBits(uint32_t(ha), uint32_t(hb), t));
                    break;
                case 0x4: // XYZF2
                case 0xC: // XYZF3: X 0-15, Y 32-47, Z 68-91, F 100-107 (ADC from B)
                case 0x5: // XYZ2
                case 0xD: // XYZ3: X 0-15, Y 32-47, Z 64-95
                {
                    const bool f24 = reg == 0x4u || reg == 0xCu;
                    const double xa = double(bits(la, 0, 16)), xb = double(bits(lb, 0, 16));
                    const double ya = double(bits(la, 32, 16)), yb = double(bits(lb, 32, 16));
                    const double za = double(f24 ? bits(ha, 4, 24) : bits(ha, 0, 32));
                    const double zb = double(f24 ? bits(hb, 4, 24) : bits(hb, 0, 32));
                    double x, y, z;
                    if (persp && w > 0.0)
                    {
                        x = homog(xa, xb, kCentre);
                        y = homog(ya, yb, kCentre);
                        z = homog(za, zb, 0.0);
                        // S and T at the blended Q: s = S/Q is linear in 3D like the position.
                        float sa, ta, sb, tb;
                        std::memcpy(&sa, a + stOff, 4);
                        std::memcpy(&ta, a + stOff + 4, 4);
                        std::memcpy(&sb, b + stOff, 4);
                        std::memcpy(&tb, b + stOff + 4, 4);
                        const double s0 = sa * wa, t0 = ta * wa, s1 = sb * wb, t1 = tb * wb;
                        const float qm = float(1.0 / w);
                        const float sm = float((s0 + (s1 - s0) * t) / w), tm = float((t0 + (t1 - t0) * t) / w);
                        if (std::isfinite(qm) && std::isfinite(sm) && std::isfinite(tm))
                        {
                            std::memcpy(out + stOff, &sm, 4);
                            std::memcpy(out + stOff + 4, &tm, 4);
                            std::memcpy(out + stOff + 8, &qm, 4);
                        }
                    }
                    else
                    {
                        x = xa + (xb - xa) * t;
                        y = ya + (yb - ya) * t;
                        z = za + (zb - za) * t;
                    }
                    lo = setBits(lo, 0, 16, uint64_t(std::clamp<int64_t>(std::llround(x), 0, 0xFFFF)));
                    lo = setBits(lo, 32, 16, uint64_t(std::clamp<int64_t>(std::llround(y), 0, 0xFFFF)));
                    if (f24)
                    {
                        hi2 = setBits(hi2, 4, 24, uint64_t(std::clamp<int64_t>(std::llround(z), 0, 0xFFFFFF)));
                        hi2 = setBits(hi2, 36, 8, uint64_t(std::clamp(lerpInt(bits(ha, 36, 8), bits(hb, 36, 8), t), 0, 255)));
                    }
                    else
                        hi2 = setBits(hi2, 0, 32, uint64_t(std::clamp<int64_t>(std::llround(z), 0, 0xFFFFFFFFll)));
                    stOff = ~size_t(0);
                    break;
                }
                case 0xA: // FOG: F 100-107
                    hi2 = setBits(hi2, 36, 8, uint64_t(std::clamp(lerpInt(bits(ha, 36, 8), bits(hb, 36, 8), t), 0, 255)));
                    break;
                default:
                    continue;
                }
                std::memcpy(out + q, &lo, 8);
                std::memcpy(out + q + 8, &hi2, 8);
            }
        });
    }

    // Matches B's packets to A's by signature: a minimal diff (Myers' O((N+M)D) algorithm,
    // cheap because consecutive frames differ by a few packets), or a greedy walk when the
    // frames differ by more than kMaxEdits packets (a scene change).
    void alignGreedy(const std::vector<uint64_t> &a, const std::vector<uint64_t> &b, std::vector<int32_t> &match)
    {
        constexpr size_t kWindow = 64;
        size_t i = 0, j = 0;
        while (i < a.size() && j < b.size())
        {
            if (a[i] == b[j])
            {
                match[j] = int32_t(i);
                ++i;
                ++j;
                continue;
            }
            size_t da = 0, db = 0;
            for (size_t k = 1; k <= kWindow && i + k < a.size(); ++k)
                if (a[i + k] == b[j])
                {
                    da = k;
                    break;
                }
            for (size_t k = 1; k <= kWindow && j + k < b.size(); ++k)
                if (b[j + k] == a[i])
                {
                    db = k;
                    break;
                }
            if (da && (!db || da <= db))
                i += da;
            else if (db)
                j += db;
            else
            {
                ++i;
                ++j;
            }
        }
    }

    // Stops as soon as one sequence is used up: the rest of the other is unmatched (a frame
    // more in one segment costs nothing).
    void alignPackets(const std::vector<uint64_t> &a, const std::vector<uint64_t> &b, std::vector<int32_t> &match)
    {
        constexpr int kMaxEdits = 600;
        const int n = int(a.size()), m = int(b.size());
        const int off = kMaxEdits + 1;
        static std::vector<int> v;
        static std::vector<std::vector<int>> trace;
        v.assign(size_t(2 * off + 1), 0);
        int found = -1, endX = n, endY = m;
        int used = 0;
        for (int d = 0; d <= kMaxEdits && found < 0; ++d)
        {
            if (int(trace.size()) <= d)
                trace.emplace_back();
            trace[size_t(d)].assign(v.begin() + (off - d - 1), v.begin() + (off + d + 2)); // V before round d, k in [-d-1, d+1]
            used = d + 1;
            for (int k = -d; k <= d; k += 2)
            {
                int x = (k == -d || (k != d && v[size_t(off + k - 1)] < v[size_t(off + k + 1)])) ? v[size_t(off + k + 1)]
                                                                                              : v[size_t(off + k - 1)] + 1;
                int y = x - k;
                while (x < n && y < m && a[size_t(x)] == b[size_t(y)])
                {
                    ++x;
                    ++y;
                }
                v[size_t(off + k)] = x;
                if (x >= n || y >= m)
                {
                    found = d;
                    endX = x;
                    endY = y;
                    break;
                }
            }
        }
        if (found < 0)
        {
            alignGreedy(a, b, match);
            return;
        }
        int x = endX, y = endY;
        for (int d = found; d >= 0 && (x > 0 || y > 0); --d)
        {
            const std::vector<int> &tv = trace[size_t(d)];
            auto V = [&](int k) { return tv[size_t(k + d + 1)]; };
            const int k = x - y;
            int prevK;
            if (d == 0)
                prevK = 0;
            else
                prevK = (k == -d || (k != d && V(k - 1) < V(k + 1))) ? k + 1 : k - 1;
            const int prevX = d == 0 ? 0 : V(prevK);
            const int prevY = prevX - prevK;
            while (x > prevX && y > prevY)
            {
                --x;
                --y;
                match[size_t(y)] = x;
            }
            x = prevX;
            y = prevY;
        }
        (void)used;
    }
}

namespace
{
    // ---- unmatched packets: vertices paired by texture coordinate -------------------------
    // Skinned characters change their vertex count from frame to frame (VU1 culls back faces),
    // so their packets do not pair up. A vertex keeps its texture coordinate (S/Q, T/Q) from
    // one frame to the next, so vertices of unmatched packets are paired with the vertex of an
    // unmatched packet of A with the same coordinate, the nearest one on screen. Vertices
    // without a partner (faces culled in A) move by the packet's mean displacement.

    struct UvVertex
    {
        int32_t ku = 0, kv = 0;
        int32_t x = 0, y = 0;
        int64_t z = 0;
        float s = 0.0f, t = 0.0f, q = 0.0f;
        bool operator<(const UvVertex &o) const { return ku != o.ku ? ku < o.ku : kv < o.kv; }
    };

    constexpr float kUvKeyScale = 256.0f;
    constexpr int kUvNear = 16 * 16; // 16 px in 1/16 px units

    // fn(stOffset or ~0u, xyzOffset, reg) for each vertex of a packet's PACKED tags; stOffset
    // is the ST qword sent for this vertex (since the previous vertex), if any.
    template <typename Fn>
    void forEachVertex(const uint8_t *d, uint32_t n, Fn &&fn)
    {
        forEachTag(d, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t) {
            if (flg != 0u)
                return;
            uint32_t st = ~0u;
            for (uint32_t i = 0; i < nloop * nreg; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                const uint32_t off = uint32_t(data - d) + i * 16u;
                if (reg == 0x2u)
                    st = off;
                else if (isVertexReg(reg))
                {
                    fn(st, off, reg);
                    st = ~0u;
                }
            }
        });
    }

    bool uvOf(const uint8_t *q, float &s, float &t, float &qq, int32_t &ku, int32_t &kv)
    {
        std::memcpy(&s, q, 4);
        std::memcpy(&t, q + 4, 4);
        std::memcpy(&qq, q + 8, 4);
        if (!std::isfinite(s) || !std::isfinite(t) || !std::isfinite(qq) || qq == 0.0f)
            return false;
        const float u = s / qq, v = t / qq;
        if (!std::isfinite(u) || !std::isfinite(v) || std::fabs(u) > 1e6f || std::fabs(v) > 1e6f)
            return false;
        ku = int32_t(std::lround(u * kUvKeyScale));
        kv = int32_t(std::lround(v * kUvKeyScale));
        return true;
    }

    void xyzOf(const uint8_t *q, uint32_t reg, int32_t &x, int32_t &y, int64_t &z)
    {
        uint64_t lo, hi;
        std::memcpy(&lo, q, 8);
        std::memcpy(&hi, q + 8, 8);
        x = int32_t(bits(lo, 0, 16));
        y = int32_t(bits(lo, 32, 16));
        z = (reg == 0x4u || reg == 0xCu) ? int64_t(bits(hi, 4, 24)) : int64_t(bits(hi, 0, 32));
    }

    void setXyz(uint8_t *q, uint32_t reg, int32_t x, int32_t y, int64_t z)
    {
        uint64_t lo, hi;
        std::memcpy(&lo, q, 8);
        std::memcpy(&hi, q + 8, 8);
        lo = setBits(lo, 0, 16, uint64_t(std::clamp(x, 0, 0xFFFF)));
        lo = setBits(lo, 32, 16, uint64_t(std::clamp(y, 0, 0xFFFF)));
        if (reg == 0x4u || reg == 0xCu)
            hi = setBits(hi, 4, 24, uint64_t(std::clamp<int64_t>(z, 0, 0xFFFFFF)));
        else
            hi = setBits(hi, 0, 32, uint64_t(std::clamp<int64_t>(z, 0, 0xFFFFFFFFll)));
        std::memcpy(q, &lo, 8);
        std::memcpy(q + 8, &hi, 8);
    }

    void collectUv(const uint8_t *d, uint32_t n, std::vector<UvVertex> &out)
    {
        forEachVertex(d, n, [&](uint32_t st, uint32_t xyz, uint32_t reg) {
            if (st == ~0u)
                return;
            UvVertex v;
            if (!uvOf(d + st, v.s, v.t, v.q, v.ku, v.kv))
                return;
            xyzOf(d + xyz, reg, v.x, v.y, v.z);
            out.push_back(v);
        });
    }

    // Blends packet out (a copy of B's) toward A's vertices found in sorted by texture coordinate.
    void uvBlend(uint8_t *out, uint32_t n, float t, const std::vector<UvVertex> &sorted, SuikodenInterpStats &s)
    {
        struct Hit
        {
            uint32_t st, xyz, reg;
            int32_t partner;
        };
        std::vector<Hit> hits;
        double sx = 0.0, sy = 0.0, sz = 0.0;
        int found = 0;
        forEachVertex(out, n, [&](uint32_t st, uint32_t xyz, uint32_t reg) {
            Hit h{st, xyz, reg, -1};
            ++s.uvVertices;
            UvVertex key;
            if (st != ~0u && uvOf(out + st, key.s, key.t, key.q, key.ku, key.kv))
            {
                int32_t bx, by;
                int64_t bz;
                xyzOf(out + xyz, reg, bx, by, bz);
                auto range = std::equal_range(sorted.begin(), sorted.end(), key);
                int64_t best = int64_t(kUvNear) * kUvNear + 1;
                for (auto it = range.first; it != range.second; ++it)
                {
                    const int64_t dx = it->x - bx, dy = it->y - by, d2 = dx * dx + dy * dy;
                    if (d2 < best)
                    {
                        best = d2;
                        h.partner = int32_t(it - sorted.begin());
                    }
                }
                if (h.partner >= 0)
                {
                    const UvVertex &a = sorted[size_t(h.partner)];
                    sx += a.x - bx;
                    sy += a.y - by;
                    sz += double(a.z - bz);
                    ++found;
                }
            }
            hits.push_back(h);
        });
        // Pairs must move together (a scrolling texture, like the bridge's water, pairs each vertex
        // with another point): pairs further than 6 px plus half the median motion from the
        // median are dropped.
        if (found > 0)
        {
            std::vector<int> pdx, pdy;
            for (const Hit &h : hits)
                if (h.partner >= 0)
                {
                    int32_t bx, by;
                    int64_t bz;
                    xyzOf(out + h.xyz, h.reg, bx, by, bz);
                    pdx.push_back(sorted[size_t(h.partner)].x - bx);
                    pdy.push_back(sorted[size_t(h.partner)].y - by);
                }
            std::vector<int> mxs = pdx, mys = pdy;
            std::nth_element(mxs.begin(), mxs.begin() + long(mxs.size() / 2u), mxs.end());
            std::nth_element(mys.begin(), mys.begin() + long(mys.size() / 2u), mys.end());
            const int medx = mxs[mxs.size() / 2u], medy = mys[mys.size() / 2u];
            const double lim = 6.0 * 16.0 + 0.5 * std::hypot(double(medx), double(medy));
            size_t k = 0;
            found = 0;
            sx = sy = sz = 0.0;
            for (Hit &h : hits)
                if (h.partner >= 0)
                {
                    if (std::hypot(double(pdx[k] - medx), double(pdy[k] - medy)) > lim)
                        h.partner = -1;
                    else
                    {
                        int32_t bx, by;
                        int64_t bz;
                        xyzOf(out + h.xyz, h.reg, bx, by, bz);
                        const UvVertex &a = sorted[size_t(h.partner)];
                        sx += a.x - bx;
                        sy += a.y - by;
                        sz += double(a.z - bz);
                        ++found;
                    }
                    ++k;
                }
        }
        // Only for compact objects fully on screen (characters), with at least half of their
        // vertices paired: large repeated-texture surfaces (the bridge's water layers) share
        // texture coordinates everywhere and drew wedges (spike-bridge-walk-1248, persp-uv0-1253).
        if (found == 0 || found * 2 < int(hits.size()))
            return;
        {
            int x0 = 1 << 30, x1 = -(1 << 30), y0 = x0, y1 = x1;
            for (const Hit &h : hits)
            {
                int32_t bx, by;
                int64_t bz;
                xyzOf(out + h.xyz, h.reg, bx, by, bz);
                x0 = std::min(x0, bx);
                x1 = std::max(x1, bx);
                y0 = std::min(y0, by);
                y1 = std::max(y1, by);
            }
            constexpr int kMaxSize = 256 * 16, kMargin = 32 * 16;
            const int sx0 = (2048 - 320) * 16 - kMargin, sx1 = (2048 + 320) * 16 + kMargin;
            const int sy0 = (2048 - 224) * 16 - kMargin, sy1 = (2048 + 224) * 16 + kMargin;
            if (x1 - x0 > kMaxSize || y1 - y0 > kMaxSize || x0 < sx0 || x1 > sx1 || y0 < sy0 || y1 > sy1)
                return;
        }
        const double mx = sx / found, my = sy / found, mz = sz / found;
        const float back = 1.0f - t; // B + (A - B) * (1 - t)
        for (const Hit &h : hits)
        {
            int32_t bx, by;
            int64_t bz;
            xyzOf(out + h.xyz, h.reg, bx, by, bz);
            if (h.partner >= 0)
            {
                const UvVertex &a = sorted[size_t(h.partner)];
                setXyz(out + h.xyz, h.reg, int32_t(std::lround(bx + (a.x - bx) * back)), int32_t(std::lround(by + (a.y - by) * back)),
                       std::llround(double(bz) + double(a.z - bz) * back));
                float bs, bt, bq;
                std::memcpy(&bs, out + h.st, 4);
                std::memcpy(&bt, out + h.st + 4, 4);
                std::memcpy(&bq, out + h.st + 8, 4);
                const float ns = bs + (a.s - bs) * back, nt = bt + (a.t - bt) * back, nq = bq + (a.q - bq) * back;
                std::memcpy(out + h.st, &ns, 4);
                std::memcpy(out + h.st + 4, &nt, 4);
                std::memcpy(out + h.st + 8, &nq, 4);
                ++s.uvMatched;
            }
            else
                setXyz(out + h.xyz, h.reg, int32_t(std::lround(bx + mx * back)), int32_t(std::lround(by + my * back)),
                       std::llround(double(bz) + mz * back));
        }
    }
}


// Every packet paraLLEl-GS receives for the frame being drawn.
void suikodenInterpCapture(const void *data, size_t size)
{
    if (!data || size < 16u)
        return;
    const uint32_t n = static_cast<uint32_t>(size);
    const auto *d = static_cast<const uint8_t *>(data);
    // No flip for a long time (a single-buffered screen): drop the frame rather than grow.
    if (g_cur.bytes.size() > (64u << 20))
        g_cur.clear();
    Packet p = describe(d, n);
    collectTex(d, n, g_cur.texBlocks, g_cur.movie);
    p.offset = static_cast<uint32_t>(g_cur.bytes.size());
    g_cur.bytes.insert(g_cur.bytes.end(), d, d + n);
    g_cur.packets.push_back(p);
}

// Whether the frame being captured samples a texture inside [first, first + count) blocks
// (the previous display buffer: the game blends the last picture into the new one).
bool suikodenInterpReadsBlocks(uint32_t first, uint32_t count)
{
    for (uint32_t tbp : g_cur.texBlocks)
        if (tbp >= first && tbp < first + count)
            return true;
    return false;
}

// Whether the frame being captured draws a movie picture.
bool suikodenInterpHasMovie()
{
    return g_cur.movie;
}

// Packets captured since the last frame ended.
size_t suikodenInterpPending()
{
    return g_cur.packets.size();
}

// The last frame ended (as [u32 size][data] records), as the game drew it.
void suikodenInterpLastFrame(std::vector<uint8_t> &out)
{
    out.clear();
    if (!g_havePrev)
        return;
    for (const Packet &p : g_prev.packets)
    {
        const size_t at = out.size();
        out.resize(at + 4u + p.size);
        std::memcpy(out.data() + at, &p.size, 4);
        std::memcpy(out.data() + at + 4u, g_prev.bytes.data() + p.offset, p.size);
    }
}

struct SuikodenInterpFrame
{
    Segment seg;
};

namespace
{
    // Frames handed between the threads are recycled with their buffers (a frame is ~5 MB at
    // the bridge; allocating it each frame showed up in the GS worker's profile).
    std::mutex g_poolMutex;
    std::vector<SuikodenInterpFrame *> g_pool;
}

SuikodenInterpFrame *suikodenInterpTake()
{
    if (g_cur.packets.empty())
        return nullptr;
    SuikodenInterpFrame *f = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_poolMutex);
        if (!g_pool.empty())
        {
            f = g_pool.back();
            g_pool.pop_back();
        }
    }
    if (!f)
        f = new SuikodenInterpFrame;
    std::swap(f->seg, g_cur); // g_cur keeps the recycled frame's capacity
    g_cur.clear();
    return f;
}

void suikodenInterpDiscard()
{
    g_cur.clear();
}

void suikodenInterpFree(SuikodenInterpFrame *frame)
{
    if (!frame)
        return;
    frame->seg.clear();
    std::lock_guard<std::mutex> lock(g_poolMutex);
    if (g_pool.size() < 8u)
        g_pool.push_back(frame);
    else
        delete frame;
}

// Forgets the previous frame (state load, interpolation restarted).
void suikodenInterpResetPrev()
{
    g_prev.clear();
    g_havePrev = false;
}

// At a flip: the frame just completed (B) and the one before (A). Fills out with B's
// stream, matched packets blended toward A at t (0 = A, 1 = B), as [u32 size][data]
// records. Returns false when there was no previous frame (out then holds B unchanged).
// B becomes the previous frame, unless keepPrev (the test keeps A for the frame after).
bool suikodenInterpEndFrame(SuikodenInterpFrame *frame, std::vector<uint8_t> &out, float t, SuikodenInterpStats *stats, bool keepPrev)
{
    return suikodenInterpEndFrameMulti(frame, &out, &t, 1, stats, keepPrev);
}

// As suikodenInterpEndFrame, for n in-between times at once (outs[k] at ts[k]): the pairing is
// done once.
bool suikodenInterpEndFrameMulti(SuikodenInterpFrame *frame, std::vector<uint8_t> *outs, const float *ts, int n,
                                 SuikodenInterpStats *stats, bool keepPrev)
{
    SuikodenInterpStats s;
    for (int k = 0; k < n; ++k)
        outs[k].clear();
    if (!frame)
        return false;
    const Segment &A = g_prev, &B = frame->seg;
    std::vector<int32_t> match(B.packets.size(), -1);
    // A segment (packets between two flips) can hold two frames when the game draws twice
    // between VBlanks, and need not start at a frame's first packet. The picture that counts
    // is the last frame, so the segments are aligned from their ends.
    if (g_havePrev)
    {
        std::vector<uint64_t> ra(A.packets.size()), rb(B.packets.size());
        for (size_t k = 0; k < ra.size(); ++k)
            ra[k] = A.packets[ra.size() - 1 - k].sig;
        for (size_t k = 0; k < rb.size(); ++k)
            rb[k] = B.packets[rb.size() - 1 - k].sig;
        std::vector<int32_t> sub(rb.size(), -1);
        alignPackets(ra, rb, sub);
        for (size_t k = 0; k < sub.size(); ++k)
            if (sub[k] >= 0)
                match[rb.size() - 1 - k] = int32_t(ra.size() - 1) - sub[k];
    }
    // A's vertices in packets without a partner, by texture coordinate (see uvBlend).
    static std::vector<UvVertex> uvA;
    uvA.clear();
    if (g_havePrev)
    {
        std::vector<bool> used(A.packets.size(), false);
        for (int32_t m : match)
            if (m >= 0)
                used[size_t(m)] = true;
        for (size_t i = 0; i < A.packets.size(); ++i)
            if (!used[i] && A.packets[i].vertices)
                collectUv(A.bytes.data() + A.packets[i].offset, A.packets[i].size, uvA);
        std::sort(uvA.begin(), uvA.end());
    }
    // What to do with each of B's packets: 0 copy, 1 blend with its partner, 2 pair its vertices by
    // texture coordinate.
    static std::vector<uint8_t> action;
    action.assign(B.packets.size(), 0);
    static const bool uvPairing = [] { const char *v = std::getenv("SUIKODEN_INTERP_UV"); return !(v && v[0] == '0'); }();
    for (size_t j = 0; j < B.packets.size(); ++j)
    {
        const Packet &pb = B.packets[j];
        const uint8_t *db = B.bytes.data() + pb.offset;
        ++s.packets;
        if (match[j] < 0)
        {
            if (uvPairing && pb.vertices && !uvA.empty())
                action[j] = 2;
            continue;
        }
        ++s.matched;
        const Packet &pa = A.packets[size_t(match[j])];
        const uint8_t *da = A.bytes.data() + pa.offset;
        if (!pb.vertices || pa.size != pb.size || std::memcmp(da, db, pb.size) == 0)
            continue;
        if (!blendable(da, db, pb.size))
        {
            ++s.rejected;
            continue;
        }
        action[j] = 1;
        ++s.blended;
    }
    for (int k = 0; k < n; ++k)
    {
        std::vector<uint8_t> &out = outs[k];
        const float t = ts[k];
        out.reserve(B.bytes.size() + B.packets.size() * 4u);
        SuikodenInterpStats uvStats; // counted for the first time only
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            const Packet &pb = B.packets[j];
            const uint8_t *db = B.bytes.data() + pb.offset;
            const size_t at = out.size();
            out.resize(at + 4u + pb.size);
            std::memcpy(out.data() + at, &pb.size, 4);
            std::memcpy(out.data() + at + 4u, db, pb.size);
            if (action[j] == 1)
            {
                const Packet &pa = A.packets[size_t(match[j])];
                blend(A.bytes.data() + pa.offset, db, out.data() + at + 4u, pb.size, t);
            }
            else if (action[j] == 2)
                uvBlend(out.data() + at + 4u, pb.size, t, uvA, k == 0 ? s : uvStats);
        }
    }
    // SUIKODEN_INTERP_LOG=1: one line per frame (segment boundaries against the frame before).
    static const bool log = [] { const char *v = std::getenv("SUIKODEN_INTERP_LOG"); return v && v[0] == '1'; }();
    if (log && g_havePrev && (A.packets.empty() || B.packets.empty()))
        std::fprintf(stderr, "[INTERPLOG] A %zu B %zu (empty)\n", A.packets.size(), B.packets.size());
    if (log && g_havePrev && !A.packets.empty() && !B.packets.empty())
    {
        long at = -1;
        for (size_t j = 0; j < B.packets.size(); ++j)
            if (B.packets[j].sig == A.packets[0].sig)
            {
                at = long(j);
                break;
            }
        std::fprintf(stderr, "[INTERPLOG] A %zu B %zu matched %u blended %u; A's first packet at B[%ld]; B's last matched A[%d]\n",
                     A.packets.size(), B.packets.size(), s.matched, s.blended, at, match.empty() ? -1 : match.back());
    }
    const bool had = g_havePrev;
    if (!keepPrev)
    {
        std::swap(g_prev, frame->seg);
        g_havePrev = true;
    }
    if (stats)
        *stats = s;
    return had;
}


// ---- CPU copy of VRAM for the interpolation thread's HD texture hook ------------------------
// The hook hashes textures from a CPU copy of GS memory. The runtime's copy is at the GS
// worker's stream position; the interpolation thread replays a frame later, when reused texture
// slots hold other textures. So it keeps its own copy, applying each host-to-local transfer
// (A+D BITBLTBUF/TRXPOS/TRXREG/TRXDIR, then IMAGE data) as it feeds the packets.
namespace
{
    void mirrorPixels(SuikodenVramMirror &m, const uint8_t *data, uint32_t bytes)
    {
        const uint32_t dbp = uint32_t((m.bitbltbuf >> 32) & 0x3FFFu);
        const uint32_t dbw = uint32_t((m.bitbltbuf >> 48) & 0x3Fu);
        const uint32_t psm = uint32_t((m.bitbltbuf >> 56) & 0x3Fu);
        const uint32_t dsax = uint32_t((m.trxpos >> 32) & 0x7FFu), dsay = uint32_t((m.trxpos >> 48) & 0x7FFu);
        const uint32_t rrw = uint32_t(m.trxreg & 0xFFFu), rrh = uint32_t((m.trxreg >> 32) & 0xFFFu);
        uint8_t *vram = m.vram.data();
        constexpr uint32_t kMask = 4u * 1024u * 1024u - 1u;
        uint32_t bits;
        switch (psm)
        {
        case 0x00: bits = 32; break;
        case 0x01: bits = 24; break;
        case 0x02: case 0x0A: bits = 16; break;
        case 0x13: case 0x1B: bits = 8; break;
        case 0x14: case 0x24: case 0x2C: bits = 4; break;
        default: m.active = false; return; // Z formats: not tracked
        }
        const uint64_t pixels = uint64_t(bytes) * 8u / bits;
        for (uint64_t i = 0; i < pixels && m.active; ++i)
        {
            const uint32_t px = dsax + m.x, py = dsay + m.y;
            switch (psm)
            {
            case 0x00:
                std::memcpy(vram + (GSPSMCT32::addrPSMCT32(dbp, dbw, px, py) & kMask), data + i * 4u, 4);
                break;
            case 0x01:
                std::memcpy(vram + (GSPSMCT32::addrPSMCT32(dbp, dbw, px, py) & kMask), data + i * 3u, 3);
                break;
            case 0x02:
                std::memcpy(vram + (GSPSMCT16::addrPSMCT16(dbp, dbw, px, py) & kMask), data + i * 2u, 2);
                break;
            case 0x0A:
                std::memcpy(vram + (GSPSMCT16::addrPSMCT16S(dbp, dbw, px, py) & kMask), data + i * 2u, 2);
                break;
            case 0x13:
                vram[GSPSMT8::addrPSMT8(dbp, dbw, px, py) & kMask] = data[i];
                break;
            case 0x1B:
                vram[(GSPSMCT32::addrPSMCT32(dbp, dbw, px, py) + 3u) & kMask] = data[i];
                break;
            default:
            {
                const uint8_t nib = uint8_t((data[i >> 1] >> ((i & 1u) * 4u)) & 0xFu);
                if (psm == 0x14)
                {
                    const uint32_t a = GSPSMT4::addrPSMT4(dbp, dbw, px, py);
                    uint8_t &b = vram[(a >> 1) & kMask];
                    b = (a & 1u) ? uint8_t((b & 0x0Fu) | (nib << 4)) : uint8_t((b & 0xF0u) | nib);
                }
                else
                {
                    uint8_t &b = vram[(GSPSMCT32::addrPSMCT32(dbp, dbw, px, py) + 3u) & kMask];
                    b = psm == 0x24 ? uint8_t((b & 0xF0u) | nib) : uint8_t((b & 0x0Fu) | (nib << 4));
                }
                break;
            }
            }
            if (++m.x >= rrw)
            {
                m.x = 0;
                if (++m.y >= rrh)
                    m.active = false;
            }
        }
    }
}

void suikodenInterpMirrorPacket(SuikodenVramMirror &m, const uint8_t *d, uint32_t n)
{
    if (m.vram.size() != 4u * 1024u * 1024u)
        return;
    forEachTag(d, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t bytes) {
        if (flg == 2u || flg == 3u)
        {
            if (m.active)
                mirrorPixels(m, data, bytes);
            return;
        }
        if (flg != 0u)
            return;
        for (uint32_t i = 0; i < nloop * nreg; ++i)
        {
            if (uint32_t((hi >> (4u * (i % nreg))) & 0xFu) != 0xEu)
                continue;
            uint64_t v;
            std::memcpy(&v, data + i * 16u, 8);
            switch (data[i * 16u + 8u])
            {
            case 0x50: m.bitbltbuf = v; break;
            case 0x51: m.trxpos = v; break;
            case 0x52: m.trxreg = v; break;
            case 0x53:
                m.x = m.y = 0;
                m.active = (v & 3u) == 0u && (m.trxreg & 0xFFFu) != 0u && ((m.trxreg >> 32) & 0xFFFu) != 0u;
                break;
            default: break;
            }
        }
    });
}

#ifdef SUIKODEN_INTERP_TOOL
// Offline check (tests/interp-tool.cpp style): reads a gs-packets.bin recording (marker 8 =
// flip), interpolates each pair of frames at 0.5 and prints the statistics. Writes
// gs-mid.bin: frame FLIP's stream with frame FLIP+1 blended in, for suikoden_gs_replay.
int main(int argc, char **argv)
{
    if (argc < 2)
        return 1;
    std::FILE *f = std::fopen(argv[1], "rb");
    if (!f)
        return 1;
    std::vector<uint8_t> raw;
    {
        uint8_t buf[1 << 16];
        size_t r;
        while ((r = std::fread(buf, 1, sizeof(buf), f)) > 0)
            raw.insert(raw.end(), buf, buf + r);
        std::fclose(f);
    }
    size_t off = 8;
    int frames = 0;
    std::vector<uint8_t> out;
    while (off < raw.size())
    {
        const uint8_t kind = raw[off];
        if (kind == 0)
        {
            uint32_t size;
            std::memcpy(&size, raw.data() + off + 2, 4);
            if (frames > 0)
                suikodenInterpCapture(raw.data() + off + 6, size);
            off += 6u + size;
        }
        else
        {
            const uint8_t code = raw[off + 1];
            off += 6;
            static const int mark = std::getenv("MARK") ? std::atoi(std::getenv("MARK")) : 8;
            if (code != mark)
                continue;
            if (frames > 0 && suikodenInterpPending() == 0u)
                continue; // the same swap written twice
            if (frames > 0)
            {
                SuikodenInterpStats s;
                SuikodenInterpFrame *f = suikodenInterpTake();
                const bool had = suikodenInterpEndFrame(f, out, 0.5f, &s, false);
                suikodenInterpFree(f);
                if (had)
                {
                    std::printf("frame %d: packets %u matched %u blended %u rejected %u; unmatched-packet vertices %u paired %u\n", frames, s.packets,
                                s.matched, s.blended, s.rejected, s.uvVertices, s.uvMatched);
                    if (argc > 2 && frames == std::atoi(argv[2]))
                    {
                        std::FILE *o = std::fopen("gs-mid.bin", "wb");
                        std::fwrite(out.data(), 1, out.size(), o);
                        std::fclose(o);
                    }
                }
            }
            ++frames;
        }
    }
    return 0;
}
#endif
