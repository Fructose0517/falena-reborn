// Battle speed hint inside the battle's own UI (DEVLOG "Battle speed"): one more row under the
// battle command menu (Fight, Formation, Retreat, Bribe, Auto), built like the game's rows, showing
// "L2 Speed x1/x2/x3", sliding in and out with them; it is never selectable. Reverse engineering
// notes: private/notes/options/README.md ("Battle UI").
//
// 0xAA3A10(cmd) in the battle overlay is the command menu's controller; the menu record is
// *(gp+0x4CF4)+0x38: +6 row count, +8 five row windows, +0x1C five highlight windows. Each command
// runs a helper over the rows (window arrays, highlight arrays, count, ...). The wrapper
// (suikodenBattleMenuWrap, returned by the overlay lookup) runs the original, then the same helper
// over our own row (count 1). SUIKODEN_BATTLE_UI_LOG=1 also logs widget creation (diagnosis).
#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "suikoden5_i18n.h"
#include "ps2_runtime.h"
#include "ps2_stubs.h"

#include <atomic>
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <string>

extern std::atomic<uint64_t> g_suikodenFlipCount;
extern std::atomic<uint64_t> g_suikodenBattleFlip; // runtime/suikoden5_overlays.cpp

namespace
{
    constexpr uint32_t kAttachText = s5disc::A(0x00263E00u);   // (node, text object)
    constexpr uint32_t kAttachSprite = s5disc::A(0x00263D50u); // (node, sprite)
    constexpr uint32_t kSetText = s5disc::A(0x00234EA0u);      // (text object, char *)
    constexpr uint32_t kNewSprite = s5disc::A(0x002280C0u);    // ($f12 w, $f13 h, texture, name, 0, layer)
    PS2Runtime::RecompiledFunction g_attachText = nullptr, g_attachSprite = nullptr, g_setText = nullptr, g_newSprite = nullptr;

    uint32_t read32(uint8_t *rdram, uint32_t a)
    {
        uint32_t v;
        std::memcpy(&v, rdram + (a & 0x01FFFFFFu), 4);
        return v;
    }
    float readFloat(uint8_t *rdram, uint32_t a)
    {
        float v;
        std::memcpy(&v, rdram + (a & 0x01FFFFFFu), 4);
        return v;
    }
    std::string guestString(uint8_t *rdram, uint32_t a)
    {
        std::string s;
        for (uint32_t i = 0; a && i < 64u; ++i)
        {
            const char c = char(rdram[(a + i) & 0x01FFFFFFu]);
            if (!c)
                break;
            s += c >= 32 && c < 127 ? c : '?';
        }
        return s;
    }
    bool logOn()
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::BATTLE_UI_LOG); return v && v[0] == '1'; }();
        return on;
    }
    bool battleRecent()
    {
        const uint64_t seen = g_suikodenBattleFlip.load(std::memory_order_relaxed);
        return seen != 0u && g_suikodenFlipCount.load(std::memory_order_relaxed) < seen + 600u;
    }

    void attachTextLogged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (battleRecent())
        {
            const uint32_t node = getRegU32(ctx, 4), obj = getRegU32(ctx, 5);
            std::fprintf(stderr, "[BATTLEUI] text node %08X (%.0f,%.0f) obj %08X '%s' ra %08X flip %llu\n", node,
                         node ? readFloat(rdram, node) : 0.0f, node ? readFloat(rdram, node + 4u) : 0.0f, obj,
                         obj ? guestString(rdram, read32(rdram, obj + 0x3Cu)).c_str() : "", getRegU32(ctx, 31),
                         (unsigned long long)g_suikodenFlipCount.load());
        }
        g_attachText(rdram, ctx, runtime);
    }
    void attachSpriteLogged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (battleRecent())
        {
            const uint32_t node = getRegU32(ctx, 4), sprite = getRegU32(ctx, 5);
            std::fprintf(stderr, "[BATTLEUI] sprite node %08X (%.0f,%.0f) sprite %08X ra %08X\n", node,
                         node ? readFloat(rdram, node) : 0.0f, node ? readFloat(rdram, node + 4u) : 0.0f, sprite,
                         getRegU32(ctx, 31));
        }
        g_attachSprite(rdram, ctx, runtime);
    }
}

