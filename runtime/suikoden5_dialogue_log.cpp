// Dialogue log (DEVLOG "Dialogue log"; ROADMAP "Quality of life and accessibility").
// The EE side (runtime/suikoden5_text.cpp) passes every dialogue line the game shows, with its
// speaker, already expanded by the game ($N: the Prince's name) and in the game's Latin-1. The
// window keeps the last kMaxEntries lines.
//
// L (keyboard) or R3 (controller) opens the log; the game is paused meanwhile
// (g_suikodenPauseGame). Up/Down scroll a line, Page Up/Page Down or L1/R1 a page, Home/End jump;
// L, R3, Esc, Backspace or Circle close it. #Name# and [Place] keep the game's highlights.
// SUIKODEN_DIALOGUE_LOG=0 turns the capture (and so the log) off. Script step dlog opens it, writes
// dialogue-log.png into SUIKODEN_VRAM_DUMP_DIR after 1 s and closes it after 2 s (probes).
#include "raylib.h"
#include "rlgl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

extern std::atomic<bool> g_suikodenPauseGame; // runtime/suikoden5_savestate.cpp
bool suikodenResumePromptOpen();              // runtime/suikoden5_savestate.cpp
bool suikodenMenuOpen();                      // runtime/suikoden5_menu.cpp (debug menu)
void suikodenMenuHoldInput();
std::atomic<bool> g_suikodenDialogueLogToggle{false}; // script step dlog

namespace
{
    constexpr size_t kMaxEntries = 1000;

    struct Entry
    {
        std::string speaker, text; // Latin-1, the game's markers kept
    };
    std::mutex g_mutex;
    std::deque<Entry> g_entries;
    uint64_t g_generation = 0; // bumped by every change, for the window's layout cache

    // The game's string: '\n' are its line breaks in the box (some from its own wrapping), so
    // they become spaces; the log wraps to its own width.
    std::string flatten(const std::string &s)
    {
        std::string out;
        for (char c : s)
        {
            if (c == '\n' || c == '\t' || c == '\r')
                c = ' ';
            if (c == ' ' && (out.empty() || out.back() == ' '))
                continue;
            out.push_back(c);
        }
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        return out;
    }

    bool placeholder(const std::string &s)
    {
        // "_@" strings: the game draws them as dashes (name boxes of unknown speakers).
        return s.find_first_not_of("- ") == std::string::npos;
    }
}

