// "PC Settings" page on the game's own Options screen (DEVLOG "In-game options menu").
// Reverse engineering notes: private/notes/options/README.md.
//
// 0x3D4200 is the Options screen's per-frame state machine (state at 0x6E9A34; 2 = the list).
// On the list, R1 (unused there) switches to the PC Settings page. The page reuses the screen's
// own widgets: the title and the ten row labels get our texts through the game's text function
// (0x234EA0), each row's label carrying the option's value too (the game's font has one advance
// for every glyph, so spaces align the values), the game's value texts are emptied and the
// volume bars detached. While the page is shown the original 0x3D4200 is not run; the page reads
// the game's pad word itself. Triangle or L2 go back (L1/R1 change tabs, and go back past the ends), and every original text, the bars
// and the cursor are put back. Values come from the settings model in runtime/suikoden5_menu.cpp,
// which writes settings.ini and applies live changes on the window thread. After the options:
// "Back", "Return to title" (user request 2026-12-03, see g_titleConfirmed) and "Quit game"
// (contributor request 2026-12-02: a way to the quit dialog from a controller), which asks like
// the window's X button (runtime/suikoden5_resume.cpp).
#include "suikoden5_disc.h"
#include "suikoden5_i18n.h"
#include "suikoden5_switch.h"
#include "ps2_runtime.h"
#include "ps2_stubs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

int suikodenSettingIndex(const char *name); // runtime/suikoden5_menu.cpp
int suikodenSettingCount();
const char *suikodenSettingName(int i);
const char *suikodenSettingSection(int i);
bool suikodenSettingOnPage(int i);
std::string suikodenSettingLabel(int i);
std::string suikodenSettingValueLabel(int i);
bool suikodenSettingPendingRestart(int i);
bool suikodenSettingNeedsRestart(int i);
std::string suikodenSettingValue(int i);
void suikodenSettingChange(int i, int step);
extern std::atomic<bool> g_suikodenCloseAsk; // runtime/suikoden5_savestate.cpp: one close request (the quit dialog)
std::atomic<bool> g_suikodenTitleAsk{false};  // opens the "Return to title" dialog (runtime/suikoden5_resume.cpp)

namespace
{
    constexpr uint32_t kOptionsTask = s5disc::A(0x003D4200u);
    constexpr uint32_t kState = s5disc::A(0x006E9A34u);      // 2 = the list
    constexpr uint32_t kPadPressed = s5disc::A(0x0089A48Au); // halfword, pressed this frame, PS2 layout
    constexpr uint32_t kWidgets = s5disc::A(0x00A48FA0u);    // the screen's widget table
    constexpr uint32_t kTexts = s5disc::A(0x00A490FCu);      // 29 text objects
    constexpr uint32_t kNodes = s5disc::A(0x00A490A8u);      // layout nodes (index = the layout table's parent)
    constexpr uint32_t kHelpText = s5disc::A(0x00A49160u);   // the help line's text object
    constexpr uint32_t kStringTable = s5disc::A(0x0053F490u); // 29 string pointers per language (0x74 bytes)

    // Game functions.
    constexpr uint32_t kSetText = s5disc::A(0x00234EA0u);    // (text object, char *)
    constexpr uint32_t kClearText = s5disc::A(0x00235AE0u);  // (text object), before a new text
    constexpr uint32_t kTextColour = s5disc::A(0x00235D40u); // (text object, 0xAABBGGRR)
    constexpr uint32_t kRedraw = s5disc::A(0x003D5FA0u);     // the list's redraw after a cursor move
    constexpr uint32_t kLanguage = s5disc::A(0x0036D410u);
    constexpr uint32_t kCursorSound = s5disc::A(0x003ACA20u); // (0)
    constexpr uint32_t kSound = s5disc::A(0x0026CEA0u);       // (id): 0x15 confirm, 0x16 cancel

    constexpr uint16_t kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u, kLeft = 0x0080u;
    constexpr uint16_t kL2 = 0x0100u, kL1 = 0x0400u, kR1 = 0x0800u, kTriangle = 0x1000u, kCircle = 0x2000u, kCross = 0x4000u;

    // Row label text indices (Message Spd ... Start game) and the game's value texts.
    constexpr std::array<int, 10> kLabels{1, 6, 9, 10, 11, 12, 15, 19, 23, 24};
    constexpr std::array<int, 14> kValues{2, 3, 4, 5, 7, 8, 13, 14, 16, 17, 18, 20, 21, 22};
    constexpr float kLabelWidth = 270.0f; // the game's width for the row labels
    constexpr float kPageWidth = 640.0f;  // label + value on our page (right-aligned text)
    constexpr uint32_t kHelpTable = s5disc::A(0x0053F640u);     // help strings, 10 per language
    constexpr uint32_t kAutoBattleHelp = s5disc::A(0x0053F6E8u); // row 6's help, 3 per language, by its value
    constexpr uint32_t kAutoBattleValue = s5disc::A(0x00A49188u);

    // The page's tabs (ROADMAP QoL 16, DEVLOG "PC Settings in tabs"): one per registry group
    // (Gameplay, Display, Graphics, Sound, Accessibility), in registry order (runtime/switches.json,
    // DEVLOG "Switch registry"), each with its options top to bottom, without those whose required
    // switch is off (Auto-save without SUIKODEN_RESUME=1) or kept off the page (the volumes). A tab
    // with no option left is not shown. L1/R1 go through the tabs; past either end they go back to
    // the game's Options screen.
    struct Tab
    {
        std::string name;
        std::vector<const char *> options;
    };
    const std::vector<Tab> &tabs()
    {
        static const std::vector<Tab> list = [] {
            std::vector<Tab> out;
            for (int i = 0; i < suikodenSettingCount(); ++i)
            {
                if (!suikodenSettingOnPage(i))
                    continue;
                const std::string section = suikodenSettingSection(i);
                auto tab = std::find_if(out.begin(), out.end(), [&](const Tab &t) { return t.name == section; });
                if (tab == out.end())
                    tab = out.insert(out.end(), Tab{section, {}});
                tab->options.push_back(suikodenSettingName(i));
            }
            return out;
        }();
        return list;
    }
    int g_tab = 0; // the tab shown
    // Entries of the tab shown: its options, then "Back", "Return to title" and "Quit game". More
    // than the screen's rows (10, or 9 in the in-game variant): the list scrolls (g_page.top = the
    // entry on the first row).
    const std::vector<const char *> &settingsList()
    {
        static const std::vector<const char *> none;
        return tabs().empty() ? none : tabs()[size_t(std::clamp(g_tab, 0, int(tabs().size()) - 1))].options;
    }
    int entryCount()
    {
        return int(settingsList().size()) + 3;
    }
    // The entries after the options: Back, Return to title, Quit game.
    enum Extra { kBack = 0, kTitle = 1, kQuit = 2 };
    int extraOf(int entry) { return entry - int(settingsList().size()); }
    const char *extraLabel(int entry)
    {
        static const char *const labels[] = {"Back", "Return to title", "Quit game"};
        return labels[extraOf(entry)];
    }