namespace
{
    void setTextLogged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (battleRecent())
            std::fprintf(stderr, "[BATTLEUI] settext obj %08X '%s' ra %08X\n", getRegU32(ctx, 4),
                         guestString(rdram, getRegU32(ctx, 5)).c_str(), getRegU32(ctx, 31));
        g_setText(rdram, ctx, runtime);
    }
    void newSpriteLogged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        const float w = ctx->f[12], h = ctx->f[13];
        const uint32_t tex = getRegU32(ctx, 4), name = getRegU32(ctx, 5), layer = getRegU32(ctx, 7);
        g_newSprite(rdram, ctx, runtime);
        if (battleRecent())
            std::fprintf(stderr, "[BATTLEUI] newsprite %.0fx%.0f tex %08X name %08X '%s' layer %u -> %08X ra %08X\n", w, h, tex,
                         name, guestString(rdram, name).c_str(), layer, getRegU32(ctx, 2), ra);
    }
}

void suikoden5BattleHintApply(PS2Runtime &runtime)
{
    if (!logOn())
        return;
    g_attachText = runtime.lookupFunction(kAttachText);
    g_attachSprite = runtime.lookupFunction(kAttachSprite);
    if (g_attachText)
        runtime.replaceFunction(kAttachText, &attachTextLogged);
    if (g_attachSprite)
        runtime.replaceFunction(kAttachSprite, &attachSpriteLogged);
    g_setText = runtime.lookupFunction(kSetText);
    g_newSprite = runtime.lookupFunction(kNewSprite);
    if (g_setText)
        runtime.replaceFunction(kSetText, &setTextLogged);
    if (g_newSprite)
        runtime.replaceFunction(kNewSprite, &newSpriteLogged);
}

// ---- the extra row -------------------------------------------------------------------------
int suikodenBattleSpeed(); // runtime/suikoden5_turbo.cpp
const char *suikodenL2Name();

extern std::atomic<uint32_t> g_suikodenHintIconX, g_suikodenHintIconY; // runtime/suikoden5_turbo.cpp
extern std::atomic<uint64_t> g_suikodenHintIconFlip;
extern std::atomic<uint64_t> g_suikodenFlipCount;

namespace
{
    constexpr uint32_t kMenuController = s5disc::A(0x00AA3A10u);
    // Overlay helpers (window = element list; arrays of window pointers; count).
    constexpr uint32_t kNewWindow = s5disc::A(0x00A58CD0u);   // (slots) -> window
    constexpr uint32_t kTemplate = s5disc::A(0x00A59730u);    // (a, b): select element templates
    constexpr uint32_t kAddSprites = s5disc::A(0x00A59290u);  // (window)
    constexpr uint32_t kSetupFirst = s5disc::A(0x00A598A0u);  // (window elements, a, total width, -1)
    constexpr uint32_t kTextTemplate = s5disc::A(0x00A5A2A0u); // (descriptor)
    constexpr uint32_t kAddText = s5disc::A(0x00A59580u);     // (window, char *, style)
    constexpr uint32_t kRowEnabled = s5disc::A(0x00A5BE60u);  // (window, enabled, 0)
    constexpr uint32_t kSlide = s5disc::A(0x00A59020u);       // (window, x0, y0, x1, y1)
    constexpr uint32_t kRowTextDescriptor = s5disc::A(0x00AE18A0u);
    constexpr uint32_t kDestroy = s5disc::A(0x00A5B100u);     // cmd 2
    constexpr uint32_t kUpdate = s5disc::A(0x00A5B050u);      // cmd 3 (per frame)
    constexpr uint32_t kSlideIn = s5disc::A(0x00A5B420u);     // cmd 4 (rows, hls, count, 900)
    constexpr uint32_t kSlideOut = s5disc::A(0x00A5B5D0u);    // cmd 5 (rows, hls, count, 900)
    constexpr uint32_t kClearText = s5disc::A(0x00235AE0u), kSetText2 = s5disc::A(0x00234EA0u);

    enum class Menu
    {
        Unknown,
        Open,
        Closed
    };

    struct Hint
    {
        Menu menu = Menu::Unknown;
        uint32_t arrays = 0; // guest: [row window][highlight window]
        uint32_t text = 0;   // guest string buffer
        uint32_t textDesc = 0; // guest copy of the name text descriptor, moved past the icon
        uint32_t pieces = 0;   // guest element template: the mirrored gold bar
        bool built = false;
        std::string shown;
        PS2Runtime::RecompiledFunction original = nullptr;
    } g_hint;

