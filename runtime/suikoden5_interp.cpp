// Geometric frame interpolation (DEVLOG "Frame interpolation from GS packets").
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
#include "suikoden5_switch.h"
#include <algorithm>
#include <climits>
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
        uint32_t tex = ~0u; // TBP0 of the last TEX0 this packet writes (~0u: none)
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
        // Winding of the packet's first triangle that is not a sliver: a mirrored copy (the palace
        // hall's floor reflects every pillar, drawn by look-alike packets) winds the other way.
        // Without it in the signature, a pillar and a reflection paired when the game added or
        // dropped one, and blended into a solid pillar between them with spikes (user, hall,
        // user-eye2-hall frame 148, itest-h148-tint2).
        int32_t vx[3] = {}, vy[3] = {};
        int nv = 0, winding = 0, triangle = 0; // triangle: its index (strips alternate their winding)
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
                {
                    p.vertices = true;
                    if (winding == 0)
                    {
                        uint64_t v;
                        std::memcpy(&v, data + i * 16u, 8);
                        const int32_t x = int32_t(v & 0xFFFFu), y = int32_t((v >> 32) & 0xFFFFu);
                        if (nv < 3)
                        {
                            vx[nv] = x;
                            vy[nv] = y;
                            ++nv;
                        }
                        else
                        {
                            vx[0] = vx[1];
                            vy[0] = vy[1];
                            vx[1] = vx[2];
                            vy[1] = vy[2];
                            vx[2] = x;
                            vy[2] = y;
                        }
                        if (nv == 3)
                        {
                            const int64_t cross = int64_t(vx[1] - vx[0]) * (vy[2] - vy[0]) - int64_t(vy[1] - vy[0]) * (vx[2] - vx[0]);
                            if (std::llabs(cross) > int64_t(16 * 16) * 16) // over 8 square pixels
                                winding = ((cross > 0) != (triangle % 2 == 1)) ? 1 : 2;
                            ++triangle;
                        }
                    }
                }
                if (reg == 0x6u || reg == 0x7u || (reg == 0xEu && (data[i * 16u + 8u] == 0x06u || data[i * 16u + 8u] == 0x07u)))
                {
                    uint64_t lo;
                    std::memcpy(&lo, data + i * 16u, 8);
                    p.tex = uint32_t(lo & 0x3FFFu);
                }
            }
        });
        p.sig = mix(h, uint64_t(winding));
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

    bool stJumps(uint64_t la, uint64_t ha, uint64_t lb, uint64_t hb); // below

    // Can packets a and b (same signature) be blended? Their register values must match and
    // no vertex may jump further than kMaxJump.
    bool blendable(const uint8_t *a, const uint8_t *b, uint32_t n, bool *reordered = nullptr)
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
            bool stJumped = false; // this vertex's ST shows another picture (sprite cell, glyph)
            for (uint32_t i = 0; i < nloop * nreg && ok; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                const uint8_t *qa = other + i * 16u, *qb = data + i * 16u;
                if (reg == 0x2u)
                {
                    uint64_t la, ha, lb, hb;
                    std::memcpy(&la, qa, 8);
                    std::memcpy(&ha, qa + 8, 8);
                    std::memcpy(&lb, qb, 8);
                    std::memcpy(&hb, qb + 8, 8);
                    stJumped = stJumps(la, ha, lb, hb);
                }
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
                    // Another picture at another place: the packet's draws were reordered (menu
                    // text when the cursor moves pairs a letter of one line with a letter of
                    // another), so nothing in it is the same object: B's packet as it is. A
                    // texture that only scrolls (water) keeps its vertices still and blends.
                    if (stJumped && (std::abs(dx) > 16 || std::abs(dy) > 16))
                    {
                        ok = false;
                        if (reordered)
                            *reordered = true;
                    }
                    stJumped = false;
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

    // Texture coordinates (s = S/Q, 0..1 across the texture) further apart than this between the
    // two frames are a different picture (sprite cell, wrapped scroll), not motion.
    constexpr double kMaxTexStep = 1.0 / 32.0;
    inline bool texJump(double a, double b) { return !(std::fabs(a - b) <= kMaxTexStep); }
    bool stJumps(uint64_t la, uint64_t ha, uint64_t lb, uint64_t hb)
    {
        float sa, ta, qa, sb, tb, qb;
        const uint32_t w[6] = {uint32_t(la), uint32_t(la >> 32), uint32_t(ha), uint32_t(lb), uint32_t(lb >> 32), uint32_t(hb)};
        std::memcpy(&sa, &w[0], 4);
        std::memcpy(&ta, &w[1], 4);
        std::memcpy(&qa, &w[2], 4);
        std::memcpy(&sb, &w[3], 4);
        std::memcpy(&tb, &w[4], 4);
        std::memcpy(&qb, &w[5], 4);
        if (!(qa > 1e-12f) || !(qb > 1e-12f))
            return false;
        return texJump(double(sa) / qa, double(sb) / qb) || texJump(double(ta) / qa, double(tb) / qb);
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
                    if (stJumps(la, ha, lb, hb))
                    {
                        if (t < 0.5f)
                        {
                            lo = la;
                            hi2 = ha;
                        }
                        break;
                    }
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
                    // A texture coordinate that jumps between the frames means another picture
                    // drawn by the paired vertex (menu glyphs: when the cursor moves, a letter of
                    // one line pairs with a letter of another): its position is taken from the
                    // same frame as its texture coordinate, not blended. Blending drew B's letters
                    // halfway between two menu lines (menu-glitch, DEVLOG "Frame interpolation:
                    // menu text between lines").
                    bool jumped = false;
                    if (stOff != ~size_t(0))
                    {
                        uint64_t sla, sha, slb, shb;
                        std::memcpy(&sla, a + stOff, 8);
                        std::memcpy(&sha, a + stOff + 8, 8);
                        std::memcpy(&slb, b + stOff, 8);
                        std::memcpy(&shb, b + stOff + 8, 8);
                        jumped = stJumps(sla, sha, slb, shb);
                    }
                    if (jumped)
                    {
                        const bool useA = t < 0.5f;
                        x = useA ? xa : xb;
                        y = useA ? ya : yb;
                        z = useA ? za : zb;
                        if (useA)
                            std::memcpy(out + stOff, a + stOff, 16);
                    }
                    else if (persp && w > 0.0)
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
                        float sm = float((s0 + (s1 - s0) * t) / w), tm = float((t0 + (t1 - t0) * t) / w);
                        // A texture coordinate that jumps is another picture, not motion: sprite
                        // animation cells in one sheet (the loading screen's runner) or a wrapped
                        // scroll. Halfway it sampled between the cells: two or three ghosted
                        // runners (showdump-1334). The nearer frame's coordinate is kept.
                        if (texJump(s0, s1) || texJump(t0, t1))
                        {
                            sm = float((t < 0.5f ? s0 : s1) / w);
                            tm = float((t < 0.5f ? t0 : t1) / w);
                        }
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

    struct SnapMove
    {
        int32_t dx, dy;
        int64_t dz;
    };
    inline uint64_t snapKey(int32_t x, int32_t y, int64_t z)
    {
        return (uint64_t(uint32_t(x) & 0xFFFFu) << 48) | (uint64_t(uint32_t(y) & 0xFFFFu) << 32) | (uint64_t(z) & 0xFFFFFFFFu);
    }

    // For a packet blendable() rejects: whether it can still be blended vertex by vertex, and the
    // vertices to keep where B has them. Near the camera the game clips polygons at the near
    // plane, so a few vertices of a strip are another point in the next frame while the others
    // move with their neighbours; taking the whole packet as B opened cracks against the blended
    // packets around it (the bridge, showdump-b3-off-1370). Allowed when every register but the
    // vertices, ST and colour is the same and at most a third of the vertices must stay. keep
    // gets (ST offset or ~0u, XYZ offset) of the vertices that stay.
    bool partialPlan(const uint8_t *a, const uint8_t *b, uint32_t n, std::vector<std::pair<uint32_t, uint32_t>> &keep)
    {
        bool ok = true;
        forEachTag(b, n, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t bytes) {
            const uint8_t *other = a + (data - b);
            if (!ok)
                return;
            if (flg != 0u)
            {
                if (std::memcmp(data, other, bytes) != 0)
                    ok = false;
                return;
            }
            for (uint32_t i = 0; i < nloop * nreg && ok; ++i)
            {
                const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                if (reg == 0x1u || reg == 0x2u || isVertexReg(reg))
                    continue;
                if (std::memcmp(other + i * 16u, data + i * 16u, 16) != 0)
                    ok = false;
            }
        });
        if (!ok)
            return false;
        struct V
        {
            uint32_t st, xyz;
            int dx, dy;
        };
        static thread_local std::vector<V> vs;
        vs.clear();
        forEachVertex(b, n, [&](uint32_t st, uint32_t off, uint32_t reg) {
            int32_t ax, ay, bx, by;
            int64_t az, bz;
            xyzOf(a + off, reg, ax, ay, az);
            xyzOf(b + off, reg, bx, by, bz);
            vs.push_back(V{st, off, ax - bx, ay - by});
        });
        if (vs.size() < 3u)
            return false;
        auto far = [](const V &p, const V &q) {
            const double lim = 6.0 * 16.0 + 0.5 * std::hypot(double(q.dx), double(q.dy));
            return std::hypot(double(p.dx - q.dx), double(p.dy - q.dy)) > lim;
        };
        const size_t before = keep.size();
        for (size_t k = 0; k < vs.size(); ++k)
        {
            const V &v = vs[k];
            const bool jump = std::abs(v.dx) > kMaxJump || std::abs(v.dy) > kMaxJump;
            const bool prevFar = k == 0 || far(v, vs[k - 1]);
            const bool nextFar = k + 1 == vs.size() || far(v, vs[k + 1]);
            if (jump || (prevFar && nextFar))
                keep.emplace_back(v.st, v.xyz);
        }
        if ((keep.size() - before) * 3u > vs.size())
        {
            keep.resize(before);
            return false;
        }
        return true;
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
    // tol: texture-coordinate keys this far apart (1/256 texture) count as the same point (a slowly
    // scrolling water texture moves by up to one key per frame); 0 for skinned characters.
    void uvBlend(uint8_t *out, uint32_t n, float t, const std::vector<UvVertex> &sorted, SuikodenInterpStats &s, int tol = 0, bool fixedMap = false)
    {
        std::vector<size_t> cands;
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
                cands.clear();
                for (int du = -tol; du <= tol; ++du)
                    for (int dv = -tol; dv <= tol; ++dv)
                    {
                        UvVertex k2 = key;
                        k2.ku += du;
                        k2.kv += dv;
                        auto r = std::equal_range(sorted.begin(), sorted.end(), k2);
                        for (auto it = r.first; it != r.second; ++it)
                            cands.push_back(size_t(it - sorted.begin()));
                    }
                int64_t best = int64_t(kUvNear) * kUvNear + 1;
                for (size_t c : cands)
                {
                    const UvVertex &cv = sorted[c];
                    const int64_t dx = cv.x - bx, dy = cv.y - by, d2 = dx * dx + dy * dy;
                    if (d2 < best)
                    {
                        best = d2;
                        h.partner = int32_t(c);
                    }
                }
                // Ambiguous: another place in A with this coordinate is also in range. Tiled
                // surfaces repeat their texture coordinates on every tile (the bridge's water), so
                // the nearest one can be the neighbouring tile's: the patch then moved by a tile
                // and left a dark quadrilateral between the water layers (showdump-fix-1343).
                // Points within 2 px of the partner are the same vertex (shared strip vertices).
                if (h.partner >= 0)
                {
                    const UvVertex &p0 = sorted[size_t(h.partner)];
                    constexpr int64_t kSame = 2 * 16;
                    for (size_t c : cands)
                    {
                        if (h.partner < 0)
                            break;
                        const UvVertex &cv = sorted[c];
                        const int64_t dx = cv.x - bx, dy = cv.y - by;
                        const int64_t ox = cv.x - p0.x, oy = cv.y - p0.y;
                        if (dx * dx + dy * dy <= int64_t(kUvNear) * kUvNear && ox * ox + oy * oy > kSame * kSame)
                            h.partner = -1;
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
            // With a fixed mapping (fixedMap) each pair is judged against its neighbours along the
            // strip instead: a large quad near the camera moves very differently from one corner to
            // the other during a pan, and the median rule dropped its good pairs; those vertices then
            // moved by the mean and the quad's edge left a white line over the water
            // (itest-tint200-1416).
            auto farFrom = [](int ax, int ay, int bx, int by) {
                const double l = 6.0 * 16.0 + 0.5 * std::hypot(double(bx), double(by));
                return std::hypot(double(ax - bx), double(ay - by)) > l;
            };
            const size_t pairs = pdx.size();
            for (Hit &h : hits)
                if (h.partner >= 0)
                {
                    bool drop;
                    if (fixedMap && pairs >= 3u)
                    {
                        const bool prevFar = k == 0 || farFrom(pdx[k], pdy[k], pdx[k - 1], pdy[k - 1]);
                        const bool nextFar = k + 1 == pairs || farFrom(pdx[k], pdy[k], pdx[k + 1], pdy[k + 1]);
                        drop = prevFar && nextFar;
                    }
                    else
                        drop = std::hypot(double(pdx[k] - medx), double(pdy[k] - medy)) > lim;
                    if (drop)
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
        // A texture with a fixed mapping (fixedMap) has no such limit: its pairs are checked against
        // their strip neighbours above, and the near water quad of the bridge, larger than 256 px
        // and running off screen, stayed at B with a white line along its edge (itest-tint200-1416).
        if (found == 0 || (!fixedMap && found * 2 < int(hits.size())))
            return;
        if (!fixedMap)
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
        // For fixedMap, an unpaired vertex (a corner the game clipped) moves like its nearest paired
        // neighbours along the strip, not like the packet's mean: on a large near quad the motion
        // varies from one corner to the other.
        std::vector<double> ndx, ndy, ndz;
        if (fixedMap)
        {
            const size_t nh = hits.size();
            ndx.assign(nh, mx);
            ndy.assign(nh, my);
            ndz.assign(nh, mz);
            for (size_t i = 0; i < nh; ++i)
            {
                if (hits[i].partner >= 0)
                    continue;
                double ax = 0.0, ay = 0.0, az = 0.0;
                int got = 0;
                for (int dir = -1; dir <= 1; dir += 2)
                    for (long j2 = long(i) + dir; j2 >= 0 && j2 < long(nh); j2 += dir)
                        if (hits[size_t(j2)].partner >= 0)
                        {
                            int32_t bx, by;
                            int64_t bz;
                            xyzOf(out + hits[size_t(j2)].xyz, hits[size_t(j2)].reg, bx, by, bz);
                            const UvVertex &a = sorted[size_t(hits[size_t(j2)].partner)];
                            ax += a.x - bx;
                            ay += a.y - by;
                            az += double(a.z - bz);
                            ++got;
                            break;
                        }
                if (got > 0)
                {
                    ndx[i] = ax / got;
                    ndy[i] = ay / got;
                    ndz[i] = az / got;
                }
            }
        }
        for (size_t hi = 0; hi < hits.size(); ++hi)
        {
            const Hit &h = hits[hi];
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
            else if (fixedMap)
                setXyz(out + h.xyz, h.reg, int32_t(std::lround(bx + ndx[hi] * back)), int32_t(std::lround(by + ndy[hi] * back)),
                       std::llround(double(bz) + ndz[hi] * back));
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
    // Partners by position among look-alikes (SUIKODEN_INTERP_REPAIR, 0 off). The alignment pairs
    // packets of the same signature in drawing order, so when the game leaves one out or draws
    // them in another order, a piece pairs with its neighbour of the same kind: in the palace hall
    // the pillars' soft shadows (identical quads) blended halfway between two pillars and showed
    // as dark blobs that are in neither frame (user "flickering", itest-hall-one). blendable()
    // passes them (the quad moves as one, its texture coordinates do not change). So among the
    // matched packets of each signature (up to 32, same size), partners are reassigned by the
    // smallest mean vertex distance, nearest pairs first, among their partners and A's unpaired
    // packets of that signature.
    static const bool repairOn = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_REPAIR); return !(v && v[0] == '0'); }();
    // SUIKODEN_INTERP_REPAIR=1: the rule before 2026-12-08 (pieces of any size, no unpairing).
    static const bool repairLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
    static const bool repairOld = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_REPAIR); return v && v[0] == '1'; }();
    if (repairOn && g_havePrev)
    {
        static std::vector<std::pair<uint64_t, uint32_t>> bySig; // (signature, B packet)
        bySig.clear();
        for (size_t j = 0; j < B.packets.size(); ++j)
            if (match[j] >= 0 && B.packets[j].vertices)
                bySig.emplace_back(B.packets[j].sig, uint32_t(j));
        std::sort(bySig.begin(), bySig.end());
        // Mean vertex position of a packet (1/16 px), from all its vertices (before 2026-12-08, and
        // with SUIKODEN_INTERP_REPAIR=1, its first 16: for a large strip the game cuts anew they say
        // little, and the gallery's soft-shadow strips, 2704 bytes, were swapped while the scene
        // stood still, a dark area drawn too far with a hard line along the carpet, itest-blobs3
        // frame 8).
        auto centre = [&](const Segment &seg, size_t p, double &cx, double &cy) {
            const uint8_t *d = seg.bytes.data() + seg.packets[p].offset;
            double sx = 0.0, sy = 0.0;
            int count = 0;
            forEachVertex(d, seg.packets[p].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                if (repairOld && count >= 16)
                    return;
                int32_t x, y;
                int64_t z;
                xyzOf(d + off, reg, x, y, z);
                sx += x;
                sy += y;
                ++count;
            });
            cx = count ? sx / count : 0.0;
            cy = count ? sy / count : 0.0;
            return count > 0;
        };
        // A's vertex packets without a partner, by signature.
        static std::vector<std::pair<uint64_t, uint32_t>> freeA;
        freeA.clear();
        {
            std::vector<uint8_t> usedA(A.packets.size(), 0);
            for (int32_t m : match)
                if (m >= 0)
                    usedA[size_t(m)] = 1;
            for (size_t i = 0; i < A.packets.size(); ++i)
                if (!usedA[i] && A.packets[i].vertices)
                    freeA.emplace_back(A.packets[i].sig, uint32_t(i));
            std::sort(freeA.begin(), freeA.end());
        }
        struct Cand
        {
            double dist;
            uint32_t b, a;
        };
        static std::vector<Cand> cands;
        static std::vector<uint32_t> groupB, groupA;
        for (size_t g0 = 0; g0 < bySig.size();)
        {
            size_t g1 = g0 + 1;
            while (g1 < bySig.size() && bySig[g1].first == bySig[g0].first)
                ++g1;
            const size_t n = g1 - g0;
            // Candidates: the group's partners in A and A's unpaired packets of the same signature.
            // When a look-alike comes into or leaves view, the drawing-order pairs shift by one, and
            // the right partner of a piece is the one left without a partner (the palace hall's
            // pillars blended halfway between two pillars, user-eye2-hall frame 148).
            groupB.clear();
            groupA.clear();
            for (size_t k = g0; k < g1; ++k)
            {
                groupB.push_back(bySig[k].second);
                groupA.push_back(uint32_t(match[bySig[k].second]));
            }
            {
                auto r = std::equal_range(freeA.begin(), freeA.end(), std::make_pair(bySig[g0].first, 0u),
                                          [](const std::pair<uint64_t, uint32_t> &l, const std::pair<uint64_t, uint32_t> &r2) { return l.first < r2.first; });
                for (auto it = r.first; it != r.second; ++it)
                    groupA.push_back(it->second);
            }
            const size_t na = groupA.size();
            bool sameSize = n <= 32u && na <= 48u && na >= 2u;
            for (size_t k = 0; k < na && sameSize; ++k)
                sameSize = A.packets[groupA[k]].size == B.packets[groupB[0]].size;
            for (size_t k = 0; k < n && sameSize; ++k)
                sameSize = B.packets[groupB[k]].size == B.packets[groupB[0]].size;
            if (sameSize)
            {
                std::vector<double> bx(n), by(n), ax(na), ay(na);
                bool ok = true;
                for (size_t k = 0; k < n && ok; ++k)
                    ok = centre(B, groupB[k], bx[k], by[k]);
                for (size_t k = 0; k < na && ok; ++k)
                    ok = centre(A, groupA[k], ax[k], ay[k]);
                if (ok)
                {
                    cands.clear();
                    for (size_t p = 0; p < n; ++p)
                        for (size_t q = 0; q < na; ++q)
                            cands.push_back({std::hypot(bx[p] - ax[q], by[p] - ay[q]), uint32_t(p), uint32_t(q)});
                    std::sort(cands.begin(), cands.end(), [](const Cand &l, const Cand &r) { return l.dist < r.dist; });
                    std::vector<uint8_t> bDone(n, 0), aDone(na, 0);
                    std::vector<uint32_t> pick(n, 0);
                    double before = 0.0, after = 0.0;
                    for (const Cand &c : cands)
                    {
                        if (bDone[c.b] || aDone[c.a])
                            continue;
                        bDone[c.b] = aDone[c.a] = 1;
                        pick[c.b] = c.a;
                        after += c.dist;
                    }
                    for (size_t k = 0; k < n; ++k)
                        before += std::hypot(bx[k] - ax[k], by[k] - ay[k]);
                    // Only a clear gain (at least half the group's total distance): a row of equal
                    // pieces moving fast keeps the drawing-order pairs.
                    if (after * 2.0 < before)
                        for (size_t k = 0; k < n; ++k)
                            if (pick[k] != k)
                            {
                                if (repairLog)
                                    std::fprintf(stderr, "[INTERPREPAIR] B[%u] A[%d] -> A[%u] sig %016llx size %u group %zu/%zu\n", groupB[k], match[groupB[k]],
                                                 groupA[pick[k]], (unsigned long long)B.packets[groupB[k]].sig, B.packets[groupB[k]].size, n, na);
                                match[groupB[k]] = int32_t(groupA[pick[k]]);
                                ++s.repaired;
                            }
                }
            }
            g0 = g1;
        }
        // Look-alikes that still jump: when the pieces of a kind entering and leaving view do not
        // balance (one shadow leaves at the top, another enters at the bottom), no spare partner is
        // left and the pair spans two pillars: the dark blobs of the user's hall video
        // (user-eye4-blobs). A look-alike (its signature twice or more in A or B) whose centre moves
        // further from the scene's median motion than max(24 px, 3x that motion) loses its partner
        // and is drawn as B has it.
        static const bool unpairLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
        if (!repairOld)
        {
            static std::vector<uint64_t> sigsA, sigsB;
            sigsA.clear();
            sigsB.clear();
            for (const auto &p : A.packets)
                if (p.vertices)
                    sigsA.push_back(p.sig);
            for (const auto &p : B.packets)
                if (p.vertices)
                    sigsB.push_back(p.sig);
            std::sort(sigsA.begin(), sigsA.end());
            std::sort(sigsB.begin(), sigsB.end());
            auto several = [](const std::vector<uint64_t> &v, uint64_t sig) {
                auto r = std::equal_range(v.begin(), v.end(), sig);
                return r.second - r.first >= 2;
            };
            static std::vector<double> mdx, mdy;
            static std::vector<std::pair<uint32_t, std::pair<double, double>>> alike;
            mdx.clear();
            mdy.clear();
            alike.clear();
            for (size_t j = 0; j < B.packets.size(); ++j)
            {
                if (match[j] < 0 || !B.packets[j].vertices)
                    continue;
                double bx, by, ax, ay;
                if (!centre(B, j, bx, by) || !centre(A, size_t(match[j]), ax, ay))
                    continue;
                mdx.push_back(bx - ax);
                mdy.push_back(by - ay);
                const uint64_t sig = B.packets[j].sig;
                if ((several(sigsB, sig) || several(sigsA, sig)))
                    alike.push_back({uint32_t(j), {bx - ax, by - ay}});
            }
            if (mdx.size() >= 8 && !alike.empty())
            {
                auto median = [](std::vector<double> &v) {
                    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                    return v[v.size() / 2];
                };
                const double sx = median(mdx), sy = median(mdy);
                const double limit = std::max(24.0 * 16.0, 3.0 * std::hypot(sx, sy));
                for (const auto &e : alike)
                    if (std::hypot(e.second.first - sx, e.second.second - sy) > limit)
                    {
                        if (unpairLog)
                            std::fprintf(stderr, "[INTERPUNPAIR] B[%u] A[%d] sig %016llx size %u moved %.1f,%.1f px scene %.1f,%.1f px\n",
                                         e.first, match[e.first], (unsigned long long)B.packets[e.first].sig, B.packets[e.first].size,
                                         e.second.first / 16.0, e.second.second / 16.0, sx / 16.0, sy / 16.0);
                        match[e.first] = -1;
                        ++s.unpaired;
                    }
            }
        }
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
    static std::vector<uint8_t> reordered; // rejected by blendable() as reordered draws
    reordered.assign(B.packets.size(), 0);
    // Texture of each of B's packets (inherited from the packets before when it writes none),
    // and per texture how many vertex packets paired: texture-coordinate pairing is for
    // textures drawn mostly by unpaired packets (skinned characters change their vertex count
    // every frame). A tiled, scrolling water layer whose packets mostly pair also had some
    // unpaired ones, paired by texture coordinate with other points of its own surface: dark
    // patches between the water layers on the bridge (showdump-fix-1343, -amb-1345).
    static std::vector<uint32_t> texOf;
    texOf.assign(B.packets.size(), ~0u);
    struct TexCount
    {
        uint32_t tex, paired, unpaired;
        bool sampled = false;
        uint32_t uvExact = 0; // sampled vertices whose (u, v) key did not change at all
        uint32_t uvSame = 0, uvMoved = 0; // sampled vertices of matched packets: same (u, v) in A and B or not
        uint32_t uvFar = 0; // sampled vertices whose (u, v) moved by more than 3 keys (a re-cut, not a scroll)
        // (u, v) shifts B - A of the sampled vertices (keys, 1/256 texture), the most common ones.
        int32_t shiftU[6] = {}, shiftV[6] = {};
        uint32_t shiftN[6] = {};
        void addShift(int32_t du, int32_t dv)
        {
            for (int i = 0; i < 6; ++i)
                if (shiftN[i] != 0u && shiftU[i] == du && shiftV[i] == dv)
                {
                    ++shiftN[i];
                    return;
                }
            int least = 0;
            for (int i = 1; i < 6; ++i)
                if (shiftN[i] < shiftN[least])
                    least = i;
            if (shiftN[least] <= 1u)
            {
                shiftU[least] = du;
                shiftV[least] = dv;
                shiftN[least] = 1u;
            }
        }
        // The shift shared by at least 4 in 5 sampled vertices (0, 0 for a fixed mapping), if any.
        bool commonShift(int32_t &du, int32_t &dv) const
        {
            const uint32_t total = uvSame + uvMoved;
            int best = 0;
            for (int i = 1; i < 6; ++i)
                if (shiftN[i] > shiftN[best])
                    best = i;
            if (total < 8u || shiftN[best] * 5u < total * 4u)
                return false;
            du = shiftU[best];
            dv = shiftV[best];
            return true;
        }
    };
    static std::vector<TexCount> texCounts;
    texCounts.clear();
    static std::vector<uint32_t> texSlot; // index into texCounts per vertex packet
    texSlot.assign(B.packets.size(), ~0u);
    {
        uint32_t cur = ~0u;
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (B.packets[j].tex != ~0u)
                cur = B.packets[j].tex;
            texOf[j] = cur;
            if (!B.packets[j].vertices)
                continue;
            auto it = std::find_if(texCounts.begin(), texCounts.end(), [&](const TexCount &c) { return c.tex == cur; });
            if (it == texCounts.end())
            {
                texCounts.push_back({cur, 0u, 0u});
                it = texCounts.end() - 1;
            }
            (match[j] >= 0 ? it->paired : it->unpaired)++;
            texSlot[j] = uint32_t(it - texCounts.begin());
        }
    }
    // Whether a texture's mapping is fixed: the first vertices of a matched packet of the same
    // size keep their (u, v) (within one key: the water scrolls slowly). Sampled only for textures
    // with unmatched packets in this frame, or rejected ones (sampleTex below); walking every
    // packet cost ~1 ms on the bridge (stable-1388).
    auto sampleOne = [&](size_t j) {
        TexCount *it = &texCounts[texSlot[j]];
        const Packet &pa = A.packets[size_t(match[j])];
        if (pa.size != B.packets[j].size)
            return;
        const uint8_t *da = A.bytes.data() + pa.offset, *db = B.bytes.data() + B.packets[j].offset;
        int sampled = 0;
        forEachVertex(db, B.packets[j].size, [&](uint32_t st, uint32_t, uint32_t) {
            if (st == ~0u || sampled >= 4)
                return;
            UvVertex ua, ub;
            if (!uvOf(da + st, ua.s, ua.t, ua.q, ua.ku, ua.kv) || !uvOf(db + st, ub.s, ub.t, ub.q, ub.ku, ub.kv))
                return;
            ++sampled;
            (std::abs(ua.ku - ub.ku) <= 1 && std::abs(ua.kv - ub.kv) <= 1 ? it->uvSame : it->uvMoved)++;
            if (ua.ku == ub.ku && ua.kv == ub.kv)
                ++it->uvExact;
            if (std::abs(ua.ku - ub.ku) > 3 || std::abs(ua.kv - ub.kv) > 3)
                ++it->uvFar;
            it->addShift(ub.ku - ua.ku, ub.kv - ua.kv);
        });
    };
    auto sampleTex = [&](uint32_t slot) {
        if (texCounts[slot].sampled)
            return;
        texCounts[slot].sampled = true;
        for (size_t j = 0; j < B.packets.size(); ++j)
            if (match[j] >= 0 && texSlot[j] == slot)
                sampleOne(j);
    };
    for (uint32_t slot = 0; slot < texCounts.size(); ++slot)
        if (texCounts[slot].unpaired != 0u)
            sampleTex(slot);
    static const bool texRule = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_UV_TEX); return !(v && v[0] == '0'); }();
    // Texture-coordinate pairing for an unmatched packet: its texture is drawn mostly by unmatched
    // packets (skinned characters), or its mapping is fixed (matched vertices keep their (u, v):
    // at most 40% of sampled vertices moved by more than one key: the bridge deck 0x3840 had 4-8
    // of 36-44, its clipped ones, texlog-b3-1414;
    // the bridge near the camera is cut again every frame, showdump-b3-tint-1385). Scrolling water
    // (0x2F60/0x2FA0: 45-65% moved, texlog-b3-1391)
    // fails both (its patches paired with other points of the surface).
    // SUIKODEN_INTERP_TEXLOG=1: per texture, every 120 frames: packets paired/unpaired, sampled (u, v) same/moved.
    static const bool texLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_TEXLOG); return v && v[0] == '1'; }();
    static uint32_t texLogFrame = 0;
    if (texLog && ++texLogFrame % 120u == 0u)
        for (const TexCount &c : texCounts)
            if (c.unpaired > 0u)
                std::fprintf(stderr, "[TEXLOG] tex 0x%x paired %u unpaired %u uv same %u moved %u; shifts %d,%d x%u %d,%d x%u %d,%d x%u\n", c.tex, c.paired, c.unpaired, c.uvSame, c.uvMoved,
                             c.shiftU[0], c.shiftV[0], c.shiftN[0], c.shiftU[1], c.shiftV[1], c.shiftN[1], c.shiftU[2], c.shiftV[2], c.shiftN[2]);
    static const bool stableRule = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_UV_STABLE); return !(v && v[0] == '0'); }();
    auto mostlyUnpaired = [&](uint32_t tex) {
        if (!texRule)
            return true;
        for (const TexCount &c : texCounts)
            if (c.tex == tex)
                return c.unpaired > c.paired || (stableRule && c.uvSame >= 8u && c.uvMoved * 5u <= (c.uvSame + c.uvMoved) * 2u);
        return true;
    };
    // Key tolerance for a texture admitted by its fixed mapping, not as a character's: the bridge's
    // water scrolls by up to one key (1/256 texture) per frame (texlog-b3-1407: shifts 0 or +-1),
    // so exact keys missed half its vertices. SUIKODEN_INTERP_UV_TOL=0 for exact keys.
    static const int uvTol = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_UV_TOL); return v && v[0] ? std::atoi(v) : 1; }();
    // Only for a texture that really scrolls (fewer than 80% of its sampled keys exactly equal: the
    // water, 59%). An exactly fixed mapping (the bridge deck, ~95%) keeps exact keys and the strict
    // rules: with the tolerance, the deck's repeating cobblestone paired wrong vertices and drew
    // slivers and wedges (crop-b3-1430).
    // Admitted by its fixed mapping, not as a character's texture (mostly unpaired packets):
    // pairs checked against strip neighbours, no size limit, unpaired corners follow neighbours.
    auto fixedOf = [&](uint32_t tex) {
        for (const TexCount &c : texCounts)
            if (c.tex == tex)
                return !(c.unpaired > c.paired);
        return false;
    };
    auto tolOf = [&](uint32_t tex) {
        for (const TexCount &c : texCounts)
            if (c.tex == tex)
                return c.unpaired > c.paired || c.uvExact * 5u >= (c.uvSame + c.uvMoved) * 4u ? 0 : uvTol;
        return 0;
    };
    static const bool uvPairing = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_UV); return !(v && v[0] == '0'); }();
    // Rejected packets blended vertex by vertex (partialPlan): opt-in, SUIKODEN_INTERP_PARTIAL=1.
    // The clipped vertices kept at B left thin dark slivers in most near-bridge pictures
    // (showdump-b3-partial-1383); texture-coordinate pairing below replaced it.
    static const bool partialOn = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_PARTIAL); return v && v[0] == '1'; }();
    static std::vector<std::pair<uint32_t, uint32_t>> keepList; // (ST offset, XYZ offset) kept at B
    static std::vector<std::pair<size_t, size_t>> keepRange;   // per packet, into keepList
    keepList.clear();
    keepRange.assign(B.packets.size(), {0u, 0u});
    auto kept = [&](size_t j, uint32_t off) {
        for (size_t i = keepRange[j].first; i < keepRange[j].second; ++i)
            if (keepList[i].second == off)
                return true;
        return false;
    };
    for (size_t j = 0; j < B.packets.size(); ++j)
    {
        const Packet &pb = B.packets[j];
        const uint8_t *db = B.bytes.data() + pb.offset;
        ++s.packets;
        if (match[j] < 0)
        {
            if (uvPairing && pb.vertices && !uvA.empty() && mostlyUnpaired(texOf[j]))
                action[j] = 2;
            continue;
        }
        ++s.matched;
        const Packet &pa = A.packets[size_t(match[j])];
        const uint8_t *da = A.bytes.data() + pa.offset;
        if (!pb.vertices || (pa.size == pb.size && std::memcmp(da, db, pb.size) == 0))
            continue;
        if (pa.size != pb.size)
        {
            action[j] = 3; // moved but not blended: closed onto its neighbours (below)
            continue;
        }
        bool reorderedHere = false;
        if (!blendable(da, db, pb.size, &reorderedHere))
        {
            ++s.rejected;
            reordered[j] = reorderedHere ? 1 : 0;
            const size_t first = keepList.size();
            if (partialOn && partialPlan(da, db, pb.size, keepList))
            {
                action[j] = 4; // blended but for its clipped vertices
                keepRange[j] = {first, keepList.size()};
                ++s.partial;
            }
            else
                action[j] = 3;
            continue;
        }
        action[j] = 1;
        ++s.blended;
    }
    // Reordered draws (blendable(): another picture at another place) come in runs, menu text
    // letter by letter. A letter can pair with the same letter of another line: its picture does
    // not change, but it is no more the same object than its neighbours. So a blended packet next
    // to a reordered one of the same signature (packets without vertices skipped) is taken from
    // B as well, along the run (menu-glitch, DEVLOG "Frame interpolation: menu text between
    // lines").
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool forward = pass == 0;
        size_t lastVertex = ~size_t(0);
        for (size_t k = 0; k < B.packets.size(); ++k)
        {
            const size_t j = forward ? k : B.packets.size() - 1 - k;
            if (!B.packets[j].vertices)
                continue;
            if (action[j] == 1 && lastVertex != ~size_t(0) && reordered[lastVertex] &&
                B.packets[lastVertex].sig == B.packets[j].sig)
            {
                action[j] = 3;
                reordered[j] = 1;
                --s.blended;
                ++s.rejected;
            }
            lastVertex = j;
        }
    }
    // Near the camera the game cuts its geometry again every frame: on the bridge the whole near
    // part was unmatched or rejected (SUIKODEN_INTERP_TINT=1, showdump-b3-tint-1385) and stayed
    // where B has it while everything behind moved, with cracks along the border. Rejected
    // packets (and ones whose size changed) are paired vertex by vertex by texture coordinate
    // like unmatched ones, against their own partners' vertices in A (SUIKODEN_INTERP_UV_REJECTED,
    // 0 off).
    static const bool uvRejected = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_UV_REJECTED); return !(v && v[0] == '0'); }();
    if (uvRejected && uvPairing && g_havePrev)
    {
        for (size_t j = 0; j < B.packets.size(); ++j)
            if ((action[j] == 3 || action[j] == 4) && match[j] >= 0 && texSlot[j] != ~0u)
                sampleTex(texSlot[j]);
        bool added = false;
        for (size_t j = 0; j < B.packets.size(); ++j)
            if ((action[j] == 3 || action[j] == 4) && match[j] >= 0 && mostlyUnpaired(texOf[j]))
            {
                const Packet &pa = A.packets[size_t(match[j])];
                collectUv(A.bytes.data() + pa.offset, pa.size, uvA);
                added = true;
            }
        if (added)
            std::sort(uvA.begin(), uvA.end());
        for (size_t j = 0; j < B.packets.size(); ++j)
            if ((action[j] == 3 || action[j] == 4) && match[j] >= 0 && !uvA.empty() && mostlyUnpaired(texOf[j]))
                action[j] = 2;
    }
    // Scrolling layers (water) from frame B as a whole (SUIKODEN_INTERP_WATER, 0 off). Water scrolls
    // its texture, so its re-cut pieces paired by texture coordinate with other points of the
    // surface, while its matched pieces were blended: pieces of two moments side by side left
    // black lines and triangles across the canals of Sol-Falena (user, eye-norisk-sf-3618). A
    // scrolling texture (fewer than 80% of its sampled vertices keep their exact (u, v)) with any
    // piece guessed (paired by texture coordinate, rejected, or unmatched) is drawn entirely as B
    // has it, and so is every other scrolling texture of the frame (the water is drawn in two
    // layers over the same geometry, and a layer at B over one moved toward A alternated in
    // stripes). The water then moves at the game's own rate while the rest is interpolated.
    static const bool waterRule = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_WATER); return !(v && v[0] == '0'); }();
    static std::vector<uint8_t> fromB; // per texCounts slot: drawn as B has it
    fromB.assign(texCounts.size(), 0);
    if (waterRule && g_havePrev)
    {
        // Scrolling: fewer than 80% of the sampled vertices keep their exact (u, v), and at most 20%
        // moved by more than 3 keys (water scrolls by at most one key per frame, texlog-b3-1407;
        // two between the frames SUIKODEN_INTERP_TEST blends).
        // A piece the game re-cuts changes its texture coordinates by more where it is cut: in
        // Lordlake a stair top passed the first test, was drawn as B has it next to moved ground,
        // and the edge showed as a dark line (user, eye-fixes-3669 save 1).
        auto scrolling = [&](uint32_t slot) {
            const TexCount &c = texCounts[slot];
            const uint32_t total = c.uvSame + c.uvMoved;
            return c.sampled && total >= 8u && c.uvExact * 5u < total * 4u && c.uvFar * 5u <= total;
        };
        // The test is made again every frame, and a water texture passed it in one frame and not in
        // the next (its sample depends on which pieces matched): the number of pieces drawn as B has
        // them swung between 30 and 48 on the bridge, a layer switching between blended and B, and
        // the water flickered (user, user-eye5-water walking up, e5-log). A texture found clearly
        // scrolling (below) at least 3 times, each within 60 frames of the one before (kept by
        // texture base pointer), stays so until 60 frames after the last. Holding any find cost
        // Lordlake 0.0042% -> 0.014% artefacts: scenery there passes the test now and then.
        constexpr uint64_t kWaterHold = 60;
        constexpr uint32_t kWaterHits = 3;
        struct Held
        {
            uint64_t last;
            uint32_t hits;
        };
        static uint64_t waterFrame = 0;
        static std::unordered_map<uint32_t, Held> lastScrolling; // texture base -> last find
        ++waterFrame;
        for (auto it = lastScrolling.begin(); it != lastScrolling.end();)
            it = waterFrame - it->second.last > kWaterHold ? lastScrolling.erase(it) : std::next(it);
        auto held = [&](uint32_t slot) {
            const auto it = lastScrolling.find(texCounts[slot].tex);
            return it != lastScrolling.end() && it->second.hits >= kWaterHits;
        };
        bool any = false;
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            const uint32_t slot = texSlot[j];
            if (slot == ~0u)
                continue;
            if (held(slot))
                any = true;
            if (!(action[j] >= 2 || (action[j] == 0 && match[j] < 0)))
                continue;
            if (scrolling(slot))
                any = true;
        }
        if (any)
        {
            for (uint32_t slot = 0; slot < texCounts.size(); ++slot)
            {
                const bool now = scrolling(slot);
                if (now || held(slot))
                    fromB[slot] = 1;
                // Only a clear scroll counts toward the hold: under half the sampled vertices exact
                // and at most 1 in 10 far (the bridge's water layers 12-35% exact, none far; the
                // scenery that passed in Lordlake 67-79% exact, itest-llhold2, e5-log3).
                const TexCount &cs = texCounts[slot];
                const uint32_t total = cs.uvSame + cs.uvMoved;
                if (now && cs.uvExact * 2u < total && cs.uvFar * 10u <= total)
                {
                    static const bool holdLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
                    Held &h = lastScrolling.try_emplace(texCounts[slot].tex, Held{waterFrame, 0u}).first->second;
                    h.last = waterFrame;
                    ++h.hits;
                    if (holdLog && h.hits == kWaterHits)
                    {
                        const TexCount &c = texCounts[slot];
                        std::fprintf(stderr, "[INTERPWATER] texture %04X held as scrolling (same %u moved %u exact %u far %u)\n", c.tex, c.uvSame, c.uvMoved, c.uvExact, c.uvFar);
                    }
                }
            }
            static std::vector<uint8_t> takeB;
            takeB.assign(B.packets.size(), 0);
            for (size_t j = 0; j < B.packets.size(); ++j)
                if (texSlot[j] != ~0u && fromB[texSlot[j]])
                    takeB[j] = 1;
            // Pieces drawn over the same surface follow it: the canal water is drawn in layers over
            // the same geometry, and a layer whose texture coordinates stay put (0x2BE0: 279 of 300
            // sampled vertices exact) is not scrolling, so it was blended toward A over a layer drawn
            // as B has it: thin stripes across the water (itest-water-o202 frame 598, 2.97%), and a
            // patch out of step (itest-sf-wind frame 708, 6.8%). A piece with at least 3 vertices,
            // 4 in 5 of them on the positions of the pieces drawn as B has it, is drawn so too.
            static std::vector<uint64_t> spots;
            spots.clear();
            auto spotKey = [](int32_t x, int32_t y) { return (uint64_t(uint32_t(x)) << 32) | uint32_t(y); };
            for (size_t j = 0; j < B.packets.size(); ++j)
                if (takeB[j] && B.packets[j].vertices)
                {
                    const uint8_t *d = B.bytes.data() + B.packets[j].offset;
                    forEachVertex(d, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                        int32_t x, y;
                        int64_t z;
                        xyzOf(d + off, reg, x, y, z);
                        spots.push_back(spotKey(x, y));
                    });
                }
            std::sort(spots.begin(), spots.end());
            spots.erase(std::unique(spots.begin(), spots.end()), spots.end());
            for (size_t j = 0; j < B.packets.size() && !spots.empty(); ++j)
            {
                if (takeB[j] || !B.packets[j].vertices)
                    continue;
                const uint8_t *d = B.bytes.data() + B.packets[j].offset;
                uint32_t n = 0, on = 0;
                forEachVertex(d, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t x, y;
                    int64_t z;
                    xyzOf(d + off, reg, x, y, z);
                    ++n;
                    on += std::binary_search(spots.begin(), spots.end(), spotKey(x, y)) ? 1u : 0u;
                });
                if (n >= 3u && on * 5u >= n * 4u)
                {
                    takeB[j] = 1;
                    ++s.layered;
                }
            }
            for (size_t j = 0; j < B.packets.size(); ++j)
                if (takeB[j])
                {
                    if (action[j] == 1)
                        --s.blended;
                    action[j] = 0;
                    ++s.fromB;
                }
        }
    }
    if (texLog && texLogFrame % 120u == 0u)
        for (size_t j = 0; j < B.packets.size(); ++j)
            if (B.packets[j].vertices && (action[j] == 3 || action[j] == 4 || (action[j] == 0 && match[j] < 0)))
            {
                int32_t x0 = 0, y0 = 0;
                int64_t z0 = 0;
                bool first = true;
                const uint8_t *db = B.bytes.data() + B.packets[j].offset;
                forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    if (first)
                        xyzOf(db + off, reg, x0, y0, z0);
                    first = false;
                });
                const TexCount *tc = texSlot[j] != ~0u ? &texCounts[texSlot[j]] : nullptr;
                std::fprintf(stderr, "[TEXLOG] unblended packet %zu action %d tex 0x%x size %u first vertex %d,%d; tex paired %u unpaired %u same %u moved %u sampled %d\n", j, int(action[j]), texOf[j], B.packets[j].size, x0 / 16, y0 / 16,
                             tc ? tc->paired : 0u, tc ? tc->unpaired : 0u, tc ? tc->uvSame : 0u, tc ? tc->uvMoved : 0u, tc ? int(tc->sampled) : -1);
            }
    // Unblended packets (unmatched, or matched but rejected) were drawn where frame B has them
    // while their blended neighbours moved toward A: during a camera pan every shared edge opened
    // a crack (cyan lines across the bridge, light diagonals over the water, showdump-b3-1363).
    // Their vertices that coincide (screen position and depth) with a blended vertex of B take
    // that vertex's displacement; their other vertices stay. Moving those too by the packet's
    // mean displacement tore the near bridge into spikes: those packets are the ones the game
    // clipped at the near plane, rejected for that reason (showdump-b3-snap-1368).
    // Opt-in (SUIKODEN_INTERP_SNAP=1): it removed most hairline cracks but stretched some
    // near-plane pieces into wedges, with no measured net gain (showdump-b3-exact-1369 against
    // -off-1370; the PSNR test runs were not repeatable enough to decide).
    static const bool snapOn = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_SNAP); return v && v[0] == '1'; }();
    for (size_t j = 0; snapOn && j < B.packets.size(); ++j)
        if (action[j] == 0 && match[j] < 0 && B.packets[j].vertices)
            action[j] = 3;
    static std::vector<size_t> packetAt;
    packetAt.assign(B.packets.size(), 0u);
    // Once per frame: the vertex keys (B position and depth) of the unblended packets, and for
    // each the first blended vertex of B with that key (packet, byte offset, register).
    struct SnapSource
    {
        uint32_t packet = ~0u, off = 0u, reg = 0u;
    };
    static std::vector<uint64_t> snapKeys;
    static std::vector<SnapSource> snapSrc;
    snapKeys.clear();
    if (snapOn)
    {
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (action[j] != 3 && action[j] != 4)
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                if (action[j] == 4 && !kept(j, off))
                    return;
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                snapKeys.push_back(snapKey(x, y, z));
            });
        }
        std::sort(snapKeys.begin(), snapKeys.end());
        snapKeys.erase(std::unique(snapKeys.begin(), snapKeys.end()), snapKeys.end());
        snapSrc.assign(snapKeys.size(), SnapSource{});
        for (size_t j = 0; j < B.packets.size() && !snapKeys.empty(); ++j)
        {
            if (action[j] != 1 && action[j] != 4)
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                if (action[j] == 4 && kept(j, off))
                    return;
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                const auto it = std::lower_bound(snapKeys.begin(), snapKeys.end(), snapKey(x, y, z));
                if (it != snapKeys.end() && *it == snapKey(x, y, z))
                {
                    SnapSource &src = snapSrc[size_t(it - snapKeys.begin())];
                    if (src.packet == ~0u)
                        src = SnapSource{uint32_t(j), off, reg};
                }
            });
        }
    }
    // Risk of this frame's in-between picture: the share of the screen covered by the bounding
    // boxes of packets that are guessed (unmatched, rejected, paired by texture coordinate) rather
    // than blended with their partner (overlaps count twice).
    {
        constexpr double kScreen = 640.0 * 448.0;
        double area = 0.0, sceneryArea = 0.0, movingArea = 0.0;
        static uint32_t motionFrame = 0; // SUIKODEN_INTERP_MOTION_LOG: frames counted
        ++motionFrame;
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (!B.packets[j].vertices || (action[j] == 0 && match[j] >= 0))
                continue;
            // Motion: packets blended or paired between the frames (action 1 or 2) that moved.
            // A blended packet counts only if a vertex moved more than one pixel (most of a still
            // dialogue's packets change by a fraction of a pixel: 300% of the screen, motion-dialogue-1479).
            bool moved = action[j] == 2;
            if (action[j] == 1)
            {
                const uint8_t *da = A.bytes.data() + A.packets[size_t(match[j])].offset;
                const uint8_t *db = B.bytes.data() + B.packets[j].offset;
                forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t ax, ay, bx, by;
                    int64_t az, bz;
                    xyzOf(da + off, reg, ax, ay, az);
                    xyzOf(db + off, reg, bx, by, bz);
                    if (std::abs(ax - bx) > 16 || std::abs(ay - by) > 16)
                        moved = true;
                });
            }
            static const bool motionLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_MOTION_LOG); return v && v[0] == '1'; }();
            if (motionLog && moved && motionFrame % 120u == 60u && action[j] == 1)
            {
                const uint8_t *da = A.bytes.data() + A.packets[size_t(match[j])].offset;
                const uint8_t *db = B.bytes.data() + B.packets[j].offset;
                int maxd = 0, nv = 0;
                int32_t fx = 0, fy = 0;
                forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t ax, ay, bx, by;
                    int64_t az, bz;
                    xyzOf(da + off, reg, ax, ay, az);
                    xyzOf(db + off, reg, bx, by, bz);
                    maxd = std::max(maxd, std::max(std::abs(ax - bx), std::abs(ay - by)));
                    if (nv++ == 0) { fx = bx; fy = by; }
                });
                std::fprintf(stderr, "[MOTIONLOG] packet %zu tex 0x%x vertices %d first %d,%d max move %.1f px\n", j, texOf[j], nv, fx / 16 - 1728, fy / 16 - 1824, maxd / 16.0);
            }
            if (moved)
            {
                int32_t mx0 = INT32_MAX, my0 = INT32_MAX, mx1 = INT32_MIN, my1 = INT32_MIN;
                const uint8_t *dm = B.bytes.data() + B.packets[j].offset;
                forEachVertex(dm, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t x, y;
                    int64_t z;
                    xyzOf(dm + off, reg, x, y, z);
                    mx0 = std::min(mx0, x);
                    my0 = std::min(my0, y);
                    mx1 = std::max(mx1, x);
                    my1 = std::max(my1, y);
                });
                if (mx0 <= mx1)
                    movingArea += (std::clamp((mx1 - (2048 - 320) * 16) / 16.0, 0.0, 640.0) - std::clamp((mx0 - (2048 - 320) * 16) / 16.0, 0.0, 640.0)) *
                                  (std::clamp((my1 - (2048 - 224) * 16) / 16.0, 0.0, 448.0) - std::clamp((my0 - (2048 - 224) * 16) / 16.0, 0.0, 448.0));
            }
            if (!(action[j] >= 2 || (action[j] == 0 && match[j] < 0)))
                continue;
            if (texSlot[j] != ~0u && fromB[texSlot[j]])
                continue; // a scrolling layer drawn as B has it (above): nothing guessed
            // Scenery re-cut near the camera (rejected, unmatched, or paired by texture coordinate
            // for a fixed mapping), as opposed to a character paired that way.
            const bool scenery = !(action[j] == 2 && !fixedOf(texOf[j]));
            int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            });
            if (x0 > x1)
                continue;
            const double cx0 = std::clamp((x0 - (2048 - 320) * 16) / 16.0, 0.0, 640.0), cx1 = std::clamp((x1 - (2048 - 320) * 16) / 16.0, 0.0, 640.0);
            const double cy0 = std::clamp((y0 - (2048 - 224) * 16) / 16.0, 0.0, 448.0), cy1 = std::clamp((y1 - (2048 - 224) * 16) / 16.0, 0.0, 448.0);
            area += (cx1 - cx0) * (cy1 - cy0);
            if (scenery)
                sceneryArea += (cx1 - cx0) * (cy1 - cy0);
            // SUIKODEN_INTERP_LOG=1: the packets that make a frame risky (scenery over a tenth of the screen).
            static const bool riskLog = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
            if (riskLog && scenery && (cx1 - cx0) * (cy1 - cy0) > 0.1 * kScreen)
            {
                int nv = 0;
                forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t, uint32_t) { ++nv; });
                const Packet *pa = match[j] >= 0 ? &A.packets[size_t(match[j])] : nullptr;
                std::fprintf(stderr, "[INTERPRISK] packet %zu/%zu action %d match %d tex 0x%x size %u (A %u) vertices %d box %.0f,%.0f-%.0f,%.0f (%.0f%%)\n",
                             j, B.packets.size(), int(action[j]), int(match[j]), texOf[j], B.packets[j].size, pa ? pa->size : 0u, nv,
                             cx0, cy0, cx1, cy1, 100.0 * (cx1 - cx0) * (cy1 - cy0) / kScreen);
            }
        }
        s.riskArea = 100.0 * area / kScreen;
        s.riskScenery = 100.0 * sceneryArea / kScreen;
        // Confidence fallback: when re-cut scenery covers more than SUIKODEN_INTERP_RISK_MAX percent
        // of the screen (default 50), every packet is copied as frame B has it and the frame gets
        // no in-between picture. The bridge panorama (55-400%, iseries-bridge-1444) kept dark
        // cracks between deck pieces in ~7% of its in-between pictures however the guessing was
        // tuned; the forest walk stays below 30% and the Lordlake street at 0% except at a few
        // spikes (iseries-forest-1445, iseries-street-1446).
        // No longer the default (DEVLOG "Frame interpolation in towns"): in towns the camera re-cuts
        // the near ground every frame, so re-cut scenery covered 479% (Lordlake walk, median) to
        // 897% (Sol-Falena canal) and the fallback left ~97% of town frames without an in-between
        // picture, while those guesses were sound by eye and by test (Lordlake 52.7 dB against
        // 37.6 for a repeated frame). Its cracks came from the water, now drawn as B has it
        // (SUIKODEN_INTERP_WATER above). Setting SUIKODEN_INTERP_RISK_MAX brings the area rule back.
        static const double riskMax = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_RISK_MAX); return v && v[0] ? std::atof(v) : 1e30; }();
        // Default instead, a cut or a load, not motion:
        // - fewer than SUIKODEN_INTERP_MIN_MATCHED percent (default 60) of the packets found a
        //   partner (walking: 88% at the least, 95% or more in 99% of frames, Lordlake and
        //   Sol-Falena walks); or
        // - a camera cut in the same place: the same objects, so their packets match, but their
        //   vertices jump and blendable() rejects them. At least 20 packets rejected and over 30%
        //   of the matched ones (walking: 5% at the most; a cutscene 0%; the smoke battle's
        //   transition 44%). Not a share of the packets that changed: in the palace hall, nearly
        //   still frames with ~34 jumping effect packets were 100% of those and the gate held
        //   interpolation off for seconds ("flickering", user, eye-lordlake-3645 / replay-hall).
        static const double minMatched = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_MIN_MATCHED); return v && v[0] ? std::atof(v) : 60.0; }();
        const bool cut = g_havePrev && s.packets > 0u &&
                         (100.0 * double(s.matched) / double(s.packets) < minMatched ||
                          (s.rejected >= 20u && s.rejected * 10u > s.matched * 3u));
        // Hysteresis: the frames after a risky one are skipped too (SUIKODEN_INTERP_RISK_HOLD,
        // default 30): in the bridge panorama a few frames dipped under the limit and got isolated
        // in-between pictures, with their cracks (play-1452: 0-7 per 2 s among ~110 skipped).
        static const int riskHold = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_RISK_HOLD); return v && v[0] ? std::atoi(v) : 30; }();
        static int riskLeft = 0;
        s.movingArea = 100.0 * movingArea / kScreen;
        // Static 2D (DEVLOG "in-between pictures half a line low"): cells covered by flat packets at
        // Z 65535 (the overlay: dialogue box, portrait, text, button). The window draws the real frame over those cells after an in-between
        // picture, which is drawn at half the real frames' resolution: the HD box border and
        // button alternated between sharp and soft ("jittering", boxjit-1475).
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            // Any flat packet at Z 65535 (2D) smaller than a quarter of the screen: the box, its text
            // and portrait are sent again each frame and are not byte-identical (boxjit2-1488);
            // larger 2D (backdrops that move with the camera) is left to the in-between picture.
            if (!B.packets[j].vertices)
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
            int64_t z0 = -1;
            bool flat = true;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                if (z0 < 0)
                    z0 = z;
                else if (z != z0)
                    flat = false;
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            });
            if (!flat || z0 < 0xFFFF || x0 > x1 || double(x1 - x0) * double(y1 - y0) / 256.0 > 0.25 * 640.0 * 448.0)
                continue;
            const int cx0 = std::clamp(((x0 >> 4) - (2048 - 320)) / 16, 0, 39), cx1 = std::clamp(((x1 >> 4) - (2048 - 320)) / 16, 0, 39);
            const int cy0 = std::clamp(((y0 >> 4) - (2048 - 224)) / 16, 0, 27), cy1 = std::clamp(((y1 >> 4) - (2048 - 224)) / 16, 0, 27);
            for (int cy = cy0; cy <= cy1; ++cy)
                for (int cx = cx0; cx <= cx1; ++cx)
                {
                    const int bit = cy * 40 + cx;
                    s.staticCells[bit / 64] |= 1ull << (bit % 64);
                }
        }
        if (s.riskScenery > riskMax || cut)
            riskLeft = riskHold;
        else if (riskLeft > 0)
            --riskLeft;
        // Little motion (SUIKODEN_INTERP_MIN_MOTION percent of the screen covered by packets that
        // changed, default 3): an in-between picture adds nothing there, and drawn at half the real
        // frames' resolution it made static, detailed 2D (the dialogue box and its button with HD
        // detail) alternate between sharp and soft: "jittering" (boxjit-1475: real frames identical
        // from one to the next). The frame is shown as is.
        static const double minMotion = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_MIN_MOTION); return v && v[0] ? std::atof(v) : 3.0; }();
        const bool still = s.movingArea < minMotion;
        if (s.riskScenery > riskMax || cut || riskLeft > 0 || still)
        {
            action.assign(B.packets.size(), 0);
            s.riskSkipped = true;
            s.still = still && !(s.riskScenery > riskMax || cut || riskLeft > 0);
        }
    }
    // Pairs (earlier, later) of texture-coordinate-paired packets with the same vertex positions in
    // B (see the layer step in the loop). SUIKODEN_INTERP_LAYERS=0 off.
    static const bool layerOn = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LAYERS); return !(v && v[0] == '0'); }();
    static std::vector<std::pair<size_t, size_t>> layerPairs;
    layerPairs.clear();
    if (layerOn)
    {
        std::vector<std::pair<uint64_t, size_t>> hashes;
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (action[j] != 2)
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            uint64_t h = 1469598103934665603ull;
            uint32_t count = 0;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                h = mix(mix(mix(h, uint64_t(x)), uint64_t(y)), uint64_t(z));
                ++count;
            });
            if (count < 3u)
                continue;
            h = mix(h, count);
            auto it = std::find_if(hashes.begin(), hashes.end(), [&](const auto &e) { return e.first == h; });
            if (it != hashes.end())
                layerPairs.emplace_back(it->second, j);
            else
                hashes.emplace_back(h, j);
        }
    }
    // Vote per shared vertex (SUIKODEN_INTERP_VOTE, 0 off; as rule-of-rose-recomp's hwi_rematch
    // vote, survey 2 item 3). Pieces paired by texture coordinate choose their partners each on its
    // own, and a texture that repeats (the palace hall's carpet, tiled ground) offers several: two
    // pieces that share a corner in B put it in two places, and the gap between them showed as a
    // jagged black crack (itest-hall-fix 128; the user's "white and black lines" in Lordlake).
    // Every vertex of a piece paired that way that is one point in B (same position and depth) is
    // put at one point: a blended piece's vertex there if any (it is paired with certainty), else
    // the position most of the pieces chose (on a tie, the one that moved least).
    // Follow: pieces drawn as B has them (unmatched and not paired by texture coordinate, or
    // rejected) move with their neighbours. In Lordlake a stair top without a partner stayed where
    // B has it while the ground beside it moved, and the edge showed as a dark line (user,
    // eye-fixes-3669 save 1). With at least two of its vertices within 2 px (in B) of a vertex of a
    // blended or paired piece, the whole piece moves by their mean displacement: moved whole, it
    // keeps its shape (the vertex-by-vertex snap, SUIKODEN_INTERP_SNAP, stretched near pieces into
    // wedges). Scrolling layers drawn from B stay.
    // Planned once per frame from B alone (only the vertices that take part), applied per picture:
    // collecting and sorting every vertex for every picture took 3-5 ms in the palace hall, and the
    // thread fell behind there (eye-hall-video: pairing 4.3 -> 7-9 ms, in-between pictures for a
    // few frames in 120).
    static const bool voteOn = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_VOTE); return !(v && v[0] == '0'); }();
    struct VoteRef
    {
        uint32_t packet, off, reg;
        uint8_t blended;
    };
    struct FollowSource
    {
        uint32_t packet, off, reg;
        int32_t bx, by;
        int64_t bz;
    };
    struct FollowPlan
    {
        uint32_t packet;
        size_t first, last; // into followSources
    };
    static std::vector<VoteRef> voteRefs;
    static std::vector<std::pair<size_t, size_t>> voteGroups;
    static std::vector<FollowSource> followSources;
    static std::vector<FollowPlan> followPlans;
    voteRefs.clear();
    voteGroups.clear();
    followSources.clear();
    followPlans.clear();
    if (voteOn && n > 0)
    {
        struct KeyRef
        {
            uint64_t key;
            VoteRef ref;
        };
        static std::vector<KeyRef> guessed;
        guessed.clear();
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (action[j] != 2)
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                guessed.push_back({snapKey(x, y, z), {uint32_t(j), off, reg, 0}});
            });
        }
        std::sort(guessed.begin(), guessed.end(), [](const KeyRef &l, const KeyRef &r) { return l.key < r.key; });
        // Follower pieces' vertices, indexed by the 2 px cells around them.
        auto cellOf = [](int32_t cx, int32_t cy) { return (uint64_t(uint32_t(cx)) << 32) | uint32_t(cy); };
        struct FollowVertex
        {
            uint32_t packet;
            int32_t x, y;
            int64_t best = int64_t(32) * 32 + 1; // within 2 px
            FollowSource src{};
        };
        static std::vector<FollowVertex> fverts;
        static std::vector<std::pair<uint64_t, uint32_t>> fcells;
        fverts.clear();
        fcells.clear();
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (!B.packets[j].vertices || !((action[j] == 0 && match[j] < 0) || action[j] == 3))
                continue;
            if (texSlot[j] != ~0u && fromB[texSlot[j]])
                continue;
            const uint8_t *db = B.bytes.data() + B.packets[j].offset;
            forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                int32_t x, y;
                int64_t z;
                xyzOf(db + off, reg, x, y, z);
                const uint32_t idx = uint32_t(fverts.size());
                fverts.push_back({uint32_t(j), x, y});
                for (int cy = (y >> 5) - 1; cy <= (y >> 5) + 1; ++cy)
                    for (int cx = (x >> 5) - 1; cx <= (x >> 5) + 1; ++cx)
                        fcells.emplace_back(cellOf(cx, cy), idx);
            });
        }
        std::sort(fcells.begin(), fcells.end());
        // One pass over the blended and paired vertices: blended ones sharing a key with a paired
        // vertex join its vote; any of them may be a follower vertex's source.
        static std::vector<KeyRef> blendedShared;
        blendedShared.clear();
        if (!guessed.empty() || !fcells.empty())
            for (size_t j = 0; j < B.packets.size(); ++j)
            {
                if (action[j] != 1 && action[j] != 2)
                    continue;
                const uint8_t *db = B.bytes.data() + B.packets[j].offset;
                forEachVertex(db, B.packets[j].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t x, y;
                    int64_t z;
                    xyzOf(db + off, reg, x, y, z);
                    if (action[j] == 1 && !guessed.empty())
                    {
                        const uint64_t key = snapKey(x, y, z);
                        const auto it = std::lower_bound(guessed.begin(), guessed.end(), key,
                                                         [](const KeyRef &e, uint64_t v) { return e.key < v; });
                        if (it != guessed.end() && it->key == key)
                            blendedShared.push_back({key, {uint32_t(j), off, reg, 1}});
                    }
                    if (!fcells.empty())
                    {
                        const uint64_t c = cellOf(x >> 5, y >> 5);
                        auto it = std::lower_bound(fcells.begin(), fcells.end(), std::make_pair(c, 0u));
                        for (; it != fcells.end() && it->first == c; ++it)
                        {
                            FollowVertex &fv = fverts[it->second];
                            if (fv.packet == j)
                                continue;
                            const int64_t d = int64_t(fv.x - x) * (fv.x - x) + int64_t(fv.y - y) * (fv.y - y);
                            if (d < fv.best)
                            {
                                fv.best = d;
                                fv.src = {uint32_t(j), off, reg, x, y, z};
                            }
                        }
                    }
                });
            }
        // Vote groups: the guessed vertices and the blended ones of each key, blended first.
        std::sort(blendedShared.begin(), blendedShared.end(), [](const KeyRef &l, const KeyRef &r) { return l.key < r.key; });
        size_t bi = 0;
        for (size_t g0 = 0; g0 < guessed.size();)
        {
            size_t g1 = g0 + 1;
            while (g1 < guessed.size() && guessed[g1].key == guessed[g0].key)
                ++g1;
            while (bi < blendedShared.size() && blendedShared[bi].key < guessed[g0].key)
                ++bi;
            const size_t first = voteRefs.size();
            for (; bi < blendedShared.size() && blendedShared[bi].key == guessed[g0].key; ++bi)
                voteRefs.push_back(blendedShared[bi].ref);
            for (size_t i = g0; i < g1; ++i)
                voteRefs.push_back(guessed[i].ref);
            if (voteRefs.size() - first >= 2u)
                voteGroups.emplace_back(first, voteRefs.size());
            else
                voteRefs.resize(first);
            g0 = g1;
        }
        // Follow plans: pieces with at least two vertices that found a source.
        for (size_t i = 0; i < fverts.size();)
        {
            size_t e = i + 1;
            while (e < fverts.size() && fverts[e].packet == fverts[i].packet)
                ++e;
            const size_t first = followSources.size();
            for (size_t v = i; v < e; ++v)
                if (fverts[v].best <= int64_t(32) * 32)
                    followSources.push_back(fverts[v].src);
            if (followSources.size() - first >= 2u)
                followPlans.push_back({fverts[i].packet, first, followSources.size()});
            else
                followSources.resize(first);
            i = e;
        }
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
            else if (action[j] == 4)
            {
                const Packet &pa = A.packets[size_t(match[j])];
                uint8_t *dout = out.data() + at + 4u;
                blend(A.bytes.data() + pa.offset, db, dout, pb.size, t);
                for (size_t i = keepRange[j].first; i < keepRange[j].second; ++i)
                {
                    std::memcpy(dout + keepList[i].second, db + keepList[i].second, 16);
                    if (keepList[i].first != ~0u)
                        std::memcpy(dout + keepList[i].first, db + keepList[i].first, 16);
                }
            }
            else if (action[j] == 2)
                uvBlend(out.data() + at + 4u, pb.size, t, uvA, k == 0 ? s : uvStats, tolOf(texOf[j]), fixedOf(texOf[j]));
            packetAt[j] = at + 4u;
        }
        // Layers: the bridge's water is drawn twice over the same geometry with two textures
        // (0x2F60, 0x2FA0). Paired by texture coordinate, each layer got slightly different
        // positions and the depth test let them alternate in stripes (itest-big200-1417). A
        // packet paired that way whose vertex positions repeat an earlier such packet's exactly
        // takes that packet's results.
        if (layerOn)
        {
            for (const auto &lp : layerPairs)
            {
                const uint8_t *src = out.data() + packetAt[lp.first];
                uint8_t *dst = out.data() + packetAt[lp.second];
                std::vector<uint32_t> so, sr;
                forEachVertex(src, B.packets[lp.first].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    so.push_back(off);
                    sr.push_back(reg);
                });
                size_t vi = 0;
                forEachVertex(dst, B.packets[lp.second].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    if (vi < so.size())
                    {
                        int32_t x, y;
                        int64_t z;
                        xyzOf(src + so[vi], sr[vi], x, y, z);
                        setXyz(dst + off, reg, x, y, z);
                    }
                    ++vi;
                });
            }
        }
        // Vote and follow (planned once per frame above): first the shared points, then the
        // pieces that follow.
        if (voteOn)
        {
            auto posOf = [&](const VoteRef &v, int32_t &x, int32_t &y, int64_t &z) {
                xyzOf(out.data() + packetAt[v.packet] + v.off, v.reg, x, y, z);
            };
            for (const auto &g : voteGroups)
            {
                int32_t tx, ty;
                int64_t tz;
                if (voteRefs[g.first].blended)
                    posOf(voteRefs[g.first], tx, ty, tz);
                else
                {
                    // The most common position; on a tie the one nearest B's.
                    const VoteRef &r0 = voteRefs[g.first];
                    int32_t bx, by;
                    int64_t bz;
                    xyzOf(B.bytes.data() + B.packets[r0.packet].offset + r0.off, r0.reg, bx, by, bz);
                    size_t best = g.first;
                    int bestCount = 0;
                    double bestMove = 1e300;
                    for (size_t i = g.first; i < g.second; ++i)
                    {
                        int32_t xi, yi;
                        int64_t zi;
                        posOf(voteRefs[i], xi, yi, zi);
                        int count = 0;
                        for (size_t k2 = g.first; k2 < g.second; ++k2)
                        {
                            int32_t xk, yk;
                            int64_t zk;
                            posOf(voteRefs[k2], xk, yk, zk);
                            if (std::abs(xk - xi) <= 8 && std::abs(yk - yi) <= 8)
                                ++count;
                        }
                        const double move = std::hypot(double(xi - bx), double(yi - by));
                        if (count > bestCount || (count == bestCount && move < bestMove))
                        {
                            best = i;
                            bestCount = count;
                            bestMove = move;
                        }
                    }
                    posOf(voteRefs[best], tx, ty, tz);
                }
                for (size_t i = g.first; i < g.second; ++i)
                    if (!voteRefs[i].blended)
                    {
                        int32_t xi, yi;
                        int64_t zi;
                        posOf(voteRefs[i], xi, yi, zi);
                        if (xi != tx || yi != ty || zi != tz)
                        {
                            setXyz(out.data() + packetAt[voteRefs[i].packet] + voteRefs[i].off, voteRefs[i].reg, tx, ty, tz);
                            if (k == 0)
                                ++s.voted;
                        }
                    }
            }
            for (const FollowPlan &fp : followPlans)
            {
                double sx = 0.0, sy = 0.0, sz = 0.0;
                for (size_t i = fp.first; i < fp.last; ++i)
                {
                    const FollowSource &src = followSources[i];
                    int32_t x, y;
                    int64_t z;
                    xyzOf(out.data() + packetAt[src.packet] + src.off, src.reg, x, y, z);
                    sx += x - src.bx;
                    sy += y - src.by;
                    sz += double(z - src.bz);
                }
                const double cnt = double(fp.last - fp.first);
                const int32_t mx = int32_t(std::lround(sx / cnt)), my = int32_t(std::lround(sy / cnt));
                const int64_t mz = std::llround(sz / cnt);
                if (mx == 0 && my == 0 && mz == 0)
                    continue;
                uint8_t *dout = out.data() + packetAt[fp.packet];
                const uint8_t *db = B.bytes.data() + B.packets[fp.packet].offset;
                forEachVertex(db, B.packets[fp.packet].size, [&](uint32_t, uint32_t off, uint32_t reg) {
                    int32_t x, y;
                    int64_t z;
                    xyzOf(db + off, reg, x, y, z);
                    setXyz(dout + off, reg, x + mx, y + my, z + mz);
                });
                if (k == 0)
                    ++s.followed;
            }
        }
        // SUIKODEN_INTERP_TINT=1 (diagnosis), in in-between pictures: rejected or partly blended packets
        // red, unmatched ones left as they are blue, packets paired by texture coordinate green.
        static const bool tint = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_TINT); return v && v[0] == '1'; }();
        static const uint32_t tintTex = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_TINT_TEX); return v && v[0] ? uint32_t(std::strtoul(v, nullptr, 0)) : ~0u; }();
        for (size_t j = 0; (tint || tintTex != ~0u) && j < B.packets.size(); ++j)
        {
            const bool unmatched = match[j] < 0;
            if (tintTex != ~0u)
            {
                if (!B.packets[j].vertices || texOf[j] != tintTex)
                    continue;
            }
            else if (!B.packets[j].vertices || (action[j] != 2 && action[j] != 3 && action[j] != 4 && !unmatched))
                continue;
            uint8_t *dout = out.data() + packetAt[j];
            const bool red = action[j] == 3 || action[j] == 4;
            const bool green = action[j] == 2;
            forEachTag(dout, B.packets[j].size, [&](uint64_t, uint64_t hi, uint32_t nreg, uint32_t flg, uint32_t nloop, const uint8_t *data, uint32_t) {
                if (flg != 0u)
                    return;
                for (uint32_t i = 0; i < nloop * nreg; ++i)
                    if (((hi >> (4u * (i % nreg))) & 0xFu) == 0x1u)
                    {
                        uint8_t *q = const_cast<uint8_t *>(data) + i * 16u;
                        q[0] = red ? 255 : 0; q[4] = green ? 255 : 0; q[8] = red || green ? 0 : 255;
                    }
            });
        }
        if (snapKeys.empty())
            continue;
        // This picture's displacement of the blended vertex that has a key, if any.
        auto moveOf = [&](int32_t x, int32_t y, int64_t z, SnapMove &mv) {
            const uint64_t key = snapKey(x, y, z);
            const auto it = std::lower_bound(snapKeys.begin(), snapKeys.end(), key);
            if (it == snapKeys.end() || *it != key)
                return false;
            const SnapSource &src = snapSrc[size_t(it - snapKeys.begin())];
            if (src.packet == ~0u)
                return false;
            int32_t ox, oy;
            int64_t oz;
            xyzOf(out.data() + packetAt[src.packet] + src.off, src.reg, ox, oy, oz);
            mv = SnapMove{ox - x, oy - y, oz - z};
            return true;
        };
        for (size_t j = 0; j < B.packets.size(); ++j)
        {
            if (action[j] != 3 && action[j] != 4)
                continue;
            uint8_t *dout = out.data() + packetAt[j];
            const uint32_t size = B.packets[j].size;
            int found = 0;
            forEachVertex(dout, size, [&](uint32_t, uint32_t off, uint32_t reg) {
                if (action[j] == 4 && !kept(j, off))
                    return;
                int32_t x, y;
                int64_t z;
                xyzOf(dout + off, reg, x, y, z);
                SnapMove mv;
                if (moveOf(x, y, z, mv))
                    ++found;
            });
            // A single coincident vertex may be chance (a 2D piece over 3D); a shared edge has two.
            // A partly blended packet is 3D already: one is enough.
            if (found < (action[j] == 4 ? 1 : 2))
                continue;
            forEachVertex(dout, size, [&](uint32_t, uint32_t off, uint32_t reg) {
                if (action[j] == 4 && !kept(j, off))
                    return;
                int32_t x, y;
                int64_t z;
                xyzOf(dout + off, reg, x, y, z);
                SnapMove mv;
                if (moveOf(x, y, z, mv))
                    setXyz(dout + off, reg, x + mv.dx, y + mv.dy, z + mv.dz);
            });
            if (k == 0)
                ++s.snapped;
        }
    }
    // SUIKODEN_INTERP_LOG=1: one line per frame (segment boundaries against the frame before).
    static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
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
        std::fprintf(stderr, "[INTERPLOG] A %zu B %zu matched %u blended %u rejected %u from B %u (layered %u) repaired %u unpaired %u voted %u followed %u; risk %.1f%% scenery %.1f%% moving %.1f%%%s%s; A's first packet at B[%ld]; B's last matched A[%d]\n",
                     A.packets.size(), B.packets.size(), s.matched, s.blended, s.rejected, s.fromB, s.layered, s.repaired, s.unpaired, s.voted, s.followed, s.riskArea, s.riskScenery, s.movingArea,
                     s.riskSkipped ? " skipped" : "", s.still ? " still" : "", at, match.empty() ? -1 : match.back());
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