    // Return to title (user request 2026-12-03; DEVLOG "Return to title"): the game still has the
    // developers' reset request, a flag (gp+0x48B4) that nothing in the retail game sets. The field
    // thread (0x36D5D0) checks it every frame: it tears the field down and sets the main loop to
    // state 4 (logos, then the title); the main loop (0x23D7C0) leaves its state and clears the
    // flag (0x446D20). The field thread does not check it while a menu is open, so
    // suikodenTitleFilter presses Triangle until the menus are closed and the flag is taken. Only
    // during play (main loop state 9, or 7). Cross opens a dialog like the quit dialog
    // (runtime/suikoden5_resume.cpp, user request 2026-12-05); while the field closes, the window
    // shows black, and the logos and the opening are skipped: when the main loop comes back to
    // state 4 it goes to 6, the title (suikodenTitleAtLoopTop; DEVLOG "Return to title: a dialog,
    // straight to the title screen").
    constexpr uint32_t kMainState = s5disc::A(0x6E9218u);   // gp+0x3F28
    constexpr uint32_t kResetRequest = s5disc::G(0x48B4u);  // gp offset
    std::atomic<bool> g_titleConfirmed{false}; // the window's dialog answered "Return to title"
    std::atomic<bool> g_titleJump{false};      // the next state 4 (logos) becomes 6 (the title)
    std::atomic<int64_t> g_titleCoverSince{0}; // steady_clock ticks: the window shows black (0: no)
    std::atomic<int64_t> g_titleCoverEnd{0};   // ticks the black ends at (0: not yet known)
    std::atomic<int64_t> g_titleSince{0}; // steady_clock ticks of the request (0: none)
    constexpr uint32_t kResetFlag = s5disc::A(0x6E52F0u) + kResetRequest; // gp is 0x6E52F0 (set at 0x1001C0)

    PS2Runtime::RecompiledFunction g_original = nullptr;

    struct Page
    {
        bool shown = false;
        bool tagged = false; // "R1: PC Settings" added to the game's title
        int cursor = 0; // entry
        int top = 0;    // entry shown on the first row
        uint32_t savedCursor = 0;
        bool rowMoved = false; // the game's "Start game" row moved up to the list's spacing
        bool recolour = false; // redraw the game's list once more on the next frame (leavePage)
        float savedRowY = 0.0f;
        uint32_t strings = 0; // guest buffer for our texts
        uint32_t nextString = 0;
    } g_page;

    uint32_t read32(uint8_t *rdram, uint32_t address)
    {
        uint32_t v;
        std::memcpy(&v, rdram + (address & 0x01FFFFFFu), 4);
        return v;
    }
    // Main loop states during play: 9 (a game started or loaded) and 7.
    bool playing(uint8_t *rdram)
    {
        const uint32_t state = read32(rdram, kMainState);
        return state == 7u || state == 9u;
    }

    void write32(uint8_t *rdram, uint32_t address, uint32_t v)
    {
        std::memcpy(rdram + (address & 0x01FFFFFFu), &v, 4);
    }
    uint16_t read16(uint8_t *rdram, uint32_t address)
    {
        uint16_t v;
        std::memcpy(&v, rdram + (address & 0x01FFFFFFu), 2);
        return v;
    }
    float readFloat(uint8_t *rdram, uint32_t address)
    {
        float f;
        std::memcpy(&f, rdram + (address & 0x01FFFFFFu), 4);
        return f;
    }
    void writeFloat(uint8_t *rdram, uint32_t address, float f)
    {
        std::memcpy(rdram + (address & 0x01FFFFFFu), &f, 4);
    }