    struct Call
    {
        uint8_t *rdram;
        R5900Context *ctx;
        PS2Runtime *runtime;
        uint32_t operator()(uint32_t address, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0, uint32_t a4 = 0)
        {
            PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(address);
            if (!fn)
                return 0;
            constexpr uint32_t kReturn = s5disc::A(0x00100008u);
            R5900Context c = *ctx;
            SET_GPR_U32(&c, 4, a0);
            SET_GPR_U32(&c, 5, a1);
            SET_GPR_U32(&c, 6, a2);
            SET_GPR_U32(&c, 7, a3);
            SET_GPR_U32(&c, 8, a4);
            SET_GPR_U32(&c, 31, kReturn);
            c.pc = address;
            fn(rdram, &c, runtime);
            for (int resumes = 0; c.pc != kReturn && resumes < 10000; ++resumes)
            {
                const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(c.pc);
                if (!next)
                    break;
                next(rdram, &c, runtime);
            }
            if (c.pc != kReturn)
                std::fprintf(stderr, "[BATTLEHINT] %08X did not return (pc %08X)\n", address, c.pc);
            return getRegU32(&c, 2);
        }
    };

    void write32(uint8_t *rdram, uint32_t a, uint32_t v) { std::memcpy(rdram + (a & 0x01FFFFFFu), &v, 4); }

    std::string hintText()
    {
        // The button is an icon (window overlay); the text in the game's language (at most 10
        // characters: tools/i18n.py), in the 32-byte guest buffer.
        return suikodenTrf("Speed x%d", suikodenBattleSpeed()).substr(0, 31);
    }

    void putText(Call &call, const std::string &t)
    {
        std::memcpy(call.rdram + (g_hint.text & 0x01FFFFFFu), t.c_str(), t.size() + 1u);
    }

    // The row's text element: the window's elements (window+8, 0x18 each, count at +0), type 0.
    void refreshText(Call &call)
    {
        const uint32_t window = read32(call.rdram, g_hint.arrays);
        if (!window)
            return;
        putText(call, hintText());
        const uint32_t count = read32(call.rdram, window), elements = read32(call.rdram, window + 8u);
        for (uint32_t i = 0; i < count && i < 16u; ++i)
        {
            const uint32_t e = elements + i * 0x18u;
            if (call.rdram[e & 0x01FFFFFFu] == 0u && read32(call.rdram, e + 0x10u))
            {
                const uint32_t obj = read32(call.rdram, e + 0x10u);
                call(kClearText, obj);
                call(kSetText2, obj, g_hint.text);
                break;
            }
        }
        g_hint.shown = hintText();
    }

    // kSetupFirst(elements, template, width, height) sets a window's drawn size; the element
    // template's own sizes are overridden there (battlehint-1542).
    // slideIn: from the right edge (with the game's cmd 4); otherwise placed at once (late build).
    // The hint box (user mockup, 2026-11-26): a selected command row, i.e. a brown row (template 0
    // on texture 0xE) under its translucent gold highlight (template 5 on 0xD), both mirrored:
    // brackets on the left, bodies running past the right screen edge like the party HP boxes
    // (x 450, frame 206 wide, uitrace-1567), so widescreen continues and fades them like those.
    // Bottom right, under the HP column; the button icon is drawn by the window over the box's
    // left part (suikodenBattleHintIcon).
    constexpr uint32_t kHintX = 470u, kHintY = 366u; // clear of the Item screen description bar (y ~413, hint7)
    constexpr uint32_t kHintW = 210u;                     // past x 640
    constexpr uint32_t kNameTextDescriptor = s5disc::A(0x00AE1300u); // the HP boxes' name text (x 10, y 6)
    constexpr uint32_t kTemplateList = s5disc::A(0x00A59720u);       // (pieces, count): own element template
    constexpr uint32_t kAddTextLeft = s5disc::A(0x00A59600u);        // (window, char *): style 0, as HP names
    constexpr uint32_t kWindows = 1u;                     // one row (+ its highlight)
    constexpr int16_t kIconRoom = 44;                     // text from x 54: after the widest icon (Shift)
    constexpr int16_t kTemplateCornerX = 110;             // templates 0 and 5: brackets at x 110

