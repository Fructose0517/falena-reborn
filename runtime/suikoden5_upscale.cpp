// Window upscaling of the GPU renderer's picture (DEVLOG "Upscaling: FSR 1").
//
// paraLLEl-GS supersamples (x16 = 2x8 sparse samples per PS2 pixel) and scans out at most
// twice the PS2 size (1280x896); it has no higher native resolution. The window used to
// stretch that picture bilinearly. Here it is upscaled with AMD FidelityFX Super Resolution 1
// (EASU, edge-adaptive spatial upsampling, then RCAS, robust contrast-adaptive sharpening),
// ported from ffx_fsr1.h (MIT licence, Copyright (c) 2021 Advanced Micro Devices, Inc.) to
// GLSL 330 for raylib. FSR 1 needs only the finished picture; DLSS and FSR 2/3 need motion
// vectors and depth, which a GS-level emulation does not have.
//
// SUIKODEN_UPSCALE=fsr (default) | bilinear; SUIKODEN_SHARPEN=STOPS (RCAS sharpness, 0 = most,
// default 0.25; a negative value disables RCAS). F6 toggles FSR and bilinear in the window.
// Only the GPU renderer's picture is upscaled, and only when the window is larger than it.
#include "suikoden5_switch.h"
#include "raylib.h"
#include "rlgl.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

extern std::mutex g_suikodenToastMutex; // runtime/suikoden5_savestate.cpp
extern std::string g_suikodenToast;
extern std::atomic<int64_t> g_suikodenToastUntilMs;
extern std::atomic<uint64_t> g_suikodenFlipCount; // tools/cmake/runtime-integration.cmake

// The colour pass (runtime/suikoden5_colour.cpp).
const char *suikodenColourGlsl();
void suikodenColourUniforms(Shader shader);
void suikodenColourDraw(Texture2D tex, Rectangle src, Rectangle dst);

namespace
{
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

