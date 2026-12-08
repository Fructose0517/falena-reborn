// Dialogue text replacement (DEVLOG "Text format"; prototype for translations, the dialogue log
// and text-to-speech).
//
// A scene loader (0x25EFA0, 0x25F720) copies the unpacked event file to 0x89AEC0, asks the
// language function 0x36D410 for the language slot, stores the address of that slot's message
// table at 0x89AE98 (read by the "show message" command, 0x24DBA0) and calls 0x25B5A0. The event
// file's name stays at 0x493E70 ("VOL_USR:ev000_0_800_00r.rom").
//
// SUIKODEN_TEXT_PATCH=FILE (UTF-8 TSV, lines "file<TAB>index<TAB>text"; file as written by
// tools/text_dump.py, e.g. /FIELD00/EV000_0_800_00R.ROM, or the bare name; text with \n line
// breaks; characters above U+00FF are dropped): when the loaded event file has replacements, a
// copy of its current message table with those strings replaced is built in guest memory and
// 0x89AE98 points at it before 0x25B5A0 runs. The event file itself is not changed.
// SUIKODEN_TEXT_LOG=1 prints every message table the game selects; =2 also the strings passed to
// the event commands' text helpers (which one shows speaker names, dialogue text...).
//
// Dialogue log (DEVLOG "Dialogue log"): every dialogue box goes through the text-object setter
// 0x234EA0(object, string), which expands the $-codes ($N: the Prince's name, 0x2364D0), wraps the
// lines to the box and stores the final string at object+0x3C; it returns -1 while the object is
// still busy (the caller retries every frame). The caller tells what the string is: the show-
// message command (return 0x24DBE4) sets the text, 0x258294 / 0x2522CC the speaker's name box.
// Successful calls are passed to runtime/suikoden5_dialogue_log.cpp with the last name set.
//
// Auto-advance text (DEVLOG "Auto-advance text"; PC Settings > Gameplay, SUIKODEN_AUTO_ADVANCE):
// after a box is typed out, the script waits for the player in the extended commands FF 3F (next
// box, handler 0x2523D0) and FF 40 (close the box, 0x252920). Both poll 0x269DB0, which pops the
// game's 16-entry input event queue (1 = advance), once a frame, and both clear box+0x30 when the
// box's voice clip has ended (box = the command's first argument word). The wrapper answers 1 for
// those two call sites only (return addresses 0x2524D4 / 0x2529C8; the third caller, FF 41, is not
// a message wait) once the voice is over and a delay has passed: a short one after a voice clip,
// otherwise one that grows with the box's text. Host time between polls longer than 0.25 s (a
// pause) does not count.
#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "ps2_runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <utility>
#include <string>
#include <vector>

void suikodenSpeechScene(int voiced); // runtime/suikoden5_speech.cpp
void suikodenSpeechSceneVoiced(int voiced);
void suikodenSpeechNextLine(int voiced);

namespace
{
    constexpr uint32_t kSetScript = s5disc::A(0x0025B5A0u);  // (context 0x89AA80, script)
    constexpr uint32_t kVm = s5disc::A(0x0089AA80u);
    constexpr uint32_t kMessageTable = kVm + 0x418u; // context + 0x418
    constexpr uint32_t kEventName = s5disc::A(0x00493E70u);

    PS2Runtime::RecompiledFunction g_original = nullptr;
    // Text-to-speech (DEVLOG "Text-to-speech"): the script command FF B5 voices the next message
    // (it always comes right before show-message, opcode 0x71); a scene whose script has none is
    // not voice-acted. Set when a scene's script is set (setScriptWrapper), keyed by its event file.
    std::string g_scriptEvent;
    int g_scriptVoiced = -1;
    std::map<std::string, std::map<uint32_t, std::string>> g_patch; // lower-case name -> index -> Latin-1 text
    uint32_t g_buffer = 0;
    uint32_t g_bufferSize = 0;

