#pragma once

// Japanese voices (DEVLOG "Japanese voices"): tools/jp_voices.py rebuilds the voice archive
// COMMON/GEN5_ADX.AFS in the US entry order with the clips of the player's Japanese disc. With
// SUIKODEN_VOICES=ja, every disc read (EE stubs and IOP CDVD) that touches the US archive's
// sectors gets the rebuilt archive's sectors instead. The game reads the archive's table of
// contents from the disc, so it then finds the Japanese clips at their new places.
// The language is fixed for a run: the game keeps the table of contents it read at boot.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

namespace suikoden
{
    struct DiscVoices
    {
        bool enabled = false;
        uint32_t firstLbn = 0u;
        uint32_t sectors = 0u;
        uint32_t firstSector = 0u;
        std::vector<uint16_t> usSectors, jaSectors; // ADXF's per-entry sector counts
        std::filesystem::path archive;
        std::ifstream file;
        std::mutex mutex;
    };

    inline uint32_t discVoicesJsonNumber(const std::string &text, const char *key)
    {
        const std::string quoted = std::string("\"") + key + "\"";
        const size_t at = text.find(quoted);
        if (at == std::string::npos)
            return 0u;
        const size_t colon = text.find(':', at + quoted.size());
        return colon == std::string::npos ? 0u : uint32_t(std::strtoul(text.c_str() + colon + 1, nullptr, 10));
    }

    inline std::vector<uint16_t> discVoicesJsonArray(const std::string &text, const char *key)
    {
        std::vector<uint16_t> values;
        const std::string quoted = std::string("\"") + key + "\"";
        size_t at = text.find(quoted);
        if (at == std::string::npos || (at = text.find('[', at)) == std::string::npos)
            return values;
        const char *c = text.c_str() + at + 1;
        while (*c && *c != ']')
        {
            char *next = nullptr;
            const unsigned long value = std::strtoul(c, &next, 10);
            if (next == c)
                ++c;
            else
            {
                values.push_back(uint16_t(value));
                c = next;
            }
        }
        return values;
    }

    inline DiscVoices &discVoices()
    {
        static DiscVoices voices;
        static const bool loaded = [](DiscVoices &v) {
            const char *language = std::getenv("SUIKODEN_VOICES");
            const bool japanese = language && std::strcmp(language, "ja") == 0;
            std::filesystem::path archive;
            if (const char *file = std::getenv("SUIKODEN_VOICES_FILE"); file && *file)
                archive = file;
            else if (const char *local = std::getenv("LOCALAPPDATA"); local && *local)
                archive = std::filesystem::path(local) / "Falena-Reborn" / "voices" / "ja" / "GEN5_ADX.AFS";
            std::ifstream meta(std::filesystem::path(archive).replace_extension(".json"));
            const std::string text((std::istreambuf_iterator<char>(meta)), std::istreambuf_iterator<char>());
            v.firstLbn = discVoicesJsonNumber(text, "disc_lbn");
            v.sectors = discVoicesJsonNumber(text, "sectors");
            v.firstSector = discVoicesJsonNumber(text, "first_sector");
            v.usSectors = discVoicesJsonArray(text, "us_sectors");
            v.jaSectors = discVoicesJsonArray(text, "ja_sectors");
            if (!japanese)
                return true; // English: the tables only undo a Japanese save state's table
            std::error_code ec;
            const auto size = std::filesystem::file_size(archive, ec);
            if (archive.empty() || !meta || v.firstLbn == 0u || v.sectors == 0u || ec ||
                size < uint64_t(v.sectors) * 2048u - 2047u)
            {
                std::cerr << "[VOICES] Japanese voices requested but " << archive.string()
                          << " is missing or incomplete (tools/jp_voices.py build); English voices kept" << std::endl;
                return true;
            }
            v.archive = archive;
            v.enabled = true;
            std::cerr << "[VOICES] Japanese voices from " << archive.string() << " (disc sectors " << v.firstLbn
                      << "+" << v.sectors << ")" << std::endl;
            return true;
        }(voices);
        (void)loaded;
        return voices;
    }

    // Replaces the part of a finished read [lbn, lbn + byteCount) that lies in the voice archive.
    inline void discVoicesPatchRead(uint32_t lbn, uint8_t *dst, size_t byteCount)
    {
        DiscVoices &v = discVoices();
        if (!v.enabled || !dst || byteCount == 0u)
            return;
        const uint64_t start = uint64_t(lbn) * 2048u, end = start + byteCount;
        const uint64_t lo = uint64_t(v.firstLbn) * 2048u, hi = lo + uint64_t(v.sectors) * 2048u;
        const uint64_t from = start > lo ? start : lo, to = end < hi ? end : hi;
        if (from >= to)
            return;
        std::lock_guard<std::mutex> lock(v.mutex);
        if (!v.file.is_open())
            v.file.open(v.archive, std::ios::binary);
        v.file.clear();
        std::memset(dst + (from - start), 0, size_t(to - from));
        if (!v.file.seekg(std::streamoff(from - lo)))
            return;
        v.file.read(reinterpret_cast<char *>(dst + (from - start)), std::streamsize(to - from));
        v.file.clear(); // a short read at the archive's end leaves zeros (the US archive's padding)
    }

    // After a save state load: ADXF keeps the archive's table of contents in EE RAM as a 16-bit
    // first sector followed by one 16-bit sector count per entry. A state saved with the other
    // voice language holds the other archive's table; swap it so clips are found again (both ways:
    // the tables are read whenever the Japanese archive has been built).
    inline void discVoicesFixTable(uint8_t *rdram, size_t size)
    {
        DiscVoices &v = discVoices();
        if (v.usSectors.empty() || v.usSectors.size() != v.jaSectors.size() || v.usSectors == v.jaSectors)
            return;
        const size_t bytes = (v.usSectors.size() + 1u) * 2u;
        std::vector<uint8_t> from(bytes), to(bytes);
        for (size_t i = 0; i <= v.usSectors.size(); ++i)
        {
            const uint16_t a = i ? v.usSectors[i - 1u] : uint16_t(v.firstSector);
            const uint16_t b = i ? v.jaSectors[i - 1u] : uint16_t(v.firstSector);
            std::memcpy(&from[i * 2u], v.enabled ? &a : &b, 2u);
            std::memcpy(&to[i * 2u], v.enabled ? &b : &a, 2u);
        }
        int swapped = 0;
        for (size_t at = 0; at + bytes <= size; at += 2u)
            if (std::memcmp(rdram + at, from.data(), bytes) == 0)
            {
                std::memcpy(rdram + at, to.data(), bytes);
                ++swapped;
            }
        if (swapped)
            std::cerr << "[VOICES] save state: voice table switched to the " << (v.enabled ? "Japanese" : "English")
                      << " archive (" << swapped << ")" << std::endl;
    }
}
