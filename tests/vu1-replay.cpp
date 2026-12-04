// Replays a VU1 call corpus (probe.sh --vu1-corpus S,N -> vu1-corpus.bin) through
// a VU1 execution engine and compares every call's result with what the live
// interpreter produced: VU1 data memory and all architectural registers, bit
// for bit, plus the cycle count. XGKICK packets are hashed per call so two
// engines can be compared on their GS output too. Diagnosis/regression tool for
// a faster VU1 engine (DEVLOG "VU1 replay harness").
//
// Usage: suikoden_vu1_replay CORPUS [--max N] [--details N] [--packets FILE]
//   --packets FILE  writes "index hash bytes" per call (XGKICK output)
//   --engine reference|lean-generic|lean  VU1 engine to test (default lean:
//                   lean loop with specialised upper instructions)
//   --fallbacks     list the instruction words that used execUpper/execLower
//   --describe OUT  write the interpreter's decoding of every distinct pair in
//                   the corpus code images (input of tools/vu1/vu1_blocks.py), exit
//   --repeat N      replay the corpus N times (timing, profiling)
//   --profile       sample the replay thread about once per millisecond and
//                   print the hottest functions (Windows, needs the PDB)
//   --no-gs         hand XGKICK packets to an uninitialised GS (times the
//                   engine alone; packets are then not hashed)
#include "ps2_runtime.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif
#include <algorithm>
#include <map>
#include <thread>
#include <unordered_map>
#include "runtime/ps2_memory.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_vu1.h"
#ifndef SUIKODEN_VU1_REPLAY_JIT
#include "suikoden5_vu1_lean.h" // (the lean engine; not built with the VU1 JIT)
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

extern std::atomic<bool> g_suikodenGsRecord;
extern std::FILE *g_suikodenGsRecordFile;
extern std::mutex g_suikodenGsRecordMutex;
extern bool g_suikodenVu1Lean;       // tools/cmake/vu1-lean.cmake
extern bool g_suikodenVu1Translated; // specialised upper instructions
extern std::unordered_map<uint64_t, uint64_t> *g_suikodenVu1Fallbacks;
extern uint64_t *g_suikodenVu1PairCount;

namespace
{
    struct Record
    {
        uint32_t kind = 0, startPc = 0, top = 0, itop = 0;
        const uint8_t *code = nullptr, *preData = nullptr, *preState = nullptr, *postData = nullptr, *postState = nullptr;
    };

    uint64_t fnv1a(const uint8_t *data, size_t size, uint64_t hash = 1469598103934665603ull)
    {
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ data[i]) * 1099511628211ull;
        return hash;
    }

    // Architectural state compared between engines; host bookkeeping such as
    // the absolute cycle counter is excluded (cycle deltas are compared separately).
    std::string diffState(const VU1State &want, const VU1State &got)
    {
        std::string out;
        char line[160];
        auto bits = [](float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; };
        for (int r = 0; r < 32; ++r)
            for (int l = 0; l < 4; ++l)
                if (bits(want.vf[r][l]) != bits(got.vf[r][l]))
                {
                    std::snprintf(line, sizeof(line), " vf%d.%c %08X/%08X", r, "xyzw"[l], bits(want.vf[r][l]), bits(got.vf[r][l]));
                    out += line;
                }
        for (int r = 0; r < 16; ++r)
            if (want.vi[r] != got.vi[r])
            {
                std::snprintf(line, sizeof(line), " vi%d %X/%X", r, want.vi[r], got.vi[r]);
                out += line;
            }
        for (int l = 0; l < 4; ++l)
            if (bits(want.acc[l]) != bits(got.acc[l]))
            {
                std::snprintf(line, sizeof(line), " acc.%c %08X/%08X", "xyzw"[l], bits(want.acc[l]), bits(got.acc[l]));
                out += line;
            }
        auto u32 = [&](const char *name, uint32_t a, uint32_t b) {
            if (a != b)
            {
                std::snprintf(line, sizeof(line), " %s %X/%X", name, a, b);
                out += line;
            }
        };
        u32("q", bits(want.q), bits(got.q));
        u32("p", bits(want.p), bits(got.p));
        u32("i", bits(want.i), bits(got.i));
        u32("r", want.r, got.r);
        u32("pc", want.pc, got.pc);
        u32("mac", want.mac, got.mac);
        u32("clip", want.clip, got.clip);
        u32("status", want.status, got.status);
        u32("stoppedByD", want.stoppedByD, got.stoppedByD);
        u32("stoppedByT", want.stoppedByT, got.stoppedByT);
        return out;
    }
}