    bool logOn()
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::OPTIONS_LOG); return v && v[0] == '1'; }();
        return on;
    }

    // Calls a game function to completion on a copy of the caller's context (the functions used
    // here do not wait for other threads); returns v0.
    struct Guest
    {
        uint8_t *rdram;
        R5900Context *ctx;
        PS2Runtime *runtime;

        uint32_t call(uint32_t address, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0, uint32_t a4 = 0)
        {
            return callF(address, 0.0f, 0.0f, a0, a1, a2, a3, a4);
        }
        // With float arguments in $f12, $f13.
        uint32_t callF(uint32_t address, float f12, float f13, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0, uint32_t a4 = 0)
        {
            static std::unordered_map<uint32_t, PS2Runtime::RecompiledFunction> functions;
            auto &fn = functions[address];
            if (!fn)
                fn = runtime->lookupFunction(address);
            if (!fn)
            {
                std::fprintf(stderr, "[OPTIONS] no function at %08X\n", address);
                return 0;
            }
            constexpr uint32_t kReturn = s5disc::A(0x00100008u); // a marker; never executed
            R5900Context c = *ctx;
            SET_GPR_U32(&c, 4, a0);
            SET_GPR_U32(&c, 5, a1);
            SET_GPR_U32(&c, 6, a2);
            SET_GPR_U32(&c, 7, a3);
            SET_GPR_U32(&c, 8, a4); // fifth argument (t0)
            c.f[12] = f12;
            c.f[13] = f13;
            SET_GPR_U32(&c, 31, kReturn);
            c.pc = address;
            fn(rdram, &c, runtime);
            // Translated code can stop at a checkpoint (its time slice) with pc inside the
            // function; the main loop would resume it at pc, and so does this.
            for (int resumes = 0; c.pc != kReturn && resumes < 10000; ++resumes)
            {
                const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(c.pc);
                if (!next)
                    break;
                next(rdram, &c, runtime);
            }
            if (c.pc != kReturn)
                std::fprintf(stderr, "[OPTIONS] %08X did not return (pc %08X)\n", address, c.pc);
            return getRegU32(&c, 2);
        }
    };

    uint32_t text(uint8_t *rdram, int i) { return read32(rdram, kTexts + 4u * uint32_t(i)); }
    uint32_t node(uint8_t *rdram, int i) { return read32(rdram, kNodes + 4u * uint32_t(i)); }

    // A string in the guest buffer (reused from the start for every redraw).
    uint32_t guestString(Guest &g, const std::string &s)
    {
        constexpr uint32_t kSize = 4096u;
        if (g_page.strings == 0u)
            g_page.strings = g.runtime->guestMalloc(kSize, 16u);
        if (g_page.strings == 0u)
            return 0u;
        const uint32_t n = uint32_t(s.size()) + 1u;
        if (g_page.nextString + n > kSize)
            g_page.nextString = 0u;
        const uint32_t at = g_page.strings + g_page.nextString;
        std::memcpy(g.rdram + (at & 0x01FFFFFFu), s.c_str(), n);
        g_page.nextString += (n + 15u) & ~15u;
        return at;
    }

    void setText(Guest &g, uint32_t obj, const std::string &s)
    {
        const uint32_t str = guestString(g, s);
        if (obj == 0u || str == 0u)
            return;
        g.call(kClearText, obj);
        g.call(kSetText, obj, str);
    }

    int rowCount(Guest &g)
    {
        return read32(g.rdram, getRegU32(g.ctx, 28) + s5disc::G(0x4748u)) != 0u ? 9 : 10;
    }

    // One row's text. The game right-aligns row labels in their text object, so every row has the
    // same length: the label, a gap, then the value right-aligned in a fixed width. The label then ends
    // where the game's labels end (x 210 from the label node) and the value starts at x 270, inside
    // the row's value box, whatever their lengths.
    // shift: pixels the label moves right inside the text (the selected row, see drawPage).
    std::string rowText(Guest &g, uint32_t obj, int entry, float shift = 0.0f)
    {
        std::string label = suikodenTr("Back"), value;
        if (entry < int(settingsList().size()))
        {
            const int index = suikodenSettingIndex(settingsList()[size_t(entry)]);
            label = suikodenTr(suikodenSettingLabel(index)); // the game's language (runtime/suikoden5_i18n.h)
            value = suikodenTr(suikodenSettingValueLabel(index));
            if (suikodenSettingPendingRestart(index))
                value += " *";
        }
        // Glyph advance of the text object's font (obj + 0x38: font, + 0x20: advance).
        const uint32_t font = read32(g.rdram, obj + 0x38u);
        int advance = font ? int(int16_t(read16(g.rdram, font + 0x20u))) : 0;
        if (advance <= 0)
            advance = 12;
        const int gap = std::max(1, 60 / advance);
        const int valueWidth = std::max(4, int((kPageWidth - 270.0f) / float(advance)) - gap);
        // Padded on the left: the game drops trailing spaces before right-aligning (optpage-1497).
        if (int(value.size()) < valueWidth)
            value.insert(0, size_t(valueWidth - int(value.size())), ' ');
        const int fewer = std::min(gap - 1, int(shift / float(advance) + 0.5f));
        return label + std::string(size_t(gap - fewer), ' ') + value;
    }

    // The value boxes the page builds on rows 8 and 9 (see rowBox).
    std::array<std::array<uint32_t, 3>, 2> g_rowBoxes{};
    constexpr float kRowBoxX[3] = {300.0f, 320.0f, 620.0f}; // the three pieces' x on the label node
    void bars(Guest &g, bool show);
    void rowBox(Guest &g, int which, bool create);
    void extraBoxes(Guest &g, int rows, bool hide);

    void drawPage(Guest &g)
    {
        uint8_t *rdram = g.rdram;
        const int rows = rowCount(g);
        extraBoxes(g, rows, false); // the value nodes back before the game's redraw
        g_page.nextString = 0u;
        std::string help;
        if (g_page.cursor < int(settingsList().size()))
        {
            const int index = suikodenSettingIndex(settingsList()[size_t(g_page.cursor)]);
            help = suikodenTr(suikodenSettingNeedsRestart(index) ? "Applies at the next start." : "Applies now.");
            // The 4x rendering resolution keeps the 16 samples of Picture quality High: with Medium
            // or Low the game shows the 2x (or the PS2's own) picture (DEVLOG "Low picture setting").
            const std::string name = suikodenSettingName(index);
            const char *res = suikoden_switch::PGS_4X.name, *quality = suikoden_switch::PGS_SS.name;
            if ((name == res || name == quality) && suikodenSettingValue(suikodenSettingIndex(res)).empty() &&
                !suikodenSettingValue(suikodenSettingIndex(quality)).empty())
                help = suikodenTr("4x needs Picture quality High."); // replaces the restart note: the box fits ~50 characters
        }
        else
        {
            const int extra = extraOf(g_page.cursor);
            help = suikodenTr(extra == kBack ? "Return to Options." : extra == kQuit ? "Close the game (asks first)." :
                              !playing(rdram) ? "Only during play." :
                              "Back to the title screen (asks first).");
        }
        help += "   " + suikodenTr("L1/R1: tabs"); // the box fits ~50 characters
        // The game's redraw places the selection marker for the cursor row and sets the help line
        // from its table (a second text request before that one is shown is ignored), so the
        // table entries it reads point to our help text for the call.
        const uint32_t language = g.call(kLanguage) & 0xFFu;
        const int markerRow = g_page.cursor - g_page.top;
        const uint32_t helpSlot = kHelpTable + (language * 10u + uint32_t(markerRow)) * 4u;
        const uint32_t autoSlot = kAutoBattleHelp + language * 12u + (read32(rdram, kAutoBattleValue) % 3u) * 4u;
        const uint32_t savedHelp = read32(rdram, helpSlot), savedAuto = read32(rdram, autoSlot);
        const uint32_t helpString = guestString(g, help);
        write32(rdram, helpSlot, helpString);
        write32(rdram, autoSlot, helpString);
        write32(rdram, getRegU32(g.ctx, 28) + s5disc::G(0x474Cu), uint32_t(markerRow));
        g.call(kRedraw);
        write32(rdram, helpSlot, savedHelp);
        write32(rdram, autoSlot, savedAuto);
        // The selected row's label box moves 30 px right, as on the game's screen (its label node
        // at x -20, the others at -50; user report 2026-12-07). Our value is in the label's text,
        // right-aligned in the text's width: the selected row's text is 30 px narrower, so the
        // value stays in its box, and its gap 30 px shorter (3 characters of the 10 px font), so
        // the label moves with its box.
        constexpr float kShift = 30.0f;
        for (int row = 0; row < rows; ++row)
            if (const uint32_t labelNode = node(rdram, row < 8 ? 1 + 2 * row : (row == 8 ? 17 : 19)))
                writeFloat(rdram, labelNode, g_page.top + row == g_page.cursor ? -50.0f + kShift : -50.0f);
        setText(g, text(rdram, 0), tabs().empty() ? suikodenTr("PC Settings") : "PC " + suikodenTr(tabs()[size_t(g_tab)].name));
        for (int row = 0; row < rows; ++row)
        {
            const uint32_t obj = text(rdram, kLabels[size_t(row)]);
            if (!obj)
                continue;
            const int entry = g_page.top + row;
            const bool back = entry >= int(settingsList().size());
            const float shift = entry == g_page.cursor && !back ? kShift : 0.0f;
            writeFloat(rdram, obj + 0x44u, back ? kLabelWidth : kPageWidth - shift);
            setText(g, obj, back ? (entry < entryCount() ? suikodenTr(extraLabel(entry)) : std::string()) : rowText(g, obj, entry, shift));
            g.call(kTextColour, obj, entry == g_page.cursor ? 0xFFFFFFFFu : 0xFFA0A0A0u);
        }
        for (const int v : kValues)
            setText(g, text(rdram, v), "");
        bars(g, false);
        // Value boxes of the last rows only while they show an option ("Back" and "Quit game" have none).
        rowBox(g, 0, g_page.top + 8 < int(settingsList().size()));
        if (rows == 10)
            rowBox(g, 1, g_page.top + 9 < int(settingsList().size()));
        // Those boxes hang from the label node: on the selected row they go back by the shift.
        for (int which = 0; which < 2; ++which)
        {
            const float back = g_page.top + 8 + which == g_page.cursor ? kShift : 0.0f;
            for (size_t i = 0; i < 3; ++i)
                if (const uint32_t sprite = g_rowBoxes[which][i])
                    writeFloat(rdram, sprite + 0x6Cu, kRowBoxX[i] - back);
        }
        extraBoxes(g, rows, true);
    }

    // The volume bars (sprites 0x2F..0x34 of the widget table: track, fill per bar). Neither
    // detaching them from their node nor 0x228720 stopped them drawing (optpage-1494, -1497), so
    // both are given a size of 0 (0x228200: sprite, u, v, width, height) after every redraw (the
    // redraw sets the fill's width from the volume); leaving the page restores the tracks
    // (0, 0, 188, 18, as the screen builds them) and the redraw the fills.
    constexpr uint32_t kSpriteRect = s5disc::A(0x00228200u);
    void bars(Guest &g, bool show)
    {
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t track = read32(g.rdram, kWidgets + 4u * uint32_t(0x2F + 2 * k));
            const uint32_t fill = read32(g.rdram, kWidgets + 4u * uint32_t(0x30 + 2 * k));
            if (track)
                g.call(kSpriteRect, track, 0u, 0u, show ? 0xBCu : 0u, show ? 0x12u : 0u);
            if (fill && !show)
                g.call(kSpriteRect, fill, 0u, 0x12u, 0u, 0u);
        }
    }

    // Row 8 (the game's "Adjust Scrn") has no value box: the page builds one like the screen's
    // own (0x2280C0: $f12 width, $f13 height, texture 0x23CB10(0), name, 0, layer; 0x228200 its
    // texture rectangle; +0x6C its x on the node) on that row's label node, at the value column
    // (300 to the right of the label node), and frees it on leaving (user report: the voice
    // filter row had no box).
    constexpr uint32_t kNewSprite = s5disc::A(0x002280C0u), kTextureHandle = s5disc::A(0x0023CB10u), kShowSprite = s5disc::A(0x00228720u);
    constexpr uint32_t kFreeSprite = s5disc::A(0x00228180u), kAttachSprite = s5disc::A(0x00263D50u), kDetachSprite = s5disc::A(0x00263DA0u);
    constexpr uint32_t kValueBoxName = s5disc::A(0x006E2560u);
    // Rows 8 and 9 (the game's "Start game" row: with the list scrolling it can show an option).
    void rowBox(Guest &g, int which, bool create)
    {
        std::array<uint32_t, 3> &box = g_rowBoxes[size_t(which)];
        const uint32_t parent = node(g.rdram, which == 0 ? 17 : 19);
        if (!parent)
            return;
        if (create && box[0] != 0u)
            return; // already built
        if (!create)
        {
            for (uint32_t &sprite : box)
                if (sprite)
                {
                    g.call(kDetachSprite, parent, sprite);
                    g.call(kFreeSprite, sprite);
                    sprite = 0u;
                }
            return;
        }
        struct Piece { float width; uint32_t u, w; float x; };
        constexpr Piece pieces[3] = {{20.0f, 0x00u, 0x14u, kRowBoxX[0]}, {300.0f, 0x14u, 0x32u, kRowBoxX[1]}, {20.0f, 0x6Cu, 0x14u, kRowBoxX[2]}};
        for (size_t i = 0; i < 3; ++i)
        {
            const uint32_t texture = g.call(kTextureHandle, 0u);
            const uint32_t sprite = g.callF(kNewSprite, pieces[i].width, 32.0f, texture, kValueBoxName, 0u, 10u);
            if (!sprite)
                continue;
            g.call(kSpriteRect, sprite, pieces[i].u, 0u, pieces[i].w, 0x20u);
            g.call(kShowSprite, sprite, 1u);
            g.call(kAttachSprite, parent, sprite);
            writeFloat(g.rdram, sprite + 0x6Cu, pieces[i].x);
            box[i] = sprite;
        }
    }

    void row8Box(Guest &g, bool create)
    {
        rowBox(g, 0, create);
        if (!create)
            rowBox(g, 1, false);
    }

    // The game's own value boxes (rows 0 to 7) stood empty beside "Back" and "Return to title"
    // when the list scrolled them onto those rows (user report 2026-12-05). Each row's value box
    // (three sprites at x 0, 20 and 320) hangs from the row's value node, node 2 + 2 * row (the
    // label's sprites from node 1 + 2 * row; optpage-boxes-3270): while the row shows an extra
    // entry that node is moved off the screen (x at +0). Each redraw first puts the nodes back
    // where they were, and so does leaving the page.
    constexpr float kAway = 1200.0f; // past the right edge; 4000 wrapped round the GS's 4096-pixel coordinates (optpage-boxes-3271)
    std::vector<std::pair<uint32_t, float>> g_movedBoxes; // value node, its x
    void extraBoxes(Guest &g, int rows, bool hide)
    {
        uint8_t *rdram = g.rdram;
        for (const auto &[valueNode, x] : g_movedBoxes)
            writeFloat(rdram, valueNode, x);
        g_movedBoxes.clear();
        if (!hide)
            return;
        for (int row = 0; row < rows && row < 8; ++row)
        {
            if (g_page.top + row < int(settingsList().size()))
                continue;
            const uint32_t valueNode = node(rdram, 2 + 2 * row);
            if (!valueNode)
                continue;
            const float x = readFloat(rdram, valueNode);
            if (logOn())
                std::fprintf(stderr, "[OPTPAGE] row %d value node 0x%X x %.1f hidden\n", row, valueNode, x);
            writeFloat(rdram, valueNode, x + kAway);
            g_movedBoxes.emplace_back(valueNode, x);
        }
        // Rows below the last entry (a short tab, DEVLOG "PC Settings in tabs"): the label's frame
        // goes too, by its label node (1 + 2 * row; 17 and 19 for rows 8 and 9).
        for (int row = 0; row < rows; ++row)
        {
            if (g_page.top + row < entryCount())
                continue;
            const uint32_t labelNode = node(rdram, row < 8 ? 1 + 2 * row : (row == 8 ? 17 : 19));
            if (!labelNode)
                continue;
            const float x = readFloat(rdram, labelNode);
            writeFloat(rdram, labelNode, x + kAway);
            g_movedBoxes.emplace_back(labelNode, x);
        }
    }

    void enterPage(Guest &g)
    {
        g_page.shown = true;
        g_page.savedCursor = read32(g.rdram, getRegU32(g.ctx, 28) + s5disc::G(0x474Cu));
        g_page.cursor = 0;
        g_page.top = 0;
        g_tab = 0;
        bars(g, false);
        row8Box(g, true);
        // The game's last row ("Start game", node 19) sits lower than the others; on our page it
        // shows ordinary options while the list scrolls, so it gets the regular spacing (user
        // report 2026-11-28: a gap above the last row that vanished at the end of the list).
        if (rowCount(g) == 10)
            if (const uint32_t last = node(g.rdram, 19), prev = node(g.rdram, 17), prev2 = node(g.rdram, 15); last && prev && prev2)
            {
                g_page.savedRowY = readFloat(g.rdram, last + 4u);
                const float y = 2.0f * readFloat(g.rdram, prev + 4u) - readFloat(g.rdram, prev2 + 4u);
                if (logOn())
                    std::fprintf(stderr, "[OPTPAGE] row 9 y %.1f -> %.1f (rows 7, 8: %.1f, %.1f)\n", g_page.savedRowY, y,
                                 readFloat(g.rdram, prev2 + 4u), readFloat(g.rdram, prev + 4u));
                writeFloat(g.rdram, last + 4u, y);
                g_page.rowMoved = true;
            }
        g.call(kSound, 0x15u);
        drawPage(g);
    }

    void tagTitle(Guest &g);

    void leavePage(Guest &g)
    {
        uint8_t *rdram = g.rdram;
        g_page.shown = false;
        const uint32_t language = g.call(kLanguage) & 0xFFu;
        const uint32_t table = kStringTable + language * 0x74u;
        auto restore = [&](int i) {
            const uint32_t obj = text(rdram, i);
            const uint32_t str = read32(rdram, table + 4u * uint32_t(i));
            if (obj && str)
            {
                g.call(kClearText, obj);
                g.call(kSetText, obj, str);
            }
        };
        restore(0);
        for (const int l : kLabels)
        {
            if (const uint32_t obj = text(rdram, l))
            {
                writeFloat(rdram, obj + 0x44u, kLabelWidth);
                g.call(kTextColour, obj, 0xFFFFFFFFu);
            }
            restore(l);
        }
        for (const int v : kValues)
            restore(v);
        bars(g, true);
        row8Box(g, false);
        extraBoxes(g, 0, false);
        if (g_page.rowMoved)
        {
            if (const uint32_t last = node(rdram, 19))
                writeFloat(rdram, last + 4u, g_page.savedRowY);
            g_page.rowMoved = false;
        }
        write32(rdram, getRegU32(g.ctx, 28) + s5disc::G(0x474Cu), g_page.savedCursor);
        g.call(kSound, 0x16u);
        g.call(kRedraw); // the game's own colours, help line and values
        tagTitle(g);
        // The value texts were set again just above, and a text set comes out white whatever colour
        // the redraw gives it in the same frame: every value showed white until the cursor moved
        // (user report, optpage-1497, white-check). The redraw on the next frame dims them.
        g_page.recolour = true;
    }

    // The hint on the game's own page: while the screen is open its help strings (10 rows, 3 Auto
    // Battle texts) point to copies ending in "   R1: PC Settings" (the longest becomes 57 of the
    // ~64 characters the line holds); the title (pushed out of its box when widened) and the
    // layout's spare text slot (the help line's place) did not work (optpage-1498, -1499).
    std::array<uint32_t, 13> g_helpOriginal{};
    uint32_t g_helpCopies = 0;
    uint32_t helpSlot(Guest &g, int i)
    {
        const uint32_t language = g.call(kLanguage) & 0xFFu;
        return i < 10 ? kHelpTable + (language * 10u + uint32_t(i)) * 4u : kAutoBattleHelp + language * 12u + uint32_t(i - 10) * 4u;
    }
    void tagTitle(Guest &g)
    {
        constexpr uint32_t kCopy = 96u;
        if (g_helpCopies == 0u)
            g_helpCopies = g.runtime->guestMalloc(kCopy * 13u, 16u);
        if (g_helpCopies == 0u)
            return;
        for (int i = 0; i < 13; ++i)
        {
            const uint32_t slot = helpSlot(g, i);
            const uint32_t original = read32(g.rdram, slot);
            if (original >= g_helpCopies && original < g_helpCopies + kCopy * 13u)
                continue; // already ours
            g_helpOriginal[size_t(i)] = original;
            std::string help;
            for (uint32_t k = 0; original && k < 80u; ++k)
            {
                const char c = char(g.rdram[(original + k) & 0x01FFFFFFu]);
                if (!c)
                    break;
                help += c;
            }
            // A save state made on this screen holds copies already tagged (at another address).
            // In the game's language. The game's longest help text is 40 characters (39 in
            // English); a line of 61 wrapped (German, eu-i18n-de-73), 57 fits: the hint holds 15
            // characters (runtime/i18n.tsv), 14 in the languages with 40-character help texts.
            const std::string tag = "   " + suikodenTr("R1: PC Settings");
            if (help.size() < tag.size() || help.compare(help.size() - tag.size(), tag.size(), tag) != 0)
                help += tag;
            const uint32_t copy = g_helpCopies + kCopy * uint32_t(i);
            std::memcpy(g.rdram + (copy & 0x01FFFFFFu), help.c_str(), std::min<size_t>(help.size() + 1u, kCopy));
            g.rdram[(copy + kCopy - 1u) & 0x01FFFFFFu] = 0;
            write32(g.rdram, slot, copy);
        }
        g.call(kRedraw); // the current row's help line with the hint
        g_page.tagged = true;
    }
    void untagTitle(Guest &g)
    {
        if (!g_page.tagged)
            return;
        for (int i = 0; i < 13; ++i)
            if (g_helpOriginal[size_t(i)])
                write32(g.rdram, helpSlot(g, i), g_helpOriginal[size_t(i)]);
        g_page.tagged = false;
    }

    void pageFrame(Guest &g)
    {
        if (g_titleConfirmed.exchange(false, std::memory_order_acq_rel))
        {
            // The dialog said "Return to title" (the game was paused meanwhile): leave the page,
            // set the reset request, let suikodenTitleFilter close the menus.
            leavePage(g);
            write32(g.rdram, getRegU32(g.ctx, 28) + kResetRequest, 1u);
            const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
            g_titleCoverEnd.store(0, std::memory_order_release);
            g_titleCoverSince.store(now, std::memory_order_release);
            g_titleJump.store(true, std::memory_order_release);
            g_titleSince.store(now, std::memory_order_release);
            std::fprintf(stderr, "[OPTIONS] return to title requested\n");
            return;
        }
        const uint16_t pressed = read16(g.rdram, kPadPressed);
        if (pressed & (kTriangle | kL2))
        {
            leavePage(g);
            return;
        }
        if (pressed & (kL1 | kR1))
        {
            // The next or previous tab; past the first or last, the game's Options screen.
            const int tab = g_tab + ((pressed & kR1) ? 1 : -1);
            if (tab < 0 || tab >= int(tabs().size()))
            {
                leavePage(g);
                return;
            }
            g_tab = tab;
            g_page.cursor = 0;
            g_page.top = 0;
            g.call(kCursorSound, 0u);
            drawPage(g);
            return;
        }
        const int rows = rowCount(g);
        bool redraw = false;
        if (pressed & kUp)
        {
            g_page.cursor = (g_page.cursor + entryCount() - 1) % entryCount();
            g.call(kCursorSound, 0u);
            redraw = true;
        }
        if (pressed & kDown)
        {
            g_page.cursor = (g_page.cursor + 1) % entryCount();
            g.call(kCursorSound, 0u);
            redraw = true;
        }
        // Keep the cursor on screen.
        if (g_page.cursor < g_page.top)
            g_page.top = g_page.cursor;
        if (g_page.cursor >= g_page.top + rows)
            g_page.top = g_page.cursor - rows + 1;
        const bool onOption = g_page.cursor < int(settingsList().size());
        const int index = onOption ? suikodenSettingIndex(settingsList()[size_t(g_page.cursor)]) : -1;
        int step = 0;
        if (pressed & kLeft)
            step = -1;
        if (pressed & (kRight | kCross))
            step = 1;
        if (onOption && step != 0)
        {
            suikodenSettingChange(index, step);
            g.call(kCursorSound, 0u);
            redraw = true;
        }
        if (onOption && (pressed & kCircle))
        {
            suikodenSettingChange(index, 0);
            g.call(kCursorSound, 0u);
            redraw = true;
        }
        if (!onOption && (pressed & kCross))
        {
            if (extraOf(g_page.cursor) == kBack)
            {
                leavePage(g);
                return;
            }
            if (extraOf(g_page.cursor) == kTitle)
            {
                if (!playing(g.rdram))
                    return;
                // The dialog opens over the page and pauses the game (runtime/suikoden5_resume.cpp);
                // "Keep playing" returns here, "Return to title" sets g_titleConfirmed.
                g.call(kSound, 0x15u);
                g_suikodenTitleAsk.store(true, std::memory_order_release);
                return;
            }
            // Quit game: the quit dialog opens over the page and pauses the game; "Keep playing"
            // returns here.
            g.call(kSound, 0x15u);
            g_suikodenCloseAsk.store(true, std::memory_order_release);
        }
        if (redraw)
            drawPage(g);
    }

    // The selected row's gold highlight: two sprites of the image "choice" (0xA49074, 0xA49078;
    // 0x3D47C0 makes them, the list's redraw 0x3D5FA0 moves them to the cursor row). The first
    // time the Options screen opens after the game starts, they show nothing (user 2026-12-07,
    // "only the 1st time the menu is opened after launching"; opt-field-*, opt-cursor): the other
    // sprites of the screen, made the same way from the same texture handle, show. Made again
    // once the screen reaches its list, they show; once per screen (a new screen makes new ones).
    uint32_t g_highlightMade = 0; // the highlight sprite made last (a new screen has another)
    bool newScreen(Guest &g) { const uint32_t a = read32(g.rdram, s5disc::A(0x00A49074u)); return a && a != g_highlightMade; }
    // The cursor is kept from the last Options screen: after the new game's screen it was on
    // "Start game" (row 9), which the in-game screen (9 rows) does not have, and the highlight stood
    // on an empty row (opt-fix). Such a cursor starts on the first row.
    void clampCursor(Guest &g)
    {
        const uint32_t cursorAt = getRegU32(g.ctx, 28) + s5disc::G(0x474Cu);
        if (read32(g.rdram, cursorAt) >= uint32_t(rowCount(g)))
            write32(g.rdram, cursorAt, 0u); // tagTitle's redraw follows (a new screen is untagged)
    }
    void refreshHighlight(Guest &g)
    {
        constexpr uint32_t kChoiceA = s5disc::A(0x00A49074u), kChoiceB = s5disc::A(0x00A49078u), kChoiceName = s5disc::A(0x006E2578u);
        const uint32_t oldA = read32(g.rdram, kChoiceA), oldB = read32(g.rdram, kChoiceB);
        if (!oldA || !oldB || oldA == g_highlightMade)
            return;
        for (uint32_t i = 0; i < 0x15u; ++i)
            if (const uint32_t n = read32(g.rdram, kWidgets + (0x42u + i) * 4u))
            {
                g.call(kDetachSprite, n, oldA);
                g.call(kDetachSprite, n, oldB);
            }
        const uint32_t texture = g.call(kTextureHandle, 0u);
        const uint32_t a = g.callF(kNewSprite, 250.0f, 32.0f, texture, kChoiceName, 0u, 2u);
        g.call(kShowSprite, a, 1u);
        g.call(kSpriteRect, a, 0u, 0u, 0x2Cu, 0x20u);
        const uint32_t b = g.callF(kNewSprite, 20.0f, 32.0f, texture, kChoiceName, 0u, 2u);
        g.call(kShowSprite, b, 1u);
        g.call(kSpriteRect, b, 0x2Cu, 0u, 0x14u, 0x20u);
        writeFloat(g.rdram, b + 0x6Cu, 250.0f);
        write32(g.rdram, kChoiceA, a);
        write32(g.rdram, kChoiceB, b);
        g.call(kFreeSprite, oldA);
        g.call(kFreeSprite, oldB);
        g.call(kRedraw);
        g_highlightMade = a;
        if (logOn())
            std::fprintf(stderr, "[OPTIONS] highlight made again (%08x %08x -> %08x %08x)\n", oldA, oldB, a, b);
    }

    void optionsTask(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        Guest g{rdram, ctx, runtime};
        const uint32_t state = read32(rdram, kState);
        const uint16_t pressed = read16(rdram, kPadPressed);
        if (logOn() && pressed)
            std::fprintf(stderr, "[OPTIONS] state %u page %d pressed %04x\n", state, int(g_page.shown), pressed);
        if (state != 2u)
        {
            if (g_page.shown)
                row8Box(g, false);
            g_movedBoxes.clear(); // the screen's nodes go with it
            g_page.shown = false; // left the screen some other way
            untagTitle(g);
        }
        if (g_page.shown)
        {
            pageFrame(g);
            setReturnS32(ctx, 0);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (state == 2u && (pressed & kR1))
        {
            enterPage(g);
            setReturnS32(ctx, 0);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        g_original(rdram, ctx, runtime);
        if (g_page.recolour)
        {
            g_page.recolour = false;
            if (read32(rdram, kState) == 2u)
                g.call(kRedraw);
        }
        // The game shows the first help line asked for in a frame (drawPage), so the cursor is put
        // right before the hint is added, and the highlight made again after.
        const bool fresh = read32(rdram, kState) == 2u && newScreen(g);
        if (fresh)
            clampCursor(g);
        if (read32(rdram, kState) == 2u && !g_page.tagged)
            tagTitle(g);
        if (fresh)
            refreshHighlight(g);
    }
}

// ---- Music, effects and voice volumes (DEVLOG "Music, effects and voice volumes in PC Settings") ----
// The game's BGM, SFX and Voice bars (levels 0..8, default 6; 0xA49178, 0xA4917C, 0xA49180) are
// the PC settings SUIKODEN_MUSIC_VOLUME, _SFX_VOLUME and _VOICE_VOLUME. 0x3D3CF0 applies the
// Options values (sound setters 0x26C990, 0x26C9E0, 0x26CA30 with level x 16 - 1): at every
// redraw of the Options list (0x3D5FA0), after the memory card's options are loaded (0x3D4120),
// at the defaults (0x3D6550) and from 0x3D6540. Only the redraw's call goes through the function
// table (the others are tail jumps, direct calls in the translated code). Its override puts the
// PC levels in the values first, except a level the player has just moved on the Options screen
// (a redraw sees a value that differs from the last one applied): that one becomes the PC
// setting. After the three others, a change from the F1 menu (window thread) or a state load, the PC
// levels are applied on the game thread at the sound manager's next per-frame update (0x30D480).
int suikodenGameVolumeSettingLevel(int which);              // runtime/suikoden5_menu.cpp
void suikodenGameVolumeSettingAdopt(int which, int level);

namespace
{
    constexpr uint32_t kApplyOptions = s5disc::A(0x003D3CF0u);
    constexpr uint32_t kRedrawApplyReturn = s5disc::A(0x003D6194u); // 0x3D5FA0's jal 0x3D3CF0
    constexpr uint32_t kSoundUpdate = s5disc::A(0x0030D480u);
    constexpr std::array<uint32_t, 3> kApplyCallers{s5disc::A(0x003D4120u), s5disc::A(0x003D6550u), s5disc::A(0x003D6540u)};
    constexpr uint32_t kLevelAddress[3] = {s5disc::A(0x00A49178u), s5disc::A(0x00A4917Cu), s5disc::A(0x00A49180u)};
    constexpr uint32_t kLevelSetter[3] = {s5disc::A(0x0026C990u), s5disc::A(0x0026C9E0u), s5disc::A(0x0026CA30u)};
    constexpr int kMaxLevel = 8;

    PS2Runtime::RecompiledFunction g_applyOriginal = nullptr;
    PS2Runtime::RecompiledFunction g_soundUpdateOriginal = nullptr;
    std::array<int, 3> g_lastApplied{-1, -1, -1}; // game thread
    std::atomic<bool> g_volumePush{false};
    std::array<PS2Runtime::RecompiledFunction, 3> g_applyCallerOriginal{};

    template <int I>
    void applyCallerOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_applyCallerOriginal[I](rdram, ctx, runtime);
        g_volumePush.store(true, std::memory_order_release); // the memory card's or default levels: ours instead
    }

    int clampLevel(int level) { return std::clamp(level, 0, kMaxLevel); }

    void applyOptionsOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool redraw = getRegU32(ctx, 31) == kRedrawApplyReturn;
        for (int k = 0; k < 3; ++k)
        {
            const int guest = int(read32(rdram, kLevelAddress[k]));
            if (redraw && g_lastApplied[size_t(k)] >= 0 && guest != g_lastApplied[size_t(k)] && guest >= 0 && guest <= kMaxLevel)
            {
                suikodenGameVolumeSettingAdopt(k, guest); // moved on the Options screen
                std::fprintf(stderr, "[VOLUME] Options bar %d set to %d\n", k, guest);
            }
            const int level = clampLevel(suikodenGameVolumeSettingLevel(k));
            write32(rdram, kLevelAddress[k], uint32_t(level));
            g_lastApplied[size_t(k)] = level;
        }
        g_applyOriginal(rdram, ctx, runtime);
    }

    void soundUpdateOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The setters need the sound manager (*(gp + 0x439C)), as 0x30D480 itself does.
        if (g_volumePush.load(std::memory_order_acquire) && read32(rdram, getRegU32(ctx, 28) + s5disc::G(0x439Cu)) != 0u)
        {
            g_volumePush.store(false, std::memory_order_release);
            Guest g{rdram, ctx, runtime};
            for (int k = 0; k < 3; ++k)
            {
                const int level = clampLevel(suikodenGameVolumeSettingLevel(k));
                write32(rdram, kLevelAddress[k], uint32_t(level));
                g_lastApplied[size_t(k)] = level;
                g.call(kLevelSetter[k], uint32_t(std::clamp(level * 16 - 1, 0, 0x7F)));
            }
            std::fprintf(stderr, "[VOLUME] music %d, effects %d, voice %d applied\n", g_lastApplied[0], g_lastApplied[1], g_lastApplied[2]);
        }
        g_soundUpdateOriginal(rdram, ctx, runtime);
    }
}

