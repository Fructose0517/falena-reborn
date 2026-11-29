// Widescreen 2D (DEVLOG "Display aspect and widescreen", SUIKODEN_WIDESCREEN=1).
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
#include "suikoden5_switch.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <set>
#include <mutex>
#include <vector>
#include <chrono>
#include <utility>
#include <cstdint>

extern int g_suikodenWidescreen; // runtime/suikoden5_overrides.cpp
void suikodenWidescreenBackdrop(uint8_t *data, uint32_t size);

namespace
{
    constexpr int32_t kCentre = 2048 * 16;    // GS X of the screen centre, 1/16 pixel units
    constexpr int32_t kHalfWidth = 320 * 16;  // half of the 640-pixel frame
    constexpr uint64_t kTopDepth = 0xFFFFu;

    // Narrowed positions are snapped to whole pixels: a glyph's edges then land on pixel
    // boundaries, so a 12-texel glyph is always 9 pixels wide with the same texel columns
    // dropped, and every copy of a letter looks alike (unsnapped, each copy started at a
    // different fraction of a pixel and lost different columns: uneven text, user report).
    bool snapEnabled()
    {
        static const bool snap = [] { const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_SNAP); return !(v && v[0] == '0'); }();
        return snap;
    }

    int32_t snapPixel(int32_t x)
    {
        return snapEnabled() ? ((x + 8) >> 4) << 4 : x;
    }

    // Narrowed X of a 2D vertex (1/16 pixel units). With snapping, the original X is first
    // rounded up to the pixel, which is where the GS starts covering (a pixel is drawn when its
    // centre column lies in [ceil(x0), ceil(x1))). Pieces the game places a fraction of a pixel
    // apart (the field menu's row strips end at ~1841.94, their brackets start at 1842) then share
    // one edge; snapped separately, the 1/16-pixel gap became a whole-pixel line across the
    // menu (user report 2026-11-26, fmenu-1594).
    int32_t narrowX(int32_t x)
    {
        if (snapEnabled())
            x = ((x + 15) >> 4) << 4;
        return snapPixel(kCentre + (x - kCentre) * 3 / 4);
    }

    // Length of the side fades in frame pixels (SUIKODEN_WIDESCREEN_FADE_LEN, default 24):
    // short, like the portrait art's own fade, rather than to the screen edge (user request).
    int32_t fadeLength()
    {
        static const int32_t length = [] {
            const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_FADE_LEN);
            return v && v[0] ? static_cast<int32_t>(std::strtol(v, nullptr, 0)) : 24;
        }();
        return length * 16;
    }

    uint32_t fadeAlpha()
    {
        static const uint32_t alpha = [] {
            const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_FADE);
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
    // TEX0_1/TEX0_2 as of the end of the previous GIF packet on any path (kept by moviePass).
    uint64_t g_hudTex0[2] = {0, 0};

    // A texture that is a copy of the screen (32-bit, at least 320 pixels per row and 512
    // wide): the battle transition draws ~4,000 small fans at the top depth from a half-size
    // screen copy (TBP 0x2BC0, TBW 5, 512x256, q3-gs-1077). Narrowed as HUD, it left 4:3 with
    // bars on both sides; it is a full-screen effect, so it keeps its width.
    bool screenCopyTexture(uint64_t tex0)
    {
        return ((tex0 >> 20) & 0x3Fu) == 0u && ((tex0 >> 14) & 0x3Fu) >= 5u && ((tex0 >> 26) & 0xFu) >= 9u;
    }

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
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_LINEAR); return !(v && v[0] == '0'); }();
        return on;
    }

    bool hudPassEnabled()
    {
        static const bool allowed = [] {
            const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_HUD);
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

namespace
{
const std::vector<uint8_t> &hudPass(uint8_t *data, uint32_t sizeBytes)
{
    static thread_local std::vector<uint8_t> extra;
    extra.clear();
    g_hudPre.clear();
    if (!data || !hudPassEnabled())
        return extra;
    const uint64_t startTex1[2] = {g_tex1[0], g_tex1[1]};
    uint64_t curTex1[2] = {g_tex1[0], g_tex1[1]};
    uint64_t curTex0[2] = {g_hudTex0[0], g_hudTex0[1]};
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
                    if (address == 0x06u || address == 0x07u)
                        curTex0[address - 0x06u] = a;
                }
                else if (reg == 0x6u || reg == 0x7u)
                    curTex0[reg - 0x6u] = a;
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
        // Entirely outside the original 640-pixel screen: menus park windows there before they
        // slide in (the skill list right of the party panels, DEVLOG "Gameplay coverage: menus").
        // Narrowed, they showed in the widescreen margin; left in place they stay off-screen.
        // SUIKODEN_WIDESCREEN_OFFSCREEN=1 narrows them too (the old behaviour).
        static const bool narrowOffscreen = [] { const char *v = suikodenSwitch(suikoden_switch::WIDESCREEN_OFFSCREEN); return v && v[0] == '1'; }();
        const bool offscreen = !narrowOffscreen && (minX >= kCentre + kHalfWidth || maxX <= kCentre - kHalfWidth);
        // Movie pictures (480x448 with the widescreen movie size, e.g. the boat scene's
        // background) are already 4:3.
        // Any tag at least 400 px tall is a full-screen picture or a background tile (the
        // save menu's water background comes in tiles narrower than the screen, which were
        // narrowed and left a black strip on the right, ws-fade-check-820); no HUD element is
        // that tall.
        bool picture = maxY - minY >= 400 * 16;
        {
            const uint64_t tagPrimValue = ((tagLo >> 46) & 1u) ? ((tagLo >> 47) & 0x7FFu) : 0u;
            if ((tagPrimValue & (1u << 4)) != 0u && screenCopyTexture(curTex0[(tagPrimValue >> 9) & 1u]))
                picture = true; // a screen copy: full-screen effect, never narrowed
        }
        if (anyVertex)
        {
            ++draws;
            if (allTop && !fullWidth && !picture && !offscreen)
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
        if (anyVertex && allTop && !fullWidth && !picture && !offscreen)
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
                const int32_t narrowed = narrowX(x);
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
}

// Movie pictures with bilinear filtering (user report: cutscenes "very pixelated" at x4/x8).
// The game draws each decoded 640x448 picture (uploaded to a 1024x512 PSMCT32 texture) as one
// full-screen textured draw with nearest filtering (TEX1 0, movie-tex-946). Upscaled, every
// movie pixel becomes a hard block, and the widescreen 640->480 squeeze drops whole columns.
// A PATH1 packet whose textured draws are all such pictures (>= 400 px tall and wide, texture
// 1024x512 PSMCT32) gets TEX1 switched to bilinear before it and restored after it; 3D and 2D
// are never touched. SUIKODEN_MOVIE_LINEAR=0 turns it off.
namespace
{
    uint64_t g_mvTex0[2] = {0, 0};
    uint64_t g_mvTex1[2] = {0, 0};
    uint64_t g_mvClamp[2] = {0, 0};

    // One GIF tag (A+D, EOP) carrying all the writes.
    void appendAdList(std::vector<uint8_t> &out, const std::vector<std::pair<uint32_t, uint64_t>> &writes)
    {
        if (writes.empty())
            return;
        const uint64_t tag[2] = {uint64_t(writes.size()) | (1ull << 15) | (1ull << 60), 0xEull};
        size_t at = out.size();
        out.resize(at + 16u * (writes.size() + 1u));
        std::memcpy(out.data() + at, tag, 16);
        for (const auto &[address, value] : writes)
        {
            at += 16u;
            const uint64_t q[2] = {value, address};
            std::memcpy(out.data() + at, q, 16);
        }
    }

    bool movieLinearEnabled()
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::MOVIE_LINEAR); return !(v && v[0] == '0'); }();
        return on;
    }

    void moviePass(uint8_t *data, uint32_t sizeBytes, std::vector<uint8_t> &pre, std::vector<uint8_t> &post)
    {
        if (!data) // runs even with SUIKODEN_MOVIE_LINEAR=0: it also keeps g_hudTex0
            return;
        const uint64_t startTex1[2] = {g_mvTex1[0], g_mvTex1[1]};
        std::vector<std::pair<uint32_t, int>> tex1Writes;
        std::vector<std::pair<uint32_t, uint32_t>> firstVertices; // (offset, reg) per picture tag
        uint32_t textured = 0, pictures = 0;
        bool ctxUsed[2] = {false, false};
        bool clampWritten = false;
        uint32_t pictureW[2] = {0, 0}, pictureH[2] = {0, 0}; // texels the picture covers
        uint64_t prim = 0;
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
            if (flg == 1u)
            {
                pos += ((nloop * nreg + 1u) / 2u) * 16u;
                continue;
            }
            if (flg != 0u)
            {
                pos += nloop * 16u;
                continue;
            }
            if ((tagLo >> 46) & 1u)
                prim = (tagLo >> 47) & 0x7FFu;
            const uint32_t count = nloop * nreg;
            const uint32_t end = (count > (sizeBytes - pos) / 16u) ? sizeBytes : pos + count * 16u;
            // Fast path: a tag that writes none of the tracked registers (PRIM, TEX0, CLAMP,
            // A+D) while no movie-sized texture is current only needs its draws counted.
            {
                bool tracked = false;
                for (uint32_t r = 0; r < nreg && !tracked; ++r)
                {
                    const uint32_t reg = static_cast<uint32_t>((tagHi >> (4u * r)) & 0xFu);
                    tracked = reg == 0x0u || reg == 0x6u || reg == 0x7u || reg == 0x8u || reg == 0x9u || reg == 0xEu;
                }
                auto movieSized = [](uint64_t tex0) {
                    return ((tex0 >> 20) & 0x3Fu) == 0u && ((tex0 >> 26) & 0xFu) == 10u && ((tex0 >> 30) & 0xFu) == 9u;
                };
                if (!tracked && !movieSized(g_mvTex0[0]) && !movieSized(g_mvTex0[1]))
                {
                    if ((prim & (1u << 4)) != 0u && count != 0u)
                        ++textured; // a textured draw that is not a movie picture
                    pos = end;
                    continue;
                }
            }
            bool anyVertex = false;
            uint32_t firstVertex = 0, firstReg = 0;
            float maxS = 0.0f, maxT = 0.0f; // normalised (STQ) texture coordinates
            float maxU = 0.0f, maxV = 0.0f; // texel (UV) coordinates
            int32_t minX = INT32_MAX, maxX = INT32_MIN, minY = INT32_MAX, maxY = INT32_MIN;
            for (uint32_t i = 0, at = pos; at + 16u <= end; ++i, at += 16u)
            {
                const uint32_t reg = static_cast<uint32_t>((tagHi >> (4u * (i % nreg))) & 0xFu);
                uint64_t a, b;
                std::memcpy(&a, data + at, 8);
                std::memcpy(&b, data + at + 8, 8);
                if (reg == 0x0u)
                    prim = a & 0x7FFu;
                else if (reg == 0x6u || reg == 0x7u)
                    g_mvTex0[reg - 0x6u] = g_hudTex0[reg - 0x6u] = a;
                else if (reg == 0x2u) // ST + Q
                {
                    float st[3];
                    const uint32_t words[3] = {static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32), static_cast<uint32_t>(b)};
                    std::memcpy(st, words, sizeof(st));
                    if (st[2] > 0.0f)
                    {
                        maxS = std::max(maxS, st[0] / st[2]);
                        maxT = std::max(maxT, st[1] / st[2]);
                    }
                }
                else if (reg == 0x3u) // UV, 1/16 texel
                {
                    maxU = std::max(maxU, static_cast<float>(a & 0x3FFFu) / 16.0f);
                    maxV = std::max(maxV, static_cast<float>((a >> 32) & 0x3FFFu) / 16.0f);
                }
                else if (reg == 0xEu)
                {
                    const uint32_t address = static_cast<uint32_t>(b & 0xFFu);
                    if (address == 0x00u)
                        prim = a & 0x7FFu;
                    else if (address == 0x06u || address == 0x07u)
                        g_mvTex0[address - 0x06u] = g_hudTex0[address - 0x06u] = a;
                    else if (address == 0x14u || address == 0x15u)
                    {
                        g_mvTex1[address - 0x14u] = a;
                        tex1Writes.emplace_back(at, static_cast<int>(address - 0x14u));
                    }
                    else if (address == 0x08u || address == 0x09u)
                    {
                        g_mvClamp[address - 0x08u] = a;
                        clampWritten = true;
                    }
                }
                else if (reg == 0x8u || reg == 0x9u)
                {
                    g_mvClamp[reg - 0x8u] = a;
                    clampWritten = true;
                }
                else if (reg == 0x4u || reg == 0x5u || reg == 0xCu || reg == 0xDu)
                {
                    if (!anyVertex)
                    {
                        firstVertex = at;
                        firstReg = reg;
                    }
                    anyVertex = true;
                    const int32_t x = static_cast<int32_t>(a & 0xFFFFu);
                    const int32_t y = static_cast<int32_t>((a >> 32) & 0xFFFFu);
                    minX = std::min(minX, x);
                    maxX = std::max(maxX, x);
                    minY = std::min(minY, y);
                    maxY = std::max(maxY, y);
                }
            }
            if (anyVertex && (prim & (1u << 4)) != 0u)
            {
                ++textured;
                const int c = static_cast<int>((prim >> 9) & 1u);
                const uint64_t tex0 = g_mvTex0[c];
                const uint32_t psm = static_cast<uint32_t>((tex0 >> 20) & 0x3Fu);
                const uint32_t tw = static_cast<uint32_t>((tex0 >> 26) & 0xFu);
                const uint32_t th = static_cast<uint32_t>((tex0 >> 30) & 0xFu);
                if (maxY - minY >= 400 * 16 && maxX - minX >= 400 * 16 && psm == 0u && tw == 10u && th == 9u)
                {
                    ++pictures;
                    firstVertices.emplace_back(firstVertex, firstReg);
                    // Macroblock-aligned extent (MPEG pictures are multiples of 16 pixels).
                    const float u = std::max(maxU, maxS * 1024.0f), v = std::max(maxT * 512.0f, maxV);
                    pictureW[c] = static_cast<uint32_t>(u / 16.0f + 0.5f) * 16u;
                    pictureH[c] = static_cast<uint32_t>(v / 16.0f + 0.5f) * 16u;
                    if (((g_mvTex1[c] >> 5) & 1u) == 0u)
                        ctxUsed[c] = true;
                }
            }
            pos = end;
        }
        if (!movieLinearEnabled() || textured == 0u || pictures != textured || !(ctxUsed[0] || ctxUsed[1]))
            return;
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            std::fprintf(stderr, "[MOVIE] bilinear filtering for full-screen movie pictures (SUIKODEN_MOVIE_LINEAR=0 off): "
                                 "picture %ux%u, clamp %llX/%llX%s\n",
                         pictureW[0] | pictureW[1], pictureH[0] | pictureH[1],
                         static_cast<unsigned long long>(g_mvClamp[0]), static_cast<unsigned long long>(g_mvClamp[1]),
                         clampWritten ? " (written in packet)" : "");
        }
        for (const auto &[offset, c] : tex1Writes)
        {
            uint64_t v;
            std::memcpy(&v, data + offset, 8);
            std::memcpy(data + offset, &(v = linearTex1(v)), 8);
        }
        // paraLLEl-GS treats a triangle whose three vertices share Z (and Q) as flat UI and
        // interpolates its texture coordinates once per PS2 pixel, so the picture stayed blocky
        // at any resolution (movie-scan-950: every pixel pair of the 2x output equal). One unit
        // of Z on its first vertex makes it sample per subsample, which bilinear filtering needs.
        for (const auto &[offset, reg] : firstVertices)
        {
            uint64_t b;
            std::memcpy(&b, data + offset + 8, 8);
            if (reg == 0x4u || reg == 0xCu) // XYZF2/XYZF3: Z in bits 4..27
            {
                const uint64_t z = (b >> 4) & 0xFFFFFFu;
                b = (b & ~(0xFFFFFFull << 4)) | ((z ? z - 1u : 1u) << 4);
            }
            else // XYZ2/XYZ3: Z in bits 0..31
            {
                const uint64_t z = b & 0xFFFFFFFFu;
                b = (b & ~0xFFFFFFFFull) | (z ? z - 1u : 1u);
            }
            std::memcpy(data + offset + 8, &b, 8);
        }
        // All writes go in one A+D tag per side: the GIF arbiter ends a packet at the first
        // EOP, so a second tag in the same buffer was dropped (movie-rec-957).
        std::vector<std::pair<uint32_t, uint64_t>> preWrites, postWrites;
        for (int c = 0; c < 2; ++c)
        {
            if (!ctxUsed[c])
                continue;
            preWrites.emplace_back(0x14u + static_cast<uint32_t>(c), linearTex1(startTex1[c]));
            // Per-sample taps past the picture read whatever lies below/right of it in the
            // 1024x512 texture (a green bottom row, movie-ss-951): clamp to the picture
            // (REGION_CLAMP), its size taken from the draw's texture coordinates.
            if (!clampWritten && pictureW[c] >= 16u && pictureH[c] >= 16u &&
                pictureW[c] <= 1024u && pictureH[c] <= 512u)
            {
                const uint64_t region = 2ull | (2ull << 2) | (uint64_t(pictureW[c] - 1u) << 14) |
                                        (uint64_t(pictureH[c] - 1u) << 34);
                preWrites.emplace_back(0x08u + static_cast<uint32_t>(c), region);
                postWrites.emplace_back(0x08u + static_cast<uint32_t>(c), g_mvClamp[c]);
            }
            postWrites.emplace_back(0x14u + static_cast<uint32_t>(c), g_mvTex1[c]);
        }
        appendAdList(pre, preWrites);
        appendAdList(post, postWrites);
    }
}

