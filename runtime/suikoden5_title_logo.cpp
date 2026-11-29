// Title screen subtitle (ROADMAP "Name: Falena Reborn"; DEVLOG "Title subtitle").
//
// The HD texture pack's title logo (UI/6a9c4fa580d9dbc8-bbb0f7352f823b2e-*.dds, 2048x512
// BC3) reads "Suikoden" with "HD REMASTER" between two rules. The pack cannot be shipped,
// so the subtitle is replaced when the runtime loads that file, on the player's machine:
//   1. decode the BC3 image;
//   2. find the subtitle band (the last group of rows with content), its rules (short
//      pieces) and its letters (tall pieces);
//   3. sample the letters' fill (top and bottom of the blue gradient) and outline colours;
//   4. erase the band, draw the new text with a Windows TrueType font at the same cap
//      height, outlined like the original, and rebuild the rules from their own end caps
//      and middle, shortened to leave the original gap around the wider text.
// SUIKODEN_TITLE_SUBTITLE=TEXT replaces the default "FALENA REBORN"; 0 keeps the
// pack's image. SUIKODEN_TITLE_FONT=PATH picks the font.
#include "suikoden5_switch.h"
#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    constexpr const char *kTitleLogo = "6a9c4fa580d9dbc8-bbb0f7352f823b2e-";

    struct Rgba
    {
        float r = 0, g = 0, b = 0, a = 0;
    };

    struct Picture
    {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> px; // RGBA8
        uint8_t *at(uint32_t x, uint32_t y) { return px.data() + (size_t(y) * w + x) * 4u; }
        uint8_t alpha(uint32_t x, uint32_t y) const { return px[(size_t(y) * w + x) * 4u + 3u]; }
    };

    void rgb565(uint16_t c, int out[3])
    {
        out[0] = ((c >> 11) & 31) * 255 / 31;
        out[1] = ((c >> 5) & 63) * 255 / 63;
        out[2] = (c & 31) * 255 / 31;
    }

    // BC3 (DXT5) to RGBA8.
    bool decodeBc3(const uint8_t *data, size_t size, Picture &pic)
    {
        const uint32_t bw = (pic.w + 3u) / 4u, bh = (pic.h + 3u) / 4u;
        if (size < size_t(bw) * bh * 16u)
            return false;
        pic.px.assign(size_t(pic.w) * pic.h * 4u, 0);
        for (uint32_t by = 0; by < bh; ++by)
            for (uint32_t bx = 0; bx < bw; ++bx)
            {
                const uint8_t *b = data + (size_t(by) * bw + bx) * 16u;
                int alpha[8] = {b[0], b[1]};
                if (alpha[0] > alpha[1])
                    for (int i = 0; i < 6; ++i)
                        alpha[2 + i] = ((6 - i) * alpha[0] + (1 + i) * alpha[1]) / 7;
                else
                {
                    for (int i = 0; i < 4; ++i)
                        alpha[2 + i] = ((4 - i) * alpha[0] + (1 + i) * alpha[1]) / 5;
                    alpha[6] = 0;
                    alpha[7] = 255;
                }
                uint64_t abits = 0;
                for (int i = 0; i < 6; ++i)
                    abits |= uint64_t(b[2 + i]) << (8 * i);
                uint16_t c0, c1;
                uint32_t cbits;
                std::memcpy(&c0, b + 8, 2);
                std::memcpy(&c1, b + 10, 2);
                std::memcpy(&cbits, b + 12, 4);
                int col[4][3];
                rgb565(c0, col[0]);
                rgb565(c1, col[1]);
                for (int k = 0; k < 3; ++k)
                {
                    col[2][k] = (2 * col[0][k] + col[1][k]) / 3;
                    col[3][k] = (col[0][k] + 2 * col[1][k]) / 3;
                }
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    const uint32_t x = bx * 4u + (i & 3u), y = by * 4u + (i >> 2u);
                    if (x >= pic.w || y >= pic.h)
                        continue;
                    uint8_t *p = pic.at(x, y);
                    const int *c = col[(cbits >> (2u * i)) & 3u];
                    p[0] = uint8_t(c[0]);
                    p[1] = uint8_t(c[1]);
                    p[2] = uint8_t(c[2]);
                    p[3] = uint8_t(alpha[(abits >> (3u * i)) & 7u]);
                }
            }
        return true;
    }

    struct Box
    {
        uint32_t x0 = 0, x1 = 0, y0 = 0, y1 = 0; // inclusive
        uint32_t width() const { return x1 - x0 + 1u; }
        uint32_t height() const { return y1 - y0 + 1u; }
    };

    std::string fontPath()
    {
        if (const char *v = suikodenSwitch(suikoden_switch::TITLE_FONT); v && *v)
            return v;
        const char *windir = std::getenv("WINDIR");
        const std::string fonts = std::string(windir && *windir ? windir : "C:\\Windows") + "\\Fonts\\";
        for (const char *name : {"Candarab.ttf", "calibrib.ttf", "segoeuib.ttf", "arialbd.ttf"})
            if (std::filesystem::exists(fonts + name))
                return fonts + name;
        return {};
    }

    // Glyph coverage of `text` at `size` px: a w x h alpha mask (0..1), cap top at y = pad.
    struct Mask
    {
        int w = 0, h = 0;
        std::vector<float> a;
        int capTop = 0, capBottom = 0; // rows of 'E' in the mask
    };

    bool renderText(const std::vector<unsigned char> &ttf, const std::string &text, int size, float tracking, int pad, Mask &m)
    {
        std::vector<int> cps;
        for (unsigned char c : text)
            if (std::find(cps.begin(), cps.end(), int(c)) == cps.end())
                cps.push_back(int(c));
        if (std::find(cps.begin(), cps.end(), int('E')) == cps.end())
            cps.push_back('E');
        GlyphInfo *glyphs = LoadFontData(ttf.data(), int(ttf.size()), size, cps.data(), int(cps.size()), FONT_DEFAULT);
        if (!glyphs)
            return false;
        auto glyph = [&](int c) -> const GlyphInfo * {
            for (size_t i = 0; i < cps.size(); ++i)
                if (glyphs[i].value == c)
                    return &glyphs[i];
            return nullptr;
        };
        const GlyphInfo *e = glyph('E');
        m.capTop = pad + (e ? e->offsetY : 0);
        m.capBottom = m.capTop + (e ? e->image.height : size) - 1;
        // Width: sum of advances plus tracking; height: the line plus padding.
        float pen = float(pad);
        std::vector<float> xs;
        for (unsigned char c : text)
        {
            xs.push_back(pen);
            const GlyphInfo *g = glyph(c);
            pen += float(g ? g->advanceX : size / 3) + tracking;
        }
        m.w = int(std::ceil(pen - tracking)) + pad;
        m.h = size + 2 * pad;
        m.a.assign(size_t(m.w) * m.h, 0.0f);
        for (size_t i = 0; i < text.size(); ++i)
        {
            const GlyphInfo *g = glyph((unsigned char)text[i]);
            if (!g || !g->image.data)
                continue;
            const auto *src = static_cast<const unsigned char *>(g->image.data);
            const int ox = int(std::lround(xs[i])) + g->offsetX, oy = pad + g->offsetY;
            for (int y = 0; y < g->image.height; ++y)
                for (int x = 0; x < g->image.width; ++x)
                {
                    const int tx = ox + x, ty = oy + y;
                    if (tx < 0 || ty < 0 || tx >= m.w || ty >= m.h)
                        continue;
                    float &d = m.a[size_t(ty) * m.w + tx];
                    d = std::max(d, src[y * g->image.width + x] / 255.0f);
                }
        }
        UnloadFontData(glyphs, int(cps.size()));
        return true;
    }

    // Horizontal resample of a mask to `factor` of its width (linear), padding kept.
    Mask condensed(const Mask &m, float factor, int pad)
    {
        Mask out = m;
        const int inner = m.w - 2 * pad;
        out.w = int(std::ceil(inner * factor)) + 2 * pad;
        out.a.assign(size_t(out.w) * out.h, 0.0f);
        for (int y = 0; y < m.h; ++y)
            for (int x = 0; x < out.w - 2 * pad; ++x)
            {
                const float sx = (x + 0.5f) / factor - 0.5f;
                const int i = int(std::floor(sx));
                const float f = sx - float(i);
                auto at = [&](int k) { return k < 0 || k >= inner ? 0.0f : m.a[size_t(y) * m.w + pad + k]; };
                out.a[size_t(y) * out.w + pad + x] = at(i) * (1.0f - f) + at(i + 1) * f;
            }
        return out;
    }

    // Grey-level dilation by a disc of radius r (outline mask).
    std::vector<float> dilate(const Mask &m, float r)
    {
        std::vector<float> out(m.a.size(), 0.0f);
        const int ri = int(std::ceil(r));
        for (int y = 0; y < m.h; ++y)
            for (int x = 0; x < m.w; ++x)
            {
                float best = 0.0f;
                for (int dy = -ri; dy <= ri; ++dy)
                    for (int dx = -ri; dx <= ri; ++dx)
                    {
                        const int sx = x + dx, sy = y + dy;
                        if (sx < 0 || sy < 0 || sx >= m.w || sy >= m.h)
                            continue;
                        // Soft disc edge: full inside r - 0.5, fading over one pixel.
                        const float w = std::clamp(r + 0.5f - std::sqrt(float(dx * dx + dy * dy)), 0.0f, 1.0f);
                        best = std::max(best, m.a[size_t(sy) * m.w + sx] * w);
                    }
                out[size_t(y) * m.w + x] = best;
            }
        return out;
    }

    // Source-over with alpha `a` (0..1) into a pixel whose full opacity is `scale` (255, or
    // 128 when the texture keeps the PS2's 0x80 = opaque).
    void over(uint8_t *p, float r, float g, float b, float a, float scale)
    {
        const float da = std::min(1.0f, p[3] / scale), oa = a + da * (1.0f - a);
        if (oa <= 0.0f)
            return;
        auto mix = [&](uint8_t &d, float s) { d = uint8_t(std::clamp((s * a + d * da * (1.0f - a)) / oa, 0.0f, 255.0f) + 0.5f); };
        mix(p[0], r);
        mix(p[1], g);
        mix(p[2], b);
        p[3] = uint8_t(std::clamp(oa * scale + 0.5f, 0.0f, 255.0f));
    }

    bool rewrite(Picture &pic, const std::string &text)
    {
        // 1. Subtitle band: the last group of rows with content (alpha > 32), groups split by
        //    at least 4 empty rows.
        std::vector<uint32_t> rowCount(pic.h, 0);
        for (uint32_t y = 0; y < pic.h; ++y)
            for (uint32_t x = 0; x < pic.w; ++x)
                rowCount[y] += pic.alpha(x, y) > 32u;
        int y1 = int(pic.h) - 1;
        while (y1 >= 0 && rowCount[y1] == 0)
            --y1;
        if (y1 < 0)
            return false;
        int y0 = y1, empty = 0;
        for (int y = y1; y >= 0; --y)
        {
            if (rowCount[y] == 0)
            {
                if (++empty >= 4)
                    break;
            }
            else
            {
                empty = 0;
                y0 = y;
            }
        }
        const uint32_t band0 = uint32_t(y0), band1 = uint32_t(y1);
        // 2. Pieces: column groups in the band split by 12 empty columns; short ones are rules.
        std::vector<Box> pieces;
        {
            int start = -1, gap = 0;
            for (uint32_t x = 0; x <= pic.w; ++x)
            {
                bool any = false;
                if (x < pic.w)
                    for (uint32_t y = band0; y <= band1 && !any; ++y)
                        any = pic.alpha(x, y) > 32u;
                if (any)
                {
                    if (start < 0)
                        start = int(x);
                    gap = 0;
                }
                else if (start >= 0 && (++gap >= 12 || x == pic.w))
                {
                    Box b{uint32_t(start), x - uint32_t(gap), band1, band0};
                    for (uint32_t cx = b.x0; cx <= b.x1; ++cx)
                        for (uint32_t y = band0; y <= band1; ++y)
                            if (pic.alpha(cx, y) > 32u)
                                b.y0 = std::min(b.y0, y), b.y1 = std::max(b.y1, y);
                    pieces.push_back(b);
                    start = -1;
                    gap = 0;
                }
            }
        }
        const uint32_t bandH = band1 - band0 + 1u;
        std::vector<Box> rules, letters;
        for (const Box &b : pieces)
            (b.height() * 10u < bandH * 4u ? rules : letters).push_back(b);
        if (letters.empty())
            return false;
        Box textBox = letters.front();
        for (const Box &b : letters)
            textBox.x0 = std::min(textBox.x0, b.x0), textBox.x1 = std::max(textBox.x1, b.x1),
            textBox.y0 = std::min(textBox.y0, b.y0), textBox.y1 = std::max(textBox.y1, b.y1);
        // 3. Colours: opaque letter pixels (alpha near the band's maximum: the pack may use
        //    the PS2's 0x80 for opaque), blue ones are the fill (top and bottom thirds), the
        //    others the outline.
        uint32_t maxAlpha = 1;
        for (uint32_t y = textBox.y0; y <= textBox.y1; ++y)
            for (uint32_t x = textBox.x0; x <= textBox.x1; ++x)
                maxAlpha = std::max<uint32_t>(maxAlpha, pic.alpha(x, y));
        const uint32_t opaque = maxAlpha * 9u / 10u;
        Rgba fillTop, fillBottom, outline;
        auto add = [](Rgba &s, const uint8_t *p) { s.r += p[0], s.g += p[1], s.b += p[2], s.a += 1.0f; };
        const uint32_t third = textBox.height() / 3u;
        for (uint32_t y = textBox.y0; y <= textBox.y1; ++y)
            for (uint32_t x = textBox.x0; x <= textBox.x1; ++x)
            {
                const uint8_t *p = pic.at(x, y);
                if (p[3] < opaque)
                    continue;
                if (int(p[2]) - int(p[0]) > 40)
                {
                    if (y < textBox.y0 + third)
                        add(fillTop, p);
                    else if (y > textBox.y1 - third)
                        add(fillBottom, p);
                }
                else
                    add(outline, p);
            }
        auto avg = [](Rgba s, Rgba fallback) {
            return s.a > 0.0f ? Rgba{s.r / s.a, s.g / s.a, s.b / s.a, 1.0f} : fallback;
        };
        fillTop = avg(fillTop, {60, 130, 170, 1});
        fillBottom = avg(fillBottom, {40, 90, 130, 1});
        outline = avg(outline, {200, 200, 200, 1});
        // Outline thickness: the outline-coloured run at the middle row of the first letter.
        float thick = 3.0f;
        {
            const uint32_t y = (textBox.y0 + textBox.y1) / 2u;
            uint32_t run = 0;
            for (uint32_t x = letters.front().x0; x <= letters.front().x1; ++x)
            {
                const uint8_t *p = pic.at(x, y);
                if (p[3] > maxAlpha / 2u && int(p[2]) - int(p[0]) <= 40)
                    ++run;
                else if (run)
                    break;
            }
            if (run >= 2u && run <= 12u)
                thick = float(run);
        }
        // Rules, copied before the band is erased.
        struct Rule
        {
            Box box;
            std::vector<uint8_t> px;
        };
        std::vector<Rule> saved;
        for (const Box &b : rules)
        {
            Rule r{b, {}};
            for (uint32_t y = b.y0; y <= b.y1; ++y)
                for (uint32_t x = b.x0; x <= b.x1; ++x)
                    r.px.insert(r.px.end(), pic.at(x, y), pic.at(x, y) + 4);
            saved.push_back(std::move(r));
        }
        // 4. Erase the band.
        for (uint32_t y = band0; y <= band1; ++y)
            for (uint32_t x = 0; x < pic.w; ++x)
                std::memset(pic.at(x, y), 0, 4);
        // Text at the original cap height (letter box minus the outline on both sides).
        const std::string font = fontPath();
        std::ifstream file(font, std::ios::binary);
        const std::vector<unsigned char> ttf((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (ttf.empty())
        {
            std::fprintf(stderr, "[TITLE] no font (%s)\n", font.c_str());
            return false;
        }
        const float capTarget = float(textBox.height()) - 2.0f * thick;
        const int pad = int(std::ceil(thick)) + 2;
        Mask m;
        int size = int(capTarget * 1.45f);
        for (int pass = 0; pass < 3; ++pass)
        {
            if (!renderText(ttf, text, size, 0.0f, pad, m))
                return false;
            const float cap = float(m.capBottom - m.capTop + 1);
            const int next = int(std::lround(size * capTarget / cap));
            if (next == size)
                break;
            size = next;
        }
        // Tracking like the original's spaced capitals.
        if (!renderText(ttf, text, size, capTarget * 0.06f, pad, m))
            return false;
        // Width limit: the rules keep their outer ends, the original gap to the text and at
        // least 45% of their length. A longer text is condensed (down to 88% width) and then
        // made smaller.
        float condense = 1.0f;
        if (rules.size() == 2u)
        {
            const Box &l = rules.front().x0 < rules.back().x0 ? rules.front() : rules.back();
            const Box &r = rules.front().x0 < rules.back().x0 ? rules.back() : rules.front();
            const int gap = (int(textBox.x0) - int(l.x1) + int(r.x0) - int(textBox.x1)) / 2;
            const int minRule = int((l.width() + r.width()) / 2u * 45u / 100u);
            const int maxW = int(r.x1) - int(l.x0) - 2 * (gap + minRule);
            const int natural = m.w - 2 * pad;
            if (maxW > 0 && natural > maxW)
            {
                const float ratio = float(maxW) / float(natural);
                condense = std::clamp(std::sqrt(ratio), 0.88f, 1.0f);
                size = std::max(8, int(size * ratio / condense));
                if (!renderText(ttf, text, size, capTarget * 0.06f * ratio / condense, pad, m))
                    return false;
            }
        }
        if (condense < 1.0f)
            m = condensed(m, condense, pad);
        const std::vector<float> ring = dilate(m, thick);
        const int cx = int(textBox.x0 + textBox.x1) / 2;
        const int left = cx - m.w / 2;
        // Caps centred on the original letters (the text may be smaller than they were).
        const int top = int(textBox.y0 + textBox.y1) / 2 - (m.capTop + m.capBottom) / 2;
        for (int y = 0; y < m.h; ++y)
            for (int x = 0; x < m.w; ++x)
            {
                const int px = left + x, py = top + y;
                if (px < 0 || py < 0 || px >= int(pic.w) || py >= int(pic.h))
                    continue;
                uint8_t *p = pic.at(uint32_t(px), uint32_t(py));
                const float o = ring[size_t(y) * m.w + x], a = m.a[size_t(y) * m.w + x];
                if (o > 0.0f)
                    over(p, outline.r, outline.g, outline.b, o, float(maxAlpha));
                if (a > 0.0f)
                {
                    const float t = std::clamp(float(y - m.capTop) / float(std::max(1, m.capBottom - m.capTop)), 0.0f, 1.0f);
                    over(p, fillTop.r + (fillBottom.r - fillTop.r) * t, fillTop.g + (fillBottom.g - fillTop.g) * t,
                         fillTop.b + (fillBottom.b - fillTop.b) * t, a, float(maxAlpha));
                }
            }
        // Rules: same outer ends, inner ends moved to keep the original gap to the text.
        const int textLeft = left + pad - int(thick), textRight = left + m.w - pad + int(thick);
        for (const Rule &r : saved)
        {
            const bool isLeft = r.box.x1 < textBox.x0;
            const int gapOrig = isLeft ? int(textBox.x0) - int(r.box.x1) : int(r.box.x0) - int(textBox.x1);
            int x0 = int(r.box.x0), x1 = int(r.box.x1);
            if (isLeft)
                x1 = textLeft - gapOrig;
            else
                x0 = textRight + gapOrig;
            const int cap = int(r.box.height()); // end caps: one band height from each end
            const int len = x1 - x0 + 1;
            if (len < 2 * cap + 8)
                continue; // no room: the rule is left out
            const int srcW = int(r.box.width());
            for (uint32_t y = 0; y < r.box.height(); ++y)
                for (int x = 0; x < len; ++x)
                {
                    int sx;
                    if (x < cap)
                        sx = x;
                    else if (x >= len - cap)
                        sx = srcW - (len - x);
                    else
                        sx = srcW / 2;
                    std::memcpy(pic.at(uint32_t(x0 + x), r.box.y0 + y), r.px.data() + (size_t(y) * srcW + sx) * 4u, 4);
                }
        }
        std::fprintf(stderr, "[TITLE] max alpha %u\n", maxAlpha);
        std::fprintf(stderr, "[TITLE] fill top %.0f,%.0f,%.0f bottom %.0f,%.0f,%.0f outline %.0f,%.0f,%.0f\n", fillTop.r, fillTop.g,
                     fillTop.b, fillBottom.r, fillBottom.g, fillBottom.b, outline.r, outline.g, outline.b);
        std::fprintf(stderr, "[TITLE] subtitle \"%s\": band y %u-%u, letters x %u-%u y %u-%u, outline %.0f px, font %s at %d px, width %d (condensed %.2f)\n",
                     text.c_str(), band0, band1, textBox.x0, textBox.x1, textBox.y0, textBox.y1, thick, font.c_str(), size, m.w - 2 * pad, condense);
        return true;
    }
}

// For the HD replacement loader (runtime/suikoden5_pgs.cpp): when `path` is the pack's title
// logo and the subtitle is enabled, the rewritten image as BGRA8 (B8G8R8A8 for Vulkan).
bool suikodenTitleLogoImage(const std::filesystem::path &path, std::vector<uint8_t> &bgra, uint32_t &width, uint32_t &height)
{
    if (path.filename().string().rfind(kTitleLogo, 0) != 0)
        return false;
    const char *setting = suikodenSwitch(suikoden_switch::TITLE_SUBTITLE);
    if (setting && std::strcmp(setting, "0") == 0)
        return false;
    const std::string text = setting && *setting ? setting : "FALENA REBORN";
    std::ifstream file(path, std::ios::binary);
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (data.size() < 128 || std::memcmp(data.data(), "DDS ", 4) != 0 || std::memcmp(data.data() + 84, "DXT5", 4) != 0)
        return false;
    Picture pic;
    std::memcpy(&pic.h, data.data() + 12, 4);
    std::memcpy(&pic.w, data.data() + 16, 4);
    if (!decodeBc3(data.data() + 128, data.size() - 128, pic) || !rewrite(pic, text))
        return false;
    width = pic.w;
    height = pic.h;
    bgra = std::move(pic.px);
    for (size_t i = 0; i < bgra.size(); i += 4)
        std::swap(bgra[i], bgra[i + 2]);
    return true;
}
