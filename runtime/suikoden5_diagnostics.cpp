// Opt-in EE state sampler for boot diagnosis. Set SUIKODEN_EE_SAMPLE=1 to print,
// every two seconds, the runtime's published debug PC/RA/SP, DMA/GIF counters,
// GS display registers, and the EE scheduler snapshot (thread status, wait
// reason, PC/RA). It reads
// only thread-safe snapshots and atomics; it does not change guest execution.

#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_psmct32.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
#include <mutex>
#include <string>
#include <thread>
#include <atomic>
#include <sstream>
#include <unordered_map>
#include "savestate/state_stream.h"

extern std::atomic<bool> g_suikodenPresentationRequested;
extern std::atomic<uint64_t> g_suikodenFlipCount; // tools/cmake/runtime-integration.cmake (script clock)

// Defined in the patched ps2_runtime.cpp (tools/cmake/runtime-integration.cmake).
extern uint32_t g_suikodenWatchLo;
extern uint32_t g_suikodenWatchEnd;
extern uint32_t g_suikodenReadLo;
extern uint32_t g_suikodenReadSize;
extern uint8_t *g_suikodenWatchRdram;
extern std::atomic<bool> g_suikodenGsRecord;
extern std::FILE *g_suikodenGsRecordFile;
extern std::mutex g_suikodenGsRecordMutex;

extern std::atomic<bool> g_suikodenCloseRequested; // runtime/suikoden5_savestate.cpp (script step close)
extern std::atomic<bool> g_suikodenCloseAsk;       // script step closeask
extern std::atomic<bool> g_suikodenDialogueLogToggle; // script step dlog (runtime/suikoden5_dialogue_log.cpp)

// Defined in other files. Declared here, at file scope: a declaration inside a function of the
// anonymous namespace below names a function with internal linkage, which GCC and Clang do not
// link to the real one (MSVC did).
void suikodenPgsCopyVram(uint8_t *dst, size_t size); // runtime/suikoden5_pgs.cpp (GPU-only mode)
bool suikodenPgsTakeFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &, uint64_t &);
void suikoden5HotkeySaveState();                          // runtime/suikoden5_savestate.cpp
void suikoden5HotkeyLoadState();
bool suikoden5StateLoadFinished();
void suikoden5RequestSaveState(const std::string &path);
void suikodenShowToast(const std::string &text);