    const char *kEasu = R"(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform vec2 inputSize;   // source texture size in texels
uniform vec4 srcRect;     // source rectangle in texels (x, y, w, h)

vec3 tap(ivec2 p)
{
    ivec2 lo = ivec2(srcRect.xy);
    ivec2 hi = ivec2(srcRect.xy + srcRect.zw) - 1;
    return texelFetch(texture0, clamp(p, lo, hi), 0).rgb;
}
float luma(vec3 c) { return c.g + 0.5 * (c.r + c.b); }

void setDir(inout vec2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE)
{
    float lenX = max(abs(lD - lC), abs(lC - lB));
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) / max(lenX, 1.0 / 65536.0), 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;
    float lenY = max(abs(lE - lC), abs(lC - lA));
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) / max(lenY, 1.0 / 65536.0), 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void addTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c)
{
    vec2 v;
    v.x = off.x * dir.x + off.y * dir.y;
    v.y = off.x * (-dir.y) + off.y * dir.x;
    v *= len;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = 2.0 / 5.0 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main()
{
    // Position of this output pixel's centre in source texel space (texel centres at +0.5).
    vec2 pp = fragTexCoord * inputSize - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
    ivec2 f0 = ivec2(fp);
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    vec3 bC = tap(f0 + ivec2(0, -1)), cC = tap(f0 + ivec2(1, -1));
    vec3 eC = tap(f0 + ivec2(-1, 0)), fC = tap(f0), gC = tap(f0 + ivec2(1, 0)), hC = tap(f0 + ivec2(2, 0));
    vec3 iC = tap(f0 + ivec2(-1, 1)), jC = tap(f0 + ivec2(0, 1)), kC = tap(f0 + ivec2(1, 1)), lC = tap(f0 + ivec2(2, 1));
    vec3 nC = tap(f0 + ivec2(0, 2)), oC = tap(f0 + ivec2(1, 2));
    float bL = luma(bC), cL = luma(cC), eL = luma(eC), fL = luma(fC), gL = luma(gC), hL = luma(hC);
    float iL = luma(iC), jL = luma(jC), kL = luma(kC), lL = luma(lC), nL = luma(nC), oL = luma(oC);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    setDir(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    setDir(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    setDir(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    setDir(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);

    vec2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < 1.0 / 32768.0;
    dirR = zro ? 1.0 : inversesqrt(dirR);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    addTap(aC, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, bC);
    addTap(aC, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, cC);
    addTap(aC, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, iC);
    addTap(aC, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, jC);
    addTap(aC, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, fC);
    addTap(aC, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, eC);
    addTap(aC, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, kC);
    addTap(aC, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, lC);
    addTap(aC, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, hC);
    addTap(aC, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, gC);
    addTap(aC, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, oC);
    addTap(aC, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, nC);

    vec3 min4 = min(min(fC, gC), min(jC, kC));
    vec3 max4 = max(max(fC, gC), max(jC, kC));
    finalColor = vec4(min(max4, max(min4, aC / aW)), 1.0);
}
)";

    const char *kRcas = R"(#version 330
in vec2 fragTexCoord;
out vec4 finalColor;
uniform sampler2D texture0;
uniform vec2 inputSize;
uniform float sharpness; // exp2(-stops)
//GRADE

vec3 tap(ivec2 p) { return texelFetch(texture0, clamp(p, ivec2(0), ivec2(inputSize) - 1), 0).rgb; }

void main()
{
    ivec2 ip = ivec2(floor(fragTexCoord * inputSize));
    //   b
    // d e f
    //   h
    vec3 b = tap(ip + ivec2(0, -1)), d = tap(ip + ivec2(-1, 0)), e = tap(ip);
    vec3 f = tap(ip + ivec2(1, 0)), h = tap(ip + ivec2(0, 1));
    float bL = b.g + 0.5 * (b.r + b.b), dL = d.g + 0.5 * (d.r + d.b), eL = e.g + 0.5 * (e.r + e.b);
    float fL = f.g + 0.5 * (f.r + f.b), hL = h.g + 0.5 * (h.r + h.b);
    // Noise detection (FSR_RCAS_DENOISE): less sharpening on isolated texel noise.
    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    float range = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = clamp(abs(nz) / max(range, 1.0 / 65536.0), 0.0, 1.0);
    nz = -0.5 * nz + 1.0;
    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    vec3 hitMin = min(mn4, e) / (4.0 * mx4 + 1.0 / 65536.0);
    vec3 hitMax = (1.0 - max(mx4, e)) / (4.0 * mn4 - 4.0 - 1.0 / 65536.0);
    vec3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(max(lobeRGB.r, lobeRGB.g), lobeRGB.b), 0.0)) * sharpness;
    lobe *= nz;
    float rcpL = 1.0 / (4.0 * lobe + 1.0);
    // The colour pass (runtime/suikoden5_colour.cpp) is applied here: RCAS is the last pass.
    finalColor = vec4(grade(clamp((lobe * (b + d + f + h) + e) * rcpL, 0.0, 1.0)), 1.0);
}
)";

    struct Upscaler
    {
        bool tried = false;
        bool ok = false;
        bool fsr = true;
        float sharpenStops = 0.25f;
        Shader easu{}, rcas{};
        int easuInputSize = -1, easuSrcRect = -1, rcasInputSize = -1, rcasSharpness = -1;
        RenderTexture2D target{};
    };
    Upscaler g_up;

    void init()
    {
        g_up.tried = true;
        const char *mode = suikodenSwitch(suikoden_switch::UPSCALE);
        g_up.fsr = !(mode && std::string(mode) == "bilinear");
        if (const char *s = suikodenSwitch(suikoden_switch::SHARPEN); s && s[0])
            g_up.sharpenStops = static_cast<float>(std::atof(s));
        g_up.easu = LoadShaderFromMemory(nullptr, kEasu);
        std::string rcas = kRcas;
        rcas.replace(rcas.find("//GRADE"), 7, suikodenColourGlsl());
        g_up.rcas = LoadShaderFromMemory(nullptr, rcas.c_str());
        g_up.ok = IsShaderValid(g_up.easu) && IsShaderValid(g_up.rcas);
        if (!g_up.ok)
        {
            std::fprintf(stderr, "[UPSCALE] FSR shaders failed to compile; bilinear only\n");
            return;
        }
        g_up.easuInputSize = GetShaderLocation(g_up.easu, "inputSize");
        g_up.easuSrcRect = GetShaderLocation(g_up.easu, "srcRect");
        g_up.rcasInputSize = GetShaderLocation(g_up.rcas, "inputSize");
        g_up.rcasSharpness = GetShaderLocation(g_up.rcas, "sharpness");
        std::fprintf(stderr, "[UPSCALE] FSR 1 (EASU + RCAS, sharpness %.2f stops)%s\n", g_up.sharpenStops,
                     g_up.fsr ? "" : ", off (SUIKODEN_UPSCALE=bilinear)");
    }
}

