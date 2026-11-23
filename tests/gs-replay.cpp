// Replays a decompressed PCSX2 GS dump (state version 9) through this runtime's GS
// implementation and writes the resulting 4 MiB VRAM, so a frame rendered by our
// GS can be compared with the reference emulator's output. Diagnosis tool.
//
// Usage: suikoden_gs_replay DUMP.gs OUT_VRAM.bin [--no-state-regs] [--repeat N]
//            [--snap-marker CODE,VALUE,BYTES PREFIX]
// --snap-marker writes the first BYTES of VRAM to PREFIX<n>.bin at every
// ordering marker (kind 4) with that code and value, e.g. after each frame.
#include "runtime/gs/gs_frontend.h"
// Host sampling profiler (SUIKODEN_HOST_PROFILE="START,DURATION", host seconds), the
// game's own (runtime/suikoden5_profiler.cpp): its sampling loop is file-local, so the
// source is included here and started directly. Use with --repeat.
#define SUIKODEN_PROFILER_STANDALONE
#include "../runtime/suikoden5_profiler.cpp"
#include "runtime/gs/gs_types.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    template <typename T>
    T load(const std::vector<uint8_t> &data, size_t offset)
    {
        T value{};
        std::memcpy(&value, data.data() + offset, sizeof(T));
        return value;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::cerr << "usage: suikoden_gs_replay DUMP.gs OUT_VRAM.bin [--no-state-regs]\n";
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<uint8_t> dump((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (dump.size() < 64 || load<uint32_t>(dump, 0) != 0xFFFFFFFFu)
    {
        std::cerr << "not a PCSX2 GS dump with the new header\n";
        return 1;
    }
    const uint32_t headerSize = load<uint32_t>(dump, 4);
    const uint32_t stateVersion = load<uint32_t>(dump, 8);
    const uint32_t stateSize = load<uint32_t>(dump, 12);
    const size_t stateOffset = 8u + headerSize;
    if (stateVersion != 9u)
    {
        std::cerr << "unsupported GS state version " << stateVersion << "\n";
        return 1;
    }
    constexpr size_t kVramOffset = 0x1A9u; // after version, env and context registers, vertex/transfer state
    constexpr size_t kVramSize = 4u * 1024u * 1024u;

#ifdef _WIN32
    if (const char *profile = std::getenv("SUIKODEN_HOST_PROFILE"); profile && profile[0])
    {
        char *end = nullptr;
        const long start = std::strtol(profile, &end, 10);
        const long duration = (end && *end == ',') ? std::strtol(end + 1, nullptr, 10) : 5;
        std::thread(profileLoop, static_cast<int>(start), static_cast<int>(std::max(1L, duration))).detach();
    }
#endif
    std::vector<uint8_t> vram(kVramSize);
    std::memcpy(vram.data(), dump.data() + stateOffset + kVramOffset, kVramSize);
    GS gs;
    gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

    bool stateRegs = true;
    int repeat = 1; // --repeat N: replay the stream N times (benchmark; VRAM is then not meaningful)
    unsigned snapCode = 256u, snapValue = 0u, snapBytes = 0u;
    std::string snapPrefix;
    for (int i = 3; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--no-state-regs") == 0)
            stateRegs = false;
        else if (std::strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeat = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--snap-marker") == 0 && i + 2 < argc)
        {
            std::sscanf(argv[i + 1], "%u,%x,%x", &snapCode, &snapValue, &snapBytes);
            snapPrefix = argv[i + 2];
            i += 2;
        }
    }
    size_t snaps = 0;
    if (stateRegs)
    {
        size_t off = stateOffset + 4u;
        const auto next = [&]() { const uint64_t v = load<uint64_t>(dump, off); off += 8u; return v; };
        gs.writeRegister(GS_REG_PRIM, next());
        gs.writeRegister(0x1A, next()); // PRMODECONT
        gs.writeRegister(0x1C, next()); // TEXCLUT
        gs.writeRegister(0x22, next()); // SCANMSK
        gs.writeRegister(0x3B, next()); // TEXA
        gs.writeRegister(0x3D, next()); // FOGCOL
        gs.writeRegister(0x44, next()); // DIMX
        gs.writeRegister(0x45, next()); // DTHE
        gs.writeRegister(0x46, next()); // COLCLAMP
        gs.writeRegister(0x49, next()); // PABE
        off += 5u * 8u;                 // BITBLTBUF, TRXDIR, TRXPOS, TRXREG x2: not replayed
        for (int c = 0; c < 2; ++c)
        {
            const uint64_t xyoffset = next(), tex0 = next(), tex1 = next(), clamp = next();
            const uint64_t miptbp1 = next(), miptbp2 = next(), scissor = next(), alpha = next();
            const uint64_t test = next(), fba = next(), frame = next(), zbuf = next();
            gs.writeRegister(0x18 + c, xyoffset);
            gs.writeRegister(0x14 + c, tex1);
            gs.writeRegister(0x08 + c, clamp);
            gs.writeRegister(0x34 + c, miptbp1);
            gs.writeRegister(0x36 + c, miptbp2);
            gs.writeRegister(0x40 + c, scissor);
            gs.writeRegister(0x42 + c, alpha);
            gs.writeRegister(0x47 + c, test);
            gs.writeRegister(0x4A + c, fba);
            gs.writeRegister(0x4C + c, frame);
            gs.writeRegister(0x4E + c, zbuf);
            gs.writeRegister(0x06 + c, tex0 & ~(7ull << 61)); // TEX0 without CLD so no CLUT reload
        }
    }

    const auto started = std::chrono::steady_clock::now();
    size_t transfers = 0, bytes = 0, vsyncs = 0;
    for (int round = 0; round < repeat; ++round)
    {
    size_t pos = stateOffset + stateSize + 8192u;
    while (pos < dump.size())
    {
        const uint8_t kind = dump[pos++];
        if (kind == 0u)
        {
            pos += 1u; // path
            const uint32_t size = load<uint32_t>(dump, pos);
            pos += 4u;
            if (pos + size > dump.size())
                break;
            gs.processGIFPacket(dump.data() + pos, size);
            pos += size;
            ++transfers;
            bytes += size;
        }
        else if (kind == 1u)
        {
            pos += 1u;
            ++vsyncs;
        }
        else if (kind == 2u)
            pos += 4u;
        else if (kind == 3u)
            pos += 8192u;
        else if (kind == 4u)
        {
            // ordering marker from our own recorder
            if (dump[pos] == snapCode && load<uint32_t>(dump, pos + 1u) == snapValue && snapBytes <= vram.size())
            {
                (void)gs.ReadVram(0, 0, 1, 0, 0); // waits for an asynchronous raster backend
                std::ofstream snap(snapPrefix + std::to_string(snaps++) + ".bin", std::ios::binary);
                snap.write(reinterpret_cast<const char *>(vram.data()), static_cast<std::streamsize>(snapBytes));
            }
            pos += 5u;
        }
        else
            break;
    }
    }
    // Read through the GS first: an asynchronous raster backend
    // (runtime/suikoden5_gs_async.cpp) finishes its queued work before reads.
    (void)gs.ReadVram(0, 0, 1, 0, 0);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::ofstream out(argv[2], std::ios::binary);
    out.write(reinterpret_cast<const char *>(vram.data()), static_cast<std::streamsize>(vram.size()));
    std::cout << "replayed " << transfers << " transfers (" << bytes << " bytes), " << vsyncs << " vsyncs in " << seconds << " s\n";
    return 0;
}
