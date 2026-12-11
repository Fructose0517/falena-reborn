// Game-style windows for our own dialogs (DEVLOG "Quit dialog in the game's style").
// The quit dialog and the quick-resume prompt are drawn by the window, while the game is paused,
// so they cannot use the game's own window code. They use the game's art instead, from the HD
// texture pack the setup installs (PCSX2 replacement files, read on the player's machine):
//
// - UI/e740a895959158ed-fbdacd8e8e33a876-00005d93.dds: the window frame atlas (PS2 64x128, BC7
//   256x512). Its top-left piece (HD x 0-63, y 0-125) is the gold frame with the corner ornament
//   and the semi-transparent brown fill used by the name-entry windows; the game mirrors it for
//   the right side. Drawn as nine slices.
// - UI/d2e41745c8547fa8-a5afe48bc10e5f03-00006214.dds: the font (PS2 256x256, RGBA 1024x1024),
//   fixed width: Latin-1 0x20-0xFF in 25 columns of 40x80 HD texels (10x20 PS2 pixels).
// - 7454444d9c8d6399-b8a615698c7ffe1e-00005553.dds: the gold selection bar (BC3 128x128).
//
// The pack keeps the PS2's alpha scale (0x80 = opaque). Every texture is turned into plain RGBA with
// that alpha doubled when loaded (BC3/BC7 decompressed by the driver: uploaded with
// glCompressedTexImage2D, read back with glGetTexImage), so everything draws with raylib's default
// shader. A custom alpha-doubling shader was used first: once it had been used, the game ran at
// about 35 instead of 60 fps in 60 fps mode (DEVLOG "Frame-rate counter").
// Layout is in the game's 640x448 space, mapped to the centred 4:3 area of the window like the
// game's own 2D (PS2 pixels are 1/480 of the height wide and 1/448 high).
//
// Without the pack, or with HD textures off (SUIKODEN_HD_TEXTURES=0), the same three images come
// from the player's disc image at the PS2's size (runtime/suikoden5_disc_art.cpp; frame 64x128,
// bar 32x32, font 256x256). Source rectangles are written in the pack's texels and scaled by each
// texture's real size. Only when both fail (or with SUIKODEN_GAME_UI=0) does suikodenUiBegin return
// false and the callers keep their plain panels.
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include "raylib.h"
#include "rlgl.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

extern "C" void *glfwGetProcAddress(const char *procname); // raylib's GLFW

// OpenGL's calling convention (APIENTRY): __stdcall on Windows, the default elsewhere.
#ifdef _WIN32
#define SUIKODEN_GLAPI __stdcall
#else
#define SUIKODEN_GLAPI
#endif
struct SuikodenDiscImage
{
    int width = 0, height = 0;
    std::vector<uint8_t> rgba; // alpha 0-255
};
bool suikodenDiscArt(SuikodenDiscImage &frame, SuikodenDiscImage &bar, SuikodenDiscImage &font); // runtime/suikoden5_disc_art.cpp

namespace
{
    using GLenum = unsigned int;
    using GLuint = unsigned int;
    using GLint = int;
    using GLsizei = int;
    constexpr GLenum kTexture2D = 0x0DE1, kMinFilter = 0x2801, kMagFilter = 0x2800, kLinear = 0x2601,
                     kWrapS = 0x2802, kWrapT = 0x2803, kClampToEdge = 0x812F;
    constexpr GLenum kBc1 = 0x83F1, kBc3 = 0x83F3, kBc7 = 0x8E8C;

