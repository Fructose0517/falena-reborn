// Debug options overlay (DEVLOG "In-game options menu"; SUIKODEN_DEBUG_MENU=1). F1, or L3 + R3, opens and
// closes it; Up/Down choose an option, Left/Right (or Enter / Cross) change it, Backspace, Esc or
// Circle close it. While it is open the game sees no input (suikodenMenuFilter) and Esc does not
// quit. The game keeps running behind it.
//
// Every option is one of the existing settings variables (DEVLOG "Settings file"). A change is
// written at once to the settings file (%LOCALAPPDATA%\Falena-Reborn\settings.ini, or the file
// SUIKODEN_SETTINGS names; nothing is written with SUIKODEN_SETTINGS=0); choosing an option's
// default removes its line. Options marked "restart" take effect at the next start; the others
// apply at once.
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "raylib.h"

bool suikodenFramegenGeometry();            // runtime/suikoden5_framegen.cpp
bool suikodenFramegenEnabled();
void suikodenFramegenSetEnabled(bool on);
bool suikodenUpscaleFsr();                  // runtime/suikoden5_upscale.cpp
void suikodenUpscaleSetFsr(bool on);
bool suikodenColourOn();                    // runtime/suikoden5_colour.cpp
void suikodenColourSet(bool on);
int suikodenColourBlind();
int suikodenScreenShading();     // runtime/suikoden5_pgs.cpp
void suikodenScreenShadingSet(int mode);
void suikodenColourBlindSet(int mode);
void suikodenAutoSaveSet(bool on);            // runtime/suikoden5_savestate.cpp
bool &suikodenShowFps();                    // below (F3 and the menu)
bool &suikodenPauseInBackground();          // runtime/suikoden5_resume.cpp
void suikodenAutoAdvanceSet(int mode);      // runtime/suikoden5_text.cpp: 0 off, 1 normal, 2 fast
void suikodenSpeechSet(int mode);            // runtime/suikoden5_speech.cpp
void suikodenSpeechSetRate(const char *value);
int suikodenBattleSpeed();                  // runtime/suikoden5_turbo.cpp
void suikodenSetBattleSpeed(int speed);
void suikodenSetPromptStyle(int style);
void suikodenGameVolumeChanged();           // runtime/suikoden5_options_page.cpp

namespace
{
    std::atomic<bool> g_open{false};
    std::atomic<bool> g_holdInput{false}; // after closing: no input until every button is released

    std::string settingsPath()
    {
        if (const char *v = suikodenSwitch(suikoden_switch::SETTINGS); v && v[0])
            return std::strcmp(v, "0") == 0 ? std::string() : std::string(v);
        if (const auto dir = suikodenDataDir(); !dir.empty())
            return (dir / "settings.ini").string();
        return {};
    }

    std::string trim(const std::string &s)
    {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
            ++a;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
            --b;
        return s.substr(a, b - a);
    }