#ifdef _WIN32
namespace
{
    // Minimal sampling profiler for the replay thread (see runtime/suikoden5_profiler.cpp).
    struct ReplayProfiler
    {
        std::atomic<bool> stop{false};
        std::unordered_map<DWORD64, uint32_t> samples;
        uint32_t total = 0;
        std::thread sampler;

        void start(DWORD threadId)
        {
            sampler = std::thread([this, threadId] {
                HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, threadId);
                while (thread && !stop.load())
                {
                    if (SuspendThread(thread) != static_cast<DWORD>(-1))
                    {
                        CONTEXT context{};
                        context.ContextFlags = CONTEXT_CONTROL;
                        if (GetThreadContext(thread, &context))
                        {
                            ++samples[context.Rip];
                            ++total;
                        }
                        ResumeThread(thread);
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (thread)
                    CloseHandle(thread);
            });
        }

        void report()
        {
            stop.store(true);
            sampler.join();
            HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(process, nullptr, TRUE);
            std::map<std::string, uint32_t> byFunction;
            for (const auto &[rip, count] : samples)
            {
                char buffer[sizeof(SYMBOL_INFO) + 512]{};
                auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = 511;
                DWORD64 displacement = 0;
                byFunction[SymFromAddr(process, rip, &displacement, symbol) ? symbol->Name : "?"] += count;
            }
            std::vector<std::pair<uint32_t, std::string>> ranked;
            for (const auto &[name, count] : byFunction)
                ranked.emplace_back(count, name);
            std::sort(ranked.rbegin(), ranked.rend());
            std::printf("profile: %u samples\n", total);
            for (size_t i = 0; i < std::min<size_t>(ranked.size(), 30u); ++i)
                std::printf("  %5.1f%% %s\n", 100.0 * ranked[i].first / std::max(1u, total), ranked[i].second.c_str());
            SymCleanup(process);
        }
    };
}
#endif

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: suikoden_vu1_replay CORPUS [--max N] [--details N] [--packets FILE]\n";
        return 2;
    }
    size_t maxRecords = SIZE_MAX, details = 10;
    const char *packetPath = nullptr;
    const char *describePath = nullptr;
    bool noGs = false;
    bool profile = false;
    size_t repeat = 1;
    for (int i = 2; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--no-gs"))
        {
            noGs = true;
            continue;
        }
        if (!std::strcmp(argv[i], "--profile"))
        {
            profile = true;
            continue;
        }
        if (!std::strcmp(argv[i], "--fallbacks"))
        {
            g_suikodenVu1Fallbacks = new std::unordered_map<uint64_t, uint64_t>();
            g_suikodenVu1PairCount = new uint64_t[3]{};
            continue;
        }
        if (i + 1 >= argc)
            break;
        if (!std::strcmp(argv[i], "--max"))
            maxRecords = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--describe"))
            describePath = argv[++i];
        else if (!std::strcmp(argv[i], "--repeat"))
            repeat = std::max<size_t>(1, std::strtoull(argv[++i], nullptr, 10));
        else if (!std::strcmp(argv[i], "--details"))
            details = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--packets"))
            packetPath = argv[++i];
        else if (!std::strcmp(argv[i], "--engine"))
        {
            const char *engine = argv[++i];
            g_suikodenVu1Lean = std::strcmp(engine, "reference") != 0;
            g_suikodenVu1Translated = std::strcmp(engine, "lean") == 0;
        }
    }

    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<uint8_t> corpus((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (corpus.size() < 8 || std::memcmp(corpus.data(), "SKVU1C01", 8) != 0)
    {
        std::cerr << "not a VU1 corpus\n";
        return 1;
    }

    std::vector<Record> records;
    size_t pos = 8;
    while (pos + 32 <= corpus.size() && records.size() < maxRecords)
    {
        uint32_t h[8];
        std::memcpy(h, corpus.data() + pos, sizeof(h));
        if (h[0] != 0x43455256u || h[5] != sizeof(VU1State) || h[6] != PS2_VU1_CODE_SIZE || h[7] != PS2_VU1_DATA_SIZE)
        {
            std::cerr << "bad record at offset " << pos << " (state size " << h[5] << ", expected " << sizeof(VU1State) << ")\n";
            return 1;
        }
        pos += sizeof(h);
        const size_t need = h[6] + 2u * (h[7] + h[5]);
        if (pos + need > corpus.size())
            break;
        Record r;
        r.kind = h[1];
        r.startPc = h[2];
        r.top = h[3];
        r.itop = h[4];
        r.code = corpus.data() + pos;
        pos += h[6];
        r.preData = corpus.data() + pos;
        pos += h[7];
        r.preState = corpus.data() + pos;
        pos += h[5];
        r.postData = corpus.data() + pos;
        pos += h[7];
        r.postState = corpus.data() + pos;
        pos += h[5];
        records.push_back(r);
    }

    if (describePath)
    {
        VU1Interpreter describer(VU1Interpreter::Unit::VU1);
        std::unordered_map<uint64_t, std::string> lines;
        for (const Record &r : records)
            for (uint32_t pc = 0; pc + 8u <= PS2_VU1_CODE_SIZE; pc += 8u)
            {
                uint64_t key = 0;
                std::memcpy(&key, r.code + pc, 8);
                if (lines.find(key) == lines.end())
#ifndef SUIKODEN_VU1_REPLAY_JIT
                    lines.emplace(key, SuikodenVu1Lean::describePair(describer, r.code, pc));
#else
                {
                    // The lean engine's disassembler is not built with the VU1 JIT: the words only.
                    (void)describer;
                    char text[32];
                    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(key));
                    lines.emplace(key, text);
                }
#endif
            }
        FILE *out = std::fopen(describePath, "w");
        if (!out)
            return 1;
        for (const auto &[key, line] : lines)
            std::fprintf(out, "%s\n", line.c_str());
        std::fclose(out);
        std::cout << "described " << lines.size() << " distinct pairs\n";
        return 0;
    }

    std::vector<uint8_t> vram(4u * 1024u * 1024u);
    GS gs;
    if (!noGs)
        gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);
    // Like the live game: one persistent engine and a PS2Memory, so the decode
    // cache is used and only rebuilt when the micro memory changes.
    PS2Memory memory;
    if (!memory.initialize())
    {
        std::cerr << "PS2Memory initialisation failed\n";
        return 1;
    }
    if (!noGs)
        memory.setGifPacketCallback([&gs](const uint8_t *packet, uint32_t size) { gs.processGIFPacket(packet, size); });
    uint8_t *code = memory.getVU1Code();
    uint8_t *data = memory.getVU1Data();
    FILE *packets = packetPath ? std::fopen(packetPath, "w") : nullptr;

    size_t dataMismatch = 0, stateMismatch = 0, cycleMismatch = 0, shown = 0;
    double engineSeconds = 0.0;
    uint64_t totalCycles = 0;
    auto engine = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
    VU1Interpreter &vu1 = *engine;