    uint32_t read32(const uint8_t *rdram, uint32_t address)
    {
        uint32_t v;
        std::memcpy(&v, rdram + (address & 0x01FFFFFFu), 4);
        return v;
    }
    void write32(uint8_t *rdram, uint32_t address, uint32_t v)
    {
        std::memcpy(rdram + (address & 0x01FFFFFFu), &v, 4);
    }
    std::string readString(const uint8_t *rdram, uint32_t address, size_t limit = 4096)
    {
        std::string s;
        for (size_t i = 0; i < limit; ++i)
        {
            const char c = static_cast<char>(rdram[(address + i) & 0x01FFFFFFu]);
            if (c == 0)
                break;
            s.push_back(c);
        }
        return s;
    }

    std::string baseName(std::string name)
    {
        if (const size_t p = name.find_last_of(":/\\"); p != std::string::npos)
            name = name.substr(p + 1);
        if (const size_t p = name.find(';'); p != std::string::npos)
            name.resize(p);
        for (char &c : name)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return name;
    }

    // UTF-8 with \n, \t, \\ escapes -> Latin-1 (the game's encoding).
    std::string toGame(const std::string &in)
    {
        std::string out;
        for (size_t i = 0; i < in.size(); ++i)
        {
            unsigned char c = static_cast<unsigned char>(in[i]);
            if (c == '\\' && i + 1 < in.size())
            {
                const char e = in[++i];
                out.push_back(e == 'n' ? '\n' : e == 't' ? '\t' : e);
                continue;
            }
            if (c < 0x80)
            {
                out.push_back(static_cast<char>(c));
                continue;
            }
            uint32_t cp = 0;
            int more = 0;
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; more = 1; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; more = 2; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; more = 3; }
            for (int k = 0; k < more && i + 1 < in.size(); ++k)
                cp = (cp << 6) | (static_cast<unsigned char>(in[++i]) & 0x3F);
            if (cp >= 0xA0 && cp <= 0xFF)
                out.push_back(static_cast<char>(cp));
            else if (cp == 0x2019 || cp == 0x2018)
                out.push_back('\'');
        }
        return out;
    }

    void loadPatch()
    {
        const char *path = suikodenSwitch(suikoden_switch::TEXT_PATCH);
        if (!path || !path[0])
            return;
        std::ifstream in(path, std::ios::binary);
        if (!in)
        {
            std::fprintf(stderr, "[TEXT] cannot read %s\n", path);
            return;
        }
        std::string line;
        size_t count = 0;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t a = line.find('\t');
            const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
            if (b == std::string::npos)
                continue;
            // file, [lang,] index, text: the dump's 4-column lines are accepted too.
            std::string file = line.substr(0, a), index = line.substr(a + 1, b - a - 1), text = line.substr(b + 1);
            if (!index.empty() && !std::isdigit(static_cast<unsigned char>(index[0])))
            {
                const size_t c = text.find('\t');
                if (c == std::string::npos)
                    continue;
                index = text.substr(0, c);
                text = text.substr(c + 1);
            }
            if (index.empty() || !std::isdigit(static_cast<unsigned char>(index[0])))
                continue; // header
            g_patch[baseName(file)][static_cast<uint32_t>(std::strtoul(index.c_str(), nullptr, 10))] = toGame(text);
            ++count;
        }
        std::fprintf(stderr, "[TEXT] %zu replacement(s) for %zu event file(s) from %s\n", count, g_patch.size(), path);
    }

    void setScriptWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::TEXT_LOG); return v && v[0] >= '1'; }();
        const uint32_t table = read32(rdram, kMessageTable);
        const std::string name = baseName(readString(rdram, kEventName, 64));
        if (log)
            std::fprintf(stderr, "[TEXT] event %s: message table 0x%08X (%u strings)\n", name.c_str(), table,
                         table ? read32(rdram, table) - 1u : 0u);
        const auto it = g_patch.find(name);
        if (table != 0u && it != g_patch.end())
        {
            const uint32_t n = read32(rdram, table);
            if (n > 1u && n < 100000u)
            {
                std::vector<std::string> strings(n - 1u);
                for (uint32_t i = 0; i + 1u < n; ++i)
                    strings[i] = readString(rdram, table + read32(rdram, table + 4u + 4u * i));
                size_t replaced = 0;
                for (const auto &[index, text] : it->second)
                    if (index < strings.size())
                    {
                        strings[index] = text;
                        ++replaced;
                    }
                uint32_t size = 4u * n;
                for (const std::string &s : strings)
                    size += static_cast<uint32_t>(s.size()) + 1u;
                size = (size + 15u) & ~15u;
                if (size > g_bufferSize)
                {
                    // Guest memory is not freed: grow in large steps.
                    g_bufferSize = std::max<uint32_t>(size, std::max<uint32_t>(0x20000u, g_bufferSize * 2u));
                    g_buffer = runtime->guestMalloc(g_bufferSize, 16u);
                }
                if (g_buffer != 0u)
                {
                    write32(rdram, g_buffer, n);
                    uint32_t at = 4u * n;
                    for (uint32_t i = 0; i + 1u < n; ++i)
                    {
                        write32(rdram, g_buffer + 4u + 4u * i, at);
                        std::memcpy(rdram + ((g_buffer + at) & 0x01FFFFFFu), strings[i].c_str(), strings[i].size() + 1u);
                        at += static_cast<uint32_t>(strings[i].size()) + 1u;
                    }
                    write32(rdram, kMessageTable, g_buffer);
                    std::fprintf(stderr, "[TEXT] %s: %zu string(s) replaced (table at 0x%08X)\n", name.c_str(), replaced, g_buffer);
                }
                else
                    std::fprintf(stderr, "[TEXT] %s: no guest memory for %u bytes\n", name.c_str(), size);
            }
        }
        // The scene's script runs up to its message table (the event file's next section).
        const uint32_t script = getRegU32(ctx, 5);
        g_scriptEvent = readString(rdram, kEventName, 64);
        g_scriptVoiced = -1;
        if (table > script && table - script < 0x100000u && script >= 0x100000u)
        {
            g_scriptVoiced = 0;
            for (uint32_t at = script; at + 2u < table; ++at)
                if (rdram[at & 0x01FFFFFFu] == 0xFFu && rdram[(at + 1u) & 0x01FFFFFFu] == 0xB5u &&
                    rdram[(at + 2u) & 0x01FFFFFFu] == 0x71u)
                {
                    g_scriptVoiced = 1;
                    break;
                }
        }
        suikodenSpeechSceneVoiced(g_scriptVoiced);
        if (log || suikodenSwitchSet(suikoden_switch::SPEECH_LOG))
            std::fprintf(stderr, "[TEXT] event %s: script 0x%08X, %s\n", name.c_str(), script,
                         g_scriptVoiced < 0 ? "voice unknown" : g_scriptVoiced ? "voice-acted" : "no voice");
        g_original(rdram, ctx, runtime);
    }
}