    // One mirrored window: the template's pieces copied, those at the bracket position U-flipped;
    // the game's setup sizes everything for `width` (bracket on the right), then the bracket
    // elements move to x 0 and the others after them.
    uint32_t buildMirrored(Call &call, uint32_t tmpl, uint32_t tex, uint32_t pieces, uint32_t width)
    {
        const uint32_t w = call(kNewWindow, 6u);
        if (!w)
            return 0u;
        call(kTemplate, tmpl, tex);
        const uint32_t gp = getRegU32(call.ctx, 28);
        const uint32_t src = read32(call.rdram, gp + s5disc::G(0x4C20u)), count = std::min<uint32_t>(read32(call.rdram, gp + s5disc::G(0x4C24u)), 6u);
        uint8_t *dst = call.rdram + (pieces & 0x01FFFFFFu);
        std::memcpy(dst, call.rdram + (src & 0x01FFFFFFu), count * 0x1Cu);
        std::vector<bool> bracket(count);
        int16_t bracketW = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            int16_t *q = reinterpret_cast<int16_t *>(dst + i * 0x1Cu);
            bracket[i] = q[0] == kTemplateCornerX;

            if (bracket[i])
            {
                q[12] = int16_t(q[12] ^ 1); // mirrored (template 0's corners are flipped already)
                bracketW = std::max(bracketW, q[2]);
            }
        }
        call(kTemplateList, pieces, count);
        call(kAddSprites, w);
        const uint32_t elements = read32(call.rdram, w + 8u);
        call(kSetupFirst, elements, tmpl, width, uint32_t(-1));
        for (uint32_t i = 0; i < count; ++i)
        {
            const float x = bracket[i] ? 0.0f : float(bracketW);
            uint32_t bits;
            std::memcpy(&bits, &x, 4);
            write32(call.rdram, elements + i * 0x18u + 8u, bits);
        }
        return w;
    }

    void build(Call &call, bool slideIn = true)
    {
        if (g_hint.arrays == 0u)
        {
            g_hint.arrays = call.runtime->guestMalloc(32u, 16u);
            if (g_hint.arrays)
                std::memset(call.rdram + (g_hint.arrays & 0x01FFFFFFu), 0, 32u);
        }
        if (g_hint.text == 0u)
            g_hint.text = call.runtime->guestMalloc(32u, 16u);
        if (g_hint.pieces == 0u)
            g_hint.pieces = call.runtime->guestMalloc(2u * 6u * 0x1Cu, 16u);
        // The name text descriptor (shorts x, y, ...) moved right past the icon.
        if (g_hint.textDesc == 0u && (g_hint.textDesc = call.runtime->guestMalloc(0x20u, 16u)) != 0u)
        {
            uint8_t *d = call.rdram + (g_hint.textDesc & 0x01FFFFFFu);
            std::memcpy(d, call.rdram + (kNameTextDescriptor & 0x01FFFFFFu), 0x20u);
            int16_t x;
            std::memcpy(&x, d, 2);
            x = int16_t(x + kIconRoom);
            std::memcpy(d, &x, 2);
            // Draw priority (field 4, lower draws on top): the row text's 12 instead of the HP
            // names' 17, which put it under the gold (13) and the row (14), hint3.
            const int16_t priority = 12;
            std::memcpy(d + 8, &priority, 2);
        }
        if (!g_hint.arrays || !g_hint.text || !g_hint.textDesc || !g_hint.pieces)
            return;
        putText(call, hintText());
        const uint32_t row = buildMirrored(call, 0u, 0xEu, g_hint.pieces, kHintW);
        if (!row)
            return;
        const uint32_t gold = buildMirrored(call, 5u, 0xDu, g_hint.pieces + 6u * 0x1Cu, kHintW);
        // Text (priority 12 in its descriptor, above the gold).
        call(kTextTemplate, g_hint.textDesc);
        call(kAddTextLeft, row, g_hint.text);
        call(kRowEnabled, row, 0u, 0u); // 0: normal text (1 greyed it, battlehint-1524)
        const uint32_t from = slideIn ? 640u : kHintX;
        call(kSlide, row, from, kHintY, kHintX, kHintY);
        if (gold)
            call(kSlide, gold, from, kHintY, kHintX, kHintY);
        write32(call.rdram, g_hint.arrays, row);
        write32(call.rdram, g_hint.arrays + 4u * kWindows, gold);
        g_hint.built = true;
        g_hint.shown = hintText();
    }

    // Where the window draws the button icon (runtime/suikoden5_turbo.cpp): the row window's
    // position (+0x10 x, +0x14 y, floats, 4:3 layout), refreshed each per-frame update.
    void publishIcon(uint8_t *rdram, uint32_t window)
    {
        if (!window)
            return;
        g_suikodenHintIconX.store(read32(rdram, window + 0x10u), std::memory_order_relaxed);
        g_suikodenHintIconY.store(read32(rdram, window + 0x14u), std::memory_order_relaxed);
        g_suikodenHintIconFlip.store(g_suikodenFlipCount.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }

    void menuController(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t cmd = getRegU32(ctx, 4);
        const uint32_t ra = getRegU32(ctx, 31);
        g_hint.original(rdram, ctx, runtime);
        // The original ends in its jump table (pc = the command's block, translated as separate
        // functions) and checkpoints can stop it part-way: run it on to its return here, so the
        // extra row is handled after the menu's own work.
        for (int resumes = 0; ctx->pc != ra && resumes < 10000; ++resumes)
        {
            const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(ctx->pc);
            if (!next)
                break;
            next(rdram, ctx, runtime);
        }
        if (logOn())
            std::fprintf(stderr, "[BATTLEHINT] cmd %u pc %08X ra %08X built %d menu %d\n", cmd, ctx->pc, ra, int(g_hint.built),
                         int(g_hint.menu));
        // Whether the game's menu exists, from its commands (1 builds it, 2 destroys it), also when
        // the original stops at a checkpoint (a thread switch during cmd 1 skipped our build: the
        // user's battle had no row, replay-1548). After a state load the first command tells: per-frame
        // updates (3) only come while the menu is up.
        if (cmd == 1u)
            g_hint.menu = Menu::Open;
        else if (cmd == 2u)
            g_hint.menu = Menu::Closed;
        else if (g_hint.menu == Menu::Unknown)
            g_hint.menu = cmd == 3u ? Menu::Open : Menu::Closed;
        if (ctx->pc != ra)
            return; // stopped at a checkpoint: the rest runs when it is resumed (not through us)
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::BATTLE_HINT); return !(v && (v[0] == '0' || v[0] == 'w')); }();
        if (!on)
            return;
        const uint32_t v0 = getRegU32(ctx, 2);
        Call call{rdram, ctx, runtime};
        const uint32_t rows = g_hint.arrays, hls = g_hint.arrays + 4u * kWindows;
        switch (cmd)
        {
        case 1:
            if (!g_hint.built)
                build(call);
            break;
        case 4:
            if (!g_hint.built && g_hint.menu == Menu::Open)
                build(call); // cmd 1 did not finish through us
            if (g_hint.built)
                call(kSlideIn, rows, hls, kWindows, 0x384u);
            break;
        case 2:
            if (g_hint.built)
            {
                call(kDestroy, rows, hls, kWindows);
                g_hint.built = false;
                g_suikodenHintIconFlip.store(0u, std::memory_order_relaxed);
            }
            break;
        case 3:
            if (!g_hint.built && g_hint.menu == Menu::Open)
                build(call, false); // menu up before (state load) or cmd 1 not through us; no cmd 4
                                    // follows, so placed at once (it stayed at the edge, bsub-1553/-1554)
            if (g_hint.built)
            {
                call(kUpdate, rows, hls, kWindows);
                publishIcon(rdram, read32(rdram, rows));
                if (g_hint.shown != hintText())
                    refreshText(call); // L2 changed the speed (the icon follows the device by itself)
            }
            break;
        case 5:
            if (g_hint.built)
                call(kSlideOut, rows, hls, kWindows, 0x384u);
            break;
        // Highlight commands (6-9) move the game's own selection; the hint's gold stays as built.
        default:
            break;
        }
        SET_GPR_U32(ctx, 2, v0); // the original's result
    }
}