namespace
{
    void sampleLoop(PS2Runtime *runtime)
    {
        uint64_t sample = 0;
        while (!runtime->isStopRequested())
        {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            const EeKernelSnapshot snapshot = runtime->eeScheduler().snapshot();
            const ps2x::iop::DebugSnapshot iop = runtime->iopDebugSnapshot();
            std::fprintf(stderr,
                         "[EESAMPLE] n=%llu eeCycle=%llu iopCycle=%llu iopInstr=%llu vsync=%llu pc=%08X ra=%08X sp=%08X run=%d dma=%llu gif=%llu\n",
                         static_cast<unsigned long long>(++sample),
                         static_cast<unsigned long long>(snapshot.eeCycle),
                         static_cast<unsigned long long>(iop.emulatorCycles),
                         static_cast<unsigned long long>(iop.emulatorInstructions),
                         static_cast<unsigned long long>(runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed)),
                         runtime->m_debugPc.load(std::memory_order_relaxed),
                         runtime->m_debugRa.load(std::memory_order_relaxed),
                         runtime->m_debugSp.load(std::memory_order_relaxed),
                         snapshot.runningThreadId,
                         static_cast<unsigned long long>(runtime->memory().dmaStartCount()),
                         static_cast<unsigned long long>(runtime->memory().gifCopyCount()));
            const GSRegisters &gs = runtime->memory().gs();
            std::fprintf(stderr,
                         "[EESAMPLE]   gs pmode=%llX dispfb1=%llX display1=%llX dispfb2=%llX display2=%llX bgcolor=%llX smode2=%llX\n",
                         static_cast<unsigned long long>(gs.pmode), static_cast<unsigned long long>(gs.dispfb1),
                         static_cast<unsigned long long>(gs.display1), static_cast<unsigned long long>(gs.dispfb2),
                         static_cast<unsigned long long>(gs.display2), static_cast<unsigned long long>(gs.bgcolor),
                         static_cast<unsigned long long>(gs.smode2));
            // SUIKODEN_EE_IO_WATCH="0x10003020,..." prints EE I/O registers (e.g. GIF_STAT).
            if (const char *ioWatch = suikodenSwitch(suikoden_switch::EE_IO_WATCH); ioWatch[0])
            {
                for (const char *p = ioWatch; *p;)
                {
                    char *end = nullptr;
                    const unsigned long address = std::strtoul(p, &end, 0);
                    if (end == p)
                        break;
                    std::fprintf(stderr, "[EESAMPLE]   io %08lX=%08X\n", address,
                                 runtime->memory().readIORegister(static_cast<uint32_t>(address)));
                    p = (*end == ',') ? end + 1 : end;
                }
            }
            // SUIKODEN_EE_WATCH="0x133EE80,..." prints four words at each EE address.
            if (const char *watch = suikodenSwitch(suikoden_switch::EE_WATCH); watch[0])
            {
                const uint8_t *rdram = runtime->memory().getRDRAM();
                for (const char *p = watch; rdram && *p;)
                {
                    char *end = nullptr;
                    const unsigned long address = std::strtoul(p, &end, 0);
                    if (end == p)
                        break;
                    uint32_t words[4] = {};
                    std::memcpy(words, rdram + (address & 0x01FFFFF0ul), sizeof(words));
                    std::fprintf(stderr, "[EESAMPLE]   watch %08lX: %08X %08X %08X %08X\n", address & ~0xFul,
                                 words[0], words[1], words[2], words[3]);
                    p = (*end == ',') ? end + 1 : end;
                }
            }
            for (const EeThreadSnapshot &thread : snapshot.threads)
            {
                std::fprintf(stderr,
                             "[EESAMPLE]   th=%d st=%d wait=%d wid=%d pc=%08X ra=%08X sp=%08X pri=%d\n",
                             thread.id, static_cast<int>(thread.status),
                             static_cast<int>(thread.waitReason), thread.waitId,
                             thread.pc, thread.ra, thread.sp, thread.currentPriority);
            }
            std::fflush(stderr);
        }
    }

    // Opt-in call tracer: SUIKODEN_TRACE_CALLS="0x1EC2A0,0x2028E8" wraps each
    // listed guest function and logs arguments and the return value whenever the
    // caller, first or third argument, or return value differs from the previous call
    // (and every 500th call), so polling loops stay quiet. Use it on functions that return to
    // their caller, such as runtime bindings and leaf helpers.
    struct TracedFunction
    {
        PS2Runtime::RecompiledFunction original = nullptr;
        uint64_t calls = 0;
        uint32_t lastRa = 0;
        uint32_t lastA0 = 0;
        uint32_t lastA2 = 0;
        uint32_t lastV0 = 0;
    };
    std::mutex g_traceMutex;
    std::unordered_map<uint32_t, TracedFunction> g_traced;

    void tracedCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t address = ctx->pc;
        PS2Runtime::RecompiledFunction original = nullptr;
        uint64_t calls = 0;
        bool log = false;
        {
            std::lock_guard<std::mutex> lock(g_traceMutex);
            const auto found = g_traced.find(address);
            if (found == g_traced.end())
                return;
            original = found->second.original;
            calls = ++found->second.calls;
            const uint32_t ra = getRegU32(ctx, 31);
            const uint32_t a0 = getRegU32(ctx, 4);
            const uint32_t a2 = getRegU32(ctx, 6);
            log = calls == 1u || (calls % 500u) == 0u ||
                  ra != found->second.lastRa || a0 != found->second.lastA0 || a2 != found->second.lastA2;
            found->second.lastRa = ra;
            found->second.lastA0 = a0;
            found->second.lastA2 = a2;
        }
        const uint32_t ra = getRegU32(ctx, 31);
        if (log)
            std::fprintf(stderr, "[TRACE] %08X n=%llu a0=%08X a1=%08X a2=%08X a3=%08X ra=%08X\n",
                         address, static_cast<unsigned long long>(calls), getRegU32(ctx, 4),
                         getRegU32(ctx, 5), getRegU32(ctx, 6), getRegU32(ctx, 7), ra);
        original(rdram, ctx, runtime);
        if (ctx->pc == ra)
        {
            // Also log when the return value changes (e.g. a button becomes pressed).
            std::lock_guard<std::mutex> lock(g_traceMutex);
            auto &traced = g_traced[address];
            if (traced.lastV0 != getRegU32(ctx, 2))
                log = true;
            traced.lastV0 = getRegU32(ctx, 2);
        }
        if (log && ctx->pc == ra)
            std::fprintf(stderr, "[TRACE] %08X n=%llu -> v0=%08X\n", address,
                         static_cast<unsigned long long>(calls), getRegU32(ctx, 2));
    }

    void applyCallTrace(PS2Runtime &runtime, const std::string &list)
    {
        size_t start = 0;
        while (start < list.size())
        {
            const size_t end = list.find(',', start);
            const std::string item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            start = end == std::string::npos ? list.size() : end + 1;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(item.c_str(), nullptr, 0));
            PS2Runtime::RecompiledFunction original = runtime.lookupFunction(address);
            if (address == 0u || !original)
            {
                std::fprintf(stderr, "[TRACE] no function at '%s'\n", item.c_str());
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(g_traceMutex);
                g_traced[address] = {original, 0u};
            }
            runtime.replaceFunction(address, &tracedCall);
        }
    }

    // Opt-in memory card log (SUIKODEN_MC_LOG=1): every libmc call (the runtime's
    // sceMc* bindings) with its arguments, path, byte counts and, for sceMcSync, the
    // command and result it returns (DEVLOG "Memory card saves").
    struct McLogged
    {
        uint32_t address;
        const char *name;
        PS2Runtime::RecompiledFunction original;
    };
    std::vector<McLogged> g_mcLogged;
    std::mutex g_mcLogMutex;

    std::string guestString(uint8_t *rdram, uint32_t address)
    {
        std::string text;
        for (uint32_t i = 0; i < 128u; ++i)
        {
            const char c = static_cast<char>(rdram[(address + i) & 0x01FFFFFFu]);
            if (!c)
                break;
            text.push_back(c);
        }
        return text;
    }

    void mcLoggedCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t address = ctx->pc;
        const McLogged *entry = nullptr;
        for (const McLogged &e : g_mcLogged)
            if (e.address == address)
                entry = &e;
        if (!entry)
            return;
        const uint32_t a0 = getRegU32(ctx, 4), a1 = getRegU32(ctx, 5), a2 = getRegU32(ctx, 6), a3 = getRegU32(ctx, 7);
        const std::string name = entry->name;
        std::string detail;
        if (name == "Open" || name == "GetDir" || name == "Mkdir" || name == "Chdir" || name == "Delete" || name == "SetFileInfo")
            detail = " path='" + guestString(rdram, a2) + "'";
        entry->original(rdram, ctx, runtime);
        std::lock_guard<std::mutex> lock(g_mcLogMutex);
        if (name == "Sync")
        {
            uint32_t cmd = 0, result = 0;
            if (a1)
                std::memcpy(&cmd, rdram + (a1 & 0x01FFFFFFu), 4);
            if (a2)
                std::memcpy(&result, rdram + (a2 & 0x01FFFFFFu), 4);
            if (getRegU32(ctx, 2) == 1u)
                std::fprintf(stderr, "[MC] Sync -> done cmd=%u result=%d\n", cmd, static_cast<int32_t>(result));
            return;
        }
        std::fprintf(stderr, "[MC] %s a0=%08X a1=%08X a2=%08X a3=%08X%s ra=%08X\n", entry->name, a0, a1, a2, a3,
                     detail.c_str(), getRegU32(ctx, 31));
    }

    void applyMcLog(PS2Runtime &runtime)
    {
        static const std::pair<uint32_t, const char *> functions[] = {
            {s5disc::A(0x001FB8E0u), "Open"}, {s5disc::A(0x001FBA08u), "Mkdir"},
            {s5disc::A(0x001FBA40u), "Close"}, {s5disc::A(0x001FBB00u), "Seek"},
            {s5disc::A(0x001FBC90u), "Read"}, {s5disc::A(0x001FBDA8u), "Write"},
            {s5disc::A(0x001FBF20u), "Sync"}, {s5disc::A(0x001FC040u), "GetInfo"},
            {s5disc::A(0x001FC230u), "GetDir"}, {s5disc::A(0x001FC410u), "Chdir"},
            {s5disc::A(0x001FC620u), "Delete"}, {s5disc::A(0x001FC740u), "Flush"},
            {s5disc::A(0x001FC800u), "SetFileInfo"}, {s5disc::A(0x001FC9D0u), "Rename"}};
        for (const auto &[address, name] : functions)
        {
            PS2Runtime::RecompiledFunction original = runtime.lookupFunction(address);
            if (!original)
                continue;
            g_mcLogged.push_back({address, name, original});
            runtime.replaceFunction(address, &mcLoggedCall);
        }
    }

    // Opt-in VRAM dump: SUIKODEN_VRAM_DUMP_DIR=<dir> SUIKODEN_VRAM_DUMP_AT="80,120"
    // writes each display framebuffer (PSMCT32, from DISPFB1/2) as a 24-bit BMP
    // of its RGB and a grayscale BMP of its alpha at those seconds after start.
    void writeBmp(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint8_t> &bgr)
    {
        const uint32_t row = (width * 3u + 3u) & ~3u;
        const uint32_t size = 54u + row * height;
        uint8_t header[54] = {'B', 'M'};
        auto put32 = [&](int at, uint32_t value) { std::memcpy(header + at, &value, 4); };
        put32(2, size); put32(10, 54u); put32(14, 40u); put32(18, width); put32(22, height);
        header[26] = 1; header[28] = 24; put32(34, row * height);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(header), sizeof(header));
        std::vector<uint8_t> line(row, 0u);
        for (uint32_t y = 0; y < height; ++y)
        {
            std::memcpy(line.data(), bgr.data() + static_cast<size_t>(height - 1u - y) * width * 3u, width * 3u);
            out.write(reinterpret_cast<const char *>(line.data()), row);
        }
    }

    void dumpFramebuffer(PS2Runtime *runtime, const std::string &dir, const std::string &tag, uint64_t dispfb)
    {
        // Wait for the async GS worker (GS::ReadVram drains its queue): with the
        // asynchronous presentation latch the EE no longer waits each frame, so
        // VRAM read without this can be half drawn (private/attempts/harbour-ab-asynclatch-431).
        (void)runtime->gs().ReadVram(0u, 0u, 1u, 0u, 0u);
        {
            suikodenPgsCopyVram(runtime->memory().getGSVRAM(), PS2_GS_VRAM_SIZE);
        }
        const uint8_t *vram = runtime->memory().getGSVRAM();
        if (!vram)
            return;
        const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
        const uint32_t fbw = static_cast<uint32_t>((dispfb >> 9) & 0x3Fu);
        constexpr uint32_t width = 640u, height = 448u;
        std::vector<uint8_t> rgb(width * height * 3u), alpha(width * height * 3u);
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                const uint32_t address = GSPSMCT32::addrPSMCT32(fbp * 32u, fbw, x, y) % PS2_GS_VRAM_SIZE;
                const uint8_t *pixel = vram + address;
                uint8_t *out = rgb.data() + (static_cast<size_t>(y) * width + x) * 3u;
                out[0] = pixel[2]; out[1] = pixel[1]; out[2] = pixel[0];
                uint8_t *a = alpha.data() + (static_cast<size_t>(y) * width + x) * 3u;
                const uint8_t value = static_cast<uint8_t>(pixel[3] >= 0x80u ? 0xFFu : pixel[3] * 2u);
                a[0] = a[1] = a[2] = value;
            }
        char name[64];
        std::snprintf(name, sizeof(name), "%s-fbp%03X", tag.c_str(), fbp);
        writeBmp(dir + "/" + name + ".bmp", width, height, rgb);
        writeBmp(dir + "/" + name + "-alpha.bmp", width, height, alpha);
        std::fprintf(stderr, "[VRAMDUMP] %s dispfb=%llX\n", name, static_cast<unsigned long long>(dispfb));
        // The GPU renderer's latest picture as shown, at its full resolution (<tag>-gpu).
        {
            std::vector<uint8_t> rgba;
            uint32_t gw = 0, gh = 0;
            uint64_t serial = ~0ull;
            if (suikodenPgsTakeFrame(rgba, gw, gh, serial) && gw && gh)
            {
                std::vector<uint8_t> bgr(size_t(gw) * gh * 3u);
                for (size_t i = 0; i < size_t(gw) * gh; ++i)
                {
                    bgr[i * 3u] = rgba[i * 4u + 2u];
                    bgr[i * 3u + 1u] = rgba[i * 4u + 1u];
                    bgr[i * 3u + 2u] = rgba[i * 4u];
                }
                writeBmp(dir + "/" + tag + "-gpu.bmp", gw, gh, bgr);
            }
        }
    }

    void dumpRawVram(PS2Runtime *runtime, const std::string &dir, const std::string &tag)
    {
        {
            (void)runtime->gs().ReadVram(0u, 0u, 1u, 0u, 0u);
            suikodenPgsCopyVram(runtime->memory().getGSVRAM(), PS2_GS_VRAM_SIZE);
        }
        // Wait for the async GS worker (GS::ReadVram drains its queue): with the
        // asynchronous presentation latch the EE no longer waits each frame, so
        // VRAM read without this can be half drawn (private/attempts/harbour-ab-asynclatch-431).
        (void)runtime->gs().ReadVram(0u, 0u, 1u, 0u, 0u);
        const uint8_t *vram = runtime->memory().getGSVRAM();
        if (!vram)
            return;

        const std::string path = dir + "/" + tag + "-gs-vram.bin";
        std::ofstream out(path, std::ios::binary);
        if (!out)
        {
            std::fprintf(stderr, "[VRAMDUMP] failed to open %s\n", path.c_str());
            return;
        }
        out.write(reinterpret_cast<const char *>(vram), PS2_GS_VRAM_SIZE);
        if (!out)
        {
            std::fprintf(stderr, "[VRAMDUMP] failed to write %s\n", path.c_str());
            return;
        }
        std::fprintf(stderr, "[VRAMDUMP] raw %s (%u bytes)\n", path.c_str(), static_cast<unsigned>(PS2_GS_VRAM_SIZE));
    }

    void vramDumpLoop(PS2Runtime *runtime, std::string dir, std::vector<int> seconds, bool dumpRaw)
    {
        const auto start = std::chrono::steady_clock::now();
        for (const int at : seconds)
        {
            std::this_thread::sleep_until(start + std::chrono::seconds(at));
            if (runtime->isStopRequested())
                return;
            const GSRegisters &gs = runtime->memory().gs();
            const std::string tag = "t" + std::to_string(at);
            dumpFramebuffer(runtime, dir, tag + "-fb1", gs.dispfb1);
            if ((gs.dispfb2 & 0x1FFu) != (gs.dispfb1 & 0x1FFu))
                dumpFramebuffer(runtime, dir, tag + "-fb2", gs.dispfb2);
            // Also dump the other double-buffer page used by this game.
            const uint64_t other = (gs.dispfb1 & ~0x1FFull) | (((gs.dispfb1 & 0x1FFu) == 0u) ? 0x8Cu : 0u);
            dumpFramebuffer(runtime, dir, tag + "-alt", other);
            if (dumpRaw)
                dumpRawVram(runtime, dir, tag);
        }
    }

    // Opt-in GS history dump: SUIKODEN_GS_HISTORY_AT="95" prints the GS
    // frontend's recent event history (draws, transfers, presents) at those seconds.
    void printGsEntry(FILE *out, const char *prefix, const GSDebugHistoryEntry &entry);

    void dumpGsHistory(PS2Runtime *runtime, int at)
    {
        const std::vector<GSDebugHistoryEntry> history = runtime->gs().getDebugHistory();
        size_t kinds[5] = {};
        for (const GSDebugHistoryEntry &entry : history)
            if (static_cast<size_t>(entry.kind) < 5u)
                ++kinds[static_cast<size_t>(entry.kind)];
        std::fprintf(stderr, "[GSHIST] t=%d events=%zu giftag=%zu reg=%zu draw=%zu transfer=%zu present=%zu\n",
                     at, history.size(), kinds[0], kinds[1], kinds[2], kinds[3], kinds[4]);
        for (const GSDebugHistoryEntry &entry : history)
            printGsEntry(stderr, "[GSHIST]   ", entry);
    }

    // Opt-in complete GS trace: SUIKODEN_GS_TRACE_AT="START,DURATION" (emulated
    // seconds) polls the 512-event history every 5 ms and writes every event,
    // de-duplicated by sequence number, to SUIKODEN_VRAM_DUMP_DIR/gs-trace.txt.
    // "gaps" counts polls that found the history had already wrapped.
    void gsTraceLoop(PS2Runtime *runtime, double startSeconds, double durationSeconds, std::string dir)
    {
        auto now = [runtime] { return runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed) / 60.0; };
        while (now() < startSeconds)
        {
            if (runtime->isStopRequested())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        FILE *out = std::fopen((dir + "/gs-trace.txt").c_str(), "w");
        if (!out)
            return;
        uint64_t lastSeq = 0;
        size_t gaps = 0;
        while (now() < startSeconds + durationSeconds && !runtime->isStopRequested())
        {
            const std::vector<GSDebugHistoryEntry> history = runtime->gs().getDebugHistory();
            bool first = true;
            for (const GSDebugHistoryEntry &entry : history)
            {
                if (entry.seq <= lastSeq)
                    continue;
                if (first && lastSeq != 0 && entry.seq != lastSeq + 1)
                    ++gaps;
                first = false;
                std::fprintf(out, "t=%.3f ", now());
                printGsEntry(out, "", entry);
                lastSeq = entry.seq;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::fprintf(out, "end gaps=%zu\n", gaps);
        std::fclose(out);
        std::fprintf(stderr, "[GSTRACE] wrote gs-trace.txt gaps=%zu\n", gaps);
    }

    void printGsEntry(FILE *out, const char *prefix, const GSDebugHistoryEntry &entry)
    {
        {
            if (entry.kind == GSDebugEventKind::Draw)
                std::fprintf(out,
                             "%sdraw seq=%llu prim=%d tme=%d abe=%d fbp=%03X fbw=%u psm=%u fbmsk=%08X tbp=%04X tpsm=%u tfx=%u alpha=%llX test=%llX zbp=%03X zpsm=%u zmsk=%u verts=%u x=%.0f..%.0f y=%.0f..%.0f z=%.0f..%.0f a=%u..%u tbw=%u tw=%u th=%u tcc=%u cbp=%04X cpsm=%u csm=%u csa=%u cld=%u\n",
                             prefix, static_cast<unsigned long long>(entry.seq), static_cast<int>(entry.prim.type),
                             entry.prim.tme, entry.prim.abe, entry.frame.fbp, entry.frame.fbw, entry.frame.psm,
                             entry.frame.fbmsk, entry.tex0.tbp0, entry.tex0.psm, entry.tex0.tfx,
                             static_cast<unsigned long long>(entry.alpha), static_cast<unsigned long long>(entry.test),
                             entry.zbuf.zbp, static_cast<unsigned>(entry.zbuf.psm), static_cast<unsigned>(entry.zbuf.zmask),
                             entry.vertexCount, entry.xMin, entry.xMax, entry.yMin, entry.yMax, entry.zMin, entry.zMax,
                             entry.aMin, entry.aMax, entry.tex0.tbw, entry.tex0.tw, entry.tex0.th, entry.tex0.tcc,
                             entry.tex0.cbp, entry.tex0.cpsm, entry.tex0.csm, entry.tex0.csa, entry.tex0.cld);
            else if (entry.kind == GSDebugEventKind::Transfer)
                std::fprintf(out, "%stransfer seq=%llu dbp=%04X dbw=%u dpsm=%u pixels=%u dir=%u dsax=%u dsay=%u rrw=%u rrh=%u sbp=%04X spsm=%u\n",
                             prefix, static_cast<unsigned long long>(entry.seq), entry.bitbltbuf.dbp, entry.bitbltbuf.dbw,
                             entry.bitbltbuf.dpsm, entry.transferPixels, entry.trxdir, entry.trxpos.dsax, entry.trxpos.dsay,
                             entry.trxreg.rrw, entry.trxreg.rrh, entry.bitbltbuf.sbp, entry.bitbltbuf.spsm);
            else if (entry.kind == GSDebugEventKind::Register)
                std::fprintf(out, "%sreg seq=%llu reg=%02X value=%llX\n",
                             prefix, static_cast<unsigned long long>(entry.seq), entry.reg,
                             static_cast<unsigned long long>(entry.regValue));
            else if (entry.kind == GSDebugEventKind::Present)
                std::fprintf(out, "%spresent seq=%llu displayFbp=%03X sourceFbp=%03X %ux%u preferred=%d\n",
                             prefix, static_cast<unsigned long long>(entry.seq), entry.displayFbp, entry.sourceFbp,
                             entry.width, entry.height, entry.usedPreferred);
        }
    }

    void gsHistoryLoop(PS2Runtime *runtime, std::vector<int> seconds)
    {
        const auto start = std::chrono::steady_clock::now();
        for (const int at : seconds)
        {
            std::this_thread::sleep_until(start + std::chrono::seconds(at));
            if (runtime->isStopRequested())
                return;
            dumpGsHistory(runtime, at);
        }
    }

    std::vector<int> parseSeconds(const char *list)
    {
        std::vector<int> seconds;
        for (const char *p = list; p && *p;)
        {
            char *end = nullptr;
            const long value = std::strtol(p, &end, 10);
            if (end == p)
                break;
            seconds.push_back(static_cast<int>(value));
            p = (*end == ',') ? end + 1 : end;
        }
        return seconds;
    }

    // Opt-in in-game input script: SUIKODEN_INPUT_SCRIPT uses the probe step
    // syntax (wait:S, key:NAME[:MS], cap:NAME, quit) timed in emulated VBlanks
    // (60 per second), not wall-clock time, so a run behaves the same at any
    // SUIKODEN_SPEED and needs no window focus. Keys are ORed into the libpad2
    // report (suikoden5ScriptButtons); each press is followed by a two-frame
    // release. cap:NAME writes the displayed framebuffer to
    // SUIKODEN_VRAM_DUMP_DIR as NAME-fbpXXX.bmp.
    std::mutex g_frameCaptureMutex;
    std::vector<std::pair<uint64_t, std::string>> g_frameCaptures; // (frame, name)
    PS2Runtime *g_frameCaptureRuntime = nullptr;
    std::string g_frameCaptureDir;
    std::atomic<uint16_t> g_scriptButtons{0};
    // Pad reads by the game (pad2GetSide calls for port 0, runtime/suikoden5_overrides.cpp).
    // Presses and releases last until the game has read the pad at least twice: at
    // --speed 16 a heavy scene updates only every ~11+ VBlanks, so a 12-VBlank press or
    // a 2-VBlank release could fall between two reads and the route lost the story
    // (private/attempts/lordlake-speed16-451 was still at the palace at 1493 s).
    std::atomic<uint64_t> g_scriptPadReads{0};
    uint64_t g_suikodenFlipCountForLog();

    uint16_t scriptButtonMask(std::string name)
    {
        for (char &c : name)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        // Bits match the libpad2 report: byte 0 SELECT L3 R3 START UP RIGHT DOWN LEFT,
        // byte 1 L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE.
        static const std::unordered_map<std::string, uint16_t> keys{
            {"TAB", 0x0001u}, {"SELECT", 0x0001u}, {"ENTER", 0x0008u}, {"START", 0x0008u},
            {"UP", 0x0010u}, {"RIGHT", 0x0020u}, {"DOWN", 0x0040u}, {"LEFT", 0x0080u},
            {"L2", 0x0100u}, {"R2", 0x0200u}, {"L1", 0x0400u}, {"R1", 0x0800u},
            {"V", 0x1000u}, {"TRIANGLE", 0x1000u}, {"C", 0x2000u}, {"CIRCLE", 0x2000u},
            {"X", 0x4000u}, {"CROSS", 0x4000u}, {"Z", 0x8000u}, {"SQUARE", 0x8000u}};
        const auto it = keys.find(name);
        return it == keys.end() ? 0u : it->second;
    }

    void inputScriptLoop(PS2Runtime *runtime, std::string script, std::string dir)
    {
        auto tick = [runtime] { return runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed); };
        // Read clock (SUIKODEN_SCRIPT_READS_PER_SEC=R): waits and holds count game pad
        // reads (about one per game frame), R per scripted second, so a route sees the
        // same number of game frames at any --speed or host speed. A wait also ends
        // after 64x its time in VBlanks (8x was too short at --speed 16, where the harbour
        // runs below 7.5 game frames per emulated second), for stretches where the game does not read the
        // pad. waitr:N waits N pad reads in either mode.
        static const double readsPerSecond = [] {
            const char *v = suikodenSwitch(suikoden_switch::SCRIPT_READS_PER_SEC);
            return v ? std::strtod(v, nullptr) : 0.0;
        }();
        // SUIKODEN_SCRIPT_CLOCK=flips: the clock counts the game's displayed-frame flips
        // (DISPFB1 changes at VBlankStart, tools/cmake/runtime-integration.cmake): exactly one
        // per game frame. Deduplicated pad reads drifted by a step between identical runs
        // (private/attempts/det-dock-474 against det-town-472).
        static const bool flipClock = [] { const char *v = suikodenSwitch(suikoden_switch::SCRIPT_CLOCK); return v && std::strcmp(v, "flips") == 0; }();
        auto reads = [] { return flipClock ? g_suikodenFlipCount.load(std::memory_order_acquire) : g_scriptPadReads.load(std::memory_order_acquire); };
        auto clockNow = reads;
        auto waitPadReads = [&](uint64_t count, uint64_t capTicks) {
            const uint64_t target = reads() + count;
            const uint64_t cap = tick() + capTicks;
            while (reads() < target && tick() < cap)
            {
                if (runtime->isStopRequested())
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        };
        auto waitTicks = [&](uint64_t ticks) {
            if (readsPerSecond > 0.0)
                return waitPadReads(static_cast<uint64_t>(ticks * readsPerSecond / 60.0 + 0.5), std::max<uint64_t>(ticks * 64u, 3600u));
            const uint64_t target = tick() + ticks;
            while (tick() < target)
            {
                if (runtime->isStopRequested())
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        };
        std::stringstream steps(script);
        std::string step;
        while (std::getline(steps, step, ','))
        {
            std::vector<std::string> parts;
            std::stringstream fields(step);
            for (std::string field; std::getline(fields, field, ':');)
                parts.push_back(field);
            if (parts.empty())
                continue;
            const std::string &kind = parts[0];
            if (kind == "waitr" && parts.size() > 1)
            {
                const uint64_t count = std::strtoull(parts[1].c_str(), nullptr, 10);
                if (!waitPadReads(count, std::max<uint64_t>(count * 16u, 600u)))
                    return;
            }
            else if (kind == "savequick" || kind == "reload")
            {
                // The F5 / F9 hotkeys, for scripts (runtime/suikoden5_savestate.cpp).
                if (kind == "savequick")
                    suikoden5HotkeySaveState();
                else
                    suikoden5HotkeyLoadState();
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu %s\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()), kind.c_str());
            }
            else if (kind == "waitload")
            {
                // Until SUIKODEN_LOAD_STATE has been applied (runtime/suikoden5_savestate.cpp).
                while (!suikoden5StateLoadFinished())
                {
                    if (runtime->isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu waitload done\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()));
            }
            else if (kind == "untilf" && parts.size() > 1)
            {
                // Wait until the script clock reaches an absolute value (frames with
                // SUIKODEN_SCRIPT_CLOCK=flips): it survives a save-state load, which
                // moves the clock to the state's value.
                const uint64_t target = std::strtoull(parts[1].c_str(), nullptr, 10);
                while (reads() < target)
                {
                    if (runtime->isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            else if (kind == "wait" && parts.size() > 1)
            {
                if (!waitTicks(static_cast<uint64_t>(std::strtod(parts[1].c_str(), nullptr) * 60.0 + 0.5)))
                    return;
            }
            else if (kind == "key" && parts.size() > 1)
            {
                // NAME may combine buttons with '+', e.g. key:DOWN+RIGHT:3000 (diagonals).
                uint16_t mask = 0u;
                {
                    std::stringstream names(parts[1]);
                    for (std::string name; std::getline(names, name, '+');)
                    {
                        const uint16_t bit = scriptButtonMask(name);
                        if (bit == 0u)
                        {
                            mask = 0u;
                            break;
                        }
                        mask = static_cast<uint16_t>(mask | bit);
                    }
                }
                const double holdMs = parts.size() > 2 ? std::strtod(parts[2].c_str(), nullptr) : 150.0;
                if (mask == 0u)
                    std::fprintf(stderr, "[SCRIPT] unknown key '%s'\n", parts[1].c_str());
                // Hold for the requested time and until two more game pad reads; the
                // same for the release (at least 2 VBlanks). 600 VBlanks cap each wait.
                auto waitReads = [&](uint64_t minTicks) {
                    const uint64_t startReads = g_scriptPadReads.load(std::memory_order_acquire);
                    const uint64_t start = tick();
                    if (!waitTicks(minTicks))
                        return false;
                    while (g_scriptPadReads.load(std::memory_order_acquire) < startReads + 2u && tick() < start + 600u)
                    {
                        if (runtime->isStopRequested())
                            return false;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    return true;
                };
                g_scriptButtons.store(mask, std::memory_order_relaxed);
                // key:NAME:#N holds for N game pad reads (about N game frames), the same
                // distance at any --speed; plain MS holds for emulated time.
                bool held = true;
                if (parts.size() > 2 && !parts[2].empty() && parts[2][0] == '#')
                {
                    const uint64_t reads = std::strtoull(parts[2].c_str() + 1, nullptr, 10);
                    const uint64_t target = clockNow() + std::max<uint64_t>(1u, reads);
                    while (clockNow() < target)
                    {
                        if (runtime->isStopRequested())
                        {
                            held = false;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
                else
                    held = waitReads(std::max<uint64_t>(1u, static_cast<uint64_t>(holdMs * 0.06 + 0.5)));
                g_scriptButtons.store(0u, std::memory_order_relaxed);
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu key %s\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()), parts[1].c_str());
                if (!held || !waitReads(2u))
                    return;
            }
            else if (kind == "save" && parts.size() > 1)
            {
                // Save state at the next clean point (runtime/suikoden5_savestate.cpp).
                suikoden5RequestSaveState(dir + "/" + parts[1] + ".state");
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu save %s\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()), parts[1].c_str());
            }
            else if (kind == "capf" && parts.size() > 2 && !dir.empty())
            {
                // capf:N:NAME captures the frame flipped to the display when the frame
                // counter reaches N, on the EE thread at that VBlank: two runs (or a run
                // and a save-state load) can be compared pixel for pixel.
                const uint64_t frame = std::strtoull(parts[1].c_str(), nullptr, 10);
                {
                    std::lock_guard<std::mutex> lock(g_frameCaptureMutex);
                    g_frameCaptureRuntime = runtime;
                    g_frameCaptureDir = dir;
                    g_frameCaptures.emplace_back(frame, parts[2]);
                }
                while (true)
                {
                    {
                        std::lock_guard<std::mutex> lock(g_frameCaptureMutex);
                        if (std::none_of(g_frameCaptures.begin(), g_frameCaptures.end(),
                                         [&](const auto &c) { return c.second == parts[2]; }))
                            break;
                    }
                    if (runtime->isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            else if (kind == "cap" && parts.size() > 1)
            {
                if (!dir.empty())
                    dumpFramebuffer(runtime, dir, parts[1], runtime->memory().gs().dispfb1);
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu cap %s\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()), parts[1].c_str());
            }
            else if (kind == "dump" && parts.size() > 1 && !dir.empty())
            {
                // Raw memory images for offline analysis: VU1 micro/data memory,
                // VU1 registers, EE RAM and GS VRAM. Racy against the EE thread;
                // use where the scene is steady.
                auto write = [&](const std::string &suffix, const void *data, size_t size) {
                    std::ofstream out(dir + "/" + parts[1] + suffix, std::ios::binary);
                    out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
                };
                PS2Memory &memory = runtime->memory();
                write("-vu1code.bin", memory.getVU1Code(), PS2_VU1_CODE_SIZE);
                write("-vu1data.bin", memory.getVU1Data(), PS2_VU1_DATA_SIZE);
                write("-vu1state.bin", &runtime->vu1().state(), sizeof(runtime->vu1().state()));
                write("-ee-ram.bin", memory.getRDRAM(), PS2_RAM_SIZE);
                write("-gs-vram.bin", memory.getGSVRAM(), PS2_GS_VRAM_SIZE);
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu dump %s\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()), parts[1].c_str());
            }
            else if (kind == "toast")
            {
                // Shows an on-screen message (its look; SUIKODEN_TOAST_SHOT=1 saves the window).
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu toast\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()));
                suikodenShowToast(parts.size() > 1 ? parts[1] : std::string("Auto-saved"));
            }
            else if (kind == "dlog")
            {
                // Opens the dialogue log; it writes dialogue-log.png and closes itself (DEVLOG "Dialogue log").
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu dlog\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()));
                g_suikodenDialogueLogToggle.store(true, std::memory_order_release);
            }
            else if (kind == "closeask")
            {
                // One close request, like the window's X button: the quit dialog opens (DEVLOG "Quit dialog").
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu closeask\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()));
                g_suikodenCloseAsk.store(true, std::memory_order_release);
            }
            else if (kind == "close")
            {
                // Like closing the window: the quick-resume save runs first (DEVLOG "Quick resume").
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu close\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()));
                g_suikodenCloseRequested.store(true, std::memory_order_release);
                return;
            }
            else if (kind == "quit")
            {
                std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu quit\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()));
                runtime->requestStop();
                return;
            }
            else
            {
                std::fprintf(stderr, "[SCRIPT] unknown step '%s'\n", step.c_str());
            }
        }
        std::fprintf(stderr, "[SCRIPT] t=%.1f f=%llu r=%llu done\n", tick() / 60.0, static_cast<unsigned long long>(g_suikodenFlipCountForLog()), static_cast<unsigned long long>(g_scriptPadReads.load()));
    }

    void applyDiagnostics(PS2Runtime &runtime)
    {
        if (const char *mcLog = suikodenSwitch(suikoden_switch::MC_LOG); mcLog && mcLog[0] == '1')
            applyMcLog(runtime);
        if (const char *historyAt = suikodenSwitch(suikoden_switch::GS_HISTORY_AT); historyAt && historyAt[0])
        {
            runtime.gs().setDebugHistoryPaused(false); // recording is off unless the debug panel enables it
            std::thread(gsHistoryLoop, &runtime, parseSeconds(historyAt)).detach();
        }
        const char *dumpDir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        const char *dumpAt = suikodenSwitch(suikoden_switch::VRAM_DUMP_AT);
        if (dumpDir && dumpDir[0] && dumpAt && dumpAt[0])
        {
            std::vector<int> seconds;
            for (const char *p = dumpAt; *p;)
            {
                char *end = nullptr;
                const long value = std::strtol(p, &end, 10);
                if (end == p)
                    break;
                seconds.push_back(static_cast<int>(value));
                p = (*end == ',') ? end + 1 : end;
            }
            const char *rawVram = suikodenSwitch(suikoden_switch::RAW_GS_VRAM_DUMP);
            const bool dumpRaw = rawVram && rawVram[0] == '1';
            std::thread(vramDumpLoop, &runtime, std::string(dumpDir), seconds, dumpRaw).detach();
        }
        if (const char *trace = suikodenSwitch(suikoden_switch::GS_TRACE_AT); trace && trace[0] && dumpDir && dumpDir[0])
        {
            runtime.gs().setDebugHistoryPaused(false);
            char *end = nullptr;
            const double at = std::strtod(trace, &end);
            const double duration = (end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0;
            std::thread(gsTraceLoop, &runtime, at, duration, std::string(dumpDir)).detach();
        }
        // SUIKODEN_PRESENT_DUMP_AT="START,DURATION" (emulated seconds): poll the
        // frame latched for the window and append every new latch to
        // present-frames.bin as {u64 vsyncTick, u32 width, u32 height, RGBA}. This is
        // what the host window shows (before scaling), unlike the VRAM dumps,
        // which copy VRAM without the GS lock and can catch a draw mid-way.
        if (const char *pd = suikodenSwitch(suikoden_switch::PRESENT_DUMP_AT); pd && pd[0] && dumpDir && dumpDir[0])
        {
            char *end = nullptr;
            const double at = std::strtod(pd, &end);
            const double duration = (end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0;
            std::thread([&runtime, at, duration, dir = std::string(dumpDir)] {
                auto tick = [&runtime] { return runtime.memory().gs().vsyncTick.load(std::memory_order_acquire); };
                while (tick() / 60.0 < at)
                {
                    if (runtime.isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                FILE *out = std::fopen((dir + "/present-frames.bin").c_str(), "wb");
                if (!out)
                    return;
                std::vector<uint8_t> pixels, previous;
                uint64_t lastTick = ~0ull;
                size_t frames = 0, changes = 0;
                while (tick() / 60.0 < at + duration && !runtime.isStopRequested())
                {
                    const uint64_t now = tick();
                    uint32_t width = 0, height = 0;
                    if (now != lastTick && runtime.gs().copyLatchedHostPresentationFrame(pixels, width, height))
                    {
                        // The latch for tick N happens on the EE thread just before
                        // the tick advances, so the frame read after a change is final.
                        lastTick = now;
                        changes += (pixels != previous);
                        previous = pixels;
                        std::fwrite(&now, sizeof(now), 1, out);
                        std::fwrite(&width, sizeof(width), 1, out);
                        std::fwrite(&height, sizeof(height), 1, out);
                        std::fwrite(pixels.data(), 1, pixels.size(), out);
                        ++frames;
                        // Ask for a latch at every vsync while dumping.
                        g_suikodenPresentationRequested.store(true, std::memory_order_release);
                    }
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
                std::fclose(out);
                std::fprintf(stderr, "[PRESENTDUMP] %zu frames (%zu distinct from the previous)\n", frames, changes);
            }).detach();
        }
        g_suikodenWatchRdram = runtime.memory().getRDRAM();
        // SUIKODEN_EE_DUMP_AT=S1[,S2...]: write the 32 MiB EE RAM to ee-ram-<S>.bin at
        // each emulated second (read without stopping the EE, so a dump can mix
        // two frames' data). Used to find effect data by value.
        if (const char *eeDump = suikodenSwitch(suikoden_switch::EE_DUMP_AT); eeDump && eeDump[0] && dumpDir && dumpDir[0])
        {
            std::vector<double> times;
            for (const char *p = eeDump; *p;)
            {
                char *end = nullptr;
                const double t = std::strtod(p, &end);
                if (end == p)
                    break;
                times.push_back(t);
                p = (*end == ',') ? end + 1 : end;
            }
            std::thread([&runtime, times, dir = std::string(dumpDir)] {
                auto now = [&runtime] { return runtime.memory().gs().vsyncTick.load(std::memory_order_relaxed) / 60.0; };
                for (const double at : times)
                {
                    while (now() < at)
                    {
                        if (runtime.isStopRequested())
                            return;
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    char name[64];
                    std::snprintf(name, sizeof(name), "/ee-ram-%.1f.bin", at);
                    if (std::FILE *out = std::fopen((dir + name).c_str(), "wb"))
                    {
                        std::fwrite(runtime.memory().getRDRAM(), 1, 32u * 1024u * 1024u, out);
                        std::fclose(out);
                        std::fprintf(stderr, "[EEDUMP] wrote %s\n", name + 1);
                    }
                }
            }).detach();
        }
        // SUIKODEN_GS_RECORD_AT="START,DURATION": record raw GIF packets to gs-packets.bin.
        if (const char *rec = suikodenSwitch(suikoden_switch::GS_RECORD_AT); rec && rec[0] && dumpDir && dumpDir[0])
        {
            char *end = nullptr;
            const double at = std::strtod(rec, &end);
            const double duration = (end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0;
            std::thread([&runtime, at, duration, dir = std::string(dumpDir)] {
                auto now = [&runtime] { return runtime.memory().gs().vsyncTick.load(std::memory_order_relaxed) / 60.0; };
                while (now() < at)
                {
                    if (runtime.isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                {
                    std::lock_guard<std::mutex> lock(g_suikodenGsRecordMutex);
                    g_suikodenGsRecordFile = std::fopen((dir + "/gs-packets.bin").c_str(), "wb");
                    if (!g_suikodenGsRecordFile)
                        return;
                    std::fwrite("SKGSPKT1", 1, 8, g_suikodenGsRecordFile);
                }
                g_suikodenGsRecord.store(true);
                while (now() < at + duration && !runtime.isStopRequested())
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                g_suikodenGsRecord.store(false);
                std::lock_guard<std::mutex> lock(g_suikodenGsRecordMutex);
                std::fclose(g_suikodenGsRecordFile);
                g_suikodenGsRecordFile = nullptr;
                std::fprintf(stderr, "[GSRECORD] wrote gs-packets.bin\n");
            }).detach();
        }
        // SUIKODEN_EE_WRITE_WATCH_AT=SECONDS arms SUIKODEN_EE_WRITE_WATCH only from
        // that emulated time, so boot-time writes do not use up the hit budget.
        if (const char *armAt = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH_AT); armAt && armAt[0])
        {
            const char *spec = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH);
            if (spec && spec[0])
            {
                const double at = std::strtod(armAt, nullptr);
                char *end = nullptr;
                const unsigned long lo = std::strtoul(spec, &end, 0);
                const unsigned long size = (end && *end == ',') ? std::strtoul(end + 1, nullptr, 0) : 16ul;
                std::thread([&runtime, at, lo, size] {
                    while (runtime.memory().gs().vsyncTick.load(std::memory_order_relaxed) < static_cast<uint64_t>(at * 60.0))
                    {
                        if (runtime.isStopRequested())
                            return;
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    g_suikodenWatchLo = static_cast<uint32_t>(lo) & 0x1FFFFFFFu;
                    g_suikodenWatchEnd = g_suikodenWatchLo + static_cast<uint32_t>(size);
                    std::fprintf(stderr, "[EEWATCH] armed at t=%.1f\n", at);
                }).detach();
            }
        }
        // SUIKODEN_EE_READ_WATCH="ADDR,SIZE": arm the load watchpoint, from
        // SUIKODEN_EE_WRITE_WATCH_AT seconds if that is set, else immediately.
        if (const char *spec = suikodenSwitch(suikoden_switch::EE_READ_WATCH); spec && spec[0])
        {
            const char *armAt = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH_AT);
            const double at = (armAt && armAt[0]) ? std::strtod(armAt, nullptr) : 0.0;
            char *end = nullptr;
            const unsigned long lo = std::strtoul(spec, &end, 0);
            const unsigned long size = (end && *end == ',') ? std::strtoul(end + 1, nullptr, 0) : 16ul;
            std::thread([&runtime, at, lo, size] {
                while (runtime.memory().gs().vsyncTick.load(std::memory_order_relaxed) < static_cast<uint64_t>(at * 60.0))
                {
                    if (runtime.isStopRequested())
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                g_suikodenReadLo = static_cast<uint32_t>(lo) & 0x1FFFFFFFu;
                g_suikodenReadSize = static_cast<uint32_t>(size);
                std::fprintf(stderr, "[EEREAD] armed at t=%.1f\n", at);
            }).detach();
        }
        if (const char *script = suikodenSwitch(suikoden_switch::INPUT_SCRIPT); script && script[0])
            std::thread(inputScriptLoop, &runtime, std::string(script), std::string(dumpDir ? dumpDir : "")).detach();
        if (const char *trace = suikodenSwitch(suikoden_switch::TRACE_CALLS); trace && trace[0] != '\0')
            applyCallTrace(runtime, trace);
        const char *enabled = suikodenSwitch(suikoden_switch::EE_SAMPLE);
        if (!enabled || enabled[0] != '1')
            return;
        std::thread(sampleLoop, &runtime).detach();
    }
}

// Counts game frames that read the pad: the game reads it about three times per frame
// (~180 reads per emulated second at full speed, private/attempts/calib-reads-*), so
// only the first read in each VBlank counts. At full speed that is 60 per second; in a
// slow scene, one per game frame.
namespace
{
    uint64_t g_suikodenFlipCountForLog() { return g_suikodenFlipCount.load(std::memory_order_relaxed); }
}

void suikoden5NotePadRead(uint64_t vsyncTick)
{
    static uint64_t lastTick = ~0ull;
    if (vsyncTick == lastTick)
        return;
    lastTick = vsyncTick;
    g_scriptPadReads.fetch_add(1u, std::memory_order_release);
}

// Pad recording and playback, timed in displayed-frame flips (g_suikodenFlipCount,
// one per game frame), so a session played by hand at normal speed replays at any
// --speed. SUIKODEN_PAD_RECORD=FILE writes "FLIP MASK" lines (MASK: pressed buttons,
// scriptButtonMask bits, hex) each time the buttons the game sees change, keyboard
// and script presses combined. SUIKODEN_PAD_PLAY=FILE feeds such a file back: the
// game sees, at each pad read, the mask of the last line whose FLIP is not after the
// current flip, ORed with the keyboard and script. The lookup happens inside the pad
// read itself, so playback does not race the game the way script-thread presses can.
namespace
{
    struct PadPlayback
    {
        std::vector<std::pair<uint64_t, uint16_t>> events; // (raw pad read index, mask)
        std::vector<std::pair<uint64_t, uint64_t>> vsync;  // (raw pad read index, VBlank count at that read)
        std::vector<std::pair<uint64_t, uint32_t>> analog; // (raw pad read index, RX RY LX LY bytes)
        size_t anext = 0;
        uint32_t axes = 0x80808080u;
        size_t vnext = 0;
        uint64_t vlimit = 0;
        bool vdiverged = false;
        size_t next = 0;
        uint16_t mask = 0;
        bool ended = false;
    };

    PadPlayback *padPlayback()
    {
        static PadPlayback *playback = [] () -> PadPlayback * {
            const char *path = suikodenSwitch(suikoden_switch::PAD_PLAY);
            if (!path || !path[0])
                return nullptr;
            FILE *file = std::fopen(path, "r");
            if (!file)
            {
                std::fprintf(stderr, "[PADPLAY] cannot open %s\n", path);
                return nullptr;
            }
            auto *result = new PadPlayback();
            unsigned long long flip = 0, read = 0;
            unsigned mask = 0;
            char line[128];
            unsigned long long tick = 0;
            while (std::fgets(line, sizeof(line), file))
            {
                unsigned axes = 0;
                if (std::sscanf(line, "v %llu %llu", &read, &tick) == 2)
                    result->vsync.emplace_back(read, tick);
                else if (std::sscanf(line, "a %llu %x", &read, &axes) == 2)
                    result->analog.emplace_back(read, static_cast<uint32_t>(axes));
                else if (std::sscanf(line, "%llu %x %llu", &flip, &mask, &read) == 3)
                    result->events.emplace_back(read, static_cast<uint16_t>(mask));
            }
            std::fclose(file);
            std::fprintf(stderr, "[PADPLAY] %zu VBlank marks (lockstep only with SUIKODEN_PAD_LOCKSTEP=1)\n",
                         result->vsync.size());
            std::fprintf(stderr, "[PADPLAY] %zu events from %s, last at pad read %llu\n", result->events.size(), path,
                         result->events.empty() ? 0ull : static_cast<unsigned long long>(result->events.back().first));
            return result;
        }();
        return playback;
    }

    FILE *padRecordFile()
    {
        static FILE *file = [] () -> FILE * {
            const char *path = suikodenSwitch(suikoden_switch::PAD_RECORD);
            if (!path || !path[0])
                return nullptr;
            FILE *f = std::fopen(path, "w");
            std::fprintf(stderr, f ? "[PADREC] recording to %s\n" : "[PADREC] cannot open %s\n", path);
            return f;
        }();
        return file;
    }
}

// Raw count of the game's port-0 pad reads (every pad2GetSide call, EE thread only).
// Unlike the flip counter, it advances with the game's own code, not host-timed
// VBlanks: flip-keyed replays landed a frame off at the same --speed (rec-c-483).
static std::atomic<uint64_t> g_padReadIndex{0};
static uint64_t g_lockstepTickAtRead = 0; // VBlank count at the last pad read (lockstep replay)
static std::atomic<uint64_t> g_padReadHostMs{0};
static uint64_t g_padRecordLastTick = ~0ull;

static uint64_t hostMs()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

namespace ps2x::iop::detail
{
    extern const uint64_t *g_suikodenSpu2Cycle; // the IOP clock (runtime/suikoden5_spu2_glue.cpp)
}

// SUIKODEN_AUDIO_STATS=1 also prints "[CLOCK]" every 120 emulated VBlanks (game thread, at
// VBlankStart): EE and IOP cycles per VBlank and host ms per VBlank, to find where the sound's
// sample clock departs from the picture's (DEVLOG "Sound drift").
void suikodenClockCheck(uint64_t eeCycle)
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::AUDIO_STATS); return v && v[0] == '1'; }();
    if (!on)
        return;
    static uint64_t count = 0, lastEe = 0, lastIop = 0;
    static auto lastHost = std::chrono::steady_clock::now();
    const uint64_t iop = ps2x::iop::detail::g_suikodenSpu2Cycle ? *ps2x::iop::detail::g_suikodenSpu2Cycle : 0u;
    if (++count % 120u != 0u)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (lastEe != 0u)
    {
        const double ee = double(eeCycle - lastEe) / 120.0, io = double(iop - lastIop) / 120.0;
        const double hostMsPerVblank = std::chrono::duration<double, std::milli>(now - lastHost).count() / 120.0;
        std::fprintf(stderr, "[CLOCK] per VBlank: EE %.0f cycles, IOP %.0f cycles (x8 / EE %.4f), host %.3f ms, samples %.1f\n",
                     ee, io, ee > 0.0 ? io * 8.0 / ee : 0.0, hostMsPerVblank, io / 768.0);
    }
    lastEe = eeCycle;
    lastIop = iop;
    lastHost = now;
}

// SUIKODEN_LATENCY_LOG=1 (DEVLOG "Input delay measured"): "[LAT] KIND MS TICK" lines on the
// steady clock, keyed by VBlank tick: v every emulated VBlank (game thread), r every pad read
// (game thread), p a new game frame's first picture published by the GPU renderer, s the window's
// swap that first shows it (window thread). p and s are written once per tick.
// tools/analysis/input_latency.py reads them.
void suikodenLatencyNote(char kind, uint64_t tick)
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::LATENCY_LOG); return v && v[0] == '1'; }();
    if (!on)
        return;
    static std::atomic<uint64_t> lastP{~0ull}, lastS{~0ull};
    if ((kind == 'p' && lastP.exchange(tick, std::memory_order_relaxed) == tick) ||
        (kind == 's' && lastS.exchange(tick, std::memory_order_relaxed) == tick))
        return;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[LAT] %c %.3f %llu\n", kind, ms, static_cast<unsigned long long>(tick));
}

bool suikodenLatencyLogOn()
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::LATENCY_LOG); return v && v[0] == '1'; }();
    return on;
}