namespace
{
    // SUIKODEN_TEXT_LOG=2: helpers called by the event commands with a message-table string.
    struct Probe
    {
        uint32_t address;
        int argument; // register holding the string (4 = a0, 5 = a1)
        PS2Runtime::RecompiledFunction original;
    };
    Probe g_probes[] = {
        {s5disc::A(0x00252190u), 5, nullptr}, // dialogue text (0x2523D0)
        {s5disc::A(0x0024ED70u), 5, nullptr}, // 0x24F130
        {s5disc::A(0x0024E660u), 5, nullptr}, // 0x24EA80
        {s5disc::A(0x00250B00u), 5, nullptr}, // 0x250C00
        {s5disc::A(0x00250480u), 4, nullptr}, // 0x250560
        {s5disc::A(0x00234740u), 4, nullptr}, // 0x24DCE0
        {s5disc::A(0x00234EA0u), 5, nullptr}, // text object set (0x24DBA0 and others)
    };
    template <int I>
    void probeWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const Probe &p = g_probes[I];
        const uint32_t text = getRegU32(ctx, p.argument);
        if (text >= 0x100000u && text < 0x2000000u)
        {
            std::string s = readString(rdram, text, 200);
            for (char &c : s)
                if (c == '\n')
                    c = '|';
            std::fprintf(stderr, "[TEXTCALL] %06X ra=%06X \"%s\"\n", p.address, getRegU32(ctx, 31), s.c_str());
        }
        p.original(rdram, ctx, runtime);
    }
    template <int... I>
    void installProbes(PS2Runtime &runtime, std::integer_sequence<int, I...>)
    {
        ((g_probes[I].original = runtime.lookupFunction(g_probes[I].address),
          g_probes[I].original ? (void)runtime.replaceFunction(g_probes[I].address, &probeWrapper<I>) : (void)0), ...);
    }
}