namespace
{
    // SUIKODEN_BATTLE_UI_TRACE=1: logs the battle window helpers with their callers (how the
    // game builds each window: template, sprites, setup width, slide positions).
    bool traceOn()
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::BATTLE_UI_TRACE); return v && v[0] == '1'; }();
        return on;
    }

    template <uint32_t Address>
    struct Traced
    {
        static inline PS2Runtime::RecompiledFunction original = nullptr;
        static void run(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t ra = getRegU32(ctx, 31);
            const uint32_t a[5] = {getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), getRegU32(ctx, 7), getRegU32(ctx, 8)};
            std::fprintf(stderr, "[UITRACE] %08X(%08X, %08X, %08X, %08X, %08X) ra %08X colour %08X %08X\n", Address, a[0], a[1], a[2],
                         a[3], a[4], ra, read32(rdram, getRegU32(ctx, 28) + s5disc::G(0x28B4u)), read32(rdram, getRegU32(ctx, 28) + s5disc::G(0x28B8u)));
            original(rdram, ctx, runtime);
            for (int resumes = 0; ctx->pc != ra && resumes < 10000; ++resumes)
            {
                const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(ctx->pc);
                if (!next)
                    break;
                next(rdram, ctx, runtime);
            }
            if (Address == s5disc::A(0x00A59020u) && ctx->pc == ra)
            {
                std::fprintf(stderr, "[UITRACE]   window %08X:", a[0]);
                for (uint32_t k = 0; k < 0x40u; k += 4u)
                    std::fprintf(stderr, " %08X", read32(rdram, a[0] + k));
                const uint32_t el = read32(rdram, a[0] + 8u), spr = read32(rdram, el + 0x10u);
                std::fprintf(stderr, "\n[UITRACE]   el0 %08X %08X %08X %08X %08X %08X spr %08X:", read32(rdram, el), read32(rdram, el + 4u),
                             read32(rdram, el + 8u), read32(rdram, el + 12u), read32(rdram, el + 16u), read32(rdram, el + 20u), spr);
                for (uint32_t k = 0; spr && k < 0x30u; k += 4u)
                    std::fprintf(stderr, " %08X", read32(rdram, spr + k));
                std::fprintf(stderr, "\n");
            }
            if (Address == s5disc::A(0x00A59730u) && ctx->pc == ra)
            {
                const uint32_t gp = getRegU32(ctx, 28);
                const uint32_t d = read32(rdram, gp + s5disc::G(0x4C20u)), n = read32(rdram, gp + s5disc::G(0x4C24u));
                for (uint32_t i = 0; d && i < n && i < 12u; ++i)
                {
                    const int16_t *q = reinterpret_cast<const int16_t *>(rdram + ((d + i * 0x1Cu) & 0x01FFFFFFu));
                    std::fprintf(stderr, "[UITRACE]   piece %u: %d,%d %dx%d uv %d,%d %dx%d +16 %d %d flags %04X %d\n", i, q[0], q[1], q[2],
                                 q[3], q[4], q[5], q[6], q[7], q[8], q[9], uint16_t(q[12]), q[13]);
                }
            }
        }
    };

    template <uint32_t Address>
    PS2Runtime::RecompiledFunction traced(PS2Runtime::RecompiledFunction original)
    {
        Traced<Address>::original = original;
        return &Traced<Address>::run;
    }
}