#ifdef _WIN32
    ReplayProfiler profiler;
    if (profile)
        profiler.start(GetCurrentThreadId());
#endif
    for (size_t step = 0; step < records.size() * repeat; ++step)
    {
        const size_t index = step % records.size();
        const Record &r = records[index];
        if (std::memcmp(code, r.code, PS2_VU1_CODE_SIZE) != 0)
        {
            std::memcpy(code, r.code, PS2_VU1_CODE_SIZE);
            memory.write8(0x11008000u, r.code[0]); // bumps the VU1 code generation
        }
        std::memcpy(data, r.preData, PS2_VU1_DATA_SIZE);
        VU1State pre, post;
        std::memcpy(&pre, r.preState, sizeof(pre));
        std::memcpy(&post, r.postState, sizeof(post));

        // The interpreter drains its pipelines when a program ends, so the
        // architectural state is the whole carried-over state; the engine's
        // own cycle counter keeps running as in the game.
        const uint64_t cyclesBefore = vu1.state().cycles;
        vu1.state() = pre;

        FILE *capture = packets ? std::tmpfile() : nullptr;
        {
            std::lock_guard<std::mutex> lock(g_suikodenGsRecordMutex);
            g_suikodenGsRecordFile = capture;
        }
        g_suikodenGsRecord.store(true);
        const auto start = std::chrono::steady_clock::now();
        if (r.kind == 0u)
            vu1.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, r.startPc, r.top, r.itop, 65536);
        else
            vu1.resume(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &memory, r.top, r.itop, 65536);
        engineSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        g_suikodenGsRecord.store(false);
        {
            std::lock_guard<std::mutex> lock(g_suikodenGsRecordMutex);
            g_suikodenGsRecordFile = nullptr;
        }
        std::vector<uint8_t> kicked;
        if (capture)
        {
            std::fflush(capture);
            const long size = std::ftell(capture);
            kicked.resize(static_cast<size_t>(size > 0 ? size : 0));
            std::rewind(capture);
            if (!kicked.empty() && std::fread(kicked.data(), 1, kicked.size(), capture) != kicked.size())
                kicked.clear();
            std::fclose(capture);
        }
        if (packets)
            std::fprintf(packets, "%zu %016llX %zu\n", index, static_cast<unsigned long long>(fnv1a(kicked.data(), kicked.size())), kicked.size());

        const uint64_t ranCycles = vu1.state().cycles - cyclesBefore;
        const uint64_t liveCycles = post.cycles - pre.cycles;
        totalCycles += ranCycles;
        const bool dataOk = std::memcmp(data, r.postData, PS2_VU1_DATA_SIZE) == 0;
        const std::string stateDiff = diffState(post, vu1.state());
        dataMismatch += !dataOk;
        stateMismatch += !stateDiff.empty();
        cycleMismatch += ranCycles != liveCycles;
        if ((!dataOk || !stateDiff.empty() || ranCycles != liveCycles) && shown < details)
        {
            ++shown;
            std::cout << "call " << index << (r.kind ? " MSCNT pc=" : " MSCAL pc=") << std::hex << r.startPc << std::dec
                      << " cycles live=" << liveCycles << " replay=" << ranCycles;
            if (!dataOk)
            {
                size_t first = 0, count = 0;
                for (size_t b = 0; b < PS2_VU1_DATA_SIZE; b += 4)
                    if (std::memcmp(data + b, r.postData + b, 4) != 0)
                    {
                        if (!count)
                            first = b;
                        ++count;
                    }
                std::cout << " data words differ=" << count << " first=0x" << std::hex << first << std::dec;
            }
            std::cout << stateDiff.substr(0, 600) << "\n";
        }
    }