namespace
{
    bool upscale(Texture2D src, Rectangle srcRect, Rectangle dstRect, RenderTexture2D *finalTarget = nullptr);

    // SUIKODEN_UPSCALE_SHOT_AT=FLIP[,FLIP...] with SUIKODEN_VRAM_DUMP_DIR: at those game
    // frames, the picture is also rendered at 3840x2160 (16:9) or 2880x2160 (4:3) with
    // bilinear filtering and with FSR, into <dir>/upscale-<flip>-bilinear.png / -fsr.png.
    void shots(Texture2D src, Rectangle srcRect, Rectangle dstRect)
    {
        static const std::string at = [] { const char *v = suikodenSwitch(suikoden_switch::UPSCALE_SHOT_AT); return std::string(v ? v : ""); }();
        static const std::string dir = [] { const char *v = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR); return std::string(v ? v : ""); }();
        if (at.empty() || dir.empty())
            return;
        static size_t next = 0;
        const uint64_t flip = g_suikodenFlipCount.load(std::memory_order_relaxed);
        size_t pos = 0;
        for (size_t i = 0; i < next && pos != std::string::npos; ++i)
            pos = at.find(',', pos) == std::string::npos ? std::string::npos : at.find(',', pos) + 1;
        if (pos == std::string::npos || pos >= at.size())
            return;
        const uint64_t want = std::strtoull(at.c_str() + pos, nullptr, 10);
        if (flip < want)
            return;
        ++next;
        const float aspect = dstRect.width / dstRect.height;
        const int h = 2160, w = aspect > 1.5f ? 3840 : 2880;
        RenderTexture2D shot = LoadRenderTexture(w, h);
        const Rectangle full{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)};
        for (int pass = 0; pass < 2; ++pass)
        {
            if (pass == 0 || !upscale(src, srcRect, full, &shot))
            {
                BeginTextureMode(shot);
                ClearBackground(BLACK);
                DrawTexturePro(src, srcRect, full, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndTextureMode();
            }
            Image image = LoadImageFromTexture(shot.texture);
            ImageFlipVertical(&image);
            const std::string path = dir + "/upscale-" + std::to_string(want) + (pass == 0 ? "-bilinear.png" : "-fsr.png");
            ExportImage(image, path.c_str());
            UnloadImage(image);
            std::fprintf(stderr, "[UPSCALE] wrote %s\n", path.c_str());
        }
        UnloadRenderTexture(shot);
    }
}