// EE thread.
void suikodenDialogueLogAdd(const std::string &speaker, const std::string &text)
{
    Entry e{flatten(speaker), flatten(text)};
    if (e.text.empty() || placeholder(e.text))
        return;
    if (placeholder(e.speaker))
        e.speaker.clear();
    static const bool print = [] { const char *v = std::getenv("SUIKODEN_DIALOGUE_LOG"); return v && std::strcmp(v, "2") == 0; }();
    if (print)
        std::fprintf(stderr, "[DLOG] %s: %s\n", e.speaker.empty() ? "-" : e.speaker.c_str(), e.text.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    g_entries.push_back(std::move(e));
    while (g_entries.size() > kMaxEntries)
        g_entries.pop_front();
    ++g_generation;
}

namespace
{
    // ---- window side ----
    const Color kPanel{16, 18, 26, 246};
    const Color kBorder{200, 170, 90, 255};
    const Color kTitle{240, 210, 130, 255};
    const Color kSpeaker{232, 196, 110, 255};
    const Color kText{226, 228, 236, 255};
    const Color kName{130, 200, 255, 255};  // #Name#
    const Color kPlace{150, 230, 150, 255}; // [Place]
    const Color kHint{150, 155, 175, 255};

    std::string utf8(const std::string &latin1)
    {
        std::string out;
        for (unsigned char c : latin1)
        {
            if (c < 0x80)
                out.push_back(char(c));
            else
            {
                out.push_back(char(0xC0 | (c >> 6)));
                out.push_back(char(0x80 | (c & 0x3F)));
            }
        }
        return out;
    }

    Font g_font{};
    int g_fontSize = 0;
    bool g_fontLoaded = false;

    std::string fontPath()
    {
        if (const char *v = std::getenv("SUIKODEN_DIALOGUE_LOG_FONT"); v && *v)
            return v;
        const char *windir = std::getenv("WINDIR");
        const std::string fonts = std::string(windir && *windir ? windir : "C:\\Windows") + "\\Fonts\\";
        for (const char *name : {"segoeui.ttf", "calibri.ttf", "arial.ttf"})
            if (std::filesystem::exists(fonts + name))
                return fonts + name;
        return {};
    }

    const Font &font(int size)
    {
        if (g_fontSize == size)
            return g_fontLoaded ? g_font : (g_font = GetFontDefault());
        if (g_fontLoaded)
            UnloadFont(g_font);
        g_fontLoaded = false;
        g_fontSize = size;
        const std::string path = fontPath();
        if (!path.empty())
        {
            std::vector<int> cps;
            for (int c = 32; c < 127; ++c)
                cps.push_back(c);
            for (int c = 0xA0; c <= 0xFF; ++c)
                cps.push_back(c);
            g_font = LoadFontEx(path.c_str(), size, cps.data(), int(cps.size()));
            g_fontLoaded = g_font.texture.id != 0;
            if (g_fontLoaded)
                SetTextureFilter(g_font.texture, TEXTURE_FILTER_BILINEAR);
        }
        if (!g_fontLoaded)
            g_font = GetFontDefault();
        return g_font;
    }

    float measure(const Font &f, int size, const std::string &u)
    {
        return MeasureTextEx(f, u.c_str(), float(size), 0.0f).x;
    }

    struct Piece
    {
        float x;
        std::string text; // UTF-8
        Color colour;
    };
    struct Line
    {
        std::vector<Piece> pieces;
        float gapAfter = 0; // extra space below (between entries)
    };

    // One entry's text, wrapped to `width`, with the game's highlight markers turned into colours.
    void layoutText(const Font &f, int size, const std::string &text, float indent, float width, std::vector<Line> &lines)
    {
        struct Word
        {
            std::string text;
            Color colour;
            bool spaceBefore;
        };
        std::vector<Word> words;
        bool name = false, place = false, space = false;
        std::string cur;
        Color curColour = kText;
        auto flush = [&] {
            if (!cur.empty())
                words.push_back({utf8(cur), curColour, space});
            cur.clear();
            space = false;
        };
        for (char c : text)
        {
            const Color colour = name ? kName : place ? kPlace : kText;
            if (c == '#' || c == '[' || c == ']')
            {
                // Markers split a word into differently coloured parts without a space.
                if (!cur.empty())
                {
                    words.push_back({utf8(cur), curColour, space});
                    cur.clear();
                    space = false;
                }
                if (c == '#')
                    name = !name;
                else
                    place = c == '[';
                continue;
            }
            if (c == ' ')
            {
                flush();
                space = true;
                continue;
            }
            if (cur.empty())
                curColour = colour;
            cur.push_back(c);
        }
        flush();
        const float spaceW = measure(f, size, " ");
        Line line;
        float x = indent;
        for (const Word &w : words)
        {
            const float ww = measure(f, size, w.text);
            const float sx = (w.spaceBefore && x > indent) ? spaceW : 0.0f;
            if (x + sx + ww > width && x > indent)
            {
                lines.push_back(std::move(line));
                line = Line{};
                x = indent;
            }
            else
                x += sx;
            line.pieces.push_back({x, w.text, w.colour});
            x += ww;
        }
        if (!line.pieces.empty())
            lines.push_back(std::move(line));
    }

    std::vector<Line> g_lines;
    uint64_t g_layoutGeneration = ~0ull;
    int g_layoutSize = 0;
    float g_layoutWidth = 0;

    void layout(const Font &f, int size, float width)
    {
        std::vector<Entry> entries;
        uint64_t generation;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            generation = g_generation;
            if (generation == g_layoutGeneration && size == g_layoutSize && width == g_layoutWidth)
                return;
            entries.assign(g_entries.begin(), g_entries.end());
        }
        g_lines.clear();
        const float indent = float(size);
        const std::string *previous = nullptr;
        for (const Entry &e : entries)
        {
            // The speaker is repeated only when it changes.
            if (!e.speaker.empty() && (!previous || *previous != e.speaker))
            {
                if (!g_lines.empty())
                    g_lines.back().gapAfter = float(size) * 0.6f;
                Line l;
                l.pieces.push_back({0.0f, utf8(e.speaker), kSpeaker});
                g_lines.push_back(std::move(l));
            }
            else if (e.speaker.empty() && !g_lines.empty())
                g_lines.back().gapAfter = float(size) * 0.6f;
            previous = &e.speaker;
            layoutText(f, size, e.text, e.speaker.empty() ? 0.0f : indent, width, g_lines);
            if (!g_lines.empty())
                g_lines.back().gapAfter = std::max(g_lines.back().gapAfter, float(size) * 0.25f);
        }
        g_layoutGeneration = generation;
        g_layoutSize = size;
        g_layoutWidth = width;
    }

    bool g_open = false;
    float g_scroll = 0; // pixels above the newest line (0: the end of the log)
    bool g_scripted = false;
    std::chrono::steady_clock::time_point g_openedAt;

    bool padPressed(int button)
    {
        return IsGamepadAvailable(0) && IsGamepadButtonPressed(0, button);
    }
    bool padDown(int button)
    {
        return IsGamepadAvailable(0) && IsGamepadButtonDown(0, button);
    }

    void setOpen(bool open)
    {
        if (open == g_open)
            return;
        g_open = open;
        g_scroll = 0;
        if (open)
        {
            g_openedAt = std::chrono::steady_clock::now();
            SetExitKey(KEY_NULL); // Esc closes the log
            g_suikodenPauseGame.store(true, std::memory_order_release);
        }
        else
        {
            SetExitKey(KEY_ESCAPE);
            suikodenMenuHoldInput(); // the closing press does not reach the game
            g_suikodenPauseGame.store(false, std::memory_order_release);
            g_scripted = false;
        }
        std::fprintf(stderr, "[DLOG] %s\n", open ? "open" : "closed");
    }
}

