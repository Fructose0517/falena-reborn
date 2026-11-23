// Widescreen 2D (README "Display aspect and widescreen", SUIKODEN_WIDESCREEN=1).
//
// With the widescreen camera the 3D keeps its proportions on a 16:9 display, but the
// game's 2D (dialogue boxes, portraits, text, place banners, menus) is still laid out
// for 640 pixels of a 4:3 screen and comes out 4/3 too wide. Every draw in this game,
// 2D included, reaches the GS through VU1 (PATH1, XGKICK); the 2D layer is drawn at
// the top depth, Z = 0xFFFF, which no 3D vertex uses (they sit around 0x700-0x900).
// This pass narrows, around the screen centre, the X of every PACKED GIF tag whose
// vertices are all at that depth: x' = 2048 + (x - 2048) * 3/4 (GS coordinates, the
// game's XYOFFSET puts the screen centre at 2048). The 2D is then a centred 4:3 layer,
// as in widescreen PC ports. Tags that span the whole width (fades, full-screen
// pictures) and anything at least 400 pixels tall (movies, background tiles) keep their width.
//
// Side fades (user request, 2026-11-23; textured version on the user's suggestion): an element that reached the left or right edge of
// the 4:3 screen (dialogue boxes, portraits, place banners) ends at the edge of the centred
// 4:3 layer once narrowed. A textured piece is continued to the screen edge with its own
// edge texture column (so a dialogue box's gold borders and background run on) for
// SUIKODEN_WIDESCREEN_FADE_LEN frame pixels (default 24), its alpha falling to 0. (A flat band for untextured pieces was tried and dropped;
// the description of that band follows.) A band over the same height is drawn after it,
// from that edge to the screen's edge: untextured, Gouraud, alpha blended, dark brown whose
// alpha falls from SUIKODEN_WIDESCREEN_FADE (default 0x40) to 0; SUIKODEN_WIDESCREEN_FADE=0
// turns all side fades off (the textured continuation uses the piece's own alpha). The bands go out as an extra PATH1 packet right after the original.
// Only elements at most 140 pixels tall get one (box and frame pieces, banners; not the
// portrait art, which also touches the left edge), and rows already faded in the same
// frame are skipped, so stacked box pieces do not darken their band twice
// (ws-fade-807: the first version did both). SUIKODEN_WIDESCREEN_HUD=0 turns the pass off.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>
#include <chrono>
#include <utility>
#include <cstdint>

extern int g_suikodenWidescreen; // runtime/suikoden5_overrides.cpp

namespace
{
    constexpr int32_t kCentre = 2048 * 16;    // GS X of the screen centre, 1/16 pixel units
    constexpr int32_t kHalfWidth = 320 * 16;  // half of the 640-pixel frame
    constexpr uint64_t kTopDepth = 0xFFFFu;

    // Narrowed positions are snapped to whole pixels: a glyph's edges then land on pixel
    // boundaries, so a 12-texel glyph is always 9 pixels wide with the same texel columns
    // dropped, and every copy of a letter looks alike (unsnapped, each copy started at a
    // different fraction of a pixel and lost different columns: uneven text, user report).
    int32_t snapPixel(int32_t x)
    {
        static const bool snap = [] { const char *v = std::getenv("SUIKODEN_WIDESCREEN_SNAP"); return !(v && v[0] == '0'); }();
        return snap ? ((x + 8) >> 4) << 4 : x;
    }

    // Length of the side fades in frame pixels (SUIKODEN_WIDESCREEN_FADE_LEN, default 24):
    // short, like the portrait art's own fade, rather than to the screen edge (user request).
    int32_t fadeLength()
    {
        static const int32_t length = [] {
            const char *v = std::getenv("SUIKODEN_WIDESCREEN_FADE_LEN");
            return v && v[0] ? static_cast<int32_t>(std::strtol(v, nullptr, 0)) : 24;
        }();
        return length * 16;
    }

    uint32_t fadeAlpha()
    {
        static const uint32_t alpha = [] {
            const char *v = std::getenv("SUIKODEN_WIDESCREEN_FADE");
            return v && v[0] ? static_cast<uint32_t>(std::strtoul(v, nullptr, 0)) & 0xFFu : 0x40u;
        }();
        return alpha;
    }