// Draws src (its srcRect part) into dstRect of the current target. Returns false when it
// did nothing (the caller then draws bilinearly).
bool suikodenUpscaleDraw(Texture2D src, Rectangle srcRect, Rectangle dstRect)
{
    if (!g_up.tried)
        init();
#ifdef FALENA_DEV // development builds only; players use PC Settings > Upscaling
    if (IsKeyPressed(KEY_F6) && g_up.ok)
    {
        g_up.fsr = !g_up.fsr;
        toast(g_up.fsr ? "Upscaling: FSR 1" : "Upscaling: bilinear");
    }
#endif
    if (g_up.ok)
        shots(src, srcRect, dstRect);
    if (!g_up.ok || !g_up.fsr)
        return false;
    return upscale(src, srcRect, dstRect);
}

namespace
{
bool upscale(Texture2D src, Rectangle srcRect, Rectangle dstRect, RenderTexture2D *finalTarget)
{
    const int outW = static_cast<int>(std::lround(dstRect.width));
    const int outH = static_cast<int>(std::lround(dstRect.height));
    const float srcW = std::fabs(srcRect.width), srcH = std::fabs(srcRect.height);
    if (outW <= 0 || outH <= 0 || (outW <= srcW * 1.01f && outH <= srcH * 1.01f))
        return false; // not an upscale: plain bilinear is right
    if (g_up.target.id == 0 || g_up.target.texture.width != outW || g_up.target.texture.height != outH)
    {
        if (g_up.target.id != 0)
            UnloadRenderTexture(g_up.target);
        g_up.target = LoadRenderTexture(outW, outH);
        SetTextureFilter(g_up.target.texture, TEXTURE_FILTER_POINT);
    }
    // Pass 1: EASU into the render texture at the output size.
    BeginTextureMode(g_up.target);
    ClearBackground(BLACK);
    BeginShaderMode(g_up.easu);
    const float inputSize[2] = {static_cast<float>(src.width), static_cast<float>(src.height)};
    const float rect[4] = {srcRect.x, srcRect.y, srcW, srcH};
    SetShaderValue(g_up.easu, g_up.easuInputSize, inputSize, SHADER_UNIFORM_VEC2);
    SetShaderValue(g_up.easu, g_up.easuSrcRect, rect, SHADER_UNIFORM_VEC4);
    DrawTexturePro(src, srcRect, Rectangle{0.0f, 0.0f, static_cast<float>(outW), static_cast<float>(outH)},
                   Vector2{0.0f, 0.0f}, 0.0f, WHITE);
    EndShaderMode();
    EndTextureMode();
    // Pass 2: RCAS from the render texture to the window (render textures are stored
    // upside down: negative source height).
    const bool sharpen = g_up.sharpenStops >= 0.0f;
    if (finalTarget)
    {
        BeginTextureMode(*finalTarget);
        ClearBackground(BLACK);
    }
    if (sharpen)
    {
        BeginShaderMode(g_up.rcas);
        const float outSize[2] = {static_cast<float>(outW), static_cast<float>(outH)};
        const float sharpness = std::exp2(-g_up.sharpenStops);
        SetShaderValue(g_up.rcas, g_up.rcasInputSize, outSize, SHADER_UNIFORM_VEC2);
        SetShaderValue(g_up.rcas, g_up.rcasSharpness, &sharpness, SHADER_UNIFORM_FLOAT);
        suikodenColourUniforms(g_up.rcas);
    }
    const Rectangle outSrc{0.0f, 0.0f, static_cast<float>(outW), -static_cast<float>(outH)};
    const Rectangle outDst{std::round(dstRect.x), std::round(dstRect.y), static_cast<float>(outW), static_cast<float>(outH)};
    if (sharpen)
    {
        DrawTexturePro(g_up.target.texture, outSrc, outDst, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        EndShaderMode();
    }
    else
        suikodenColourDraw(g_up.target.texture, outSrc, outDst);
    if (finalTarget)
        EndTextureMode();
    return true;
}
}

// In-game menu (runtime/suikoden5_menu.cpp): the F6 switch as functions.
bool suikodenUpscaleFsr()
{
    return !g_up.tried || g_up.fsr;
}
void suikodenUpscaleSetFsr(bool on)
{
    g_up.fsr = on;
}