// A volume changed in the settings model (F1 menu or PC Settings page): applied at the next
// sound update (the PC Settings page's redraw applies it at once through 0x3D3CF0 too).
void suikodenGameVolumeChanged()
{
    g_volumePush.store(true, std::memory_order_release);
}

void suikoden5OptionsPageApply(PS2Runtime &runtime)
{
    g_applyOriginal = runtime.lookupFunction(kApplyOptions);
    g_soundUpdateOriginal = runtime.lookupFunction(kSoundUpdate);
    if (g_applyOriginal && g_soundUpdateOriginal)
    {
        runtime.replaceFunction(kApplyOptions, &applyOptionsOverride);
        runtime.replaceFunction(kSoundUpdate, &soundUpdateOverride);
        constexpr std::array<PS2Runtime::RecompiledFunction, 3> wrappers{&applyCallerOverride<0>, &applyCallerOverride<1>, &applyCallerOverride<2>};
        for (size_t i = 0; i < kApplyCallers.size(); ++i)
            if ((g_applyCallerOriginal[i] = runtime.lookupFunction(kApplyCallers[i])))
                runtime.replaceFunction(kApplyCallers[i], wrappers[i]);
    }
    else
        std::fprintf(stderr, "[OPTIONS] no function at %08X or %08X: game volumes not in PC Settings\n", kApplyOptions, kSoundUpdate);
    g_original = runtime.lookupFunction(kOptionsTask);
    if (!g_original)
    {
        std::fprintf(stderr, "[OPTIONS] no function at %08X: PC Settings page off\n", kOptionsTask);
        return;
    }
    runtime.replaceFunction(kOptionsTask, &optionsTask);
}