    struct Gl
    {
        void(SUIKODEN_GLAPI *genTextures)(GLsizei, GLuint *) = nullptr;
        void(SUIKODEN_GLAPI *bindTexture)(GLenum, GLuint) = nullptr;
        void(SUIKODEN_GLAPI *texParameteri)(GLenum, GLenum, GLint) = nullptr;
        void(SUIKODEN_GLAPI *compressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *) = nullptr;
        GLenum(SUIKODEN_GLAPI *getError)() = nullptr;
        void(SUIKODEN_GLAPI *getTexImage)(GLenum, GLint, GLenum, GLenum, void *) = nullptr;
        void(SUIKODEN_GLAPI *deleteTextures)(GLsizei, const GLuint *) = nullptr;
        bool load()
        {
            genTextures = reinterpret_cast<decltype(genTextures)>(glfwGetProcAddress("glGenTextures"));
            bindTexture = reinterpret_cast<decltype(bindTexture)>(glfwGetProcAddress("glBindTexture"));
            texParameteri = reinterpret_cast<decltype(texParameteri)>(glfwGetProcAddress("glTexParameteri"));
            compressedTexImage2D = reinterpret_cast<decltype(compressedTexImage2D)>(glfwGetProcAddress("glCompressedTexImage2D"));
            getError = reinterpret_cast<decltype(getError)>(glfwGetProcAddress("glGetError"));
            getTexImage = reinterpret_cast<decltype(getTexImage)>(glfwGetProcAddress("glGetTexImage"));
            deleteTextures = reinterpret_cast<decltype(deleteTextures)>(glfwGetProcAddress("glDeleteTextures"));
            return genTextures && bindTexture && texParameteri && compressedTexImage2D && getError && getTexImage && deleteTextures;
        }
    };

    std::filesystem::path packDir()
    {
        if (const char *v = suikodenSwitch(suikoden_switch::HD_DIR); v && *v)
            return v;
        const auto data = suikodenDataDir(); // (SUIKODEN_DATA_DIR under RecompLauncher)
        if (data.empty())
            return {};
        return data / "textures" / "SLUS-21291" / "replacements";
    }

    std::filesystem::path findFile(const std::filesystem::path &dir, const std::string &name)
    {
        std::error_code ec;
        for (const auto &sub : {dir / "UI" / name, dir / name})
            if (std::filesystem::exists(sub, ec))
                return sub;
        return {};
    }