PS2Runtime::RecompiledFunction suikodenBattleMenuWrap(uint32_t address, PS2Runtime::RecompiledFunction original)
{
    if (traceOn())
        switch (address)
        {
        case s5disc::A(0x00A58CD0u): return traced<s5disc::A(0x00A58CD0u)>(original);
        case s5disc::A(0x00A59730u): return traced<s5disc::A(0x00A59730u)>(original);
        case s5disc::A(0x00A59290u): return traced<s5disc::A(0x00A59290u)>(original);
        case s5disc::A(0x00A598A0u): return traced<s5disc::A(0x00A598A0u)>(original);
        case s5disc::A(0x00A59020u): return traced<s5disc::A(0x00A59020u)>(original);
        case s5disc::A(0x00A59580u): return traced<s5disc::A(0x00A59580u)>(original);
        case s5disc::A(0x00A5A2A0u): return traced<s5disc::A(0x00A5A2A0u)>(original);
        default: break;
        }
    if (address != kMenuController)
        return nullptr;
    g_hint.original = original;
    return &menuController;
}

// Save-state load: the guest memory our row lived in is replaced, so start over (the next battle
// menu command rebuilds it).
void suikodenBattleHintReset()
{
    const PS2Runtime::RecompiledFunction original = g_hint.original;
    g_hint = Hint{};
    g_hint.original = original;
    g_suikodenHintIconFlip.store(0u, std::memory_order_relaxed);
}