// Each game pad read (runtime/suikoden5_overrides.cpp), after a "Return to title" request: the
// player's buttons are held back and Triangle is pressed (100 ms down, 100 ms up) to close the
// Options screen and the menu, until the main loop has taken the reset request (flag cleared),
// at most 5 s.
uint16_t suikodenTitleFilter(uint8_t *rdram, uint16_t buttons)
{
    const int64_t since = g_titleSince.load(std::memory_order_acquire);
    if (since == 0 || !rdram)
        return buttons;
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = now - std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(since));
    if (read32(rdram, kResetFlag) == 0u || elapsed > std::chrono::seconds(5))
    {
        g_titleSince.store(0, std::memory_order_release);
        const bool taken = read32(rdram, kResetFlag) == 0u;
        if (!taken)
        {
            g_titleJump.store(false, std::memory_order_release); // the game goes on: no black, no jump
            g_titleCoverSince.store(0, std::memory_order_release);
        }
        std::fprintf(stderr, "[OPTIONS] return to title: %s\n", taken ? "taken" : "not taken in 5 s");
        return 0;
    }
    constexpr uint16_t kTriangleButton = 0x1000u;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    return (ms / 100) % 2 == 1 ? kTriangleButton : 0u; // the first 100 ms up: Cross is released
}