void suikodenDialogueLogAdd(const std::string &speaker, const std::string &text); // runtime/suikoden5_dialogue_log.cpp
bool suikodenMenuBlocking();                                                       // runtime/suikoden5_menu.cpp
void suikoden5TextApplyReplacements(PS2Runtime &runtime);

namespace
{
    constexpr uint32_t kTextSet = s5disc::A(0x00234EA0u);
    size_t g_lastLineChars = 0;          // the last dialogue line's length (auto-advance)
    std::atomic<uint32_t> g_lineSerial{0}; // bumped by every captured dialogue line
    PS2Runtime::RecompiledFunction g_textSetOriginal = nullptr;
    std::string g_speaker, g_speakerEvent;

    void forgetOnNewEvent(const uint8_t *rdram)
    {
        const std::string event = readString(rdram, kEventName, 64);
        if (event != g_speakerEvent)
        {
            g_speakerEvent = event;
            g_speaker.clear();
            // Text-to-speech: a new scene, voiced or not as its script said (-1: script not seen,
            // e.g. after a state load).
            suikodenSpeechScene(event == g_scriptEvent ? g_scriptVoiced : -1);
        }
    }

    // 0x252190(name box pair, name): called by the show-name commands for every line, also when the
    // name is unchanged (then it does not reach 0x234EA0). Names with $-codes are left to the
    // expanded string the setter stores.
    PS2Runtime::RecompiledFunction g_nameOriginal = nullptr;
    void nameWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t name = getRegU32(ctx, 5);
        if (name >= 0x100000u && name < 0x2000000u)
        {
            forgetOnNewEvent(rdram);
            const std::string s = readString(rdram, name, 128);
            if (s.find('$') == std::string::npos)
                g_speaker = s;
        }
        g_nameOriginal(rdram, ctx, runtime); // waits frames inside: nothing to do after it
    }

    // Show-message command 0x24DBA0 (opcode 0x71, 2-byte message number): the dispatcher has set
    // the argument pointer at vm+8, so the opcode is at arg-1 and a voice command FF B5 right
    // before it at arg-3. Runs once per command: when the task resumes inside the command, the
    // runtime enters the translated code at that PC, not this wrapper.
    PS2Runtime::RecompiledFunction g_showMessageOriginal = nullptr;
    void showMessageWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t arg = read32(rdram, getRegU32(ctx, 4) + 8u);
        if (arg >= 0x100003u && arg < 0x2000000u && rdram[(arg - 1u) & 0x01FFFFFFu] == 0x71u)
            suikodenSpeechNextLine(rdram[(arg - 3u) & 0x01FFFFFFu] == 0xFFu && rdram[(arg - 2u) & 0x01FFFFFFu] == 0xB5u ? 1 : 0);
        else
            suikodenSpeechNextLine(-1);
        g_showMessageOriginal(rdram, ctx, runtime);
    }

    void textSetWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t object = getRegU32(ctx, 4), ra = getRegU32(ctx, 31);
        g_textSetOriginal(rdram, ctx, runtime);
        // A translated function can hand back a resume PC inside itself (checkpoints): run it to
        // its return before reading the result.
        for (int resumes = 0; ctx->pc != ra && resumes < 10000; ++resumes)
        {
            const PS2Runtime::RecompiledFunction next = runtime->lookupFunction(ctx->pc);
            if (!next)
                break;
            next(rdram, ctx, runtime);
        }
        if (ctx->pc != ra || (getRegU32(ctx, 2) & 0xFFFFu) == 0xFFFFu || object < 0x100000u || object >= 0x2000000u)
            return;
        const bool text = ra == s5disc::A(0x0024DBE4u), speaker = ra == s5disc::A(0x00258294u) || ra == s5disc::A(0x002522CCu) || ra == s5disc::A(0x0024E824u);
        if (!text && !speaker)
            return;
        const uint32_t string = read32(rdram, object + 0x3Cu);
        if (string < 0x100000u || string >= 0x2000000u)
            return;
        const std::string s = readString(rdram, string, 1024);
        // The name box keeps its name until another one is set (0x252190 does not even set it again
        // when it is unchanged), so the speaker is the last name set, forgotten when another event
        // file is loaded (dlog-obj-2033: object+0x2A and +0x40 are no use, +0x40 is the typewriter
        // cursor). 0x252190's own argument (below) covers lines whose name was set before a state
        // load.
        forgetOnNewEvent(rdram);
        if (speaker)
            g_speaker = s;
        else
        {
            g_lastLineChars = s.size();
            g_lineSerial.fetch_add(1, std::memory_order_relaxed);
            suikodenDialogueLogAdd(g_speaker, s);
        }
    }
}

