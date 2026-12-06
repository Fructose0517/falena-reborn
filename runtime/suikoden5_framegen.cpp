// Frame generation for high-refresh displays (DEVLOG "Frame generation"), opt-in with
// SUIKODEN_FRAMEGEN=1 or F7 in the window.
//
// The game draws 30 (or, with SUIKODEN_FPS60, 60) pictures per second; a 120/144 Hz
// window shows each one several times. Here the window instead shows in-between pictures:
// for each new game picture B (with A the one before) the GPU estimates motion from A to B
// by hierarchical block matching on luma (1/16, 1/8, 1/4 and 1/2 resolution, a zero-motion
// bias that keeps the HUD and text still), and each display refresh warps A forward and B
// backward to the refresh's time between them. Where the two warps disagree (occlusions,
// effects) the nearer picture is used; on a scene cut (poor match everywhere) B is shown as
// is. Costs one game picture of latency (33 ms at 30 fps, 17 ms at 60 fps).
//
// SUIKODEN_FRAMEGEN_TEST=FLIP (with SUIKODEN_VRAM_DUMP_DIR, best with SUIKODEN_FPS60=1):
// pictures FLIP and FLIP+2 are interpolated at the midpoint and compared with the real
// picture FLIP+1 and with a plain 50% blend (PSNR printed, PNGs written).
#include "suikoden5_switch.h"
#include "raylib.h"
#include "rlgl.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

extern std::mutex g_suikodenToastMutex; // runtime/suikoden5_savestate.cpp
extern std::string g_suikodenToast;
extern std::atomic<int64_t> g_suikodenToastUntilMs;
bool suikodenUpscaleDraw(Texture2D src, Rectangle srcRect, Rectangle dstRect); // runtime/suikoden5_upscale.cpp
void suikodenColourDraw(Texture2D tex, Rectangle src, Rectangle dst);           // runtime/suikoden5_colour.cpp
bool suikodenPgsTakeMid(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, int index, int &count); // runtime/suikoden5_pgs.cpp
void suikodenPgsSetInterpolation(bool on);
bool suikodenVrrOn(); // runtime/suikoden5_profiler.cpp
void suikodenPgsSetInterpolationCount(int count);
bool suikodenPgsMidReady(int index);
void suikodenPgsMidStaticCells(uint64_t *out); // runtime/suikoden5_pgs.cpp
int suikodenPgsMidSpan();
uint64_t suikodenPgsTakenTick();
void suikodenPgsSetMidTarget(uint32_t width, uint32_t height);

namespace
{
    double nowSeconds()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void toast(const std::string &text)
    {
        {
            std::lock_guard<std::mutex> lock(g_suikodenToastMutex);
            g_suikodenToast = text;
        }
        g_suikodenToastUntilMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count() + 2500,
                                     std::memory_order_release);
    }

    // Every pass writes the texel whose sampling position (image coordinates, origin at the
    // top-left, as for uploaded textures) is p; raylib render textures are stored upside
    // down, hence the flip.
    const char *kHeader = R"(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
vec2 P() { return vec2(fragTexCoord.x, 1.0 - fragTexCoord.y); }
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
)";

    // Copy of a picture (the previous game picture is kept in a render texture).
    const char *kCopy = R"(
void main() { finalColor = vec4(texture(texture0, P()).rgb, 1.0); }
)";

    // Luma at half the size of the input (2x2 box). The first level reads colour.
    const char *kDown = R"(
uniform vec2 srcTexel; // 1 / input size
uniform int fromColor;
float L(vec2 q) { vec4 c = texture(texture0, q); return fromColor != 0 ? luma(c.rgb) : c.r; }
void main()
{
    vec2 p = P();
    vec2 o = 0.5 * srcTexel;
    float l = 0.25 * (L(p + vec2(-o.x, -o.y)) + L(p + vec2(o.x, -o.y)) + L(p + vec2(-o.x, o.y)) + L(p + vec2(o.x, o.y)));
    finalColor = vec4(l, l, l, 1.0);
}
)";

    // Block matching at one pyramid level. Flow = displacement in full-resolution pixels
    // from A to B (B(p) ~ A(p - v)). Coarse level: search +-range texels around zero;
    // finer levels: around the upsampled coarser flow.
    const char *kMatch = R"(
uniform sampler2D lumA;
uniform sampler2D lumB;
uniform sampler2D coarse;   // previous level's flow (unused at the coarsest)
uniform int hasCoarse;
uniform vec2 texel;         // 1 / level size
uniform float pixelsPerTexel; // full-resolution pixels per level texel
uniform int range;
uniform vec2 fullSize;      // full-resolution size in pixels
void main()
{
    vec2 p = P();
    vec2 base = hasCoarse != 0 ? texture(coarse, p).xy : vec2(0.0);
    vec2 baseT = base / pixelsPerTexel; // in level texels
    float bestCost = 1e9;
    vec2 best = base;
    float zeroCost = 0.0;
    for (int dy = -range; dy <= range; ++dy)
        for (int dx = -range; dx <= range; ++dx)
        {
            vec2 d = baseT + vec2(dx, dy);
            float cost = 0.0;
            for (int oy = -1; oy <= 1; ++oy)
                for (int ox = -1; ox <= 1; ++ox)
                {
                    vec2 q = p + vec2(ox, oy) * texel;
                    cost += abs(texture(lumB, q).r - texture(lumA, q - d * texel).r);
                }
            // Prefer small motion (still HUD, text, flat areas): 1% of a luma step per texel.
            float vfull = length(d) * pixelsPerTexel;
            cost += 0.0004 * vfull;
            if (cost < bestCost)
            {
                bestCost = cost;
                best = d * pixelsPerTexel;
            }
        }
    // Plain zero motion wins ties.
    for (int oy = -1; oy <= 1; ++oy)
        for (int ox = -1; ox <= 1; ++ox)
        {
            vec2 q = p + vec2(ox, oy) * texel;
            zeroCost += abs(texture(lumB, q).r - texture(lumA, q).r);
        }
    if (zeroCost <= bestCost + 0.002)
    {
        best = vec2(0.0);
        bestCost = zeroCost;
    }
    finalColor = vec4(best, bestCost / 9.0, 1.0);
}
)";

    // 3x3 median of the flow (each component), removing isolated wrong vectors.
    const char *kMedian = R"(
uniform vec2 texel;
float med9(float a[9])
{
    for (int i = 0; i < 9; ++i)
        for (int j = i + 1; j < 9; ++j)
            if (a[j] < a[i]) { float t = a[i]; a[i] = a[j]; a[j] = t; }
    return a[4];
}
void main()
{
    vec2 p = P();
    float xs[9], ys[9];
    int k = 0;
    for (int oy = -1; oy <= 1; ++oy)
        for (int ox = -1; ox <= 1; ++ox)
        {
            vec4 f = texture(texture0, p + vec2(ox, oy) * texel);
            xs[k] = f.x; ys[k] = f.y; ++k;
        }
    finalColor = vec4(med9(xs), med9(ys), texture(texture0, p).z, 1.0);
}
)";

    // The in-between picture at time s (0 = A, 1 = B).
    const char *kWarp = R"(