    // A triangle strip from xInner (alpha a) to xOuter (alpha 0) over [y0, y1], at the top
    // depth, in context ctxt; GS coordinates in 1/16 pixels.
    void appendFade(std::vector<uint8_t> &out, int32_t xInner, int32_t xOuter, int32_t y0, int32_t y1,
                    uint32_t ctxt, uint32_t alpha)
    {
        const uint64_t prim = 4u | (1u << 3) | (1u << 6) | (ctxt << 9); // TRISTRIP, IIP, ABE
        const uint64_t tag[2] = {4u | (1ull << 15) | (1ull << 46) | (prim << 47) | (2ull << 60), 0x51u};
        const size_t start = out.size();
        out.resize(start + 16u + 4u * 32u);
        uint8_t *p = out.data() + start;
        std::memcpy(p, tag, 16);
        p += 16;
        const int32_t xs[4] = {xInner, xOuter, xInner, xOuter};
        const int32_t ys[4] = {y0, y0, y1, y1};
        const uint32_t as[4] = {alpha, 0u, alpha, 0u};
        for (int v = 0; v < 4; ++v)
        {
            const uint32_t rgba[4] = {0x28u, 0x1Cu, 0x0Cu, as[v]};
            std::memcpy(p, rgba, 16);
            const uint64_t xyz[2] = {uint64_t(uint32_t(xs[v]) & 0xFFFFu) | (uint64_t(uint32_t(ys[v]) & 0xFFFFu) << 32), kTopDepth};
            std::memcpy(p + 16, xyz, 16);
            p += 32;
        }
    }

    // A vertex of a narrowed tag with the attribute qwords in effect for it.
    struct EdgeVertex
    {
        int32_t x = 0, y = 0;      // original GS x, y (1/16 pixel)
        uint64_t xyz[2] = {};      // its XYZ qword (x already narrowed)
        uint32_t xyzReg = 5;
        uint64_t tex[2] = {};      // last ST or UV qword before it
        uint32_t texReg = 0;       // 2 = ST, 3 = UV, 0 = none
        uint64_t rgba[2] = {};     // last RGBAQ qword before it
        bool hasRgba = false;
    };

    // The piece continued to the screen edge with its own edge texture column: a strip from
    // the top and bottom vertices on that edge (their texture coordinates kept at both ends)
    // to the screen edge, alpha falling from the piece's to 0. prim: the tag's PRIM.
    bool appendTexturedFade(std::vector<uint8_t> &out, const EdgeVertex &top, const EdgeVertex &bottom,
                            int32_t xOuter, uint64_t prim)
    {
        if (top.texReg == 0u || !top.hasRgba || !bottom.hasRgba || top.texReg != bottom.texReg)
            return false;
        const uint64_t stripPrim = (prim & ~7ull) | 4u | (1u << 3) | (1u << 6); // TRISTRIP, IIP, ABE
        const uint64_t regs = uint64_t(top.texReg) | (1ull << 4) | (5ull << 8);
        const uint64_t tag[2] = {4u | (1ull << 15) | (1ull << 46) | (stripPrim << 47) | (3ull << 60), regs};
        const size_t start = out.size();
        out.resize(start + 16u + 4u * 48u);
        uint8_t *p = out.data() + start;
        std::memcpy(p, tag, 16);
        p += 16;
        const EdgeVertex *vs[4] = {&top, &top, &bottom, &bottom};
        for (int v = 0; v < 4; ++v)
        {
            const bool outer = (v & 1) != 0;
            uint64_t rgba[2] = {vs[v]->rgba[0], vs[v]->rgba[1]};
            if (outer)
                rgba[1] &= ~(0xFFull << 32); // packed RGBAQ: A in bits 96-103
            const uint64_t x = outer ? uint64_t(uint32_t(xOuter) & 0xFFFFu) : (vs[v]->xyz[0] & 0xFFFFu);
            const uint64_t z = vs[v]->xyzReg == 4u ? (vs[v]->xyz[1] >> 4) & 0xFFFFFFull : vs[v]->xyz[1] & 0xFFFFFFFFull;
            const uint64_t xyz[2] = {x | (vs[v]->xyz[0] & 0xFFFFFFFF00000000ull), z};
            std::memcpy(p, vs[v]->tex, 16);
            std::memcpy(p + 16, rgba, 16);
            std::memcpy(p + 32, xyz, 16); // as XYZ2 (no fog)
            p += 48;
        }
        return true;
    }