namespace
{
    // SUIKODEN_SPEECH_LOG=2: every event script command (dispatcher 0x25B700, DEVLOG "Scene skip"
    // notes: opcode byte < 0xFD indexes the handler table at 0x492D0C, 0xFD-0xFF + a second byte
    // select the extended tables), with the host time, to find the voice command.
    PS2Runtime::RecompiledFunction g_dispatchOriginal = nullptr;
    void dispatchWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t vm = getRegU32(ctx, 4);
        const uint32_t script = read32(rdram, vm + 4u);
        if (script >= 0x100000u && script < 0x2000000u)
        {
            char bytes[64] = {};
            int at = 0;
            for (uint32_t i = 0; i < 12u; ++i)
                at += std::snprintf(bytes + at, sizeof(bytes) - at, "%02X", rdram[(script + i) & 0x01FFFFFFu]);
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            std::fprintf(stderr, "[EVOP] %lld ms: vm %08X at %08X: %s\n", ms, vm, script, bytes);
        }
        g_dispatchOriginal(rdram, ctx, runtime);
    }
}

namespace
{
    std::atomic<int> g_autoAdvance{-1}; // 0 off, 1 normal, 2 fast; -1 = read the switch
    uint32_t g_waitBox = 0;              // box of the FF 3F / FF 40 command now waiting
    bool g_waitVoiced = false;
    double g_waitCounted = 0;            // game-running seconds since the box could advance
    std::chrono::steady_clock::time_point g_lastPoll;

    int autoAdvanceMode()
    {
        int m = g_autoAdvance.load(std::memory_order_relaxed);
        if (m < 0)
        {
            const char *v = suikodenSwitch(suikoden_switch::AUTO_ADVANCE);
            m = std::strcmp(v, "fast") == 0 ? 2 : (v[0] && v[0] != '0') ? 1 : 0;
            g_autoAdvance.store(m, std::memory_order_relaxed);
        }
        return m;
    }

    PS2Runtime::RecompiledFunction g_nextBoxOriginal = nullptr, g_closeBoxOriginal = nullptr, g_advanceOriginal = nullptr;