uniform sampler2D picA;
uniform sampler2D flow;
uniform float s;
uniform vec2 fullTexel; // 1 / full size
void main()
{
    vec2 p = P();
    vec2 v = texture(flow, p).xy * fullTexel;
    vec3 a = texture(picA, p - s * v).rgb;
    vec3 b = texture(texture0, p + (1.0 - s) * v).rgb;
    vec3 c = mix(a, b, s);
    // Where the two warps disagree, take the nearer picture's warp alone.
    float disagree = abs(luma(a) - luma(b));
    vec3 nearer = s < 0.5 ? a : b;
    float w = smoothstep(0.08, 0.2, disagree);
    finalColor = vec4(mix(c, nearer, w), 1.0);
}
)";

    // Plain blend, for the test only.
    const char *kBlend = R"(
uniform sampler2D picA;
uniform float s;
void main() { vec2 p = P(); finalColor = vec4(mix(texture(picA, p).rgb, texture(texture0, p).rgb, s), 1.0); }
)";

    struct Target
    {
        RenderTexture2D rt{};
        int w = 0, h = 0;
    };

    // A render target with a 16-bit float colour texture (flow) or RGBA8 (pictures, luma).
    void ensure(Target &t, int w, int h, bool floatFormat, bool linear)
    {
        if (t.rt.id != 0 && t.w == w && t.h == h)
            return;
        if (t.rt.id != 0)
            UnloadRenderTexture(t.rt);
        if (!floatFormat)
            t.rt = LoadRenderTexture(w, h);
        else
        {
            RenderTexture2D rt{};
            rt.id = rlLoadFramebuffer();
            rlEnableFramebuffer(rt.id);
            rt.texture.id = rlLoadTexture(nullptr, w, h, RL_PIXELFORMAT_UNCOMPRESSED_R16G16B16A16, 1);
            rt.texture.width = w;
            rt.texture.height = h;
            rt.texture.format = PIXELFORMAT_UNCOMPRESSED_R16G16B16A16;
            rt.texture.mipmaps = 1;
            rlFramebufferAttach(rt.id, rt.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
            rlFramebufferComplete(rt.id);
            rlDisableFramebuffer();
            t.rt = rt;
        }
        SetTextureFilter(t.rt.texture, linear ? TEXTURE_FILTER_BILINEAR : TEXTURE_FILTER_POINT);
        SetTextureWrap(t.rt.texture, TEXTURE_WRAP_CLAMP);
        t.w = w;
        t.h = h;
    }

    struct FrameGen
    {
        bool tried = false, ok = false, enabled = false;
        Shader copy{}, down{}, match{}, median{}, warp{}, blend{};
        Target prev;           // previous game picture (A), colour
        Target lum[2][4];      // luma pyramids (1/2 .. 1/16) for A and B
        int lumCur = 0;        // which pyramid is B's
        bool lumValid[2] = {false, false};
        Target flowL[4], flowMed;
        Target out;
        bool flowValid = false, cut = false;
        double arrive = 0.0, interval = 1.0 / 30.0;
        uint64_t lastFlip = ~0ull;
        bool havePrev = false;
        int width = 0, height = 0;
        // SUIKODEN_FRAMEGEN=geometry (DEVLOG "Frame interpolation from GS packets"): the
        // in-between picture is drawn by a second paraLLEl-GS instance from the game's own
        // geometry (runtime/suikoden5_interp.cpp) and shown for the second half of each frame.
        bool geometry = false;
        bool newFlip = false;
        Texture2D midTex{};
        bool midValid = false;
        int midIndex = -1, midCount = 1; // the in-between picture in midTex, of midCount per frame
        double holdUntil = 0.0;          // keep showing midTex (the previous frame's last) until then
        // Pacing (DEVLOG "Frame interpolation: even pacing below 60 fps"): the game's nominal frame
        // time, from the shortest recent frame times in whole VBlanks, so a frame that runs long
        // does not stretch the schedule of the next ones.
        double period = 1.0 / 60.0;
        double recent[16] = {};
        int recentCount = 0, recentAt = 0;
        bool realShown = false; // the new frame has had its refresh
        // VBlank at which the frame was first shown, and the VBlanks of game time the in-between
        // pictures after it cover (the game moves by elapsed VBlanks); the previous frame's too.
        uint64_t arriveTick = 0, prevArriveTick = 0;
        int span = 0, prevSpan = 0, prevCount = 1;
        std::vector<uint8_t> midPixels;
        uint64_t midCells[18] = {}; // static 2D cells of the in-between picture in midTex
        double arrivalSum = 0.0;
        int arrivals = 0, arrivalLate = 0, frames = 0;
    };
    FrameGen g_fg;
    void showTimes(int kind, double now, double value); // SUIKODEN_SHOW_TIMES, below
    // SUIKODEN_INTERP_PACING=old: the schedule before 2026-12-01 (smoothed frame time), for comparison.
    bool oldPacing()
    {
        static const bool v = [] { const char *s = suikodenSwitch(suikoden_switch::INTERP_PACING); return s && std::strcmp(s, "old") == 0; }();
        return v;
    }
    // Delay of the in-between schedule, in frames, when there are several per frame (they are
    // made one after another, about 0.3/0.57/0.84 of the frame for three: multi-menu-1302).
    const double kMultiDelay = [] {
        const char *v = suikodenSwitch(suikoden_switch::INTERP_DELAY);
        return v && v[0] ? std::clamp(std::atof(v), 0.0, 0.25) : 0.0;
    }();

    Shader load(const char *body)
    {
        const std::string src = std::string(kHeader) + body;
        return LoadShaderFromMemory(nullptr, src.c_str());
    }

    void init()
    {
        g_fg.tried = true;
        const char *v = suikodenSwitch(suikoden_switch::FRAMEGEN);
        g_fg.geometry = v && (std::strcmp(v, "geometry") == 0 || std::strcmp(v, "2") == 0);
        g_fg.enabled = v && (v[0] == '1' || g_fg.geometry);
        // Variable refresh shows each game picture as it comes; in-between pictures need a fixed
        // refresh (DEVLOG "Variable refresh").
        if (suikodenVrrOn())
            g_fg.enabled = false;
        g_fg.copy = load(kCopy);
        g_fg.down = load(kDown);
        g_fg.match = load(kMatch);
        g_fg.median = load(kMedian);
        g_fg.warp = load(kWarp);
        g_fg.blend = load(kBlend);
        g_fg.ok = IsShaderValid(g_fg.copy) && IsShaderValid(g_fg.down) && IsShaderValid(g_fg.match) &&
                  IsShaderValid(g_fg.median) && IsShaderValid(g_fg.warp) && IsShaderValid(g_fg.blend);
        if (g_fg.geometry)
            g_fg.ok = true; // no shaders needed
        std::fprintf(stderr, "[FRAMEGEN] %s%s\n", !g_fg.ok ? "shaders failed to compile; off" : g_fg.enabled ? "on" : "available (F7)",
                     g_fg.geometry ? " (geometry: interpolated from GS packets)" : "");
        if (!g_fg.ok)
            g_fg.enabled = false;
        suikodenPgsSetInterpolation(g_fg.enabled && g_fg.geometry);
    }

    // Draws a full-target quad with texture0 = src into target t using shader sh.
    void pass(Target &t, Shader sh, Texture2D src)
    {
        BeginTextureMode(t.rt);
        BeginShaderMode(sh);
        DrawTexturePro(src, Rectangle{0.0f, 0.0f, static_cast<float>(src.width), static_cast<float>(src.height)},
                       Rectangle{0.0f, 0.0f, static_cast<float>(t.w), static_cast<float>(t.h)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        EndShaderMode();
        EndTextureMode();
    }

    void setF(Shader sh, const char *name, float v) { SetShaderValue(sh, GetShaderLocation(sh, name), &v, SHADER_UNIFORM_FLOAT); }
    void setI(Shader sh, const char *name, int v) { SetShaderValue(sh, GetShaderLocation(sh, name), &v, SHADER_UNIFORM_INT); }
    void setV2(Shader sh, const char *name, float x, float y)
    {
        const float v[2] = {x, y};
        SetShaderValue(sh, GetShaderLocation(sh, name), v, SHADER_UNIFORM_VEC2);
    }
    void setTex(Shader sh, const char *name, Texture2D t) { SetShaderValueTexture(sh, GetShaderLocation(sh, name), t); }

    // Luma pyramid of the picture into slot k.
    void pyramid(int k, Texture2D pic)
    {
        int w = pic.width, h = pic.height;
        for (int level = 0; level < 4; ++level)
        {
            const Texture2D input = level == 0 ? pic : g_fg.lum[k][level - 1].rt.texture;
            w = std::max(1, w / 2);
            h = std::max(1, h / 2);
            ensure(g_fg.lum[k][level], w, h, false, true);
            BeginTextureMode(g_fg.lum[k][level].rt);
            BeginShaderMode(g_fg.down);
            setV2(g_fg.down, "srcTexel", 1.0f / input.width, 1.0f / input.height);
            setI(g_fg.down, "fromColor", level == 0 ? 1 : 0);
            DrawTexturePro(input, Rectangle{0.0f, 0.0f, static_cast<float>(input.width), static_cast<float>(input.height)},
                           Rectangle{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
            EndShaderMode();
            EndTextureMode();
        }
        g_fg.lumValid[k] = true;
    }

    // Motion from A (pyramid 1 - lumCur) to B (pyramid lumCur), coarse to fine.
    void estimate()
    {
        const int a = 1 - g_fg.lumCur, b = g_fg.lumCur;
        const float fullW = static_cast<float>(g_fg.width), fullH = static_cast<float>(g_fg.height);
        for (int level = 3; level >= 0; --level)
        {
            Target &la = g_fg.lum[a][level], &lb = g_fg.lum[b][level];
            ensure(g_fg.flowL[level], lb.w, lb.h, true, true);
            BeginTextureMode(g_fg.flowL[level].rt);
            BeginShaderMode(g_fg.match);
            setTex(g_fg.match, "lumA", la.rt.texture);
            setTex(g_fg.match, "lumB", lb.rt.texture);
            setI(g_fg.match, "hasCoarse", level < 3 ? 1 : 0);
            if (level < 3)
                setTex(g_fg.match, "coarse", g_fg.flowL[level + 1].rt.texture);
            setV2(g_fg.match, "texel", 1.0f / lb.w, 1.0f / lb.h);
            setF(g_fg.match, "pixelsPerTexel", fullW / lb.w);
            setI(g_fg.match, "range", level == 3 ? 4 : (level == 0 ? 1 : 2));
            setV2(g_fg.match, "fullSize", fullW, fullH);
            DrawTexturePro(lb.rt.texture, Rectangle{0.0f, 0.0f, static_cast<float>(lb.w), static_cast<float>(lb.h)},
                           Rectangle{0.0f, 0.0f, static_cast<float>(lb.w), static_cast<float>(lb.h)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
            EndShaderMode();
            EndTextureMode();
        }
        Target &f0 = g_fg.flowL[0];
        ensure(g_fg.flowMed, f0.w, f0.h, true, true);
        BeginTextureMode(g_fg.flowMed.rt);
        BeginShaderMode(g_fg.median);
        setV2(g_fg.median, "texel", 1.0f / f0.w, 1.0f / f0.h);
        DrawTexturePro(f0.rt.texture, Rectangle{0.0f, 0.0f, static_cast<float>(f0.w), static_cast<float>(f0.h)},
                       Rectangle{0.0f, 0.0f, static_cast<float>(f0.w), static_cast<float>(f0.h)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        EndShaderMode();
        EndTextureMode();
        // Scene cut: the coarse match is poor on average.
        Image img = LoadImageFromTexture(g_fg.flowL[3].rt.texture);
        double sum = 0.0;
        int n = 0;
        if (img.data && img.format == PIXELFORMAT_UNCOMPRESSED_R16G16B16A16)
        {
            const uint16_t *px = static_cast<const uint16_t *>(img.data);
            for (int i = 0; i < img.width * img.height; ++i, ++n)
            {
                // half float to float (cost channel z)
                const uint16_t hbits = px[i * 4 + 2];
                const int e = (hbits >> 10) & 31, m = hbits & 1023;
                sum += e == 0 ? m / 16777216.0 : std::ldexp(1.0 + m / 1024.0, e - 15);
            }
        }
        UnloadImage(img);
        g_fg.cut = n > 0 && sum / n > 0.12;
        g_fg.flowValid = true;
    }

    // Writes the in-between picture at time s into g_fg.out.
    void render(Texture2D cur, float s, Shader sh)
    {
        ensure(g_fg.out, cur.width, cur.height, false, true);
        BeginTextureMode(g_fg.out.rt);
        BeginShaderMode(sh);
        setTex(sh, "picA", g_fg.prev.rt.texture);
        if (sh.id == g_fg.warp.id)
            setTex(sh, "flow", g_fg.flowMed.rt.texture);
        setF(sh, "s", s);
        setV2(sh, "fullTexel", 1.0f / cur.width, 1.0f / cur.height);
        DrawTexturePro(cur, Rectangle{0.0f, 0.0f, static_cast<float>(cur.width), static_cast<float>(cur.height)},
                       Rectangle{0.0f, 0.0f, static_cast<float>(cur.width), static_cast<float>(cur.height)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        EndShaderMode();
        EndTextureMode();
    }

    // ---- test: interpolate FLIP and FLIP+2 at 0.5, compare with FLIP+1 -------------------
    struct Test
    {
        uint64_t at = 0;
        std::string dir;
        Image truth{};
        int stage = 0; // 4: done
    };
    Test g_test;

    double psnr(const Image &x, const Image &y)
    {
        if (!x.data || !y.data || x.width != y.width || x.height != y.height)
            return 0.0;
        const uint8_t *a = static_cast<const uint8_t *>(x.data), *b = static_cast<const uint8_t *>(y.data);
        double se = 0.0;
        const size_t n = size_t(x.width) * x.height;
        for (size_t i = 0; i < n; ++i)
            for (int c = 0; c < 3; ++c)
            {
                const double d = double(a[i * 4 + c]) - double(b[i * 4 + c]);
                se += d * d;
            }
        const double mse = se / (n * 3.0);
        return mse <= 0.0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
    }

    Image readUpright(Texture2D t, bool renderTarget)
    {
        (void)renderTarget; // our passes store render targets upright (see P())
        Image img = LoadImageFromTexture(t);
        ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        return img;
    }
}

// Called by the window before it overwrites the GPU picture texture with a newly taken one.
// flip: the game frame of the new picture.
void suikodenFramegenBeforeUpdate(Texture2D cur, uint64_t flip)
{
    if (!g_fg.tried)
        init();
    if (!g_fg.ok || flip == g_fg.lastFlip)
        return;
    static const bool testOn = [] {
        const char *a = suikodenSwitch(suikoden_switch::FRAMEGEN_TEST);
        const char *d = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (a && a[0] && d && d[0])
        {
            g_test.at = std::strtoull(a, nullptr, 10);
            g_test.dir = d;
            return true;
        }
        return false;
    }();
    if (!g_fg.enabled && !testOn)
    {
        if (flip != g_fg.lastFlip)
        {
            g_fg.arriveTick = suikodenPgsTakenTick();
            showTimes(1, nowSeconds(), double(flip));
        }
        g_fg.lastFlip = flip;
        g_fg.havePrev = false;
        return;
    }
    if (g_fg.geometry)
    {
        // Only the arrival time and interval are needed; the picture comes from paraLLEl-GS.
        g_fg.lastFlip = flip;
        const double t = nowSeconds();
        if (g_fg.arrive > 0.0)
        {
            const double d = std::clamp(t - g_fg.arrive, 1.0 / 240.0, 1.0 / 10.0);
            g_fg.interval = 0.8 * g_fg.interval + 0.2 * d;
            g_fg.recent[g_fg.recentAt] = std::clamp(t - g_fg.arrive, 1.0 / 240.0, 0.5);
            g_fg.recentAt = (g_fg.recentAt + 1) % 16;
            g_fg.recentCount = std::min(g_fg.recentCount + 1, 16);
            double sorted[16];
            std::copy(g_fg.recent, g_fg.recent + g_fg.recentCount, sorted);
            std::sort(sorted, sorted + g_fg.recentCount);
            constexpr double kVBlank = 1001.0 / 60000.0;
            const double shortest = sorted[g_fg.recentCount / 4]; // 25th percentile
            g_fg.period = std::max(1.0, std::round(shortest / kVBlank)) * kVBlank;
        }
        g_fg.realShown = false;
        g_fg.prevArriveTick = g_fg.arriveTick;
        g_fg.prevSpan = g_fg.span;
        g_fg.prevCount = g_fg.midCount;
        g_fg.arriveTick = suikodenPgsTakenTick();
        g_fg.span = 0;
        // With several in-between pictures the schedule is delayed by a fraction of the frame
        // (they are made one after another): the last one of the previous frame stays until then.
        g_fg.holdUntil = 0.0;
        if (g_fg.midValid && g_fg.midCount > 1 && g_fg.midIndex == g_fg.midCount - 1)
            g_fg.holdUntil = t + kMultiDelay * g_fg.interval;
        g_fg.arrive = t;
        showTimes(1, t, double(flip));
        g_fg.newFlip = true;
        g_fg.midValid = false;
        g_fg.midIndex = -1;
        ++g_fg.frames;
        return;
    }
    // The texture still holds the previous picture: keep it as A.
    if (cur.id != 0 && g_fg.lastFlip != ~0ull)
    {
        ensure(g_fg.prev, cur.width, cur.height, false, true);
        pass(g_fg.prev, g_fg.copy, cur);
        g_fg.havePrev = true;
    }
    g_fg.lastFlip = flip;
    const double t = nowSeconds();
    if (g_fg.arrive > 0.0)
    {
        const double d = std::clamp(t - g_fg.arrive, 1.0 / 240.0, 1.0 / 10.0);
        g_fg.interval = 0.8 * g_fg.interval + 0.2 * d;
    }
    g_fg.arrive = t;
    g_fg.flowValid = false;
}

// Called after the texture holds the new picture (same frame as the call above).
void suikodenFramegenAfterUpdate(Texture2D cur, uint64_t)
{
    if (!g_fg.ok || !g_fg.enabled)
        return;
    if (g_fg.geometry)
        return; // the in-between picture is fetched while the frame is shown (suikodenFramegenDraw)
    if (g_fg.flowValid || !g_fg.havePrev)
        return;
    if (cur.width != g_fg.prev.w || cur.height != g_fg.prev.h)
    {
        g_fg.havePrev = false;
        return;
    }
    g_fg.width = cur.width;
    g_fg.height = cur.height;
    g_fg.lumCur = 1 - g_fg.lumCur;
    if (!g_fg.lumValid[1 - g_fg.lumCur])
        pyramid(1 - g_fg.lumCur, g_fg.prev.rt.texture);
    pyramid(g_fg.lumCur, cur);
    estimate();
}

namespace
{
    // Geometry mode: fetches the in-between picture after the current frame once it is read back.
    bool takeMid(int index, int &count)
    {
        uint32_t w = 0, h = 0;
        if (!suikodenPgsTakeMid(g_fg.midPixels, w, h, index, count) || w == 0u || h == 0u)
            return false;
        for (size_t i = 3; i < g_fg.midPixels.size(); i += 4)
            g_fg.midPixels[i] = 0xFF; // the scanout's alpha is not opacity
        if (g_fg.midTex.id == 0 || g_fg.midTex.width != int(w) || g_fg.midTex.height != int(h))
        {
            if (g_fg.midTex.id != 0)
                UnloadTexture(g_fg.midTex);
            Image image = GenImageColor(int(w), int(h), BLACK);
            g_fg.midTex = LoadTextureFromImage(image);
            UnloadImage(image);
            SetTextureFilter(g_fg.midTex, TEXTURE_FILTER_BILINEAR);
        }
        UpdateTexture(g_fg.midTex, g_fg.midPixels.data());
        suikodenPgsMidStaticCells(g_fg.midCells);
        return true;
    }

    // Distinct pictures shown per second (F3 overlay): game frames plus in-between pictures.
    std::atomic<float> g_shownRate{0.0f};
    std::atomic<double> g_shownStamp{0.0}; // when g_shownRate was last updated
    double g_gapSum = 0.0, g_gapSq = 0.0, g_gapMax = 0.0;
    int g_gaps = 0;
    uint64_t g_shownLast = ~0ull, g_shownCount = 0, g_shownSerial = 0;
    double g_shownSince = 0.0;

    // SUIKODEN_SHOW_DUMP=START,SECONDS (host seconds after the first window picture; needs
    // SUIKODEN_VRAM_DUMP_DIR): every picture the window shows in that span, as 640-wide PPMs
    // (show/NNNNN-fFLIP-K.ppm, K = 0 real frame, 1-3 in-between picture) plus show.txt with the
    // host time of each change. Kept in memory and written after the span, so the timing of the
    // shown pictures is not disturbed by file writes.
    Texture2D g_dumpCur{};
    struct ShownDump
    {
        bool tried = false, on = false, done = false;
        double start = 0.0, span = 0.0, origin = 0.0;
        std::string dir;
        struct Pic
        {
            double t;
            uint64_t id;
            uint32_t w, h;
            std::vector<uint8_t> rgb;
        };
        std::vector<Pic> pics;
    } g_dump;

    // SUIKODEN_SHOW_DUMP_CROP=X,Y,W,H (fractions of the picture): keep that region at full
    // resolution instead of the 640-wide picture (thin lines vanish when shrunk).
    void shrinkRgb(const uint8_t *rgba, uint32_t w, uint32_t h, std::vector<uint8_t> &rgb, uint32_t &ow, uint32_t &oh)
    {
        static const std::array<double, 4> crop = [] {
            std::array<double, 4> c{0.0, 0.0, 0.0, 0.0};
            if (const char *v = suikodenSwitch(suikoden_switch::SHOW_DUMP_CROP); v[0])
                std::sscanf(v, "%lf,%lf,%lf,%lf", &c[0], &c[1], &c[2], &c[3]);
            return c;
        }();
        if (crop[2] > 0.0 && crop[3] > 0.0)
        {
            const uint32_t x0 = uint32_t(std::clamp(crop[0], 0.0, 1.0) * w), y0 = uint32_t(std::clamp(crop[1], 0.0, 1.0) * h);
            ow = std::min(w - x0, uint32_t(crop[2] * w));
            oh = std::min(h - y0, uint32_t(crop[3] * h));
            rgb.resize(size_t(ow) * oh * 3u);
            for (uint32_t y = 0; y < oh; ++y)
                for (uint32_t x = 0; x < ow; ++x)
                {
                    const uint8_t *src = rgba + (size_t(y0 + y) * w + (x0 + x)) * 4u;
                    uint8_t *dst = &rgb[(size_t(y) * ow + x) * 3u];
                    dst[0] = src[0];
                    dst[1] = src[1];
                    dst[2] = src[2];
                }
            return;
        }
        const uint32_t step = std::max(1u, w / 640u);
        ow = w / step;
        oh = h / step;
        rgb.resize(size_t(ow) * oh * 3u);
        for (uint32_t y = 0; y < oh; ++y)
            for (uint32_t x = 0; x < ow; ++x)
            {
                unsigned sum[3] = {};
                for (uint32_t dy = 0; dy < step; ++dy)
                    for (uint32_t dx = 0; dx < step; ++dx)
                    {
                        const uint8_t *s = rgba + (size_t(y * step + dy) * w + (x * step + dx)) * 4u;
                        for (int c = 0; c < 3; ++c)
                            sum[c] += s[c];
                    }
                for (int c = 0; c < 3; ++c)
                    rgb[(size_t(y) * ow + x) * 3u + c] = uint8_t(sum[c] / (step * step));
            }
    }

    float midShiftY(); // defined below (window draw of in-between pictures)

    void dumpShown(uint64_t id, double now)
    {
        if (!g_dump.tried)
        {
            g_dump.tried = true;
            const char *v = suikodenSwitch(suikoden_switch::SHOW_DUMP);
            const char *d = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
            if (v && v[0] && d && d[0])
            {
                g_dump.on = std::sscanf(v, "%lf,%lf", &g_dump.start, &g_dump.span) == 2;
                g_dump.dir = d;
                g_dump.origin = now;
            }
        }
        if (!g_dump.on || g_dump.done)
            return;
        const double at = now - g_dump.origin;
        if (at < g_dump.start)
            return;
        if (at > g_dump.start + g_dump.span)
        {
            g_dump.done = true;
            std::FILE *log = std::fopen((g_dump.dir + "/show.txt").c_str(), "w");
            for (size_t i = 0; i < g_dump.pics.size(); ++i)
            {
                const auto &p = g_dump.pics[i];
                char name[96];
                std::snprintf(name, sizeof name, "show-%05zu-f%llu-%u.ppm", i, (unsigned long long)(p.id >> 2), unsigned(p.id & 3u));
                if (log)
                    std::fprintf(log, "%zu %.2f %llu %u %s\n", i, (p.t - g_dump.origin - g_dump.start) * 1000.0,
                                 (unsigned long long)(p.id >> 2), unsigned(p.id & 3u), name);
                if (std::FILE *f = std::fopen((g_dump.dir + "/" + name).c_str(), "wb"))
                {
                    std::fprintf(f, "P6\n%u %u\n255\n", p.w, p.h);
                    std::fwrite(p.rgb.data(), 1, p.rgb.size(), f);
                    std::fclose(f);
                }
            }
            if (log)
                std::fclose(log);
            std::fprintf(stderr, "[SHOWDUMP] %zu pictures written\n", g_dump.pics.size());
            g_dump.pics.clear();
            g_dump.pics.shrink_to_fit();
            return;
        }
        ShownDump::Pic pic{now, id, 0, 0, {}};
        // SUIKODEN_SHOW_DUMP_AS_SHOWN=1: in-between pictures as the window draws them (half-line
        // shift, real frame over the static 2D cells), at their own resolution.
        static const bool asShown = [] { const char *v = suikodenSwitch(suikoden_switch::SHOW_DUMP_AS_SHOWN); return v && v[0] == '1'; }();
        if ((id >> 63) == 0 && (id & 3u) != 0u && !g_fg.midPixels.empty() && g_fg.midTex.id != 0 && asShown && g_dumpCur.id != 0)
        {
            const uint32_t w = uint32_t(g_fg.midTex.width), h = uint32_t(g_fg.midTex.height);
            std::vector<uint8_t> comp(size_t(w) * h * 4u);
            const int shift = int(std::lround(midShiftY()));
            for (uint32_t y = 0; y < h; ++y)
            {
                const uint32_t sy = uint32_t(std::clamp(int(y) + shift, 0, int(h) - 1));
                std::memcpy(&comp[size_t(y) * w * 4u], &g_fg.midPixels[size_t(sy) * w * 4u], size_t(w) * 4u);
            }
            Image img = LoadImageFromTexture(g_dumpCur);
            ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
            const auto *real = static_cast<const uint8_t *>(img.data);
            const uint32_t fx = std::max(1u, uint32_t(img.width) / w), fy = std::max(1u, uint32_t(img.height) / h);
            for (int bit = 0; bit < 40 * 28; ++bit)
            {
                if (!((g_fg.midCells[bit / 64] >> (bit % 64)) & 1u))
                    continue;
                const uint32_t cx = uint32_t(bit % 40), cy = uint32_t(bit / 40);
                const uint32_t x0 = cx * w / 40u, x1 = (cx + 1u) * w / 40u, y0 = cy * h / 28u, y1 = (cy + 1u) * h / 28u;
                for (uint32_t y = y0; y < y1; ++y)
                    for (uint32_t x = x0; x < x1; ++x)
                        for (int c = 0; c < 3; ++c)
                        {
                            unsigned sum = 0;
                            for (uint32_t dy = 0; dy < fy; ++dy)
                                for (uint32_t dx = 0; dx < fx; ++dx)
                                    sum += real[(size_t(y * fy + dy) * uint32_t(img.width) + (x * fx + dx)) * 4u + c];
                            comp[(size_t(y) * w + x) * 4u + c] = uint8_t(sum / (fx * fy));
                        }
            }
            UnloadImage(img);
            shrinkRgb(comp.data(), w, h, pic.rgb, pic.w, pic.h);
        }
        else if ((id >> 63) == 0 && (id & 3u) != 0u && !g_fg.midPixels.empty() && g_fg.midTex.id != 0)
            shrinkRgb(g_fg.midPixels.data(), uint32_t(g_fg.midTex.width), uint32_t(g_fg.midTex.height), pic.rgb, pic.w, pic.h);
        else if (g_dumpCur.id != 0)
        {
            Image img = LoadImageFromTexture(g_dumpCur);
            ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
            shrinkRgb(static_cast<const uint8_t *>(img.data), uint32_t(img.width), uint32_t(img.height), pic.rgb, pic.w, pic.h);
            UnloadImage(img);
        }
        if (!pic.rgb.empty())
            g_dump.pics.push_back(std::move(pic));
    }

    // SUIKODEN_SHOW_TIMES=START,SECONDS (host seconds after the first window picture; needs
    // SUIKODEN_VRAM_DUMP_DIR): show-times.txt, one line per picture change ("S time_ms content"; content
    // = the VBlank at which its game frame was first shown, plus an in-between picture's share of
    // the VBlanks to the next frame) and per game frame arrival ("A time_ms flip"). Text only, kept in memory and written after the span: measures pacing without the
    // cost of SUIKODEN_SHOW_DUMP's pictures (tools/analysis/show_pacing.py).
    struct ShowTimes
    {
        bool tried = false, on = false, done = false;
        double start = 0.0, span = 0.0, origin = 0.0;
        std::string dir;
        std::vector<std::array<double, 3>> rows; // kind (0 shown, 1 arrival), time, value
    } g_times;
    void showTimes(int kind, double now, double value)
    {
        if (!g_times.tried)
        {
            g_times.tried = true;
            const char *v = suikodenSwitch(suikoden_switch::SHOW_TIMES);
            const char *d = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
            if (v && v[0] && d && d[0])
            {
                g_times.on = std::sscanf(v, "%lf,%lf", &g_times.start, &g_times.span) == 2;
                g_times.dir = d;
                g_times.origin = now;
            }
        }
        if (!g_times.on || g_times.done)
            return;
        const double at = now - g_times.origin;
        if (at < g_times.start)
            return;
        if (at > g_times.start + g_times.span)
        {
            g_times.done = true;
            if (std::FILE *f = std::fopen((g_times.dir + "/show-times.txt").c_str(), "w"))
            {
                for (const auto &r : g_times.rows)
                    std::fprintf(f, r[0] == 0.0 ? "S %.3f %.4f\n" : "A %.3f %.0f\n", (r[1] - g_times.origin - g_times.start) * 1000.0, r[2]);
                std::fclose(f);
            }
            std::fprintf(stderr, "[SHOWTIMES] %zu rows written\n", g_times.rows.size());
            g_times.rows.clear();
            return;
        }
        g_times.rows.push_back({double(kind), now, value});
    }

    // content: the picture's game time in VBlanks (SUIKODEN_SHOW_TIMES; -1: the current frame's).
    void countShown(uint64_t id, double content = -1.0)
    {
        const double now = nowSeconds();
        if (g_shownSince == 0.0)
            g_shownSince = now;
        if (id != g_shownLast)
        {
            dumpShown(id, now);
            if ((id >> 63) == 0)
                showTimes(0, now, content >= 0.0 ? content : double(g_fg.arriveTick));
            g_shownLast = id;
            ++g_shownCount;
            // Spacing between picture changes (log): even spacing is what looks smooth.
            static double lastChange = 0.0;
            if (lastChange > 0.0)
            {
                const double gap = (now - lastChange) * 1000.0;
                g_gapSum += gap;
                g_gapSq += gap * gap;
                g_gapMax = std::max(g_gapMax, gap);
                ++g_gaps;
            }
            lastChange = now;
        }
        if (now - g_shownSince >= 0.5)
        {
            g_shownRate.store(float(g_shownCount / (now - g_shownSince)), std::memory_order_relaxed);
            g_shownStamp.store(now, std::memory_order_relaxed);
            g_shownCount = 0;
            g_shownSince = now;
        }
    }

    // The test needs A = FLIP and B = FLIP+2: they are captured separately.
    Image g_testA{};
    bool g_testHaveA = false;
}

namespace
{
    // After an in-between picture: the real frame again over the cells of static 2D (the overlay
    // that is the same in both frames: dialogue box, portrait, button frame), so it keeps the real
    // frames' full detail instead of alternating with the half-resolution in-between picture
    // (DEVLOG "in-between pictures half a line low"). Cells are 16x16 of the 640x448 frame; each
    // row's runs are drawn as one rectangle. SUIKODEN_INTERP_STATIC_2D=0 turns it off.
    void drawStaticOverlay(Texture2D cur, Rectangle srcRect, Rectangle dstRect)
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_STATIC_2D); return !(v && v[0] == '0'); }();
        if (!on || cur.id == 0 || srcRect.width == 0.0f || srcRect.height == 0.0f)
            return;
        const float sx = float(cur.width) / 640.0f, sy = float(cur.height) / 448.0f;
        const float kx = dstRect.width / srcRect.width, ky = dstRect.height / srcRect.height;
        for (int cy = 0; cy < 28; ++cy)
            for (int cx = 0; cx < 40;)
            {
                auto set = [&](int x) { const int bit = cy * 40 + x; return ((g_fg.midCells[bit / 64] >> (bit % 64)) & 1u) != 0u; };
                if (!set(cx))
                {
                    ++cx;
                    continue;
                }
                int run = cx;
                while (run < 40 && set(run))
                    ++run;
                const Rectangle src{cx * 16.0f * sx, cy * 16.0f * sy, (run - cx) * 16.0f * sx, 16.0f * sy};
                // Clipped to the displayed part of the frame.
                const float l = std::max(src.x, srcRect.x), r = std::min(src.x + src.width, srcRect.x + srcRect.width);
                const float t = std::max(src.y, srcRect.y), b = std::min(src.y + src.height, srcRect.y + srcRect.height);
                if (r > l && b > t)
                {
                    const Rectangle s2{l, t, r - l, b - t};
                    const Rectangle d2{dstRect.x + (l - srcRect.x) * kx, dstRect.y + (t - srcRect.y) * ky, (r - l) * kx, (b - t) * ky};
                    suikodenColourDraw(cur, s2, d2);
                }
                cx = run;
            }
    }
}

namespace
{
    // In-between pictures (second paraLLEl-GS instance, 2x scanout) came out half a PS2 line lower
    // than the real frames (4x scanout, tools/pgs-shaders/sample_circuit_4x.frag): one row of the
    // 1280x896 picture in all 55 pairs measured over the dialogue box (boxjit-1475), seen as
    // jitter on the box border and its button once 2D had HD detail. They are drawn shifted up by
    // SUIKODEN_INTERP_SHIFT_Y PS2 lines (default 0.5), in their own pixels.
    float midShiftY()
    {
        static const float lines = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_SHIFT_Y); return v && v[0] ? float(std::atof(v)) : 0.5f; }();
        return g_fg.midTex.height > 0 ? lines * float(g_fg.midTex.height) / 448.0f : 0.0f;
    }
}

// Draws the picture for this display refresh.// Draws the picture for this display refresh. Returns false when frame generation is off or
// not ready (the caller draws the latest picture itself).
bool suikodenFramegenDraw(Texture2D cur, Rectangle srcRect, Rectangle dstRect)
{
    if (!g_fg.tried)
        init();
    g_dumpCur = cur;
#ifdef FALENA_DEV // development builds only; players use PC Settings > Frame interpolation
    if (IsKeyPressed(KEY_F7) && g_fg.ok && !suikodenVrrOn())
    {
        g_fg.enabled = !g_fg.enabled;
        suikodenPgsSetInterpolation(g_fg.enabled && g_fg.geometry);
        g_fg.midValid = false;
        g_fg.havePrev = false;
        g_fg.lumValid[0] = g_fg.lumValid[1] = false;
        toast(g_fg.enabled ? "Frame generation: on" : "Frame generation: off");
    }
#endif
    // Once every 2 s while on: window refreshes and generated pictures per second.
    static double statStart = nowSeconds();
    static int statWindow = 0, statGenerated = 0;
    ++statWindow;
    if (g_fg.enabled && nowSeconds() - statStart >= 2.0)
    {
        const double span = nowSeconds() - statStart;
        std::fprintf(stderr, "[FRAMEGEN] window %.1f fps, generated %.1f/s, shown %.1f pictures/s, game pictures every %.1f ms",
                     statWindow / span, statGenerated / span, double(g_shownRate.load()), g_fg.interval * 1000.0);
        if (g_fg.geometry)
            std::fprintf(stderr, "; in-between pictures for %d of %d frames, available at %.2f of the frame on average, %d after the half",
                         g_fg.arrivals, g_fg.frames, g_fg.arrivals ? g_fg.arrivalSum / g_fg.arrivals : 0.0, g_fg.arrivalLate);
        if (g_gaps > 1)
        {
            const double mean = g_gapSum / g_gaps;
            std::fprintf(stderr, "; picture changes every %.1f ms (sd %.1f, max %.1f)", mean,
                         std::sqrt(std::max(0.0, g_gapSq / g_gaps - mean * mean)), g_gapMax);
        }
        g_gapSum = g_gapSq = g_gapMax = 0.0;
        g_gaps = 0;
        std::fprintf(stderr, "\n");
        g_fg.arrivals = g_fg.arrivalLate = g_fg.frames = 0;
        g_fg.arrivalSum = 0.0;
        statStart = nowSeconds();
        statWindow = statGenerated = 0;
    }
    if (g_fg.geometry)
    {
        // The game draws one frame ahead, so the in-between picture lies after this frame:
        // the frame for the first half of its time, then the in-between picture. It is asked for
        // on every refresh until it has been drawn and read back.
        if (!g_fg.ok || !g_fg.enabled)
        {
            countShown(g_fg.lastFlip << 2);
            return false;
        }
        // In-between picture k of n is shown from (k + 1) / (n + 1) of the frame's time; n follows
        // the window's refresh rate (1 at 120/144 Hz, 3 at 240 Hz) and what the thread can afford.
        {
            // The monitor and its refresh rate, asked once a second: GetMonitorRefreshRate is an
            // EnumDisplaySettings call, ~12% of the window thread when asked on every redraw at
            // 240 Hz (busywait-240-ours-3004; DEVLOG "Window thread: no busy wait").
            static int hz = 0;
            static double hzCheckedAt = -1.0;
            if (hzCheckedAt < 0.0 || nowSeconds() - hzCheckedAt >= 1.0)
            {
                hzCheckedAt = nowSeconds();
                const int monitor = GetCurrentMonitor();
                hz = monitor >= 0 ? GetMonitorRefreshRate(monitor) : 0;
            }
            const double gameHz = oldPacing() ? 1.0 / std::max(1.0 / 240.0, g_fg.interval)
                                             : 1.0 / g_fg.period; // nominal: steady while the game slows
            suikodenPgsSetInterpolationCount(hz > 0 ? int(std::lround(hz / gameHz)) - 1 : 1);
            // The size the whole picture is drawn at: 4x in-between pictures are shrunk to it.
            if (std::fabs(srcRect.width) > 0.0f && std::fabs(srcRect.height) > 0.0f)
                suikodenPgsSetMidTarget(uint32_t(std::lround(dstRect.width * float(cur.width) / std::fabs(srcRect.width))),
                                        uint32_t(std::lround(dstRect.height * float(cur.height) / std::fabs(srcRect.height))));
        }
        const double now = nowSeconds();
        if (now < g_fg.holdUntil && g_fg.midTex.id != 0)
        {
            countShown((g_fg.lastFlip << 2) | 3u, double(g_fg.prevArriveTick) + double(g_fg.prevSpan) * g_fg.prevCount / (g_fg.prevCount + 1)); // the previous frame's last in-between picture
            const float kx = cur.width > 0 ? float(g_fg.midTex.width) / float(cur.width) : 1.0f;
            const float ky = cur.height > 0 ? float(g_fg.midTex.height) / float(cur.height) : 1.0f;
            const Rectangle midRect{srcRect.x * kx, srcRect.y * ky + midShiftY(), srcRect.width * kx, srcRect.height * ky};
            if (!suikodenUpscaleDraw(g_fg.midTex, midRect, dstRect))
                suikodenColourDraw(g_fg.midTex, midRect, dstRect);
            drawStaticOverlay(cur, srcRect, dstRect);
            return true;
        }
        const double since = now - g_fg.arrive;
        // SUIKODEN_INTERP_LOG=1: when in the frame each in-between picture is first read back.
        {
            static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
            static double sum[3] = {}, seen[3] = {};
            static int frames = 0, readyMask = 0;
            static uint64_t lastFlip = ~0ull;
            if (log)
            {
                if (g_fg.lastFlip != lastFlip)
                {
                    lastFlip = g_fg.lastFlip;
                    readyMask = 0;
                    if (++frames % 120 == 0)
                    {
                        std::fprintf(stderr, "[FRAMEGEN] in-between pictures read back at %.2f / %.2f / %.2f of the frame (%g/%g/%g of 120)\n",
                                     seen[0] ? sum[0] / seen[0] : -1.0, seen[1] ? sum[1] / seen[1] : -1.0, seen[2] ? sum[2] / seen[2] : -1.0,
                                     seen[0], seen[1], seen[2]);
                        sum[0] = sum[1] = sum[2] = seen[0] = seen[1] = seen[2] = 0.0;
                    }
                }
                for (int i = 0; i < g_fg.midCount; ++i)
                    if (!(readyMask & (1 << i)) && suikodenPgsMidReady(i))
                    {
                        readyMask |= 1 << i;
                        sum[i] += since / g_fg.interval;
                        seen[i] += 1.0;
                    }
            }
        }
        // The game moves by elapsed VBlanks, so the pictures between this frame and the next
        // cover the VBlanks between their frame ends (suikodenPgsMidSpan): in-between picture k of
        // n belongs (k + 1) / (n + 1) of that time after the frame arrived, and each refresh shows
        // the picture whose time is nearest. The schedule used to follow the smoothed frame time,
        // which put pictures late in short frames and early in long ones (forest-walk-*-2291/2292).
        // The real frame always gets a refresh of its own, and an in-between picture read back
        // after its time is skipped rather than shown late.
        if (g_fg.span == 0)
            g_fg.span = suikodenPgsMidSpan();
        constexpr double kVBlank = 1001.0 / 60000.0;
        const double frameTime = oldPacing() ? g_fg.interval : g_fg.span > 0 ? g_fg.span * kVBlank : g_fg.period;
        const double delay = g_fg.midCount > 1 ? kMultiDelay : 0.0;
        const double frac = since / frameTime - delay;
        if (oldPacing() ? since < 1.5 * frameTime : g_fg.realShown && g_fg.span > 0 && since < 2.0 * frameTime)
        {
            int count = g_fg.midCount;
            // Nearest slot: refreshes fall on the slot boundaries (240 Hz at 60 fps: 0, 1/4, 1/2,
            // 3/4), so truncating put about half of them one refresh late or skipped them
            // (multi-menu-1315: all three read back at 0.05 of the frame, 170 shown per second).
            const int want = std::min(count - 1, int(std::floor(frac * (count + 1) + 0.5)) - 1);
            if (oldPacing() ? want >= 0 && want != g_fg.midIndex : want > g_fg.midIndex)
            {
                if (takeMid(want, count))
                {
                    if (g_fg.midIndex < 0)
                    {
                        // When in the frame's time the first in-between picture became available (log).
                        g_fg.arrivalSum += frac;
                        g_fg.arrivalLate += frac > 1.0 / (count + 1) + 0.25 ? 1 : 0;
                        ++g_fg.arrivals;
                    }
                    g_fg.midIndex = want;
                    g_fg.midValid = true;
                }
                g_fg.midCount = std::clamp(count, 1, 3);
            }
        }
        // Long after the frame (loading, a pause) the real frame again: nothing moves then.
        if (oldPacing() ? !g_fg.midValid || g_fg.midIndex < 0 || int(std::floor(frac * (g_fg.midCount + 1) + 0.5)) - 1 < g_fg.midIndex ||
                             since > (2.0 + delay) * frameTime
                       : !g_fg.realShown || !g_fg.midValid || g_fg.midIndex < 0 || since > (6.0 + delay) * frameTime)
        {
            countShown(g_fg.lastFlip << 2);
            g_fg.realShown = true;
            return false;
        }
        countShown((g_fg.lastFlip << 2) | uint64_t(g_fg.midIndex + 1), double(g_fg.arriveTick) + double(g_fg.span) * (g_fg.midIndex + 1) / (g_fg.midCount + 1));
        ++statGenerated;
        // The in-between picture may be smaller (SUIKODEN_INTERP_SS): same region, scaled.
        const float kx = cur.width > 0 ? float(g_fg.midTex.width) / float(cur.width) : 1.0f;
        const float ky = cur.height > 0 ? float(g_fg.midTex.height) / float(cur.height) : 1.0f;
        const Rectangle midRect{srcRect.x * kx, srcRect.y * ky + midShiftY(), srcRect.width * kx, srcRect.height * ky};
        if (!suikodenUpscaleDraw(g_fg.midTex, midRect, dstRect))
            suikodenColourDraw(g_fg.midTex, midRect, dstRect);
        drawStaticOverlay(cur, srcRect, dstRect);
        return true;
    }
    if (!g_fg.ok || !g_fg.enabled || !g_fg.havePrev || !g_fg.flowValid || g_fg.cut)
    {
        countShown(g_fg.lastFlip << 2);
        return false;
    }
    const double since = nowSeconds() - g_fg.arrive;
    if (since > 2.0 * g_fg.interval)
    {
        countShown(g_fg.lastFlip << 2);
        return false; // no new picture for a while (pause, menu): show it as is
    }
    const float s = static_cast<float>(std::clamp(since / g_fg.interval, 0.0, 1.0));
    if (s >= 0.999f)
    {
        countShown(g_fg.lastFlip << 2);
        return false;
    }
    render(cur, s, g_fg.warp);
    countShown((uint64_t(1) << 63) | ++g_shownSerial); // every warped picture differs
    ++statGenerated;
    if (!suikodenUpscaleDraw(g_fg.out.rt.texture, srcRect, dstRect))
        suikodenColourDraw(g_fg.out.rt.texture, srcRect, dstRect);
    return true;
}

// Distinct pictures shown per second, game frames plus generated ones (the F3 overlay).
// 0 when no picture has been counted for a second (interpolation and frame generation off).
float suikodenFramegenShownRate()
{
    if (nowSeconds() - g_shownStamp.load(std::memory_order_relaxed) > 1.0)
        return 0.0f;
    return g_shownRate.load(std::memory_order_relaxed);
}

// Test hook, called with every new picture whatever the mode (see SUIKODEN_FRAMEGEN_TEST).
void suikodenFramegenTest(Texture2D cur, uint64_t flip)
{
    if (g_test.at == 0 || g_test.stage >= 4 || !g_fg.ok)
        return;
    if (flip == g_test.at && !g_testHaveA)
    {
        g_testA = readUpright(cur, false);
        g_testHaveA = true;
        return;
    }
    if (flip == g_test.at + 1 && g_testHaveA && !g_test.truth.data)
    {
        g_test.truth = readUpright(cur, false);
        return;
    }
    if (flip != g_test.at + 2 || !g_testHaveA || !g_test.truth.data)
        return;
    g_test.stage = 4;
    // Rebuild A as a texture, estimate A -> B (B = cur), render the midpoint both ways.
    Texture2D texA = LoadTextureFromImage(g_testA);
    SetTextureFilter(texA, TEXTURE_FILTER_BILINEAR);
    ensure(g_fg.prev, cur.width, cur.height, false, true);
    pass(g_fg.prev, g_fg.copy, texA);
    g_fg.width = cur.width;
    g_fg.height = cur.height;
    pyramid(1 - g_fg.lumCur, g_fg.prev.rt.texture);
    pyramid(g_fg.lumCur, cur);
    estimate();
    const std::string base = g_test.dir + "/framegen-" + std::to_string(g_test.at);
    render(cur, 0.5f, g_fg.warp);
    Image interp = readUpright(g_fg.out.rt.texture, true);
    render(cur, 0.5f, g_fg.blend);
    Image blend = readUpright(g_fg.out.rt.texture, true);
    Image b = readUpright(cur, false);
    const double pInterp = psnr(interp, g_test.truth), pBlend = psnr(blend, g_test.truth);
    const double pA = psnr(g_testA, g_test.truth), pB = psnr(b, g_test.truth);
    std::fprintf(stderr, "[FRAMEGEN] test flips %llu..%llu: PSNR vs real middle picture: interpolated %.2f dB, 50%% blend %.2f dB, repeat A %.2f dB, repeat B %.2f dB%s\n",
                 (unsigned long long)g_test.at, (unsigned long long)(g_test.at + 2), pInterp, pBlend, pA, pB,
                 g_fg.cut ? " (scene cut detected)" : "");
    ExportImage(g_test.truth, (base + "-truth.png").c_str());
    ExportImage(interp, (base + "-interp.png").c_str());
    ExportImage(blend, (base + "-blend.png").c_str());
    ExportImage(g_testA, (base + "-a.png").c_str());
    ExportImage(b, (base + "-b.png").c_str());
    UnloadImage(interp);
    UnloadImage(blend);
    UnloadImage(b);
    UnloadTexture(texA);
}

// In-game menu (runtime/suikoden5_menu.cpp): the F7 switch as functions.
bool suikodenFramegenGeometry()
{
    if (!g_fg.tried)
        return false;
    return g_fg.ok && g_fg.geometry;
}
bool suikodenFramegenEnabled()
{
    return g_fg.tried && g_fg.enabled;
}
void suikodenFramegenSetEnabled(bool on)
{
    if (!g_fg.tried || !g_fg.ok || g_fg.enabled == on || (on && suikodenVrrOn()))
        return;
    g_fg.enabled = on;
    suikodenPgsSetInterpolation(g_fg.enabled && g_fg.geometry);
    g_fg.midValid = false;
    g_fg.havePrev = false;
    g_fg.lumValid[0] = g_fg.lumValid[1] = false;
}