#ifdef _WIN32
    if (profile)
        profiler.report();
#endif
    if (g_suikodenVu1PairCount)
        std::printf("pairs executed %llu, cycles visited %llu (with XGKICK active %llu)\n",
                    static_cast<unsigned long long>(g_suikodenVu1PairCount[0]),
                    static_cast<unsigned long long>(g_suikodenVu1PairCount[1]),
                    static_cast<unsigned long long>(g_suikodenVu1PairCount[2]));
    if (g_suikodenVu1Fallbacks)
    {
        std::vector<std::pair<uint64_t, uint64_t>> ranked;
        for (const auto &[word, count] : *g_suikodenVu1Fallbacks)
            ranked.emplace_back(count, word);
        std::sort(ranked.rbegin(), ranked.rend());
        for (size_t i = 0; i < std::min<size_t>(ranked.size(), 20u); ++i)
            std::printf("fallback %s %08X x%llu\n", (ranked[i].second >> 32) ? "lower" : "upper",
                        static_cast<uint32_t>(ranked[i].second), static_cast<unsigned long long>(ranked[i].first));
    }
    if (packets)
        std::fclose(packets);
    std::cout << "engine " << (!g_suikodenVu1Lean ? "reference " : g_suikodenVu1Translated ? "lean " : "lean-generic ") << "calls " << records.size() << " data-mismatch " << dataMismatch << " state-mismatch " << stateMismatch
              << " cycle-mismatch " << cycleMismatch << " vu1-cycles " << totalCycles << " engine-seconds " << engineSeconds
              << (noGs ? " (VU1 only)\n" : " (includes GS processing of XGKICK packets)\n");
    return (dataMismatch || stateMismatch) ? 1 : 0;
}