    void beginWait(uint8_t *rdram, R5900Context *ctx)
    {
        const uint32_t args = read32(rdram, getRegU32(ctx, 4) + 8u);
        uint32_t box = 0;
        if (args >= 0x100000u && args < 0x2000000u)
            for (int i = 3; i >= 0; --i)
                box = (box << 8) | rdram[(args + uint32_t(i)) & 0x01FFFFFFu]; // unaligned word
        g_waitBox = box >= 0x100000u && box < 0x2000000u ? box : 0;
        g_waitVoiced = false;
        g_waitCounted = 0;
        g_lastPoll = std::chrono::steady_clock::now();
    }
    void nextBoxWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        beginWait(rdram, ctx);
        g_nextBoxOriginal(rdram, ctx, runtime);
    }
    void closeBoxWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        beginWait(rdram, ctx);
        g_closeBoxOriginal(rdram, ctx, runtime);
    }

    void advanceWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        g_advanceOriginal(rdram, ctx, runtime);
        if ((ra != s5disc::A(0x002524D4u) && ra != s5disc::A(0x002529C8u)) || !g_waitBox || ctx->pc != ra)
            return;
        const auto now = std::chrono::steady_clock::now();
        const double gap = std::chrono::duration<double>(now - g_lastPoll).count();
        g_lastPoll = now;
        if ((getRegU32(ctx, 2) & 0xFFu) != 0u) // the player's own press (or another event)
            return;
        const int mode = autoAdvanceMode();
        if (mode == 0)
            return;
        if (read32(rdram, g_waitBox + 0x30u) != 0u) // its voice clip still belongs to the box
        {
            g_waitVoiced = true;
            g_waitCounted = 0;
            return;
        }
        if (gap < 0.25)
            g_waitCounted += gap;
        const double chars = double(g_lastLineChars);
        const double delay = g_waitVoiced ? (mode == 2 ? 0.4 : 1.0)
                                          : (mode == 2 ? 0.6 + 0.025 * chars : 1.2 + 0.045 * chars);
        if (g_waitCounted < delay)
            return;
        setReturnU32(ctx, 1u);
        std::fprintf(stderr, "[AUTOADV] %s after %.1f s (%s, %zu characters)\n", ra == s5disc::A(0x002524D4u) ? "next box" : "box closed",
                     g_waitCounted, g_waitVoiced ? "voiced" : "unvoiced", g_lastLineChars);
        g_waitBox = 0;
    }
}

// Field conversations and many scenes wait in another way: commands FF 26 / op 9E and FF 27 /
// op 9F (handlers 0x2501D0, 0x250200) call 0x24FD20, which, once the box is shown, loops until the
// pad's newly-pressed buttons (0x89A48A & 0x5500) are set, then until they are released. There is
// no function to answer, so this pad filter (each game pad read, runtime/suikoden5_overrides.cpp)
// presses Cross for six reads (~100 ms) while the event interpreter (context 0x89AA80; the command
// is at its script pointer +4 less the advance at +1) sits in one of those commands, after a delay
// like the one above. At most one press per captured line: once a conversation ends the script
// pointer can stay on the command, and a press in the field would talk again.
uint16_t suikodenAutoAdvanceFilter(uint8_t *rdram, uint16_t buttons)
{
    static uint32_t pressedFor = ~0u, waitingFor = ~0u, waitArg = 0;
    static int holding = 0;
    static double counted = 0;
    static std::chrono::steady_clock::time_point last;
    if (holding > 0)
    {
        --holding;
        return static_cast<uint16_t>(buttons | 0x4000u); // Cross
    }
    if (!rdram || autoAdvanceMode() == 0 || buttons != 0u || suikodenMenuBlocking())
    {
        waitingFor = ~0u; // the player's own input restarts the count
        return buttons;
    }
    // The command being run: the script pointer (+4) was advanced past it by the byte count at +1
    // (in the interpreter's call mode the arguments sit on its stack, so +8 does not lead to it).
    const uint32_t script = read32(rdram, kVm + 4u);
    const uint32_t cmd = script - rdram[(kVm + 1u) & 0x01FFFFFFu];
    if (cmd < 0x100000u || cmd >= 0x2000000u)
        return buttons;
    const uint8_t op = rdram[cmd & 0x01FFFFFFu], ext = rdram[(cmd + 1u) & 0x01FFFFFFu];
    const bool boxWait = (op == 0xFFu && (ext == 0x26u || ext == 0x27u)) || op == 0x9Eu || op == 0x9Fu;
    const uint32_t arg = cmd;
    const uint32_t serial = g_lineSerial.load(std::memory_order_relaxed);
    if (!boxWait || serial == pressedFor)
    {
        waitingFor = ~0u;
        return buttons;
    }
    const auto now = std::chrono::steady_clock::now();
    if (waitingFor != serial || waitArg != arg)
    {
        waitingFor = serial;
        waitArg = arg;
        counted = 0;
        last = now;
        return buttons;
    }
    const double gap = std::chrono::duration<double>(now - last).count();
    last = now;
    if (gap < 0.25)
        counted += gap;
    const int mode = autoAdvanceMode();
    const double chars = double(g_lastLineChars);
    // The count starts when the box command starts, before the text is typed out: a little more
    // than in the FF 3F / FF 40 path.
    const double delay = mode == 2 ? 1.0 + 0.025 * chars : 1.8 + 0.045 * chars;
    if (counted < delay)
        return buttons;
    pressedFor = serial;
    holding = 5; // six reads, ~100 ms: two were too short for the game to see (autoadv1-talk-3319)
    std::fprintf(stderr, "[AUTOADV] box wait %s %02X after %.1f s (%zu characters)\n", op == 0xFFu ? "FF" : "op",
                 op == 0xFFu ? ext : op, counted, g_lastLineChars);
    return static_cast<uint16_t>(buttons | 0x4000u);
}

