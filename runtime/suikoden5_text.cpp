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
#include "ps2_runtime.h"

#include <algorithm>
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

namespace
{
    constexpr uint32_t kSetScript = 0x0025B5A0u;  // (context 0x89AA80, script)
    constexpr uint32_t kMessageTable = 0x0089AE98u; // context + 0x418
    constexpr uint32_t kEventName = 0x00493E70u;

    PS2Runtime::RecompiledFunction g_original = nullptr;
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
        const char *path = std::getenv("SUIKODEN_TEXT_PATCH");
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
        static const bool log = [] { const char *v = std::getenv("SUIKODEN_TEXT_LOG"); return v && v[0] >= '1'; }();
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
        {0x00252190u, 5, nullptr}, // dialogue text (0x2523D0)
        {0x0024ED70u, 5, nullptr}, // 0x24F130
        {0x0024E660u, 5, nullptr}, // 0x24EA80
        {0x00250B00u, 5, nullptr}, // 0x250C00
        {0x00250480u, 4, nullptr}, // 0x250560
        {0x00234740u, 4, nullptr}, // 0x24DCE0
        {0x00234EA0u, 5, nullptr}, // text object set (0x24DBA0 and others)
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

void suikoden5TextApply(PS2Runtime &runtime)
{
    loadPatch();
    static const bool log = [] { const char *v = std::getenv("SUIKODEN_TEXT_LOG"); return v && v[0] >= '1'; }();
    if (const char *v = std::getenv("SUIKODEN_TEXT_LOG"); v && v[0] == '2')
        installProbes(runtime, std::make_integer_sequence<int, 7>{});
    if (g_patch.empty() && !log)
        return;
    g_original = runtime.lookupFunction(kSetScript);
    if (g_original == nullptr)
    {
        std::fprintf(stderr, "[TEXT] no function at %08X: text replacement off\n", kSetScript);
        return;
    }
    runtime.replaceFunction(kSetScript, &setScriptWrapper);
}