    // Sets NAME=value in the settings file (an empty value removes the line); other lines and
    // comments are kept.
    bool writeSetting(const std::string &name, const std::string &value)
    {
        const std::string path = settingsPath();
        if (path.empty())
            return false;
        std::vector<std::string> lines;
        {
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line))
                lines.push_back(line);
        }
        bool done = false;
        std::vector<std::string> out;
        for (const std::string &line : lines)
        {
            std::string code = line;
            const size_t comment = code.find_first_of("#;");
            if (comment != std::string::npos)
                code.resize(comment);
            const size_t eq = code.find('=');
            std::string key = eq == std::string::npos ? std::string() : trim(code.substr(0, eq));
            for (const suikoden_switch::Alias *a = suikoden_switch::kAliases; a->oldName; ++a)
                if (key == a->oldName)
                    key = a->name; // a line under a renamed switch's old name is replaced too
            if (eq != std::string::npos && key == name)
            {
                if (!value.empty() && !done)
                    out.push_back(name + "=" + value);
                done = true;
                continue;
            }
            out.push_back(line);
        }
        if (!done && !value.empty())
            out.push_back(name + "=" + value);
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
        std::ofstream file(path, std::ios::trunc);
        if (!file)
            return false;
        for (const std::string &line : out)
            file << line << "\n";
        return true;
    }

    struct Choice
    {
        const char *label;
        const char *value; // written to the settings file; "" = the default (line removed)
        const char *sets = nullptr; // a Preset's choice: "NAME=value;..." it writes (nullptr: Custom)
    };

    enum class Live
    {
        Restart,
        WindowMode,
        WindowSize,
        Upscale,
        ShowFps,
        Interpolation,
        BattleSpeed,
        Prompts,
        Colours,
        ColourBlind,
        ScreenShading,
        AutoSave,
        Speech,
        SpeechRate,
        GameVolume, // the game's BGM, SFX and Voice bars (runtime/suikoden5_options_page.cpp)
        Preset,     // writes other settings (Graphics preset); its value follows them (DEVLOG "Graphics preset")
        PauseBackground,
        AutoAdvance,
    };

    struct Item
    {
        const char *section;
        const char *label;
        const char *name; // settings variable
        std::vector<Choice> choices;
        Live live;
        const char *needs = nullptr; // shown on the PC Settings page only when this switch is "1"
        bool onPage = true;          // false: launcher and F1 menu only (the game's own Options screen has it)
        int current = 0;
        int atStart = 0; // the value the game started with (restart options)
    };

    std::vector<Item> g_items;
    int g_cursor = 0;
    std::string g_message;

    int choiceFromEnv(const Item &item)
    {
        const char *v = std::getenv(item.name);
        const std::string value = v ? v : "";
        for (size_t i = 0; i < item.choices.size(); ++i)
            if (value == item.choices[i].value)
                return int(i);
        for (size_t i = 0; i < item.choices.size(); ++i)
            if (item.choices[i].value[0] == 0)
                return int(i); // unset or unknown: the default
        return 0;
    }

    Item *itemNamed(const std::string &name)
    {
        for (Item &item : g_items)
            if (name == item.name)
                return &item;
        return nullptr;
    }

    // A Preset choice's "NAME=value;NAME=value" pairs.
    std::vector<std::pair<std::string, std::string>> presetPairs(const char *sets)
    {
        std::vector<std::pair<std::string, std::string>> pairs;
        std::string all = sets ? sets : "";
        size_t start = 0;
        while (start < all.size())
        {
            size_t end = all.find(';', start);
            if (end == std::string::npos)
                end = all.size();
            const std::string pair = all.substr(start, end - start);
            const size_t eq = pair.find('=');
            if (eq != std::string::npos)
                pairs.emplace_back(pair.substr(0, eq), pair.substr(eq + 1));
            start = end + 1;
        }
        return pairs;
    }

    // A Preset's value follows its members: the first preset whose values they all have, else Custom.
    void syncPresets(bool atStart = false)
    {
        for (Item &preset : g_items)
        {
            if (preset.live != Live::Preset)
                continue;
            int found = -1, custom = 0;
            for (size_t c = 0; c < preset.choices.size(); ++c)
            {
                if (!preset.choices[c].sets)
                {
                    custom = int(c);
                    continue;
                }
                bool all = true;
                for (const auto &[name, value] : presetPairs(preset.choices[c].sets))
                {
                    const Item *member = itemNamed(name);
                    all = all && member && value == member->choices[size_t(member->current)].value;
                }
                if (all && found < 0)
                    found = int(c);
            }
            preset.current = found >= 0 ? found : custom;
            if (atStart)
                preset.atStart = preset.current;
        }
    }

    // The next choice in that direction; a Preset skips Custom, which only shows a mix.
    int stepChoice(const Item &item, int step)
    {
        const int n = int(item.choices.size());
        int c = item.current;
        for (int tries = 0; tries < n; ++tries)
        {
            c = (c + step + n) % n;
            if (item.live != Live::Preset || item.choices[size_t(c)].sets)
                return c;
        }
        return item.current;
    }

    void buildItems()
    {
        // The model comes from the switch registry (runtime/switches.json, tools/switches.py;
        // DEVLOG "Switch registry"): add or change settings there, not here.
        // The game volumes can change on the game's Options screen, which does not set the
        // environment: a rebuild (opening the F1 menu) keeps the model's levels.
        std::vector<std::pair<std::string, int>> gameVolumes;
        for (const Item &item : g_items)
            if (item.live == Live::GameVolume)
                gameVolumes.emplace_back(item.name, item.current);
        g_items = {
#include "suikoden5_switches.inc"
        };
        for (Item &item : g_items)
        {
            item.current = item.atStart = choiceFromEnv(item);
            if (item.live == Live::WindowMode)
                item.current = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) ? 1 : 0;
            else if (item.live == Live::Upscale)
                item.current = suikodenUpscaleFsr() ? 0 : 1;
            else if (item.live == Live::Colours)
                item.current = suikodenColourOn() ? 1 : 0;
            else if (item.live == Live::ColourBlind)
                item.current = suikodenColourBlind();
            else if (item.live == Live::ScreenShading)
                item.current = suikodenScreenShading();
            else if (item.live == Live::Interpolation && suikodenFramegenGeometry())
                item.current = suikodenFramegenEnabled() ? 1 : 0;
            else if (item.live == Live::BattleSpeed)
                item.current = std::clamp(suikodenBattleSpeed(), 1, 3) - 1;
            else if (item.live == Live::GameVolume)
                for (const auto &[name, level] : gameVolumes)
                    if (name == item.name)
                        item.current = level;
        }
        syncPresets(true);
    }

    bool needsRestart(const Item &item)
    {
        if (item.live == Live::Restart || item.live == Live::Preset) // the preset's members are all restart settings
            return true;
        // Interpolation is live only when the game started with the geometry mode.
        return item.live == Live::Interpolation && !suikodenFramegenGeometry();
    }

    // Window-thread part of a change (raylib window calls, the renderer switches).
    void applyLive(Item &item)
    {
        const Choice &c = item.choices[size_t(item.current)];
        switch (item.live)
        {
        case Live::WindowMode:
            if ((item.current == 1) != IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
                ToggleBorderlessWindowed();
            break;
        case Live::WindowSize:
            if (c.value[0] && !IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
            {
                int w = 0, h = 0;
                if (std::sscanf(c.value, "%dx%d", &w, &h) == 2 && w > 0 && h > 0)
                    SetWindowSize(w, h);
            }
            break;
        case Live::Upscale:
            suikodenUpscaleSetFsr(item.current == 0);
            break;
        case Live::Colours:
            suikodenColourSet(item.current == 1);
            break;
        case Live::ColourBlind:
            suikodenColourBlindSet(item.current);
            break;
        case Live::ScreenShading:
            suikodenScreenShadingSet(item.current);
            break;
        case Live::AutoSave:
            suikodenAutoSaveSet(item.current == 0);
            break;
        case Live::ShowFps:
            suikodenShowFps() = item.current == 1;
            break;
        case Live::PauseBackground:
            suikodenPauseInBackground() = item.current == 0;
            break;
        case Live::AutoAdvance:
            suikodenAutoAdvanceSet(item.current);
            break;
        case Live::Interpolation:
            if (suikodenFramegenGeometry())
                suikodenFramegenSetEnabled(item.current == 1);
            break;
        case Live::BattleSpeed:
            suikodenSetBattleSpeed(item.current + 1);
            break;
        case Live::Prompts:
            suikodenSetPromptStyle(item.current == 0 ? -1 : (item.current == 1 ? 1 : (item.current == 2 ? 2 : 0)));
            break;
        case Live::Speech:
            suikodenSpeechSet(item.current);
            break;
        case Live::SpeechRate:
            suikodenSpeechSetRate(c.value);
            break;
        case Live::GameVolume:
        case Live::Restart:
        case Live::Preset:
            break;
        }
    }

    // The settings model is shared by the debug overlay (window thread) and the game's Options
    // screen page (game thread, runtime/suikoden5_options_page.cpp): g_modelMutex guards it, and
    // live changes requested from the game thread run on the window thread (g_pendingLive).
    std::recursive_mutex g_modelMutex;
    std::vector<int> g_pendingLive;
    bool g_built = false;

    void ensureItems()
    {
        if (!g_built)
        {
            buildItems();
            g_built = true;
        }
    }

    // Records the change in the settings file; the live part runs now (window thread) or is
    // queued for the window thread.
    void apply(Item &item, bool windowThread = true)
    {
        const Choice &c = item.choices[size_t(item.current)];
        if (item.live == Live::Preset)
        {
            // Each member takes the preset's value through its own path (settings file, live part).
            std::string message;
            for (const auto &[name, value] : presetPairs(c.sets))
            {
                Item *member = itemNamed(name);
                if (!member)
                    continue;
                for (size_t k = 0; k < member->choices.size(); ++k)
                    if (value == member->choices[k].value)
                        member->current = int(k);
                apply(*member, windowThread);
                if (!g_message.empty())
                    message = g_message;
            }
            g_message = message;
            syncPresets();
            return;
        }
        // The battle speed is one atomic, set at once on either thread: the page's value label reads
        // it back (L2 changes it too), and a queued change was undone by that read before the
        // window thread ran (contributor report: several presses to change the value).
        if (item.live == Live::BattleSpeed)
            suikodenSetBattleSpeed(item.current + 1);
        else if (item.live == Live::GameVolume)
            suikodenGameVolumeChanged(); // applied on the game thread
        else if (windowThread)
            applyLive(item);
        else
            g_pendingLive.push_back(int(&item - g_items.data()));
        g_message = writeSetting(item.name, c.value) ? std::string() : std::string("Settings file not written (SUIKODEN_SETTINGS=0?)");
        syncPresets();
    }

    // Settings with an effect at the window's first frame: the window size.
    void applyStartup()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        if (const char *v = suikodenSwitch(suikoden_switch::WINDOW_SIZE); v && v[0] && !IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
        {
            int w = 0, h = 0;
            if (std::sscanf(v, "%dx%d", &w, &h) == 2 && w > 0 && h > 0)
                SetWindowSize(w, h);
        }
    }

    bool padPressed(int button)
    {
        return IsGamepadAvailable(0) && IsGamepadButtonPressed(0, button);
    }

    void setOpen(bool open)
    {
        g_open.store(open, std::memory_order_release);
        if (open)
        {
            std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
            buildItems();
            g_built = true;
            g_message.clear();
            SetExitKey(KEY_NULL); // Esc closes the menu instead of the game
        }
        else
        {
            g_holdInput.store(true, std::memory_order_release);
            SetExitKey(KEY_ESCAPE);
        }
    }

    int g_scroll = 0; // first list row shown (section headers count as rows)

    void draw(int width, int height)
    {
        const int font = std::max(14, height / 32);
        const int line = font + font / 2;
        const int panelW = std::min(width - 40, font * 34);
        // The list as rows: a section header row before each new section, then the item's row
        // (item index, or -1 for a header).
        struct Row
        {
            int item;
            const char *section;
        };
        std::vector<Row> list;
        const char *section = nullptr;
        for (size_t i = 0; i < g_items.size(); ++i)
        {
            if (!section || std::strcmp(section, g_items[i].section) != 0)
                list.push_back({-1, g_items[i].section});
            section = g_items[i].section;
            list.push_back({int(i), nullptr});
        }
        // Taller than the window: the list scrolls with the cursor (scrollbar on the right).
        const int fitRows = std::max(3, (height - 20) / line - 5);
        const int shownRows = std::min(int(list.size()), fitRows);
        const bool scrolls = shownRows < int(list.size());
        int cursorRow = 0;
        for (int r = 0; r < int(list.size()); ++r)
            if (list[size_t(r)].item == g_cursor)
                cursorRow = r;
        if (cursorRow - 1 < g_scroll) // keep the section header above the cursor in view
            g_scroll = std::max(0, cursorRow - 1);
        if (cursorRow >= g_scroll + shownRows)
            g_scroll = cursorRow - shownRows + 1;
        g_scroll = std::clamp(g_scroll, 0, int(list.size()) - shownRows);
        const int panelH = (shownRows + 5) * line;
        const int x = (width - panelW) / 2, y = std::max(10, (height - panelH) / 2);
        DrawRectangle(0, 0, width, height, Color{0, 0, 0, 120});
        DrawRectangle(x, y, panelW, panelH, Color{20, 22, 30, 235});
        DrawRectangleLines(x, y, panelW, panelH, Color{200, 170, 90, 255});
        DrawText("Options", x + font, y + font / 2, font + font / 3, Color{240, 210, 130, 255});
        const int listTop = y + line * 2;
        const int valueRight = x + panelW - font - (scrolls ? font : 0);
        int cy = listTop;
        bool anyRestart = false;
        for (const Item &item : g_items)
            anyRestart = anyRestart || (needsRestart(item) && item.current != item.atStart);
        for (int r = g_scroll; r < g_scroll + shownRows; ++r)
        {
            const Row &row = list[size_t(r)];
            if (row.item < 0)
            {
                DrawText(row.section, x + font, cy, font, Color{150, 160, 190, 255});
                cy += line;
                continue;
            }
            const Item &item = g_items[size_t(row.item)];
            const bool selected = row.item == g_cursor;
            if (selected)
                DrawRectangle(x + font / 2, cy - font / 4, valueRight - x, line, Color{70, 60, 30, 255});
            const bool pending = needsRestart(item) && item.current != item.atStart;
            DrawText(item.label, x + font * 2, cy, font, selected ? Color{255, 240, 200, 255} : Color{220, 220, 220, 255});
            std::string value = std::string("< ") + item.choices[size_t(item.current)].label + " >";
            if (pending)
                value += " *";
            const int vw = MeasureText(value.c_str(), font);
            DrawText(value.c_str(), valueRight - vw, cy, font, selected ? Color{255, 220, 120, 255} : Color{200, 200, 200, 255});
            cy += line;
        }
        if (scrolls)
        {
            const int trackX = x + panelW - font + font / 4, trackW = font / 2;
            const int trackH = shownRows * line;
            DrawRectangle(trackX, listTop, trackW, trackH, Color{45, 48, 60, 255});
            const int thumbH = std::max(font, trackH * shownRows / int(list.size()));
            const int thumbY = listTop + (trackH - thumbH) * g_scroll / std::max(1, int(list.size()) - shownRows);
            DrawRectangle(trackX, thumbY, trackW, thumbH, Color{200, 170, 90, 255});
        }
        cy += line / 2;
        const char *hint = "Up/Down: choose   Left/Right, Enter or Cross: change   Esc, Backspace, F1 or Circle: close";
        int hintFont = font * 3 / 4;
        while (hintFont > 10 && MeasureText(hint, hintFont) > panelW - font * 2)
            --hintFont;
        DrawText(hint, x + font, cy, hintFont, Color{160, 160, 170, 255});
        cy += line;
        const std::string note = !g_message.empty() ? g_message : (anyRestart ? std::string("* takes effect at the next start") : std::string());
        if (!note.empty())
            DrawText(note.c_str(), x + font, cy, hintFont, Color{240, 200, 120, 255});
    }
}

bool &suikodenShowFps()
{
    static bool show = [] { const char *v = suikodenSwitch(suikoden_switch::SHOW_FPS); return v && v[0] == '1'; }();
    return show;
}

// Game pad reads (runtime/suikoden5_overrides.cpp): no buttons while the menu is open, nor after it
// closes until every button is released (the closing press must not reach the game).
uint16_t suikodenMenuFilter(uint16_t buttons)
{
    if (g_open.load(std::memory_order_acquire))
        return 0;
    if (g_holdInput.load(std::memory_order_acquire))
    {
        if (buttons != 0)
            return 0;
        g_holdInput.store(false, std::memory_order_release);
    }
    return buttons;
}

// After the quick-resume prompt (runtime/suikoden5_resume.cpp): the answering press must not reach the game.
void suikodenMenuHoldInput()
{
    g_holdInput.store(true, std::memory_order_release);
}

bool suikodenMenuOpen()
{
    return g_open.load(std::memory_order_acquire);
}

bool suikodenMenuBlocking()
{
    return g_open.load(std::memory_order_acquire) || g_holdInput.load(std::memory_order_acquire);
}

// Window thread, every drawn frame, after the picture and overlays.
void suikodenMenuFrame(int width, int height)
{
    applyStartup();
    {
        // Live changes made on the game's Options screen page.
        std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
        for (const int i : g_pendingLive)
            if (i >= 0 && size_t(i) < g_items.size())
                applyLive(g_items[size_t(i)]);
        g_pendingLive.clear();
    }
    // A debugging tool since 2026-11-25 (user decision): players change these settings on the
    // game's own Options screen (DEVLOG "In-game options menu"); development builds only.
    static const bool debugMenu = [] {
#ifdef FALENA_DEV
        return true;
#else
        return false; // player build: no F1 menu (FALENA_DEV)
#endif
    }();
    if (!debugMenu)
        return;
    const bool open = g_open.load(std::memory_order_acquire);
    const bool toggle = IsKeyPressed(KEY_F1) ||
                        (IsGamepadAvailable(0) &&
                         ((IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_THUMB) && IsGamepadButtonDown(0, GAMEPAD_BUTTON_RIGHT_THUMB)) ||
                          (IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_THUMB) && IsGamepadButtonDown(0, GAMEPAD_BUTTON_LEFT_THUMB))));
    if (!open)
    {
        if (toggle)
            setOpen(true);
        return;
    }
    if (toggle || IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
    {
        setOpen(false);
        return;
    }
    const int count = int(g_items.size());
    if (IsKeyPressed(KEY_UP) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_UP))
        g_cursor = (g_cursor + count - 1) % count;
    if (IsKeyPressed(KEY_DOWN) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN))
        g_cursor = (g_cursor + 1) % count;
    int step = 0;
    if (IsKeyPressed(KEY_LEFT) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT))
        step = -1;
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_ENTER) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT) ||
        padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
        step = 1;
    if (step != 0)
    {
        std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
        Item &item = g_items[size_t(g_cursor)];
        item.current = stepChoice(item, step);
        apply(item);
    }
    draw(width, height);
}