// Frame interpolation's part (DEVLOG "Interpolation delay"): "[LAT] KIND MS A B". P at a publish
// (A the VBlank tick, B the game frame number), m when the first in-between picture before frame A
// is submitted and M when the GPU has finished it (B unused).
void suikodenLatencyNote2(char kind, uint64_t a, uint64_t b)
{
    if (!suikodenLatencyLogOn())
        return;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[LAT] %c %.3f %llu %llu\n", kind, ms, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
}

// Called at every port-0 pad read with the current VBlank count. Recording writes
// "v READ TICK" whenever the count differs from the previous read's, so a replay
// can give the game exactly the same VBlanks between its reads.
void suikoden5CountPadRead(uint64_t vsyncTick)
{
    const uint64_t index = g_padReadIndex.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    g_padReadHostMs.store(hostMs(), std::memory_order_relaxed);
    g_lockstepTickAtRead = vsyncTick;
    if (vsyncTick != g_padRecordLastTick)
    {
        g_padRecordLastTick = vsyncTick;
        if (FILE *file = padRecordFile())
            std::fprintf(file, "v %llu %llu\n", static_cast<unsigned long long>(index),
                         static_cast<unsigned long long>(vsyncTick));
    }
}

// Lockstep replay (EE scheduler, tools/cmake/runtime-integration.cmake): the game moves
// by VBlanks elapsed per frame, so a replay at another --speed walked a different
// distance. While a recording with VBlank marks plays, after each pad read the game
// gets exactly as many VBlanks as the recording had before its next read: VBlankStart
// is held once that many have passed and fired at once while fewer have. Counts are
// relative to the last read: absolute ones held the boot before the first read, which
// needed more VBlanks than recorded (private/attempts/lockstep-490). Before the first
// read VBlanks run freely. If 8M EE cycles (about 1.6 frames of EE time) pass with a
// VBlank held and no pad read, one more VBlank is released: the game is waiting for it
// (a load that took longer than recorded). The fallback counts EE cycles, not host
// time, so it is itself deterministic; [PADPLAY] reports each release.
static uint64_t g_lockstepExtra = 0;
static uint64_t g_lockstepHoldCycle = 0;
static uint64_t g_lockstepHoldRead = 0;
static uint64_t g_lockstepReleases = 0;