    // Rows (GS y, 1/16 pixel) faded on each side in the current frame. A frame's 2D comes
    // in one burst; a gap of more than 8 ms starts a new frame.
    std::vector<std::pair<int32_t, int32_t>> g_faded[2];
    std::chrono::steady_clock::time_point g_lastFade;

    void fadeUncovered(std::vector<uint8_t> &out, int side, int32_t xInner, int32_t xOuter, int32_t y0, int32_t y1,
                       uint32_t ctxt, uint32_t alpha)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - g_lastFade > std::chrono::milliseconds(8))
        {
            g_faded[0].clear();
            g_faded[1].clear();
        }
        g_lastFade = now;
        std::vector<std::pair<int32_t, int32_t>> todo{{y0, y1}};
        for (const auto &[c0, c1] : g_faded[side])
        {
            std::vector<std::pair<int32_t, int32_t>> next;
            for (const auto &[a, b] : todo)
            {
                if (b <= c0 || a >= c1)
                {
                    next.emplace_back(a, b);
                    continue;
                }
                if (a < c0)
                    next.emplace_back(a, c0);
                if (b > c1)
                    next.emplace_back(c1, b);
            }
            todo.swap(next);
        }
        for (const auto &[a, b] : todo)
            if (b - a >= 16)
                appendFade(out, xInner, xOuter, a, b, ctxt, alpha);
        g_faded[side].emplace_back(y0, y1);
    }

    // Bilinear text (user request: narrowed text lost strokes). The game's font is a 4-bit
    // texture drawn as fans with nearest filtering (TEX1 0), set by a small A+D packet before
    // the draws; paraLLEl-GS supersamples textures only for 8-bit+ sprites, so 16x did not
    // help. A packet whose draws are all narrowed 2D and textured with nearest filtering
    // gets TEX1 switched to bilinear (MMAG = MMIN = 1) before it and restored after it;
    // TEX1 writes inside the packet are patched the same way. The 3D is never touched.
    // SUIKODEN_WIDESCREEN_LINEAR=0 turns it off.
    uint64_t g_tex1[2] = {0, 0}; // TEX1_1/TEX1_2 as the game last wrote them (PATH1 A+D)

    uint64_t linearTex1(uint64_t tex1)
    {
        return (tex1 & ~0x1E0ull) | 0x20ull | 0x40ull;
    }

    void appendAd(std::vector<uint8_t> &out, uint32_t address, uint64_t value)
    {
        const uint64_t q[4] = {1u | (1ull << 15) | (1ull << 60), 0xEull, value, address};
        const size_t start = out.size();
        out.resize(start + sizeof(q));
        std::memcpy(out.data() + start, q, sizeof(q));
    }

    bool linearEnabled()
    {
        static const bool on = [] { const char *v = std::getenv("SUIKODEN_WIDESCREEN_LINEAR"); return !(v && v[0] == '0'); }();
        return on;
    }

    bool hudPassEnabled()
    {
        static const bool allowed = [] {
            const char *v = std::getenv("SUIKODEN_WIDESCREEN_HUD");
            return !(v && v[0] == '0');
        }();
        return allowed && g_suikodenWidescreen != 0;
    }
}

// Returns the extra packet (side fades) to send after this one; empty when none.
namespace
{
    thread_local std::vector<uint8_t> g_hudPre; // packet to send before the current one
}

// The packet to send before the one just passed to suikodenWidescreenHud (TEX1 to bilinear).
const std::vector<uint8_t> &suikodenWidescreenHudPre()
{
    return g_hudPre;
}