    // Level 0 of a DDS file (BC1/BC3/BC7, or 32-bit BGRA) as a plain RGBA texture with the PS2's
    // alpha (0x80 = opaque) doubled to the full range, so it draws with raylib's default shader.
    // Compressed data is decompressed by the driver: uploaded, read back (glGetTexImage), dropped.
    Texture2D fromRgba(std::vector<uint8_t> &rgba, int w, int h, bool ps2Alpha = true)
    {
        if (ps2Alpha)
            for (size_t i = 0; i < size_t(w) * h; ++i)
                rgba[i * 4 + 3] = uint8_t(std::min(255, rgba[i * 4 + 3] * 2));
        Image image{rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        Texture2D t = LoadTextureFromImage(image);
        if (t.id != 0)
            SetTextureFilter(t, TEXTURE_FILTER_BILINEAR);
        return t;
    }

    bool loadDds(const std::filesystem::path &path, Gl &gl, Texture2D &out)
    {
        std::ifstream in(path, std::ios::binary);
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (d.size() < 128 || std::memcmp(d.data(), "DDS ", 4) != 0)
            return false;
        auto u32 = [&d](size_t o) { uint32_t v; std::memcpy(&v, d.data() + o, 4); return v; };
        const int h = int(u32(12)), w = int(u32(16));
        size_t offset = 128;
        GLenum format = 0;
        const uint32_t fourcc = u32(84);
        if (fourcc == 0x30315844u) // DX10
        {
            const uint32_t dxgi = u32(128);
            offset = 148;
            format = (dxgi == 71 || dxgi == 72) ? kBc1 : (dxgi == 77 || dxgi == 78) ? kBc3 : (dxgi == 98 || dxgi == 99) ? kBc7 : 0;
            if (format == 0)
                return false;
        }
        else if (fourcc == 0x31545844u)
            format = kBc1;
        else if (fourcc == 0x35545844u)
            format = kBc3;
        if (format == 0)
        {
            // Uncompressed 32-bit (masks R 0xFF0000: BGRA in memory).
            if (u32(88) != 32 || d.size() < offset + size_t(w) * h * 4)
                return false;
            std::vector<uint8_t> p(d.begin() + std::ptrdiff_t(offset), d.begin() + std::ptrdiff_t(offset + size_t(w) * h * 4));
            if (u32(92) == 0x00FF0000u) // R mask: stored BGRA
                for (size_t i = 0; i < size_t(w) * h; ++i)
                    std::swap(p[i * 4], p[i * 4 + 2]);
            out = fromRgba(p, w, h);
            return out.id != 0;
        }
        const size_t blockBytes = format == kBc1 ? 8 : 16;
        const size_t size = size_t((w + 3) / 4) * size_t((h + 3) / 4) * blockBytes;
        if (d.size() < offset + size)
            return false;
        rlDrawRenderBatchActive();
        while (gl.getError() != 0)
        {
        }
        GLuint id = 0;
        gl.genTextures(1, &id);
        gl.bindTexture(kTexture2D, id);
        gl.texParameteri(kTexture2D, kMinFilter, kLinear);
        gl.texParameteri(kTexture2D, kMagFilter, kLinear);
        gl.texParameteri(kTexture2D, kWrapS, kClampToEdge);
        gl.texParameteri(kTexture2D, kWrapT, kClampToEdge);
        gl.compressedTexImage2D(kTexture2D, 0, format, w, h, 0, GLsizei(size), d.data() + offset);
        GLenum error = gl.getError();
        std::vector<uint8_t> rgba(size_t(w) * h * 4);
        if (error == 0)
        {
            gl.getTexImage(kTexture2D, 0, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, rgba.data());
            error = gl.getError();
        }
        gl.bindTexture(kTexture2D, 0);
        gl.deleteTextures(1, &id);
        if (error != 0)
        {
            std::fprintf(stderr, "[GAMEUI] %s: OpenGL error 0x%X\n", path.filename().string().c_str(), error);
            return false;
        }
        out = fromRgba(rgba, w, h);
        return out.id != 0;
    }

    struct Ui
    {
        bool tried = false, ok = false;
        Texture2D frame{}, font{}, bar{};
        // Pack texels per texture texel: 1 with the HD pack, 1/4 with the disc's art.
        float frameScale = 1, fontScale = 1;
        // Screen mapping of the game's 640x448 space.
        float x0 = 0, y0 = 0, ux = 1, uy = 1;
    } g_ui;


    bool loadPack();
    bool loadDisc();

    bool load()
    {
        g_ui.tried = true;
        const char *off = suikodenSwitch(suikoden_switch::GAME_UI);
        const char *hd = suikodenSwitch(suikoden_switch::HD_TEXTURES);
        if (off && off[0] == '0')
            return false;
        if (!(hd && hd[0] == '0') && loadPack())
            return true;
        return loadDisc();
    }

    bool loadDisc()
    {
        SuikodenDiscImage frame, bar, font;
        if (!suikodenDiscArt(frame, bar, font))
        {
            std::fprintf(stderr, "[GAMEUI] no window art: plain dialogs\n");
            return false;
        }
        g_ui.frame = fromRgba(frame.rgba, frame.width, frame.height, false);
        g_ui.bar = fromRgba(bar.rgba, bar.width, bar.height, false);
        g_ui.font = fromRgba(font.rgba, font.width, font.height, false);
        if (g_ui.frame.id == 0 || g_ui.bar.id == 0 || g_ui.font.id == 0)
        {
            std::fprintf(stderr, "[GAMEUI] could not upload the disc's window art: plain dialogs\n");
            return false;
        }
        g_ui.frameScale = float(g_ui.frame.width) / 256.0f;
        g_ui.fontScale = float(g_ui.font.width) / 1024.0f;
        std::fprintf(stderr, "[GAMEUI] window art loaded from the disc\n");
        return true;
    }

    bool loadPack()
    {
        const std::filesystem::path dir = packDir();
        const std::filesystem::path frame = findFile(dir, "e740a895959158ed-fbdacd8e8e33a876-00005d93.dds");
        const std::filesystem::path font = findFile(dir, "d2e41745c8547fa8-a5afe48bc10e5f03-00006214.dds");
        const std::filesystem::path bar = findFile(dir, "7454444d9c8d6399-b8a615698c7ffe1e-00005553.dds");
        Gl gl;
        if (frame.empty() || font.empty() || bar.empty() || !gl.load())
        {
            std::fprintf(stderr, "[GAMEUI] HD pack window art not found\n");
            return false;
        }
        if (!loadDds(frame, gl, g_ui.frame) || !loadDds(font, gl, g_ui.font) || !loadDds(bar, gl, g_ui.bar))
        {
            for (Texture2D *t : {&g_ui.frame, &g_ui.font, &g_ui.bar})
                if (t->id != 0)
                {
                    UnloadTexture(*t);
                    *t = Texture2D{};
                }
            std::fprintf(stderr, "[GAMEUI] could not load the HD pack's window art\n");
            return false;
        }
        g_ui.frameScale = float(g_ui.frame.width) / 256.0f;
        g_ui.fontScale = float(g_ui.font.width) / 1024.0f;
        std::fprintf(stderr, "[GAMEUI] window art loaded from %s\n", dir.string().c_str());
        return true;
    }

    Rectangle screen(float x, float y, float w, float h)
    {
        return Rectangle{g_ui.x0 + x * g_ui.ux, g_ui.y0 + y * g_ui.uy, w * g_ui.ux, h * g_ui.uy};
    }

    // One glyph of the font (25 cells of 10x20 game texels per row from Latin-1 0x20; the HD pack's
    // atlas is 4x the disc's 256x256, g_ui.fontScale = atlas width / 1024) into a screen cell.
    // Bilinear sampling at the cell's edge reads the next cell: in the HD atlas the left edge of
    // "@" showed as a sliver after every "?". Source and screen rectangles are both pulled in by
    // half a game texel, so the glyph keeps its size and place and only the cell's outer half texel
    // (blank) is not drawn, as SUIKODEN_HD_FONT_INSET does for the game's own text (DEVLOG "Thin
    // white line after "?": the next HD glyph").
    void drawGlyph(int index, Rectangle cell, Color tint)
    {
        const float k = g_ui.fontScale;
        const float half = 2.0f * k;  // half a game texel in atlas pixels (a texel is 4k)
        const Rectangle src{float(index % 25) * 40.0f * k + half, float(index / 25) * 80.0f * k + half,
                            40.0f * k - 2.0f * half, 80.0f * k - 2.0f * half};
        const float hx = cell.width / 20.0f, hy = cell.height / 40.0f;  // half a texel on screen
        DrawTexturePro(g_ui.font, src, Rectangle{cell.x + hx, cell.y + hy, cell.width - 2.0f * hx, cell.height - 2.0f * hy},
                       Vector2{0, 0}, 0.0f, tint);
    }

    void piece(const Rectangle &src, float x, float y, float w, float h, bool mirror)
    {
        const float k = g_ui.frameScale;
        Rectangle s{src.x * k, src.y * k, src.width * k, src.height * k};
        if (mirror)
            s.width = -s.width;
        DrawTexturePro(g_ui.frame, s, screen(x, y, w, h), Vector2{0, 0}, 0.0f, WHITE);
    }
}

// Window thread. Loads the art on first use; false when it is not available.
bool suikodenUiBegin(int width, int height)
{
    if (!g_ui.tried)
        g_ui.ok = load();
    if (!g_ui.ok)
        return false;
    const float areaW = std::min(float(width), float(height) * 4.0f / 3.0f);
    const float areaH = areaW * 3.0f / 4.0f;
    g_ui.x0 = (float(width) - areaW) / 2.0f;
    g_ui.y0 = (float(height) - areaH) / 2.0f;
    g_ui.ux = areaW / 640.0f;
    g_ui.uy = areaH / 448.0f;
    return true;
}

void suikodenUiEnd()
{
}

// A window in the game's 640x448 space: the name-entry frame piece in nine slices (HD texels;
// 4 texels = 1 PS2 pixel). Corners and edges keep their size, the middle stretches.
void suikodenUiWindow(float x, float y, float w, float h)
{
    // Corners: HD x 0-24, y 0-24 (ornament) and y 104-125. The stretched parts come from x 36-56 /
    // y 36-96, past the ornament's shading (stretching x 24-56 smeared it, quit-game-ui-2063).
    constexpr float L = 24, T = 24, B0 = 104, B1 = 125, M0 = 36, M1 = 56, V0 = 36, V1 = 96;
    const float l = L / 4.0f, t = T / 4.0f, b = (B1 - B0) / 4.0f;
    const float mw = w - 2.0f * l, mh = h - t - b;
    // Top row
    piece({0, 0, L, T}, x, y, l, t, false);
    piece({M0, 0, M1 - M0, T}, x + l, y, mw, t, false);
    piece({0, 0, L, T}, x + w - l, y, l, t, true);
    // Middle
    piece({0, V0, L, V1 - V0}, x, y + t, l, mh, false);
    piece({M0, V0, M1 - M0, V1 - V0}, x + l, y + t, mw, mh, false);
    piece({0, V0, L, V1 - V0}, x + w - l, y + t, l, mh, true);
    // Bottom row
    piece({0, B0, L, B1 - B0}, x, y + h - b, l, b, false);
    piece({M0, B0, M1 - M0, B1 - B0}, x + l, y + h - b, mw, b, false);
    piece({0, B0, L, B1 - B0}, x + w - l, y + h - b, l, b, true);
}

// The gold selection bar behind a choice.
void suikodenUiBar(float x, float y, float w, float h)
{
    DrawTexturePro(g_ui.bar, Rectangle{0, 0, float(g_ui.bar.width), float(g_ui.bar.height)}, screen(x, y, w, h), Vector2{0, 0}, 0.0f, WHITE);
}

// Text in the game's font (Latin-1), 10x20 PS2 pixels per character.
float suikodenUiTextWidth(const std::string &latin1)
{
    return float(latin1.size()) * 10.0f;
}

void suikodenUiText(float x, float y, const std::string &latin1, Color tint)
{
    for (size_t i = 0; i < latin1.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char>(latin1[i]);
        if (c < 0x20 || c == ' ')
            continue;
        drawGlyph(c - 0x20, screen(x + float(i) * 10.0f, y, 10.0f, 20.0f), tint);
    }
}

// A screen rectangle for a rectangle of the game's 640x448 space (after suikodenUiBegin).
Rectangle suikodenUiScreenRect(float x, float y, float w, float h)
{
    return screen(x, y, w, h);
}

// On-screen messages ("Auto-saved", "Saving your place..."; runtime/suikoden5_savestate.cpp) as a
// small game window at the top centre of the game's picture. Called by the window loop
// (tools/cmake/runtime-integration.cmake); false when the art is missing (the plain label is drawn).
bool suikodenUiToast(int width, int height, const std::string &text)
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::GAME_UI); return !(v && v[0] == '0'); }();
    if (!on)
        return false;
    if (!g_ui.tried)
        g_ui.ok = load();
    if (!g_ui.ok)
        return false;
    // Messages are Latin-1, translated ones with accents (runtime/suikoden5_i18n.h): the game's
    // font has 0xA0-0xFF. Control bytes and 0x7F-0x9F show as spaces (eu-speech-de-99 lost its "ü"
    // when only ASCII was kept).
    std::string latin1;
    for (unsigned char c : text)
        latin1.push_back((c >= 0x20 && c < 0x7F) || c >= 0xA0 ? char(c) : ' ');
    // Top centre: clear of the battle menus and HP boxes (top corners), the battle speed hint and
    // NOW LOADING (bottom right) and the dialogue boxes (bottom); toast-*-2074..2076.
    const float w = std::min(624.0f, suikodenUiTextWidth(latin1) + 36.0f), h = 40.0f;
    const float x = (640.0f - w) / 2.0f, y = 12.0f;
    suikodenUiBegin(width, height);
    suikodenUiWindow(x, y, w, h);
    suikodenUiText(x + (w - suikodenUiTextWidth(latin1)) / 2.0f, y + 10.0f, latin1, WHITE);
    // SUIKODEN_TOAST_SHOT=1 (probes): the window 0.4 s after each new message, toast-N.png.
    static const bool shots = [] { const char *v = suikodenSwitch(suikoden_switch::TOAST_SHOT); return v && v[0] == '1'; }();
    if (shots)
    {
        static std::string last;
        static int count = 0, frames = 0;
        if (text != last)
        {
            last = text;
            frames = 0;
        }
        if (++frames == 24)
            if (const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR); dir && dir[0])
            {
                rlDrawRenderBatchActive();
                Image image = LoadImageFromScreen();
                ExportImage(image, (std::string(dir) + "/toast-" + std::to_string(++count) + ".png").c_str());
                UnloadImage(image);
            }
    }
    return true;
}