bool suikoden5ReplayVsyncLimit(uint64_t vsyncTick, uint64_t eeCycle, uint64_t &limit)
{
    // Opt-in (SUIKODEN_PAD_LOCKSTEP=1): lockstep-491 diverged to a black screen and was
    // no faster than the speed-1 recording it replayed; plain playback is the default.
    static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::PAD_LOCKSTEP); return v && v[0] == '1'; }();
    PadPlayback *playback = padPlayback();
    if (!enabled || !playback || playback->vsync.empty())
        return false;
    const uint64_t reads = g_padReadIndex.load(std::memory_order_acquire);
    if (reads == 0u || reads + 1u > playback->vsync.back().first)
        return false;
    // Recorded VBlank count at read k: the last mark at or before k.
    auto recordedAt = [&](uint64_t k) {
        auto it = std::upper_bound(playback->vsync.begin(), playback->vsync.end(), k,
                                   [](uint64_t value, const std::pair<uint64_t, uint64_t> &e) { return value < e.first; });
        return it == playback->vsync.begin() ? 0ull : std::prev(it)->second;
    };
    if (g_lockstepHoldRead != reads)
    {
        g_lockstepHoldRead = reads;
        g_lockstepExtra = 0;
        g_lockstepHoldCycle = 0;
    }
    const uint64_t delta = recordedAt(reads + 1u) - recordedAt(reads);
    limit = g_lockstepTickAtRead + delta + g_lockstepExtra;
    if (vsyncTick >= limit)
    {
        if (g_lockstepHoldCycle == 0u)
            g_lockstepHoldCycle = eeCycle;
        else if (eeCycle - g_lockstepHoldCycle > 8000000u)
        {
            ++g_lockstepExtra;
            ++limit;
            g_lockstepHoldCycle = 0;
            if (++g_lockstepReleases <= 20u || (g_lockstepReleases % 100u) == 0u)
                std::fprintf(stderr, "[PADPLAY] lockstep released an extra VBlank before pad read %llu (%llu so far)\n",
                             static_cast<unsigned long long>(reads + 1u), static_cast<unsigned long long>(g_lockstepReleases));
        }
    }
    else
        g_lockstepHoldCycle = 0;
    return true;
}