// The window's "Return to title" dialog (runtime/suikoden5_resume.cpp), window thread: the answer.
// The page acts on it at its next frame (the game thread, once the dialog unpauses the game).
void suikodenTitleAnswer(bool returnToTitle)
{
    if (returnToTitle)
        g_titleConfirmed.store(true, std::memory_order_release);
}

// Game thread, at the top of each main loop pass (runtime/suikoden5_overrides.cpp, before the
// loop switches on its state). After a return to title the loop comes back in state 4 (the
// logos, then 5, the opening, then 6, the title): it goes to 6 directly, as the boot reaches the
// title after Start skips the logos and the opening.
void suikodenTitleAtLoopTop(uint8_t *ram)
{
    if (!g_titleJump.load(std::memory_order_acquire))
        return;
    // States 4 and 5 come only after the reset is taken (during play the state is 7 or 9).
    const uint32_t state = read32(ram, kMainState);
    if (state != 4u && state != 5u)
        return;
    g_titleJump.store(false, std::memory_order_release);
    const uint32_t title = 6u;
    write32(ram, kMainState, title);
    // The black ends shortly after the title starts (it fades in from black itself).
    g_titleCoverEnd.store((std::chrono::steady_clock::now() + std::chrono::milliseconds(300)).time_since_epoch().count(), std::memory_order_release);
    std::fprintf(stderr, "[OPTIONS] return to title: main loop state %u -> 6 (title)\n", state);
}

// Window thread, every drawn frame: whether the window shows black instead of the game (from the
// confirmation until just after the title starts; at most 20 s).
bool suikodenTitleCover()
{
    const int64_t since = g_titleCoverSince.load(std::memory_order_acquire);
    if (since == 0)
        return false;
    const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
    const int64_t end = g_titleCoverEnd.load(std::memory_order_acquire);
    const bool over = (end != 0 && now >= end) ||
                      std::chrono::steady_clock::duration(now - since) > std::chrono::seconds(20);
    if (over)
    {
        g_titleCoverSince.store(0, std::memory_order_release);
        return false;
    }
    return true;
}