// The frame-rate counter for players (PC Settings > Show frame rate; F3 in development builds): only the number of
// pictures shown per second, at the window's top right, in the game's font at 80% opacity. No
// frame, box or shadow (user decision 2026-11-28). False without the art.
bool suikodenUiCounter(int width, int height, const char *text)
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::GAME_UI); return !(v && v[0] == '0'); }();
    if (!on)
        return false;
    if (!g_ui.tried)
        g_ui.ok = load();
    if (!g_ui.ok)
        return false;
    const float gh = float(height) / 448.0f * 8.0f;  // glyph cell height: 8 game lines
    const float gw = gh * 0.5f * (448.0f / 480.0f);  // PS2 pixels are 448/480 as wide as high
    const float margin = gh * 0.6f;
    const size_t n = std::strlen(text);
    const float x0 = float(width) - margin - float(n) * gw, y0 = margin * 0.5f;
    for (size_t i = 0; i < n; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c <= 0x20)
            continue;
        drawGlyph(c - 0x20, Rectangle{x0 + float(i) * gw, y0, gw, gh}, Color{255, 255, 255, 204});
    }
    return true;
}

// The window's game picture textures: the renderer's scanout alpha is not opacity, so sampling
// reads alpha as 1 (GL_TEXTURE_SWIZZLE_A = GL_ONE) instead of the window rewriting the alpha byte
// of every pixel before each upload (DEVLOG "Window thread: the picture without copies").
void suikodenTextureOpaque(unsigned int id)
{
    using TexParameteri = void(SUIKODEN_GLAPI *)(GLenum, GLenum, GLint);
    using BindTexture = void(SUIKODEN_GLAPI *)(GLenum, GLuint);
    static const auto texParameteri = reinterpret_cast<TexParameteri>(glfwGetProcAddress("glTexParameteri"));
    static const auto bindTexture = reinterpret_cast<BindTexture>(glfwGetProcAddress("glBindTexture"));
    if (!texParameteri || !bindTexture || id == 0)
        return;
    rlDrawRenderBatchActive();
    bindTexture(kTexture2D, id);
    texParameteri(kTexture2D, 0x8E45 /* GL_TEXTURE_SWIZZLE_A */, 1 /* GL_ONE */);
    bindTexture(kTexture2D, 0);
}