// ---- Settings model API for the game's Options screen page (game thread) ----------------------
int suikodenSettingIndex(const char *name)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    for (size_t i = 0; i < g_items.size(); ++i)
        if (std::strcmp(g_items[i].name, name) == 0)
            return int(i);
    return -1;
}
std::string suikodenSettingLabel(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    return i >= 0 && size_t(i) < g_items.size() ? std::string(g_items[size_t(i)].label) : std::string();
}
std::string suikodenSettingValueLabel(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    if (i < 0 || size_t(i) >= g_items.size())
        return {};
    Item &item = g_items[size_t(i)];
    if (item.live == Live::BattleSpeed)
        item.current = std::clamp(suikodenBattleSpeed(), 1, 3) - 1; // L2 in battle changes it too
    return item.choices[size_t(item.current)].label;
}
// The value the option is set to now (written to settings.ini; "" = the default).
std::string suikodenSettingValue(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    if (i < 0 || size_t(i) >= g_items.size())
        return {};
    const Item &item = g_items[size_t(i)];
    return item.choices[size_t(item.current)].value;
}
int suikodenSettingCount()
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    return int(g_items.size());
}
const char *suikodenSettingName(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    return i >= 0 && size_t(i) < g_items.size() ? g_items[size_t(i)].name : "";
}
// The option's group in the registry (Gameplay, Display...): a tab of the PC Settings page.
const char *suikodenSettingSection(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    return i >= 0 && size_t(i) < g_items.size() ? g_items[size_t(i)].section : "";
}
// Whether the PC Settings page lists the option: always, or only when the switch it requires is "1"
// (Auto-save needs the experimental quick resume, SUIKODEN_RESUME=1); never for the music, effects
// and voice volumes, which are the bars on the game's own Options screen ("page": false).
bool suikodenSettingOnPage(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    if (i < 0 || size_t(i) >= g_items.size())
        return false;
    if (!g_items[size_t(i)].onPage)
        return false;
    const char *needs = g_items[size_t(i)].needs;
    if (!needs)
        return true;
    const char *v = std::getenv(needs);
    return v && std::strcmp(v, "1") == 0;
}
// True when the option only takes effect at the next start and differs from what the game started with.
bool suikodenSettingPendingRestart(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    if (i < 0 || size_t(i) >= g_items.size())
        return false;
    const Item &item = g_items[size_t(i)];
    return needsRestart(item) && item.current != item.atStart;
}
bool suikodenSettingNeedsRestart(int i)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    return i >= 0 && size_t(i) < g_items.size() && needsRestart(g_items[size_t(i)]);
}
// step +1/-1 changes the value (wrapping); step 0 sets the default (the choice written as "").
void suikodenSettingChange(int i, int step)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    if (i < 0 || size_t(i) >= g_items.size())
        return;
    Item &item = g_items[size_t(i)];
    const int n = int(item.choices.size());
    if (step == 0)
    {
        for (int c = 0; c < n; ++c)
            if (item.choices[size_t(c)].value[0] == 0)
                item.current = c;
    }
    else
        item.current = stepChoice(item, step);
    apply(item, false);
}