// Called for every GIF packet; the HUD pass only for PATH1 (VU1) packets. The movie pass
// sees all paths because the movie's TEX0/TEX1 come in a separate setup packet.
// SUIKODEN_PRIM_LOG_TBP=HEX[,HEX...] (diagnosis): once per (texture, primitive type, FST, vertex
// count, flatness), how draws sampling those texture addresses are made.
namespace
{
    void primLog(const uint8_t *data, uint32_t sizeBytes)
    {
        static const std::vector<uint32_t> tbps = [] {
            std::vector<uint32_t> v;
            if (const char *e = suikodenSwitch(suikoden_switch::PRIM_LOG_TBP); e[0])
                for (const char *p = e; *p;)
                {
                    char *end = nullptr;
                    const unsigned long x = std::strtoul(p, &end, 16);
                    if (end == p)
                        break;
                    v.push_back(uint32_t(x));
                    p = *end == ',' ? end + 1 : end;
                }
            return v;
        }();
        if (tbps.empty() || !data)
            return;
        static thread_local uint64_t tex0[2] = {0, 0};
        static thread_local uint64_t prim = 0;
        static std::mutex mutex;
        static std::set<uint64_t> seen;
        uint32_t pos = 0;
        while (pos + 16u <= sizeBytes)
        {
            uint64_t tagLo, tagHi;
            std::memcpy(&tagLo, data + pos, 8);
            std::memcpy(&tagHi, data + pos + 8, 8);
            pos += 16u;
            const uint32_t nloop = uint32_t(tagLo & 0x7FFFu), flg = uint32_t((tagLo >> 58) & 3u);
            uint32_t nreg = uint32_t((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            if (flg == 1u)
            {
                pos += ((nloop * nreg + 1u) / 2u) * 16u;
                continue;
            }
            if (flg != 0u)
            {
                pos += nloop * 16u;
                continue;
            }
            if ((tagLo >> 46) & 1u)
                prim = (tagLo >> 47) & 0x7FFu;
            const uint32_t count = nloop * nreg;
            const uint32_t end = count > (sizeBytes - pos) / 16u ? sizeBytes : pos + count * 16u;
            uint32_t verts = 0;
            uint64_t z0 = ~0ull;
            bool flat = true;
            for (uint32_t i = 0, at = pos; at + 16u <= end; ++i, at += 16u)
            {
                const uint32_t reg = uint32_t((tagHi >> (4u * (i % nreg))) & 0xFu);
                uint64_t a, b;
                std::memcpy(&a, data + at, 8);
                std::memcpy(&b, data + at + 8, 8);
                if (reg == 0x0u)
                    prim = a & 0x7FFu;
                else if (reg == 0x6u || reg == 0x7u)
                    tex0[reg - 6u] = a;
                else if (reg == 0xEu && ((b & 0xFFu) == 0x06u || (b & 0xFFu) == 0x07u))
                    tex0[(b & 0xFFu) - 6u] = a;
                else if (reg == 0xEu && (b & 0xFFu) == 0x00u)
                    prim = a & 0x7FFu;
                else if (reg == 0x4u || reg == 0x5u || reg == 0xCu || reg == 0xDu)
                {
                    const uint64_t z = (reg == 0x4u || reg == 0xCu) ? ((b >> 4) & 0xFFFFFFu) : (b & 0xFFFFFFFFu);
                    if (z0 == ~0ull)
                        z0 = z;
                    else if (z != z0)
                        flat = false;
                    ++verts;
                }
            }
            pos = end;
            if (verts == 0u || !((prim >> 4) & 1u))
                continue;
            const uint64_t t0 = tex0[(prim >> 9) & 1u];
            const uint32_t tbp = uint32_t(t0 & 0x3FFFu);
            if (std::find(tbps.begin(), tbps.end(), tbp) == tbps.end())
                continue;
            const uint64_t key = (uint64_t(tbp) << 40) | (uint64_t(prim & 7u) << 36) | (uint64_t((prim >> 8) & 1u) << 35) |
                                 (uint64_t(flat) << 34) | (uint64_t(std::min<uint32_t>(verts, 0xFFFFu)) << 16);
            std::lock_guard<std::mutex> lock(mutex);
            if (seen.insert(key).second && seen.size() < 200u)
                std::fprintf(stderr, "[PRIMLOG] TBP %04x prim type %u FST %u vertices %u Z %llu flat %d PRIM 0x%03llx\n", tbp,
                             uint32_t(prim & 7u), uint32_t((prim >> 8) & 1u), verts, (unsigned long long)z0, int(flat), (unsigned long long)prim);
        }
    }
}

// HD detail for 2D (DEVLOG "HD 2D detail"): paraLLEl-GS interpolates a flat triangle (equal Z)
// once per PS2 pixel, so a 4x HD replacement (the pack's portraits, its font) was read at 1x
// detail. The game draws them as flat triangle fans at Z 65535 with ST coordinates
// (primlog-1463). For flat textured ST triangles (lists, strips, fans) whose texture address has
// an HD replacement (suikodenHdReplacedTex, runtime/suikoden5_pgs.cpp), every third vertex gets
// S, T, Q scaled alike: same texture position, non-constant Q, so paraLLEl-GS interpolates the
// triangle per sample. SUIKODEN_HD_2D_DETAIL=0 turns it off.
bool suikodenHdReplacedTex(uint64_t tex0);
namespace
{
    void hdDetailPass(uint8_t *data, uint32_t sizeBytes)
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::HD_2D_DETAIL); return !(v && v[0] == '0'); }();
        if (!on || !data)
            return;
        static thread_local uint64_t tex0[2] = {0, 0};
        static thread_local uint64_t prim = 0;
        uint32_t pos = 0;
        while (pos + 16u <= sizeBytes)
        {
            uint64_t tagLo, tagHi;
            std::memcpy(&tagLo, data + pos, 8);
            std::memcpy(&tagHi, data + pos + 8, 8);
            pos += 16u;
            const uint32_t nloop = uint32_t(tagLo & 0x7FFFu), flg = uint32_t((tagLo >> 58) & 3u);
            uint32_t nreg = uint32_t((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            if (flg == 1u)
            {
                pos += ((nloop * nreg + 1u) / 2u) * 16u;
                continue;
            }
            if (flg != 0u)
            {
                pos += nloop * 16u;
                continue;
            }
            if ((tagLo >> 46) & 1u)
                prim = (tagLo >> 47) & 0x7FFu;
            const uint32_t count = nloop * nreg;
            const uint32_t end = count > (sizeBytes - pos) / 16u ? sizeBytes : pos + count * 16u;
            // Tags without PRIM/TEX0/A+D registers (most VU1 3D output) keep one PRIM: skip
            // them unless it is a textured, ST triangle draw, and stop their walk at the first
            // differing Z (60 fps harbour: the full walk of every 3D vertex was 2.4% of the
            // game thread). Results are unchanged: only unused work is skipped.
            bool stateRegs = false;
            for (uint32_t r = 0; r < nreg; ++r)
            {
                const uint32_t reg = uint32_t((tagHi >> (4u * r)) & 0xFu);
                stateRegs |= reg == 0x0u || reg == 0x6u || reg == 0x7u || reg == 0xEu;
            }
            if (!stateRegs)
            {
                const uint32_t type = uint32_t(prim & 7u);
                if (!(type == 3u || type == 4u || type == 5u) || !((prim >> 4) & 1u) || ((prim >> 8) & 1u))
                {
                    pos = end;
                    continue;
                }
            }
            // First walk: state changes, and whether the tag's vertices share one Z.
            uint64_t z0 = ~0ull;
            bool flat = true;
            uint32_t verts = 0;
            for (uint32_t i = 0, at = pos; at + 16u <= end && (flat || stateRegs); ++i, at += 16u)
            {
                const uint32_t reg = uint32_t((tagHi >> (4u * (i % nreg))) & 0xFu);
                uint64_t a, b;
                std::memcpy(&a, data + at, 8);
                std::memcpy(&b, data + at + 8, 8);
                if (reg == 0x0u)
                    prim = a & 0x7FFu;
                else if (reg == 0x6u || reg == 0x7u)
                    tex0[reg - 6u] = a;
                else if (reg == 0xEu && ((b & 0xFFu) == 0x06u || (b & 0xFFu) == 0x07u))
                    tex0[(b & 0xFFu) - 6u] = a;
                else if (reg == 0xEu && (b & 0xFFu) == 0x00u)
                    prim = a & 0x7FFu;
                else if (reg == 0x4u || reg == 0x5u || reg == 0xCu || reg == 0xDu)
                {
                    const uint64_t z = (reg == 0x4u || reg == 0xCu) ? ((b >> 4) & 0xFFFFFFu) : (b & 0xFFFFFFFFu);
                    if (z0 == ~0ull)
                        z0 = z;
                    else if (z != z0)
                        flat = false;
                    ++verts;
                }
            }
            const uint32_t type = uint32_t(prim & 7u);
            const bool triangles = type == 3u || type == 4u || type == 5u;
            // Only ST (perspective) draws: their per-sample test also looks at Q. Every third
            // vertex has S, T and Q scaled by 1 + 1/1024: S/Q and T/Q are unchanged, Q is not
            // constant, and the triangle is interpolated per sample. Z is left alone: lowering it
            // made the triangles fail the depth test against earlier 2D at 65535 (hd2d-1466).
            if (verts >= 3u && flat && triangles && ((prim >> 4) & 1u) && !((prim >> 8) & 1u) &&
                suikodenHdReplacedTex(tex0[(prim >> 9) & 1u]))
            {
                // Font glyphs (the one 4-bit 256x256 texture, PSMT4): sampled per sample, a glyph
                // reads its whole UV rectangle at 4x, and the HD pack's wider glyphs reach into
                // their neighbour's cell (a thin line after "?": the edge of the next "@",
                // qmark-def-1677). Native sampling at pixel centres stays half a texel inside the
                // rectangle; the glyph's UVs are pulled in by that much (SUIKODEN_HD_FONT_INSET,
                // texels, default 0.5; 0 off). Each glyph comes as triangles of 3 vertices (three corners of
                // its rectangle, primlog-1684), so a tag's UV bounds are the glyph's.
                static const float inset = [] {
                    const char *v = suikodenSwitch(suikoden_switch::HD_FONT_INSET);
                    return v && v[0] ? float(std::atof(v)) : 0.5f;
                }();
                const uint64_t t0 = tex0[(prim >> 9) & 1u];
                const uint32_t psm = uint32_t((t0 >> 20) & 0x3Fu), tw = uint32_t((t0 >> 26) & 0xFu), th = uint32_t((t0 >> 30) & 0xFu);
                if (inset > 0.0f && psm == 0x14u && (verts == 3u || verts == 4u) && tw == 8u && th == 8u)
                {
                    uint32_t stAt[4] = {};
                    float u[4] = {}, v[4] = {};
                    uint32_t n = 0, lastSt = 0;
                    bool ok = true;
                    for (uint32_t i = 0, at = pos; at + 16u <= end && n < 4u; ++i, at += 16u)
                    {
                        const uint32_t reg = uint32_t((tagHi >> (4u * (i % nreg))) & 0xFu);
                        if (reg == 0x2u)
                            lastSt = at;
                        else if (reg == 0x4u || reg == 0x5u || reg == 0xCu || reg == 0xDu)
                        {
                            float stq[3];
                            if (!lastSt)
                            {
                                ok = false;
                                break;
                            }
                            std::memcpy(stq, data + lastSt, 12);
                            if (!(stq[2] > 0.0f))
                            {
                                ok = false;
                                break;
                            }
                            stAt[n] = lastSt;
                            u[n] = stq[0] / stq[2];
                            v[n] = stq[1] / stq[2];
                            ++n;
                            lastSt = 0;
                        }
                    }
                    if (ok && n == verts)
                    {
                        const float du = inset / float(1u << tw), dv = inset / float(1u << th);
                        float umin = u[0], umax = u[0], vmin = v[0], vmax = v[0];
                        for (uint32_t k = 1; k < n; ++k)
                        {
                            umin = std::min(umin, u[k]), umax = std::max(umax, u[k]);
                            vmin = std::min(vmin, v[k]), vmax = std::max(vmax, v[k]);
                        }
                        if (umax - umin > 2.0f * du && vmax - vmin > 2.0f * dv)
                            for (uint32_t k = 0; k < n; ++k)
                            {
                                float stq[3];
                                std::memcpy(stq, data + stAt[k], 12);
                                const float nu = u[k] <= (umin + umax) * 0.5f ? u[k] + du : u[k] - du;
                                const float nv = v[k] <= (vmin + vmax) * 0.5f ? v[k] + dv : v[k] - dv;
                                stq[0] = nu * stq[2];
                                stq[1] = nv * stq[2];
                                std::memcpy(data + stAt[k], stq, 8);
                            }
                    }
                }
                uint32_t vi = 0, st = 0;
                bool haveSt = false;
                for (uint32_t i = 0, at = pos; at + 16u <= end; ++i, at += 16u)
                {
                    const uint32_t reg = uint32_t((tagHi >> (4u * (i % nreg))) & 0xFu);
                    if (reg == 0x2u)
                    {
                        st = at;
                        haveSt = true;
                        continue;
                    }
                    if (!(reg == 0x4u || reg == 0x5u || reg == 0xCu || reg == 0xDu))
                        continue;
                    if (vi++ % 3u == 0u && haveSt)
                    {
                        float stq[3];
                        std::memcpy(stq, data + st, 12);
                        constexpr float k = 1.0f + 1.0f / 1024.0f;
                        if (stq[2] > 0.0f)
                        {
                            stq[0] *= k;
                            stq[1] *= k;
                            stq[2] *= k;
                            std::memcpy(data + st, stq, 12);
                        }
                    }
                    haveSt = false;
                }
            }
            pos = end;
        }
    }
}

const std::vector<uint8_t> &suikodenWidescreenHud(uint8_t *data, uint32_t sizeBytes, bool path1)
{
    primLog(data, sizeBytes);
    suikodenWidescreenBackdrop(data, sizeBytes); // runtime/suikoden5_widescreen_backdrop.cpp (TEX0 comes by PATH2)
    static thread_local std::vector<uint8_t> none;
    std::vector<uint8_t> &extra = path1 ? const_cast<std::vector<uint8_t> &>(hudPass(data, sizeBytes)) : none;
    if (!path1)
    {
        none.clear();
        g_hudPre.clear();
    }
    moviePass(data, sizeBytes, g_hudPre, extra);
    // After the widescreen pass, which recognises 2D by its Z of 65535 (hd2d-1465: run before it,
    // the lowered vertices were not narrowed and the portrait's triangles were misplaced).
    hdDetailPass(data, sizeBytes);
    return extra;
}

// X of a 2D layout position (640-wide frame) where it is drawn: narrowed into the centred 4:3
// layer like the game's 2D when the pass is on (window overlays aligned with game 2D, e.g. the
// battle speed hint's button icon in runtime/suikoden5_turbo.cpp).
float suikodenHudLayoutX(float x)
{
    return hudPassEnabled() ? 320.0f + (x - 320.0f) * 0.75f : x;
}