void suikodenAutoAdvanceSet(int mode) // PC Settings (runtime/suikoden5_menu.cpp)
{
    g_autoAdvance.store(mode, std::memory_order_relaxed);
}

void suikoden5TextApply(PS2Runtime &runtime)
{
    if (suikodenSwitchIs(suikoden_switch::SPEECH_LOG, "2"))
    {
        g_dispatchOriginal = runtime.lookupFunction(s5disc::A(0x0025B700u));
        if (g_dispatchOriginal)
            runtime.replaceFunction(s5disc::A(0x0025B700u), &dispatchWrapper);
    }
    suikoden5TextApplyReplacements(runtime);
    // Dialogue log capture, on unless SUIKODEN_DIALOGUE_LOG=0. Installed after the
    // SUIKODEN_TEXT_LOG=2 probes, so it chains to them.
    if (const char *v = suikodenSwitch(suikoden_switch::DIALOGUE_LOG); v && std::strcmp(v, "0") == 0)
        return;
    g_nameOriginal = runtime.lookupFunction(s5disc::A(0x00252190u));
    if (g_nameOriginal)
        runtime.replaceFunction(s5disc::A(0x00252190u), &nameWrapper);
    g_showMessageOriginal = runtime.lookupFunction(s5disc::A(0x0024DBA0u));
    if (g_showMessageOriginal)
        runtime.replaceFunction(s5disc::A(0x0024DBA0u), &showMessageWrapper);
    g_textSetOriginal = runtime.lookupFunction(kTextSet);
    if (g_textSetOriginal)
        runtime.replaceFunction(kTextSet, &textSetWrapper);
    else
        std::fprintf(stderr, "[DLOG] no function at %08X: dialogue log off\n", kTextSet);
    // Auto-advance (installed always: the setting can be turned on in game).
    g_nextBoxOriginal = runtime.lookupFunction(s5disc::A(0x002523D0u));
    g_closeBoxOriginal = runtime.lookupFunction(s5disc::A(0x00252920u));
    g_advanceOriginal = runtime.lookupFunction(s5disc::A(0x00269DB0u));
    if (g_nextBoxOriginal && g_closeBoxOriginal && g_advanceOriginal)
    {
        runtime.replaceFunction(s5disc::A(0x002523D0u), &nextBoxWrapper);
        runtime.replaceFunction(s5disc::A(0x00252920u), &closeBoxWrapper);
        runtime.replaceFunction(s5disc::A(0x00269DB0u), &advanceWrapper);
    }
}

void suikoden5TextApplyReplacements(PS2Runtime &runtime)
{
    loadPatch();
    static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::TEXT_LOG); return v && v[0] >= '1'; }();
    if (const char *v = suikodenSwitch(suikoden_switch::TEXT_LOG); v && v[0] == '2')
        installProbes(runtime, std::make_integer_sequence<int, 7>{});
    // (installed even without replacements: text-to-speech reads the scene's script there)
    g_original = runtime.lookupFunction(kSetScript);
    if (g_original == nullptr)
    {
        std::fprintf(stderr, "[TEXT] no function at %08X: text replacement off\n", kSetScript);
        return;
    }
    runtime.replaceFunction(kSetScript, &setScriptWrapper);
}