bool suikodenDialogueLogOpen()
{
    return g_open;
}

void suikodenDialogueLogClose()
{
    setOpen(false);
}

// Window thread, every drawn frame (from suikodenResumeFrame, under the quit dialog).
void suikodenDialogueLogFrame(int width, int height)
{
    static const bool enabled = [] { const char *v = std::getenv("SUIKODEN_DIALOGUE_LOG"); return !(v && std::strcmp(v, "0") == 0); }();
    if (!enabled)
        return;
    const bool toggle = IsKeyPressed(KEY_L) || (padPressed(GAMEPAD_BUTTON_RIGHT_THUMB) && !padDown(GAMEPAD_BUTTON_LEFT_THUMB));
    if (!g_open)
    {
        // Not over the quit dialog / a pause, the resume prompt or the debug menu. A scripted
        // request waits until the log can open.
        const bool scripted = g_suikodenDialogueLogToggle.load();
        if ((toggle || scripted) && !g_suikodenPauseGame.load() && !suikodenResumePromptOpen() && !suikodenMenuOpen())
        {
            g_suikodenDialogueLogToggle.store(false);
            setOpen(true);
            g_scripted = scripted;
        }
        if (!g_open)
            return;
    }
    else if (toggle || IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) ||
             (g_scripted && std::chrono::steady_clock::now() - g_openedAt > std::chrono::milliseconds(2000)))
    {
        setOpen(false);
        return;
    }

    const int size = std::max(16, height / 32);
    const Font &f = font(size);
    const int margin = std::max(16, height / 20);
    const float panelW = std::min(float(width - 2 * 16), float(size) * 38.0f);
    const float panelH = float(height - 2 * margin);
    const float px = (float(width) - panelW) / 2.0f, py = float(margin);
    const float pad = float(size);
    const float textW = panelW - 2.0f * pad;
    const float lineH = float(size) * 1.3f;
    const float top = py + pad + float(size) * 2.0f;              // below the title
    const float bottom = py + panelH - pad - float(size) * 1.6f;  // above the hint
    layout(f, size, textW);

    float total = 0;
    for (const Line &l : g_lines)
        total += lineH + l.gapAfter;
    const float view = bottom - top;
    const float maxScroll = std::max(0.0f, total - view);
    auto pressed = [](int key) { return IsKeyPressed(key) || IsKeyPressedRepeat(key); };
    if (pressed(KEY_UP) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_UP))
        g_scroll += lineH;
    if (pressed(KEY_DOWN) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN))
        g_scroll -= lineH;
    if (pressed(KEY_PAGE_UP) || padPressed(GAMEPAD_BUTTON_LEFT_TRIGGER_1))
        g_scroll += view - lineH;
    if (pressed(KEY_PAGE_DOWN) || padPressed(GAMEPAD_BUTTON_RIGHT_TRIGGER_1))
        g_scroll -= view - lineH;
    if (IsKeyPressed(KEY_HOME))
        g_scroll = maxScroll;
    if (IsKeyPressed(KEY_END))
        g_scroll = 0;
    // Held D-pad (after a short delay) or a stick: scroll smoothly.
    if (IsGamepadAvailable(0))
    {
        static float held = 0;
        float dpad = padDown(GAMEPAD_BUTTON_LEFT_FACE_UP) ? -1.0f : padDown(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ? 1.0f : 0.0f;
        held = dpad != 0.0f ? held + GetFrameTime() : 0.0f;
        float axis = GetGamepadAxisMovement(0, GAMEPAD_AXIS_LEFT_Y) + GetGamepadAxisMovement(0, GAMEPAD_AXIS_RIGHT_Y);
        if (held > 0.3f)
            axis = dpad;
        if (std::fabs(axis) > 0.3f)
            g_scroll -= axis * lineH * 12.0f * GetFrameTime();
    }
    g_scroll -= GetMouseWheelMove() * lineH * 3.0f;
    g_scroll = std::clamp(g_scroll, 0.0f, maxScroll);

    DrawRectangle(0, 0, width, height, Color{0, 0, 0, 170});
    DrawRectangleRounded(Rectangle{px, py, panelW, panelH}, 0.02f, 8, kPanel);
    DrawRectangleRoundedLinesEx(Rectangle{px, py, panelW, panelH}, 0.02f, 8, 2.0f, kBorder);
    const float titleSize = float(size) * 1.2f;
    const char *title = "Dialogue log";
    DrawTextEx(f, title, Vector2{px + (panelW - MeasureTextEx(f, title, titleSize, 0).x) / 2.0f, py + pad * 0.7f}, titleSize, 0, kTitle);

    if (g_lines.empty())
    {
        const char *none = "No dialogue yet.";
        DrawTextEx(f, none, Vector2{px + (panelW - measure(f, size, none)) / 2.0f, top + view / 2.0f - float(size)}, float(size), 0, kHint);
    }
    else
    {
        BeginScissorMode(int(px + 2), int(top), int(panelW - 4), int(view));
        // Newest at the bottom: lay the lines out upwards from the end.
        float y = bottom + g_scroll;
        for (size_t i = g_lines.size(); i-- > 0;)
        {
            const Line &l = g_lines[i];
            y -= lineH + l.gapAfter;
            if (y > bottom)
                continue;
            if (y + lineH < top)
                break;
            for (const Piece &p : l.pieces)
                DrawTextEx(f, p.text.c_str(), Vector2{px + pad + p.x, y}, float(size), 0, p.colour);
        }
        EndScissorMode();
        // Scroll bar.
        if (maxScroll > 0)
        {
            const float barH = std::max(float(size), view * view / total);
            const float barY = top + (view - barH) * (1.0f - g_scroll / maxScroll);
            DrawRectangle(int(px + panelW - pad * 0.5f), int(barY), 3, int(barH), Color{200, 170, 90, 160});
        }
    }
    const char *hint = IsGamepadAvailable(0) ? "D-pad: scroll    L1/R1: page    Circle or R3: close"
                                             : "Up/Down: scroll    Page Up/Down: page    L or Esc: close";
    const float hintSize = float(size) * 0.8f;
    DrawTextEx(f, hint, Vector2{px + (panelW - MeasureTextEx(f, hint, hintSize, 0).x) / 2.0f, py + panelH - pad - hintSize}, hintSize, 0, kHint);

    // Probe screenshot (script step dlog).
    static bool shot = false;
    const char *dir = std::getenv("SUIKODEN_VRAM_DUMP_DIR");
    if (g_scripted && !shot && dir && dir[0] && std::chrono::steady_clock::now() - g_openedAt > std::chrono::milliseconds(1000))
    {
        shot = true;
        rlDrawRenderBatchActive();
        Image image = LoadImageFromScreen();
        const std::string path = std::string(dir) + "/dialogue-log.png";
        ExportImage(image, path.c_str());
        UnloadImage(image);
    }
}