uint16_t suikoden5ScriptButtons()
{
    uint16_t mask = g_scriptButtons.load(std::memory_order_relaxed);
    if (PadPlayback *playback = padPlayback())
    {
        const uint64_t flip = g_padReadIndex.load(std::memory_order_acquire);
        while (playback->next < playback->events.size() && playback->events[playback->next].first <= flip)
            playback->mask = playback->events[playback->next++].second;
        // Ends with the last recorded button change, stick change or VBlank mark.
        const uint64_t lastRead = std::max({playback->events.empty() ? 0ull : playback->events.back().first,
                                            playback->analog.empty() ? 0ull : playback->analog.back().first,
                                            playback->vsync.empty() ? 0ull : playback->vsync.back().first});
        if (!playback->ended && flip >= lastRead)
        {
            playback->ended = true;
            std::fprintf(stderr, "[PADPLAY] playback finished at pad read %llu; the keyboard has control\n",
                         static_cast<unsigned long long>(flip));
        }
        mask = static_cast<uint16_t>(mask | playback->mask);
    }
    return mask;
}

// Analog sticks (pad bytes 4..7: RX RY LX LY). Recording writes "a READ AXES" (hex,
// RX in the low byte) when they change; playback replaces the host's axes with the
// recorded ones until the recording ends. play-487 was walked with a stick and had
// no axes: its replays never left the Lordlake exit (battle-s1-489).
void suikoden5PadAxes(uint8_t *axes)
{
    if (PadPlayback *playback = padPlayback(); playback && !playback->ended)
    {
        const uint64_t index = g_padReadIndex.load(std::memory_order_acquire);
        while (playback->anext < playback->analog.size() && playback->analog[playback->anext].first <= index)
            playback->axes = playback->analog[playback->anext++].second;
        if (!playback->analog.empty())
            for (int i = 0; i < 4; ++i)
                axes[i] = static_cast<uint8_t>(playback->axes >> (8 * i));
    }
    static uint32_t last = 0xFFFFFFFFu;
    const uint32_t now = static_cast<uint32_t>(axes[0]) | (static_cast<uint32_t>(axes[1]) << 8) |
                         (static_cast<uint32_t>(axes[2]) << 16) | (static_cast<uint32_t>(axes[3]) << 24);
    if (now != last)
    {
        last = now;
        if (FILE *file = padRecordFile())
            std::fprintf(file, "a %llu %08x\n", static_cast<unsigned long long>(g_padReadIndex.load(std::memory_order_acquire)), now);
    }
}