// The game's BGM (0), SFX (1) and Voice (2) volume levels, 0..8 (runtime/suikoden5_options_page.cpp):
// the PC setting (choices in level order), and the level the player set on the Options screen.
namespace
{
    Item *gameVolumeItem(int which)
    {
        static const char *const names[3] = {suikoden_switch::MUSIC_VOLUME.name, suikoden_switch::SFX_VOLUME.name,
                                             suikoden_switch::VOICE_VOLUME.name};
        if (which < 0 || which > 2)
            return nullptr;
        for (Item &item : g_items)
            if (std::strcmp(item.name, names[which]) == 0)
                return &item;
        return nullptr;
    }
}
int suikodenGameVolumeSettingLevel(int which)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    const Item *item = gameVolumeItem(which);
    return item ? item->current : 6;
}
void suikodenGameVolumeSettingAdopt(int which, int level)
{
    std::lock_guard<std::recursive_mutex> lock(g_modelMutex);
    ensureItems();
    Item *item = gameVolumeItem(which);
    if (!item || level < 0 || level >= int(item->choices.size()) || item->current == level)
        return;
    item->current = level;
    g_message = writeSetting(item->name, item->choices[size_t(level)].value) ? std::string() : std::string("Settings file not written (SUIKODEN_SETTINGS=0?)");
}

// One NAME=value line in the settings file ("" removes it), for settings outside the model
// (the battle speed, runtime/suikoden5_turbo.cpp).
bool suikodenWriteSettingValue(const char *name, const char *value)
{
    return writeSetting(name, value ? value : "");
}