const std::vector<uint8_t> &suikodenWidescreenHud(uint8_t *data, uint32_t sizeBytes)
{
    static thread_local std::vector<uint8_t> extra;
    extra.clear();
    g_hudPre.clear();
    if (!data || !hudPassEnabled())
        return extra;
    const uint64_t startTex1[2] = {g_tex1[0], g_tex1[1]};
    uint64_t curTex1[2] = {g_tex1[0], g_tex1[1]};
    std::vector<std::pair<uint32_t, int>> tex1Writes; // offset of the A+D value, context
    uint32_t draws = 0, narrowedDraws = 0, nearestNarrowed = 0;
    bool ctxUsed[2] = {false, false};
    uint32_t pos = 0;
    while (pos + 16u <= sizeBytes)
    {
        uint64_t tagLo, tagHi;
        std::memcpy(&tagLo, data + pos, 8);
        std::memcpy(&tagHi, data + pos + 8, 8);
        pos += 16u;
        const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
        const uint32_t flg = static_cast<uint32_t>((tagLo >> 58) & 3u);
        uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
        if (nreg == 0u)
            nreg = 16u;
        if (flg == 1u) // REGLIST
        {
            pos += ((nloop * nreg + 1u) / 2u) * 16u;
            continue;
        }
        if (flg != 0u) // IMAGE
        {
            pos += nloop * 16u;
            continue;
        }
        const uint32_t count = nloop * nreg;
        const uint32_t end = (count > (sizeBytes - pos) / 16u) ? sizeBytes : pos + count * 16u;
        bool anyVertex = false, allTop = true;
        int32_t minX = INT32_MAX, maxX = INT32_MIN, minY = INT32_MAX, maxY = INT32_MIN;
        for (uint32_t i = 0, at = pos; at + 16u <= end; ++i, at += 16u)
        {
            const uint32_t reg = static_cast<uint32_t>((tagHi >> (4u * (i % nreg))) & 0xFu);
            uint64_t a, b;
            std::memcpy(&a, data + at, 8);
            std::memcpy(&b, data + at + 8, 8);
            uint64_t z;
            if (reg == 0x4u)
                z = (b >> 4) & 0xFFFFFFu; // XYZF2
            else if (reg == 0x5u)
                z = b & 0xFFFFFFFFu;      // XYZ2
            else
            {
                if (reg == 0xEu) // A+D: leave tags that write vertices this way alone
                {
                    const uint32_t address = static_cast<uint32_t>(b & 0xFFu);
                    if (address == 0x04u || address == 0x05u || address == 0x0Cu || address == 0x0Du)
                        allTop = false;
                    if (address == 0x14u || address == 0x15u)
                    {
                        curTex1[address - 0x14u] = a;
                        tex1Writes.emplace_back(at, static_cast<int>(address - 0x14u));
                    }
                }
                continue;
            }
            anyVertex = true;
            if (z != kTopDepth)
            {
                allTop = false;
                break;
            }
            const int32_t x = static_cast<int32_t>(a & 0xFFFFu);
            const int32_t y = static_cast<int32_t>((a >> 32) & 0xFFFFu);
            minX = x < minX ? x : minX;
            maxX = x > maxX ? x : maxX;
            minY = y < minY ? y : minY;
            maxY = y > maxY ? y : maxY;
        }
        const bool fullWidth = minX <= kCentre - kHalfWidth + 16 && maxX >= kCentre + kHalfWidth - 16;
        // Movie pictures (480x448 with the widescreen movie size, e.g. the boat scene's
        // background) are already 4:3.
        // Any tag at least 400 px tall is a full-screen picture or a background tile (the
        // save menu's water background comes in tiles narrower than the screen, which were
        // narrowed and left a black strip on the right, ws-fade-check-820); no HUD element is
        // that tall.
        const bool picture = maxY - minY >= 400 * 16;
        if (anyVertex)
        {
            ++draws;
            if (allTop && !fullWidth && !picture)
            {
                ++narrowedDraws;
                const uint64_t prim = ((tagLo >> 46) & 1u) ? ((tagLo >> 47) & 0x7FFu) : 0u;
                const int c = static_cast<int>((prim >> 9) & 1u);
                if ((prim & (1u << 4)) != 0u && ((curTex1[c] >> 5) & 1u) == 0u)
                {
                    ++nearestNarrowed;
                    ctxUsed[c] = true;
                }
            }
        }
        if (anyVertex && allTop && !fullWidth && !picture)
        {
            const uint32_t alpha = fadeAlpha();
            const uint32_t ctxt = ((tagLo >> 46) & 1u) ? static_cast<uint32_t>((tagLo >> (47 + 9)) & 1u) : 0u;
            // Box pieces and banners: at most 140 px tall (not portrait art) and at least 48 px
            // wide (not scroll bars, whose stretched edge made a blocky strip in the save menu,
            // ws-fade-check-816).
            const bool small = maxY - minY <= 140 * 16 && maxX - minX >= 48 * 16;
            const bool tagTextured = ((tagLo >> 46) & 1u) && ((tagLo >> (47 + 4)) & 1u);
            // Untextured pieces (menu panel fills) get no band: flat bands over them stacked
            // into a blocky strip (ws-fade-check-818). fadeUncovered() is kept for experiments.
            (void)tagTextured;
            (void)ctxt;
            EdgeVertex current, leftTop, leftBottom, rightTop, rightBottom;
            bool haveLeft = false, haveRight = false;
            for (uint32_t i = 0, at = pos; at + 16u <= end; ++i, at += 16u)
            {
                const uint32_t reg = static_cast<uint32_t>((tagHi >> (4u * (i % nreg))) & 0xFu);
                if (reg == 0x2u || reg == 0x3u)
                {
                    std::memcpy(current.tex, data + at, 16);
                    current.texReg = reg;
                    continue;
                }
                if (reg == 0x1u)
                {
                    std::memcpy(current.rgba, data + at, 16);
                    current.hasRgba = true;
                    continue;
                }
                if (reg != 0x4u && reg != 0x5u)
                    continue;
                uint64_t a;
                std::memcpy(&a, data + at, 8);
                const int32_t x = static_cast<int32_t>(a & 0xFFFFu);
                const int32_t narrowed = snapPixel(kCentre + (x - kCentre) * 3 / 4);
                a = (a & ~0xFFFFull) | static_cast<uint64_t>(narrowed & 0xFFFF);
                std::memcpy(data + at, &a, 8);
                EdgeVertex v = current;
                v.x = x;
                v.y = static_cast<int32_t>((a >> 32) & 0xFFFFu);
                std::memcpy(v.xyz, data + at, 16);
                v.xyzReg = reg;
                if (x <= minX + 16)
                {
                    if (!haveLeft || v.y < leftTop.y) leftTop = v;
                    if (!haveLeft || v.y > leftBottom.y) leftBottom = v;
                    haveLeft = true;
                }
                if (x >= maxX - 16)
                {
                    if (!haveRight || v.y < rightTop.y) rightTop = v;
                    if (!haveRight || v.y > rightBottom.y) rightBottom = v;
                    haveRight = true;
                }
            }
            const uint64_t tagPrim = ((tagLo >> 46) & 1u) ? ((tagLo >> 47) & 0x7FFu) : 0u;
            const bool textured = (tagPrim & (1u << 4)) != 0u;
            if (alpha != 0u && small && textured && haveLeft && minX <= kCentre - kHalfWidth + 2 * 16 &&
                leftBottom.y > leftTop.y)
                appendTexturedFade(extra, leftTop, leftBottom,
                                   std::max<int32_t>(kCentre - kHalfWidth, static_cast<int32_t>(leftTop.xyz[0] & 0xFFFFu) - fadeLength()), tagPrim);
            if (alpha != 0u && small && textured && haveRight && maxX >= kCentre + kHalfWidth - 2 * 16 &&
                rightBottom.y > rightTop.y)
                appendTexturedFade(extra, rightTop, rightBottom,
                                   std::min<int32_t>(kCentre + kHalfWidth, static_cast<int32_t>(rightTop.xyz[0] & 0xFFFFu) + fadeLength()), tagPrim);
        }
        pos = end;
    }
    g_tex1[0] = curTex1[0];
    g_tex1[1] = curTex1[1];
    if (linearEnabled() && nearestNarrowed != 0u && narrowedDraws == draws)
    {
        for (const auto &[offset, c] : tex1Writes)
        {
            uint64_t v;
            std::memcpy(&v, data + offset, 8);
            v = linearTex1(v);
            std::memcpy(data + offset, &v, 8);
        }
        for (int c = 0; c < 2; ++c)
        {
            if (!ctxUsed[c])
                continue;
            appendAd(g_hudPre, 0x14u + static_cast<uint32_t>(c), linearTex1(startTex1[c]));
            appendAd(extra, 0x14u + static_cast<uint32_t>(c), curTex1[c]); // restore after
        }
    }
    return extra;
}
