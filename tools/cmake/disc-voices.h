#pragma once

// Japanese voices (DEVLOG "Japanese voices"): tools/jp_voices.py rebuilds the voice archive
// COMMON/GEN5_ADX.AFS in the US entry order with the clips of the player's Japanese disc. With
// SUIKODEN_VOICES=ja, every disc read (EE stubs and IOP CDVD) that touches the US archive's
// sectors gets the rebuilt archive's sectors instead. The game reads the archive's table of
// contents from the disc, so it then finds the Japanese clips at their new places.
// The language is fixed for a run: the game keeps the table of contents it read at boot.
// Movies (MOVIE/*.PSS) keep the US file; only the bytes of its PCM audio packets are replaced from
// movies/NAME.pcm, at the places listed in movies/NAME.map (tools/jp_voices.py, "Movies").

#include <cstdint>
#include "suikoden5_switch.h" // runtime/ (DEVLOG "Switch registry")
#include "suikoden5_disc.h"   // runtime/ (DEVLOG "European disc (SLES-54087)")
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace suikoden
{
    struct DiscVoicesMovie
    {
        std::string name;
        uint32_t firstLbn = 0u, sectors = 0u;
        std::filesystem::path pcm, map;
        bool loaded = false;
        std::vector<uint32_t> segments; // file offset, length, offset in the .pcm (triplets)
        std::ifstream file;
    };

    struct DiscVoices
    {
        std::vector<std::unique_ptr<DiscVoicesMovie>> movies;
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
            // The archive, its tables and the movie list hold US disc sectors; they are built once per
            // PC and shared by every install. The European disc has the same files a few sectors
            // further on: its build adds the shifts (DEVLOG "Japanese voices on the European disc").
            const char *language = suikodenSwitch(suikoden_switch::VOICES);
            const bool japanese = language && std::strcmp(language, "ja") == 0;
            std::filesystem::path archive;
            if (const char *file = suikodenSwitch(suikoden_switch::VOICES_FILE); file && *file)
                archive = file;
            else if (const char *data = suikodenSwitch(suikoden_switch::DATA_DIR); data && *data) // (runtime/suikoden5_paths.h)
                archive = std::filesystem::path(data) / "voices" / "ja" / "GEN5_ADX.AFS";
            else if (const char *local = std::getenv("LOCALAPPDATA"); local && *local)
                archive = std::filesystem::path(local) / "Falena-Reborn" / "voices" / "ja" / "GEN5_ADX.AFS";
            std::ifstream meta(std::filesystem::path(archive).replace_extension(".json"));
            const std::string text((std::istreambuf_iterator<char>(meta)), std::istreambuf_iterator<char>());
            v.firstLbn = discVoicesJsonNumber(text, "disc_lbn");
            if (v.firstLbn != 0u)
                v.firstLbn += s5disc::kVoicesShift;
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
            const auto movieDir = archive.parent_path() / "movies";
            std::ifstream list(movieDir / "movies.txt");
            std::string line;
            while (std::getline(list, line))
            {
                std::istringstream fields(line);
                auto movie = std::make_unique<DiscVoicesMovie>();
                if (!(fields >> movie->name >> movie->firstLbn >> movie->sectors))
                    continue;
                movie->firstLbn += s5disc::kMoviesShift;
                movie->pcm = movieDir / (movie->name + ".pcm");
                movie->map = movieDir / (movie->name + ".map");
                v.movies.push_back(std::move(movie));
            }
            std::cerr << "[VOICES] Japanese voices from " << archive.string() << " (disc sectors " << v.firstLbn
                      << "+" << v.sectors << ", " << v.movies.size() << " movies)" << std::endl;
            return true;
        }(voices);
        (void)loaded;
        return voices;
    }

    // Movie audio: the Japanese PCM bytes over the US file's audio payloads in [start, end).
    inline void discVoicesPatchMovie(DiscVoicesMovie &m, uint64_t start, uint64_t end, uint8_t *dst)
    {
        const uint64_t base = uint64_t(m.firstLbn) * 2048u;
        const uint64_t from = std::max(start, base) - base, to = std::min(end, base + uint64_t(m.sectors) * 2048u) - base;
        if (!m.loaded)
        {
            m.loaded = true;
            std::ifstream map(m.map, std::ios::binary | std::ios::ate);
            const auto size = map ? uint64_t(map.tellg()) : 0u;
            m.segments.resize(size_t(size / 4u));
            map.seekg(0);
            map.read(reinterpret_cast<char *>(m.segments.data()), std::streamsize(m.segments.size() * 4u));
            m.segments.resize(m.segments.size() / 3u * 3u);
            m.file.open(m.pcm, std::ios::binary);
            std::cerr << "[VOICES] movie " << m.name << ": " << m.segments.size() / 3u << " audio packets" << std::endl;
        }
        const size_t count = m.segments.size() / 3u;
        // The first payload that ends after `from` (payloads are in file order).
        size_t lo = 0u, hi = count;
        while (lo < hi)
        {
            const size_t mid = (lo + hi) / 2u;
            if (uint64_t(m.segments[mid * 3u]) + m.segments[mid * 3u + 1u] <= from)
                lo = mid + 1u;
            else
                hi = mid;
        }
        for (size_t i = lo; i < count && m.segments[i * 3u] < to; ++i)
        {
            const uint64_t offset = m.segments[i * 3u], length = m.segments[i * 3u + 1u], track = m.segments[i * 3u + 2u];
            const uint64_t a = std::max(offset, from), b = std::min(offset + length, to);
            if (a >= b)
                continue;
            m.file.clear();
            if (m.file.seekg(std::streamoff(track + (a - offset))))
                m.file.read(reinterpret_cast<char *>(dst + (base + a - start)), std::streamsize(b - a));
        }
    }

    // Voice clips read from the disc (text-to-speech, runtime/suikoden5_speech.cpp, DEVLOG
    // "Text-to-speech"): a read that starts a clip of the voice archive begins with the clip's CRI
    // header (0x80 0x00, a big-endian offset to "(c)CRI", the encoding at byte 4); voices are AHX
    // (encoding 0x10/0x11), music plain ADX (3). Counted here, on both read paths, after the
    // Japanese swap. Inline statics: one counter for the whole program, no hook to link.
    inline std::atomic<uint64_t> &discVoiceClipCount()
    {
        static std::atomic<uint64_t> count{0u};
        return count;
    }
    inline std::atomic<int64_t> &discVoiceClipMs() // steady clock, milliseconds
    {
        static std::atomic<int64_t> ms{0};
        return ms;
    }
    inline void discVoicesNoteClip(uint32_t lbn, const uint8_t *dst, size_t byteCount)
    {
        // The archive COMMON/GEN5_ADX.AFS (DEVLOG "Japanese voices": 1,039,451 + 456,872 sectors on the
        // US disc; the European one has it kVoicesShift sectors further on).
        constexpr uint32_t kFirst = 1039451u + s5disc::kVoicesShift, kSectors = 456872u;
        if (!dst || byteCount < 64u || lbn < kFirst || lbn >= kFirst + kSectors || dst[0] != 0x80u || dst[1] != 0x00u)
            return;
        const size_t at = (size_t(dst[2]) << 8) | dst[3];
        if (at < 2u || at + 4u > byteCount || std::memcmp(dst + at - 2u, "(c)CRI", 6) != 0)
            return;
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        static const bool log = suikodenSwitchSet(suikoden_switch::SPEECH_LOG);
        if (log)
            std::cerr << "[SPEECH] " << now << " ms: clip at sector " << lbn << ", encoding " << int(dst[4]) << std::endl;
        if (dst[4] != 0x10u && dst[4] != 0x11u)
            return;
        discVoiceClipMs() = now;
        ++discVoiceClipCount();
    }

    inline void discVoicesPatchReadInner(uint32_t lbn, uint8_t *dst, size_t byteCount);
    // Replaces the part of a finished read [lbn, lbn + byteCount) that lies in the voice archive or
    // in a movie's audio, then notes a voice clip start.
    inline void discVoicesPatchRead(uint32_t lbn, uint8_t *dst, size_t byteCount)
    {
        discVoicesPatchReadInner(lbn, dst, byteCount);
        discVoicesNoteClip(lbn, dst, byteCount);
    }
    inline void discVoicesPatchReadInner(uint32_t lbn, uint8_t *dst, size_t byteCount)
    {
        DiscVoices &v = discVoices();
        if (!v.enabled || !dst || byteCount == 0u)
            return;
        const uint64_t start = uint64_t(lbn) * 2048u, end = start + byteCount;
        for (auto &movie : v.movies)
        {
            const uint64_t base = uint64_t(movie->firstLbn) * 2048u;
            if (start < base + uint64_t(movie->sectors) * 2048u && end > base)
            {
                std::lock_guard<std::mutex> lock(v.mutex);
                discVoicesPatchMovie(*movie, start, end, dst);
                return;
            }
        }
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