// Called with the buttons the game is about to see (pressed bits set).
void suikoden5RecordPad(uint16_t pressed)
{
    static uint16_t last = 0;
    static bool first = true;
    FILE *file = padRecordFile();
    if (!file || (!first && pressed == last))
        return;
    first = false;
    last = pressed;
    std::fprintf(file, "%llu %04x %llu\n", static_cast<unsigned long long>(g_suikodenFlipCount.load(std::memory_order_acquire)),
                 pressed, static_cast<unsigned long long>(g_padReadIndex.load(std::memory_order_acquire)));
    std::fflush(file);
}

PS2_REGISTER_GAME_OVERRIDE("Suikoden V (SLUS-21291) opt-in EE sampler",
                           s5disc::kBootElf, s5disc::A(0x00100008u), 0u, &applyDiagnostics)

// Save states: the input counters the clocks of scripts and pad recordings run on,
// so a recording or route continues from a loaded state at the same pad read.
void suikoden5DiagnosticsSave(ps2x::StateWriter &out)
{
    out.u64(g_padReadIndex.load());
    out.u64(g_scriptPadReads.load());
    out.u64(g_suikodenFlipCount.load());
}

void suikoden5DiagnosticsLoad(ps2x::StateReader &in)
{
    g_padReadIndex.store(in.u64());
    g_scriptPadReads.store(in.u64());
    g_suikodenFlipCount.store(in.u64());
}

// Called on the EE thread at every displayed-frame flip (tools/cmake/runtime-integration.cmake).
void suikoden5FrameCapture(uint64_t frame, uint64_t dispfb1)
{
    std::lock_guard<std::mutex> lock(g_frameCaptureMutex);
    if (g_frameCaptures.empty())
        return;
    for (auto it = g_frameCaptures.begin(); it != g_frameCaptures.end();)
    {
        if (frame >= it->first)
        {
            dumpFramebuffer(g_frameCaptureRuntime, g_frameCaptureDir, it->second, dispfb1);
            std::fprintf(stderr, "[SCRIPT] f=%llu capf %s (asked for frame %llu)\n", static_cast<unsigned long long>(frame),
                         it->second.c_str(), static_cast<unsigned long long>(it->first));
            it = g_frameCaptures.erase(it);
        }
        else
            ++it;
    }
}
