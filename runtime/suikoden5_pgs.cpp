// paraLLEl-GS beside the CPU rasteriser (ROADMAP "GPU renderer plan", step C: shadow mode;
// README "GPU renderer: paraLLEl-GS").
//
// SUIKODEN_PGS=shadow feeds every GIF packet the GS front end processes
// (GS::processGIFPacket, tools/gs-packet-record.cmake) and, at every VBlank
// (VBlankStart on the EE thread, tools/runtime-integration.cmake), the privileged
// registers to a paraLLEl-GS instance on its own Vulkan device. The CPU rasteriser keeps
// drawing the picture the game sees and shows. While SUIKODEN_PRESENT_DUMP_AT is in its
// window, paraLLEl-GS's scanout of every VBlank is read back and written to <dump dir>/pgs-frames.bin in the --present-dump format
// ({u64 vsyncTick, u32 width, u32 height, RGBA}), so both can be compared frame by frame.
// SUIKODEN_PGS=present shows its picture in the window; SUIKODEN_PGS=gpu also stops the CPU
// rasteriser's drawing (README "GPU renderer: paraLLEl-GS", GPU-only mode).
// SUIKODEN_PGS_SS=1|2|4|8|16 sets its supersampling (4 and up scan out at twice the size).
#include "context.hpp"
#include "device.hpp"
#include "gs_interface.hpp"
#include "gs_dump_generator.hpp"
#include "gs_dump_parser.hpp"
#include "gs_renderer.hpp"
#include "thread_id.hpp"
#define XXH_INLINE_ALL
#include "xxhash.h" // external/xxhash (v0.8.2, BSD-2-Clause)

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <mutex>
#include <string>
#include <array>
#include <functional>
#include <vector>

extern std::atomic<uint64_t> g_suikodenFlipCount; // tools/runtime-integration.cmake

// Scanout scale of the high-resolution output, 2 or 4 (read by the gs_renderer.cpp build copy,
// tools/parallel-gs.cmake).
int g_suikodenPgsOutputScale = 2;

namespace
{
    struct Pgs
    {
        Vulkan::Context context;
        Vulkan::Device device;
        ParallelGS::GSInterface iface;
        bool highResolution = false;
        bool present = false;
        // SUIKODEN_PGS=present: the scanout goes to the window. Each VBlank copies it into one
        // of four host buffers; the copy made two VBlanks earlier (complete by then) becomes
        // the latest frame, which the window thread copies straight from the mapped buffer
        // (suikodenPgsTakeFrame). No copy on the game thread: at 4x a picture is 18 MB and the
        // two copies were ~13% of the game thread in 60 fps mode (fps60-prof4x-996).
        struct Readback
        {
            Vulkan::BufferHandle buffer;
            Vulkan::Fence fence;
            uint32_t width = 0, height = 0;
            uint64_t flip = 0; // game frame (g_suikodenFlipCount) at this VBlank
        };
        Readback ring[4];
        uint32_t ringIndex = 0;
        std::FILE *dump = nullptr;
        double dumpStart = 0.0, dumpEnd = 0.0;
        uint64_t frames = 0, written = 0, lastTick = 0;
        // SUIKODEN_PGS_DUMP_AT=S,D: everything sent to paraLLEl-GS from emulated second S for
        // D seconds, as a GS dump (<dump dir>/pgs-dump.gs) that tools/pgs/pgs_replay replays.
        std::FILE *rec = nullptr;
        double recStart = -1.0, recEnd = -1.0;
        bool recDone = false;
    };

    std::mutex g_pgsMutex;
    std::mutex g_frameMutex;
    const uint8_t *g_framePtr = nullptr; // mapped readback buffer of the latest picture
    uint32_t g_frameWidth = 0, g_frameHeight = 0;
    uint64_t g_frameSerial = 0;
    uint64_t g_frameFlip = 0;
    std::atomic<uint64_t> g_takenFlip{0};
    bool g_presenting = false;
    // SUIKODEN_PGS=gpu: paraLLEl-GS alone draws; the CPU rasteriser drops draws
    // (runtime/suikoden5_gs_async.cpp) and its VRAM is refreshed from paraLLEl-GS where
    // something reads it (suikodenPgsCopyVram: local-to-host transfers, save states, captures).
    std::atomic<bool> g_gpuOnly{false};
    std::unique_ptr<Pgs> g_pgs;
    bool g_pgsTried = false;

    Pgs *pgs()
    {
        // Granite keys its command pools by a per-thread index; our calls come from several
        // host threads but are serialised by g_pgsMutex, so all of them use index 0 (without
        // this Granite logs "Thread does not exist in thread manager" and falls back to 0).
        Util::register_thread_index(0);
        if (g_pgsTried)
            return g_pgs.get();
        g_pgsTried = true;
        // Default (SUIKODEN_PGS unset or empty): GPU only. SUIKODEN_PGS=cpu (or 0/off) keeps
        // the CPU rasteriser; any failure below also leaves it in charge.
        const char *mode = std::getenv("SUIKODEN_PGS");
        if (!mode || !mode[0])
            mode = "gpu";
        if (std::strcmp(mode, "shadow") != 0 && std::strcmp(mode, "present") != 0 && std::strcmp(mode, "gpu") != 0)
            return nullptr;
        auto state = std::make_unique<Pgs>();
        if (!Vulkan::Context::init_loader(nullptr))
        {
            std::fprintf(stderr, "[PGS] no Vulkan loader\n");
            return nullptr;
        }
        state->context.set_num_thread_indices(1);
        if (!state->context.init_instance_and_device(nullptr, 0, nullptr, 0,
                                                     Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT))
        {
            std::fprintf(stderr, "[PGS] Vulkan device creation failed\n");
            return nullptr;
        }
        state->device.set_context(state->context);
        // Frame contexts: each VBlank's scanout ends one (next_frame_context), and Granite waits
        // for the context it reuses. SUIKODEN_PGS_FRAME_CONTEXTS (default 8: 51.8 against 48.1
        // flips/s at 4 in 60 fps mode, fps60-ctx8-926 / -ctx4-925; max 8); the scanout
        // image ring in the gs_renderer.cpp build copy holds 10 per role, enough for 8.
        {
            const char *v = std::getenv("SUIKODEN_PGS_FRAME_CONTEXTS");
            const int n = v && v[0] ? std::atoi(v) : 8;
            state->device.init_frame_contexts(unsigned(std::max(2, std::min(8, n))));
        }
        ParallelGS::GSOptions options = {};
        // Supersampling: SUIKODEN_PGS_SS=1|2|4|8|16, default 16 when the GPU draws (free on an
        // RTX 5070 Ti at 30 fps, and the most even narrowed text in widescreen), 1 in shadow mode.
        const char *ss = std::getenv("SUIKODEN_PGS_SS");
        const int factor = ss && ss[0] ? std::atoi(ss) : (std::strcmp(mode, "shadow") == 0 ? 1 : 16);
        options.super_sampling = ParallelGS::SuperSampling(factor == 2 || factor == 4 || factor == 8 || factor == 16 ? factor : 1);
        // Textures sampled per sample, not once per pixel (SUIKODEN_PGS_SS_TEXTURES=0 turns it
        // off): narrowed 2D in widescreen keeps every texel column (12 texels on 9 pixels =
        // 36 samples at 16x, 3 per texel) instead of losing a column in four.
        {
            const char *sst = std::getenv("SUIKODEN_PGS_SS_TEXTURES");
            options.super_sampled_textures = !(sst && sst[0] == '0');
        }
        state->highResolution = static_cast<int>(options.super_sampling) >= 4;
        // 4x output (README "4x output"): the scanout keeps all 16 samples of the ordered x16 grid
        // (2560x1792) instead of averaging them 2x2. Default with x16; SUIKODEN_PGS_4X=0 for 2x.
        {
            const char *v = std::getenv("SUIKODEN_PGS_4X");
            const bool want = !(v && v[0] == '0');
            g_suikodenPgsOutputScale = want && factor == 16 ? 4 : 2;
            options.ordered_super_sampling = true;
            if (v && v[0] == '1' && factor != 16)
                std::fprintf(stderr, "[PGS] 4x output needs SUIKODEN_PGS_SS=16; staying at 2x\n");
        }
        state->present = std::strcmp(mode, "present") == 0 || std::strcmp(mode, "gpu") == 0;
        g_gpuOnly.store(std::strcmp(mode, "gpu") == 0, std::memory_order_release);
        if (!state->iface.init(&state->device, options))
        {
            std::fprintf(stderr, "[PGS] paraLLEl-GS init failed\n");
            return nullptr;
        }
        const char *window = std::getenv("SUIKODEN_PRESENT_DUMP_AT");
        const char *dir = std::getenv("SUIKODEN_VRAM_DUMP_DIR");
        if (window && window[0] && dir && dir[0])
        {
            char *end = nullptr;
            state->dumpStart = std::strtod(window, &end);
            state->dumpEnd = state->dumpStart + ((end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0);
            state->dump = std::fopen((std::string(dir) + "/pgs-frames.bin").c_str(), "wb");
        }
        if (const char *at = std::getenv("SUIKODEN_PGS_DUMP_AT"); at && at[0] && dir && dir[0])
        {
            char *end = nullptr;
            state->recStart = std::strtod(at, &end);
            state->recEnd = state->recStart + ((end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0);
        }
        std::fprintf(stderr, "[PGS] paraLLEl-GS (%s) on %s, supersampling x%d%s\n",
                     std::strcmp(mode, "gpu") == 0 ? "GPU only" : std::strcmp(mode, "present") == 0 ? "shown, CPU rasteriser also drawing" : "shadow",
                     state->device.get_gpu_properties().deviceName, static_cast<int>(options.super_sampling),
                     state->dump ? ", dumping frames" : "");
        g_presenting = state->present;
        g_pgs = std::move(state);
        return g_pgs.get();
    }

    void writeFrame(Pgs &p, const Vulkan::ImageHandle &image, uint64_t tick)
    {
        const uint32_t w = image->get_width(), h = image->get_height();
        Vulkan::BufferCreateInfo info = {};
        info.domain = Vulkan::BufferDomain::CachedHost;
        info.size = VkDeviceSize(w) * h * 4u;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        auto buffer = p.device.create_buffer(info);
        auto cmd = p.device.request_command_buffer();
        cmd->copy_image_to_buffer(*buffer, *image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                     VK_ACCESS_HOST_READ_BIT);
        Vulkan::Fence fence;
        p.device.submit(cmd, &fence);
        fence->wait();
        const void *rgba = p.device.map_host_buffer(*buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
        std::fwrite(&tick, 8, 1, p.dump);
        std::fwrite(&w, 4, 1, p.dump);
        std::fwrite(&h, 4, 1, p.dump);
        std::fwrite(rgba, 1, size_t(w) * h * 4u, p.dump);
        p.device.unmap_host_buffer(*buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
        ++p.written;
    }
}

namespace
{
    void send(Pgs &p, const void *data, size_t size)
    {
        if (p.rec)
        {
            const uint8_t head[2] = {uint8_t(ParallelGS::GSDumpPacketType::Transfer), 3};
            const uint32_t bytes = static_cast<uint32_t>(size);
            std::fwrite(head, 1, 2, p.rec);
            std::fwrite(&bytes, 4, 1, p.rec);
            std::fwrite(data, 1, size, p.rec);
        }
        p.iface.gif_transfer(3, data, size);
    }
}

bool suikodenGsEnqueueOrdered(std::function<void()> fn); // runtime/suikoden5_gs_async.cpp
void suikodenPgsFlushBatch();
void suikodenGsDrainOrdered();
bool suikodenGsOnWorker();

namespace
{
    // README "60 fps: paraLLEl-GS front end on the GS worker": in GPU-only mode the
    // paraLLEl-GS work (GIF parsing, vertex kicks, scanout) runs on the GS worker, in order
    // with the CPU backend's texture uploads, instead of on the EE thread.
    // SUIKODEN_PGS_ASYNC=0 runs it on the calling thread as before.
    bool pgsAsync()
    {
        static const bool allowed = [] { const char *v = std::getenv("SUIKODEN_PGS_ASYNC"); return !(v && v[0] == '0'); }();
        return allowed && g_gpuOnly.load(std::memory_order_acquire);
    }

    // The first call initialises synchronously (GPU-only mode is decided before any draw).
    bool pgsReady()
    {
        static std::atomic<bool> ready{false};
        if (ready.load(std::memory_order_acquire))
            return true;
        std::lock_guard<std::mutex> lock(g_pgsMutex);
        const bool ok = pgs() != nullptr;
        ready.store(true, std::memory_order_release);
        return ok;
    }

    // Batched GIF packets (suikodenPgsGif). SUIKODEN_PGS_BATCH=0 sends one job per packet.
    bool pgsBatchEnabled()
    {
        static const bool enabled = [] { const char *v = std::getenv("SUIKODEN_PGS_BATCH"); return !(v && v[0] == '0'); }();
        return enabled;
    }
    std::mutex g_batchMutex;
    std::vector<uint8_t> g_batch;
    std::vector<std::vector<uint8_t>> g_batchSpare;
    thread_local bool t_flushingBatch = false;

    // Runs fn with g_pgsMutex held: on the GS worker when possible, else here. Does not
    // flush the packet batch (suikodenPgsFlushBatch uses it).
    void pgsRunDirect(std::function<void(Pgs &)> fn)
    {
        if (!pgsReady() || !g_pgs)
            return;
        auto job = [fn = std::move(fn)] {
            std::lock_guard<std::mutex> lock(g_pgsMutex);
            if (Pgs *p = pgs())
                fn(*p);
        };
        if (pgsAsync() && !suikodenGsOnWorker() && suikodenGsEnqueueOrdered(job))
            return;
        job();
    }

    // Runs fn with g_pgsMutex held: on the GS worker when possible, else here.
    void pgsRun(std::function<void(Pgs &)> fn)
    {
        suikodenPgsFlushBatch();
        if (!pgsReady() || !g_pgs)
            return;
        auto job = [fn = std::move(fn)] {
            std::lock_guard<std::mutex> lock(g_pgsMutex);
            if (Pgs *p = pgs())
                fn(*p);
        };
        if (pgsAsync() && !suikodenGsOnWorker() && suikodenGsEnqueueOrdered(job))
            return;
        job();
    }
}

// Every GIF packet the GS front end processes (one GIF state, as the front end has).
void suikodenPgsGif(const uint8_t *data, uint32_t sizeBytes)
{
    if (!pgsReady() || !g_pgs)
        return;
    if (!pgsAsync())
    {
        std::lock_guard<std::mutex> lock(g_pgsMutex);
        if (Pgs *p = pgs())
            send(*p, data, sizeBytes);
        return;
    }
    // README "60 fps: batched paraLLEl-GS packets": packets are appended to one buffer and
    // handed to the GS worker as one job (flushed before any other queued GS work), instead
    // of a copy, two std::functions and a worker wake-up per packet.
    if (!pgsBatchEnabled())
    {
        std::vector<uint8_t> copy(data, data + sizeBytes);
        pgsRun([copy = std::move(copy)](Pgs &p) { send(p, copy.data(), copy.size()); });
        return;
    }
    bool full;
    {
        std::lock_guard<std::mutex> lock(g_batchMutex);
        const size_t at = g_batch.size();
        g_batch.resize(at + 4u + sizeBytes);
        std::memcpy(g_batch.data() + at, &sizeBytes, 4);
        std::memcpy(g_batch.data() + at + 4u, data, sizeBytes);
        full = g_batch.size() >= (256u << 10);
    }
    if (full)
        suikodenPgsFlushBatch();
}

void suikodenPgsFlushBatch()
{
    // Not from the GS worker: it would run the batch ahead of commands still queued.
    if (t_flushingBatch || suikodenGsOnWorker())
        return;
    std::vector<uint8_t> batch;
    {
        std::lock_guard<std::mutex> lock(g_batchMutex);
        if (g_batch.empty())
            return;
        batch.swap(g_batch);
        if (!g_batchSpare.empty())
        {
            g_batch.swap(g_batchSpare.back());
            g_batchSpare.pop_back();
        }
    }
    t_flushingBatch = true;
    auto shared = std::make_shared<std::vector<uint8_t>>(std::move(batch));
    pgsRunDirect([shared](Pgs &p) {
        const uint8_t *at = shared->data();
        const uint8_t *end = at + shared->size();
        while (at + 4u <= end)
        {
            uint32_t size;
            std::memcpy(&size, at, 4);
            send(p, at + 4u, size);
            at += 4u + size;
        }
        shared->clear();
        std::lock_guard<std::mutex> lock(g_batchMutex);
        if (g_batchSpare.size() < 4u)
            g_batchSpare.push_back(std::move(*shared));
    });
    t_flushingBatch = false;
}

namespace
{
    // A PACKED GIF tag with A+D registers (REGS = 0xE), NLOOP entries, EOP.
    void putAdTag(std::vector<uint64_t> &q, uint32_t nloop)
    {
        q.push_back(uint64_t(nloop) | (1ull << 15) | (1ull << 60));
        q.push_back(0xEull);
    }
}

// GS::writeRegister (the runtime's direct writes, e.g. the clear stubs), as an A+D packet.
void suikodenPgsRegister(uint8_t regAddr, uint64_t value)
{
    std::vector<uint64_t> q;
    putAdTag(q, 1);
    q.push_back(value);
    q.push_back(regAddr);
    pgsRun([q = std::move(q)](Pgs &p) { send(p, q.data(), q.size() * 8u); });
}

// GS::uploadImageNative (GIF DMA image chains taken by the runtime's fast path): the four
// transfer registers, then an IMAGE tag with the data, as the chain would have sent them.
void suikodenPgsImage(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir,
                      const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return;
    std::vector<uint64_t> q;
    putAdTag(q, 4);
    const uint64_t regs[4][2] = {{bitbltbuf, 0x50}, {trxpos, 0x51}, {trxreg, 0x52}, {trxdir, 0x53}};
    for (const auto &r : regs)
    {
        q.push_back(r[0]);
        q.push_back(r[1]);
    }
    const uint32_t qwords = sizeBytes / 16u;
    q.push_back(uint64_t(qwords) | (1ull << 15) | (2ull << 58)); // IMAGE, EOP
    q.push_back(0);
    const size_t head = q.size() * 8u;
    std::vector<uint8_t> packet(head + size_t(qwords) * 16u);
    std::memcpy(packet.data(), q.data(), head);
    std::memcpy(packet.data() + head, data, size_t(qwords) * 16u);
    pgsRun([packet = std::move(packet)](Pgs &p) { send(p, packet.data(), packet.size()); });
}

// Each VBlankStart: the privileged registers (PMODE ... BGCOLOR, in the same order as
// GSRegisters), then a scanout. presented: the window latched a frame on this VBlank.
void suikodenGsGlobalRegisters(void *gsPointer, uint64_t out[9]); // runtime/suikoden5_savestate.cpp

namespace { void *g_gsPointer = nullptr; } // for HD texture hashing (suikodenPgsReplacement)
const uint8_t *suikodenGsDrainedVram(void *gsPointer); // runtime/suikoden5_savestate.cpp

namespace
{
    void pgsVblank(Pgs *p, void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds,
                   bool presented, const uint64_t *globalRegs);
}

void suikodenPgsVblank(void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds, bool presented)
{
    g_gsPointer = gs;
    // Copied now: the registers keep changing while the work waits in the queue. The global
    // registers (read from the CPU front end) are only needed when the VRAM is copied over:
    // the first VBlank and after a state load (the VBlank counter jumps).
    static uint64_t lastQueuedTick = ~0ull;
    const bool resync = lastQueuedTick == ~0ull || tick != lastQueuedTick + 1u;
    lastQueuedTick = tick;
    std::array<uint64_t, 15> priv{};
    std::memcpy(priv.data(), privRegs, sizeof(priv));
    std::array<uint64_t, 9> global{};
    if (resync)
    {
        if (gs)
            suikodenGsGlobalRegisters(gs, global.data());
        else
            global[0] = 1u;
    }
    pgsRun([=](Pgs &p) { pgsVblank(&p, gs, priv.data(), vram, tick, seconds, presented, resync ? global.data() : nullptr); });
}

namespace
{
void pgsVblank(Pgs *p, void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds,
               bool presented, const uint64_t *globalRegs)
{
    // Start from the CPU rasteriser's VRAM (raw GS local memory, the same layout) when
    // shadowing starts and after a state load (the VBlank counter jumps), so textures
    // uploaded before that point exist on both sides.
    if (vram && (p->frames == 0 || tick != p->lastTick + 1u))
    {
        constexpr size_t kVram = 4u * 1024u * 1024u;
        std::memcpy(p->iface.map_vram_write(0, kVram), vram, kVram);
        p->iface.end_vram_write(0, kVram);
        p->iface.write_register(ParallelGS::RegisterAddr::TEXFLUSH, uint64_t(0));
        // The global registers the game wrote at boot, from the CPU front end. PRMODECONT
        // (reset value 1, never written by the game) at 0 left every primitive untextured
        // and flat; COLCLAMP at 0 made additive glows wrap round (pgs-shadow-783, -787).
        uint64_t regs[9] = {};
        if (globalRegs)
            std::memcpy(regs, globalRegs, sizeof(regs));
        else if (gs && !suikodenGsOnWorker()) // the worker must not take the GS state lock
            suikodenGsGlobalRegisters(gs, regs);
        else
            regs[0] = 1u;
        const ParallelGS::RegisterAddr addrs[9] = {
            ParallelGS::RegisterAddr::PRMODECONT, ParallelGS::RegisterAddr::COLCLAMP, ParallelGS::RegisterAddr::DIMX,
            ParallelGS::RegisterAddr::DTHE, ParallelGS::RegisterAddr::PABE, ParallelGS::RegisterAddr::SCANMSK,
            ParallelGS::RegisterAddr::TEXA, ParallelGS::RegisterAddr::TEXCLUT, ParallelGS::RegisterAddr::FOGCOL};
        for (int i = 0; i < 9; ++i)
            p->iface.write_register(addrs[i], regs[i]);
        std::fprintf(stderr, "[PGS] global registers: PRMODECONT %llx COLCLAMP %llx DIMX %llx DTHE %llx PABE %llx TEXA %llx\n",
                     (unsigned long long)regs[0], (unsigned long long)regs[1], (unsigned long long)regs[2],
                     (unsigned long long)regs[3], (unsigned long long)regs[4], (unsigned long long)regs[6]);
        std::fprintf(stderr, "[PGS] VRAM copied from the CPU rasteriser at VBlank %llu\n", static_cast<unsigned long long>(tick));
    }
    p->lastTick = tick;
    auto &priv = p->iface.get_priv_register_state();
    for (int i = 0; i < 15; ++i) // PMODE, SMODE1, SMODE2, SRFSH, SYNCH1, SYNCH2, SYNCV, DISPFB1, DISPLAY1,
        priv.qwords_lo[i * 2] = privRegs[i]; // DISPFB2, DISPLAY2, EXTBUF, EXTDATA, EXTWRITE, BGCOLOR
    // The runtime's SetGsCrt HLE writes SMODE2 only; the BIOS also sets SMODE1. Without it
    // paraLLEl-GS sees an unknown video mode and scans nothing out. 0x740814504 is NTSC,
    // analogue (CMOD 2, LC 32), the value in the PCSX2 harbour dump.
    if (privRegs[1] == 0u)
        priv.qwords_lo[2] = 0x740814504ull;
    // The runtime's libgraph stubs (sceGsSetDefDBuffDc, Kernel/Stubs/GS.cpp) also write
    // simplified display registers, which its CPU presenter expects: DISPLAY with MAGH 0 and
    // DW = width - 1, PMODE 0x8003, SMODE2 0. The hardware gets, in the same scene (PCSX2
    // harbour dump): MAGH 3 with DW = 4 x width - 1, PMODE 0x8067 (CRTMD 1, MMOD and AMOD
    // set), SMODE2 1 (interlaced, frame mode). Converted here for paraLLEl-GS only.
    for (int circuit = 0; circuit < 2; ++circuit)
    {
        uint64_t &display = priv.qwords_lo[(circuit == 0 ? 8 : 10) * 2];
        const uint64_t magh = (display >> 23) & 0xFu, dw = (display >> 32) & 0xFFFu;
        if (magh == 0u && dw + 1u <= 720u)
            display = (display & ~((0xFull << 23) | (0xFFFull << 32))) | (3ull << 23) | (((dw + 1u) * 4u - 1u) << 32);
    }
    if ((priv.qwords_lo[0] & 0x64u) == 0u)
        priv.qwords_lo[0] |= 0x64u;
    const uint64_t dh = (priv.qwords_lo[8 * 2] >> 44) & 0x7FFu;
    if (priv.qwords_lo[2 * 2] == 0u && dh + 1u >= 400u)
        priv.qwords_lo[2 * 2] = 1u;
    if (!p->rec && !p->recDone && p->recStart >= 0.0 && seconds >= p->recStart)
    {
        const std::string path = std::string(std::getenv("SUIKODEN_VRAM_DUMP_DIR")) + "/pgs-dump.gs";
        {
            ParallelGS::GSDumpGenerator generator; // header, register state, VRAM, priv registers
            generator.init(path.c_str(), 4u * 1024u * 1024u, p->iface);
        }
        p->rec = std::fopen(path.c_str(), "ab");
        std::fprintf(stderr, "[PGS] recording paraLLEl-GS input to %s\n", path.c_str());
    }
    if (p->rec)
    {
        const uint8_t type = uint8_t(ParallelGS::GSDumpPacketType::PrivRegisters);
        std::fwrite(&type, 1, 1, p->rec);
        std::fwrite(&priv, 1, sizeof(priv), p->rec);
        const uint8_t vsync[2] = {uint8_t(ParallelGS::GSDumpPacketType::Vsync), uint8_t(tick & 1u)};
        std::fwrite(vsync, 1, 2, p->rec);
        if (seconds >= p->recEnd)
        {
            std::fclose(p->rec);
            p->rec = nullptr;
            p->recDone = true;
            std::fprintf(stderr, "[PGS] recording closed\n");
        }
    }
    ParallelGS::VSyncInfo info = {};
    info.phase = static_cast<uint32_t>(tick & 1u);
    info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
    info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
    info.force_progressive = true;
    info.anti_blur = true;
    info.adapt_to_internal_horizontal_resolution = true;
    info.high_resolution_scanout = p->highResolution;
    // Draws are batched; without a flush the scanout misses everything still queued
    // (characters, trees, 2D and the haze were missing, pgs-shadow-786).
    p->iface.flush();
    ParallelGS::ScanoutResult result = p->iface.vsync(info);
    ++p->frames;
    (void)presented;
    if (result.image)
    {
        // Scanout changes (resolution or high-resolution state), e.g. a scene shown at 1x.
        static uint64_t lastKey = ~0ull;
        const uint64_t key = (uint64_t(result.image->get_width()) << 32) | (uint64_t(result.image->get_height()) << 1) |
                             uint64_t(result.high_resolution_scanout);
        if (key != lastKey)
        {
            lastKey = key;
            std::fprintf(stderr, "[PGS] scanout %ux%u internal %ux%u high-res %d interlaced %d at VBlank %llu\n",
                         result.image->get_width(), result.image->get_height(), result.internal_width,
                         result.internal_height, int(result.high_resolution_scanout), int(result.interlaced),
                         static_cast<unsigned long long>(tick));
        }
    }
    if (p->dump && result.image && seconds >= p->dumpStart && seconds < p->dumpEnd)
        writeFrame(*p, result.image, tick);
    if (p->present && result.image)
    {
        auto &slot = p->ring[p->ringIndex];
        const uint32_t w = result.image->get_width(), h = result.image->get_height();
        // This slot was published two VBlanks ago at the latest; a newer one has been published
        // since, and the lock waits for a window copy of it that might still be running.
        {
            std::lock_guard<std::mutex> frameLock(g_frameMutex);
            if (slot.buffer && g_framePtr == p->device.map_host_buffer(*slot.buffer, Vulkan::MEMORY_ACCESS_READ_BIT))
                g_framePtr = nullptr;
        }
        if (!slot.buffer || slot.width != w || slot.height != h)
        {
            Vulkan::BufferCreateInfo binfo = {};
            binfo.domain = Vulkan::BufferDomain::CachedHost;
            binfo.size = VkDeviceSize(w) * h * 4u;
            binfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            slot.buffer = p->device.create_buffer(binfo);
            slot.width = w;
            slot.height = h;
        }
        auto cmd = p->device.request_command_buffer();
        cmd->copy_image_to_buffer(*slot.buffer, *result.image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                     VK_ACCESS_HOST_READ_BIT);
        slot.fence.reset();
        slot.flip = g_suikodenFlipCount.load(std::memory_order_relaxed);
        p->device.submit(cmd, &slot.fence);
        auto &ready = p->ring[(p->ringIndex + 2u) % 4u]; // submitted two VBlanks ago
        if (ready.fence)
        {
            ready.fence->wait();
            const auto *rgba = static_cast<const uint8_t *>(p->device.map_host_buffer(*ready.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            {
                std::lock_guard<std::mutex> frameLock(g_frameMutex);
                g_framePtr = rgba;
                g_frameWidth = ready.width;
                g_frameHeight = ready.height;
                g_frameFlip = ready.flip;
                ++g_frameSerial;
                // SUIKODEN_TEXT_INK=1: bright pixels in the dialogue text area of each picture
                // (1280x896 output, widescreen box), to time new lines against the movie.
                static const bool ink = [] { const char *v = std::getenv("SUIKODEN_TEXT_INK"); return v && v[0] == '1'; }();
                if (ink && ready.width == 1280 && ready.height == 896)
                {
                    uint32_t count = 0;
                    for (uint32_t y = 700; y < 830; y += 2)
                        for (uint32_t x = 400; x < 1000; x += 2)
                        {
                            const uint8_t *px = g_framePtr + (size_t(y) * 1280u + x) * 4u;
                            count += px[0] > 200 && px[1] > 200 && px[2] > 200;
                        }
                    std::fprintf(stderr, "[INK] flip %llu ink %u\n", (unsigned long long)ready.flip, count);
                }
            }
            ready.fence.reset(); // stays mapped (host-cached memory) while it is the latest
        }
        p->ringIndex = (p->ringIndex + 1u) % 4u;
    }
    p->device.next_frame_context();
    if (p->dump && seconds >= p->dumpEnd)
    {
        std::fclose(p->dump);
        p->dump = nullptr;
        std::fprintf(stderr, "[PGS] %llu frames written to pgs-frames.bin\n", static_cast<unsigned long long>(p->written));
    }
}

} // namespace

// SUIKODEN_PGS=gpu (see g_gpuOnly). Decided at the first GS packet, before any draw.
bool suikodenPgsGpuOnly()
{
    return g_gpuOnly.load(std::memory_order_acquire);
}

// Copies paraLLEl-GS's VRAM over the CPU rasteriser's (same raw layout) in GPU-only mode.
void suikodenPgsCopyVram(uint8_t *dst, size_t size)
{
    if (!suikodenPgsGpuOnly() || !dst)
        return;
    if (pgsAsync() && !suikodenGsOnWorker())
        suikodenGsDrainOrdered(); // the queued GPU renderer work first
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = pgs();
    if (!p)
        return;
    constexpr size_t kVram = 4u * 1024u * 1024u;
    p->iface.flush();
    const void *vram = p->iface.map_vram_read(0, kVram);
    std::memcpy(dst, vram, std::min(size, kVram));
}

// The window thread (tools/runtime-integration.cmake): true while SUIKODEN_PGS=present runs;
// copies the latest paraLLEl-GS frame (RGBA) when it is newer than *serial.
bool suikodenPgsPresenting()
{
    return g_presenting;
}

bool suikodenPgsTakeFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t &serial)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    if (g_frameSerial == serial || !g_framePtr)
        return false;
    rgba.assign(g_framePtr, g_framePtr + size_t(g_frameWidth) * g_frameHeight * 4u);
    // SUIKODEN_AV_HOST_LOG=1: host time at which the window takes each picture, with the
    // game frame it shows (README "Movie sound behind the picture", host side).
    static const bool hostLog = [] { const char *v = std::getenv("SUIKODEN_AV_HOST_LOG"); return v && v[0] == '1'; }();
    if (hostLog)
        std::fprintf(stderr, "[AVHOST] video %.1f flip %llu\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                     (unsigned long long)g_frameFlip);
    width = g_frameWidth;
    height = g_frameHeight;
    serial = g_frameSerial;
    g_takenFlip.store(g_frameFlip, std::memory_order_relaxed);
    return true;
}

// Game frame (flip count) of the picture last returned by suikodenPgsTakeFrame (frame
// generation, runtime/suikoden5_framegen.cpp).
uint64_t suikodenPgsTakenFlip()
{
    return g_takenFlip.load(std::memory_order_relaxed);
}

// ---- HD texture replacement (README "HD textures") ----------------------------------------
//
// A PCSX2 replacement pack (default %LOCALAPPDATA%\Suikoden5-PC\textures\SLUS-21291\replacements,
// SUIKODEN_HD_TEXTURES=DIR elsewhere, =0 off) names each file after PCSX2's texture key:
// <TEX0Hash>[-<CLUTHash>]-<bits>.dds. paraLLEl-GS calls suikodenPgsReplacement() before it
// decodes a texture into its cache (build copy of gs_interface.cpp, tools/parallel-gs.cmake);
// the key is computed here as PCSX2 computes it (GSTextureCache::HashTexture,
// PaletteKeyHash): XXH3-64 of the texture's 256-byte GS blocks in row-major block order,
// XXH3-64 of its palette's entries in index order. The texels come from the front end's VRAM
// (the CPU backend still applies uploads in GPU-only mode). The file's level 0 (BC1/2/3/7)
// (or uncompressed 32-bit) becomes the texture as is; the shader samples it with the texture's logical size.
// Covered: PSMCT32, PSMT8 and PSMT4 textures at least one block in size, PSMCT32 palettes in
// CSM1 layout, no region clamp names (-r). SUIKODEN_HD_LOG=1 logs every replacement used.
namespace
{
    struct HdKey
    {
        uint64_t tex = 0, clut = 0;
        uint32_t bits = 0;
        bool operator==(const HdKey &o) const { return tex == o.tex && clut == o.clut && bits == o.bits; }
    };
    struct HdKeyHash
    {
        size_t operator()(const HdKey &k) const { return size_t(k.tex ^ (k.clut * 0x9E3779B97F4A7C15ull) ^ k.bits); }
    };
    struct HdPack
    {
        bool tried = false;
        bool log = false;
        std::unordered_map<HdKey, std::filesystem::path, HdKeyHash> files;
        std::unordered_set<uint32_t> bits; // PSM/TW/TH combinations present: most textures skip hashing
        std::unordered_map<HdKey, Vulkan::ImageHandle, HdKeyHash> images; // null: failed to load
        std::unordered_set<HdKey, HdKeyHash> missed; // SUIKODEN_HD_LOG: each missing key logged once
        uint64_t hashed = 0, used = 0, loaded = 0;
    };
    HdPack g_hd;

    constexpr uint32_t kPsmct32 = 0x00, kPsmt8 = 0x13, kPsmt4 = 0x14;
    constexpr uint32_t kHdBitsMask = 0x3FFFu; // PSM, TW, TH (bit 14 is a legacy field PCSX2 ignores)

    constexpr uint8_t kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
                                        {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
    constexpr uint8_t kBlock4[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
                                       {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
    constexpr uint8_t kColumn32[8][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15},
                                         {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
                                         {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47},
                                         {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
    constexpr uint32_t kVramMask = 4u * 1024u * 1024u - 1u;

    void hdIndex()
    {
        g_hd.tried = true;
        const char *log = std::getenv("SUIKODEN_HD_LOG");
        g_hd.log = log && log[0] == '1';
        std::filesystem::path dir;
        const char *env = std::getenv("SUIKODEN_HD_TEXTURES");
        if (env && env[0] == '0' && env[1] == 0)
            return;
        if (env && env[0])
            dir = env;
        else if (const char *local = std::getenv("LOCALAPPDATA"); local && local[0])
            dir = std::filesystem::path(local) / "Suikoden5-PC" / "textures" / "SLUS-21291" / "replacements";
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec))
            return;
        size_t skipped = 0, portraits = 0;
        // UI/Widescreen_portraits: portraits pre-squeezed for PCSX2's widescreen patch; our
        // widescreen HUD pass already narrows 2D to 4:3 (runtime/suikoden5_widescreen_hud.cpp),
        // so they would be squeezed twice. SUIKODEN_HD_WIDESCREEN_PORTRAITS=1 keeps them.
        const char *wsp = std::getenv("SUIKODEN_HD_WIDESCREEN_PORTRAITS");
        const bool keepPortraits = wsp && wsp[0] == '1';
        // The pack's font (TEX0 hashes below, every palette): 1-texel strokes at 4x come out
        // thinner and fainter than the game's own font at our 1280x896 output (README "HD
        // textures"), so the original font is kept. SUIKODEN_HD_FONT=1 uses the pack's.
        const char *font = std::getenv("SUIKODEN_HD_FONT");
        const bool keepFont = font && font[0] == '1';
        size_t fonts = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (!it->is_regular_file(ec))
                continue;
            const auto &path = it->path();
            if (!keepPortraits && path.string().find("Widescreen_portraits") != std::string::npos)
            {
                ++portraits;
                continue;
            }
            std::string ext = path.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            const std::string stem = path.stem().string();
            std::vector<std::string> parts;
            for (size_t start = 0;;)
            {
                const size_t dash = stem.find('-', start);
                parts.push_back(stem.substr(start, dash == std::string::npos ? std::string::npos : dash - start));
                if (dash == std::string::npos)
                    break;
                start = dash + 1;
            }
            const auto hex = [](const std::string &t, uint64_t &out) {
                if (t.empty() || t.size() > 16)
                    return false;
                char *end = nullptr;
                out = std::strtoull(t.c_str(), &end, 16);
                return end && *end == 0;
            };
            HdKey key;
            uint64_t bits = 0;
            bool ok = ext == ".dds" && (parts.size() == 2 || parts.size() == 3);
            ok = ok && hex(parts[0], key.tex) && hex(parts.back(), bits) && (parts.size() == 2 || hex(parts[1], key.clut));
            if (!ok)
            {
                ++skipped;
                continue;
            }
            key.bits = uint32_t(bits) & kHdBitsMask;
            if (!keepFont && (key.tex == 0xd2e41745c8547fa8ull || key.tex == 0xeee4ff343ceb3219ull))
            {
                ++fonts;
                continue;
            }
            g_hd.files.emplace(key, path);
            g_hd.bits.insert(key.bits);
        }
        std::fprintf(stderr, "[HD] %zu replacement textures in %s (%zu widescreen portraits, %zu font and %zu other files skipped)\n",
                     g_hd.files.size(), dir.string().c_str(), portraits, fonts, skipped);
    }

    // Raw-block hash of a PSMCT32/PSMT8/PSMT4 texture (HashTextureLevel). false: other format
    // or smaller than a block (PCSX2 then hashes expanded texels, not done here).
    bool hdTextureHash(const uint8_t *vram, uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th, uint64_t &out)
    {
        uint32_t pw, ph, bw, bh;
        if (psm == kPsmct32)
            pw = 64, ph = 32, bw = 8, bh = 8;
        else if (psm == kPsmt8)
            pw = 128, ph = 64, bw = 16, bh = 16;
        else if (psm == kPsmt4)
            pw = 128, ph = 128, bw = 32, bh = 16;
        else
            return false;
        if (tw < bw || th < bh)
            return false;
        const uint32_t pagesPerRow = std::max<uint32_t>(tbw * 64u / pw, 1u);
        XXH3_state_t state;
        XXH3_64bits_reset(&state);
        for (uint32_t y = 0; y < th; y += bh)
            for (uint32_t x = 0; x < tw; x += bw)
            {
                const uint32_t page = x / pw + (y / ph) * pagesPerRow;
                const uint32_t bx = (x % pw) / bw, by = (y % ph) / bh;
                const uint32_t inPage = psm == kPsmt4 ? kBlock4[by][bx] : kBlock32[by][bx];
                const uint32_t block = (tbp + page * 32u + inPage) & 0x3FFFu;
                XXH3_64bits_update(&state, vram + ((block * 256u) & kVramMask), 256);
            }
        out = XXH3_64bits_digest(&state);
        return true;
    }

    uint32_t hdReadCt32(const uint8_t *vram, uint32_t cbp, uint32_t x, uint32_t y)
    {
        const uint32_t block = (cbp + kBlock32[y >> 3][x >> 3]) & 0x3FFFu;
        uint32_t v;
        std::memcpy(&v, vram + ((block * 256u + kColumn32[y & 7][x & 7] * 4u) & kVramMask), 4);
        return v;
    }

    // PaletteKeyHash: the 256 (PSMT8) or 16 (PSMT4) PSMCT32 entries in index order, read from
    // CBP (CSM1: 8-bit palettes are stored 16x16 with entries 8-15 and 16-23 of each 32 swapped).
    bool hdClutHash(const uint8_t *vram, uint32_t cbp, uint32_t cpsm, uint32_t csm, uint32_t psm, uint64_t &out)
    {
        if (cpsm != kPsmct32 || csm != 0)
            return false;
        uint32_t entries[256];
        const uint32_t count = psm == kPsmt8 ? 256u : 16u;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t j = count == 256u ? ((i & 0xE7u) | ((i & 8u) << 1) | ((i & 16u) >> 1)) : i;
            entries[i] = count == 256u ? hdReadCt32(vram, cbp, j & 15u, j >> 4) : hdReadCt32(vram, cbp, j & 7u, j >> 3);
        }
        out = XXH3_64bits(entries, count * 4u);
        return true;
    }

    // Level 0 of a BC1/BC2/BC3/BC7 DDS file (legacy FourCC or DX10 header) or of an
    // uncompressed 32-bit one.
    Vulkan::ImageHandle hdLoadDds(Vulkan::Device &device, const std::filesystem::path &path)
    {
        std::ifstream file(path, std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (data.size() < 128 || std::memcmp(data.data(), "DDS ", 4) != 0)
            return {};
        const auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, data.data() + at, 4); return v; };
        const uint32_t height = u32(12), width = u32(16);
        size_t offset = 128;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t blockBytes = 16;
        if (std::memcmp(data.data() + 84, "DX10", 4) == 0)
        {
            if (data.size() < 148)
                return {};
            offset = 148;
            switch (u32(128))
            {
            case 71: case 72: format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; blockBytes = 8; break;
            case 74: case 75: format = VK_FORMAT_BC2_UNORM_BLOCK; break;
            case 77: case 78: format = VK_FORMAT_BC3_UNORM_BLOCK; break;
            case 98: case 99: format = VK_FORMAT_BC7_UNORM_BLOCK; break;
            default: break;
            }
        }
        else if (std::memcmp(data.data() + 84, "DXT1", 4) == 0)
            format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, blockBytes = 8;
        else if (std::memcmp(data.data() + 84, "DXT3", 4) == 0)
            format = VK_FORMAT_BC2_UNORM_BLOCK;
        else if (std::memcmp(data.data() + 84, "DXT5", 4) == 0)
            format = VK_FORMAT_BC3_UNORM_BLOCK;
        else if ((u32(80) & 0x40u) && u32(88) == 32u && u32(104) == 0xFF000000u)
        {
            // Uncompressed 32-bit: B8G8R8A8 as stored (R mask 0xFF0000), or R8G8B8A8 swapped to
            // it (an RGBA8 image would be taken for paraLLEl-GS's own decoded textures).
            format = VK_FORMAT_B8G8R8A8_UNORM;
            const size_t pixels = size_t(width) * height;
            if (data.size() < offset + pixels * 4u)
                return {};
            if (u32(92) == 0xFFu)
                for (size_t i = 0; i < pixels; ++i)
                    std::swap(data[offset + i * 4u], data[offset + i * 4u + 2u]);
            else if (u32(92) != 0xFF0000u)
                return {};
            Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(width, height, format);
            Vulkan::ImageInitialData initial = {data.data() + offset, 0, 0};
            return device.create_image(info, &initial);
        }
        const size_t bytes = size_t((width + 3u) / 4u) * ((height + 3u) / 4u) * blockBytes;
        if (format == VK_FORMAT_UNDEFINED || width == 0 || height == 0 || data.size() < offset + bytes)
            return {};
        Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(width, height, format);
        Vulkan::ImageInitialData initial = {data.data() + offset, 0, 0};
        return device.create_image(info, &initial);
    }
}

// CBP and CSM of the texture being set up (paraLLEl-GS clears them in its descriptor).
uint32_t g_suikodenPgsTexCbp = 0, g_suikodenPgsTexCsm = 0;

// paraLLEl-GS (gs_interface.cpp build copy) asks for a replacement before decoding a texture
// into its cache; called with g_pgsMutex held (from inside gif_transfer).
bool suikodenMovieHdActive();
bool suikodenMovieHdLookup(const std::function<uint32_t(int, int)> &pixel, std::shared_ptr<const std::vector<uint8_t>> &frame, int &w, int &h,
                           int &pictureW, int &pictureH);

namespace
{
    // HD movies (runtime/suikoden5_movie_hd.cpp): the movie picture's 1024x512 PSMCT32 texture
    // is replaced by the upscaled frame, placed at the same scale in an image N times the
    // texture's size (sampled in normalised coordinates like the HD texture pack).
    Vulkan::ImageHandle movieHdReplacement(const ParallelGS::TextureDescriptor &desc)
    {
        const auto &t = desc.tex0.desc;
        if (uint32_t(t.PSM) != kPsmct32 || uint32_t(t.TW) != 10u || uint32_t(t.TH) != 9u || !g_gsPointer ||
            !suikodenMovieHdActive())
            return {};
        const uint8_t *vram = suikodenGsDrainedVram(g_gsPointer);
        if (!vram)
            return {};
        const uint32_t tbp = uint32_t(t.TBP0), tbw = std::max<uint32_t>(1u, uint32_t(t.TBW));
        auto pixel = [&](int x, int y) -> uint32_t {
            const uint32_t page = uint32_t(y >> 5) * tbw + uint32_t(x >> 6);
            const uint32_t block = tbp + page * 32u + kBlock32[(y >> 3) & 3][(x >> 3) & 7];
            uint32_t v;
            std::memcpy(&v, vram + ((block * 256u + kColumn32[y & 7][x & 7] * 4u) & kVramMask), 4);
            return v;
        };
        static std::vector<uint8_t> image; // reused: only the picture rows are rewritten
        std::shared_ptr<const std::vector<uint8_t>> frame;
        int w = 0, h = 0, pw = 0, ph = 0;
        if (!suikodenMovieHdLookup(pixel, frame, w, h, pw, ph) || !frame || pw <= 0 || ph <= 0 || w % pw != 0 ||
            w / pw != h / ph)
            return {};
        const uint32_t scale = uint32_t(w / pw), iw = 1024u * scale, ih = 512u * scale;
        if (uint32_t(w) > iw || uint32_t(h) > ih)
            return {};
        if (image.size() != size_t(iw) * ih * 4u)
            image.assign(size_t(iw) * ih * 4u, 0);
        for (int y = 0; y < h; ++y) // alpha is already 0x80 (set by the decoder thread)
            std::memcpy(image.data() + size_t(y) * iw * 4u, frame->data() + size_t(y) * w * 4u, size_t(w) * 4u);
        Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(iw, ih, VK_FORMAT_B8G8R8A8_UNORM);
        Vulkan::ImageInitialData initial = {image.data(), 0, 0};
        return g_pgs->device.create_image(info, &initial);
    }
}

Vulkan::ImageHandle suikodenPgsReplacement(const ParallelGS::TextureDescriptor &desc)
{
    if (g_pgs)
        if (Vulkan::ImageHandle movie = movieHdReplacement(desc))
            return movie;
    if (!g_hd.tried)
        hdIndex();
    if (g_hd.files.empty() || !g_pgs || !g_gsPointer)
        return {};
    const auto &t = desc.tex0.desc;
    const uint32_t psm = uint32_t(t.PSM), tw = uint32_t(t.TW), th = uint32_t(t.TH);
    HdKey key;
    key.bits = (psm | (tw << 6) | (th << 10)) & kHdBitsMask;
    if (!g_hd.bits.count(key.bits) || tw > 10 || th > 10)
        return {};
    // Uploads reach the front end's VRAM through the asynchronous backend: wait for them.
    const uint8_t *vram = suikodenGsDrainedVram(g_gsPointer);
    if (!vram || !hdTextureHash(vram, uint32_t(t.TBP0), uint32_t(t.TBW), psm, 1u << tw, 1u << th, key.tex))
        return {};
    if ((psm == kPsmt8 || psm == kPsmt4) &&
        !hdClutHash(vram, g_suikodenPgsTexCbp, uint32_t(t.CPSM), g_suikodenPgsTexCsm, psm, key.clut))
        return {};
    ++g_hd.hashed;
    auto cached = g_hd.images.find(key);
    if (cached == g_hd.images.end())
    {
        const auto file = g_hd.files.find(key);
        if (file == g_hd.files.end())
        {
            if (g_hd.log && g_hd.missed.insert(key).second)
                std::fprintf(stderr, "[HD] miss %016llx-%016llx-%08x TBP %04x TBW %u CBP %04x CSA %u\n", (unsigned long long)key.tex,
                             (unsigned long long)key.clut, key.bits, uint32_t(t.TBP0), uint32_t(t.TBW), g_suikodenPgsTexCbp, uint32_t(t.CSA));
            return {};
        }
        Vulkan::ImageHandle image = hdLoadDds(g_pgs->device, file->second);
        ++g_hd.loaded;
        std::fprintf(stderr, "[HD] %s %s (%ux%u texture)\n", image ? "loaded" : "FAILED to load",
                     file->second.filename().string().c_str(), 1u << tw, 1u << th);
        cached = g_hd.images.emplace(key, image).first;
    }
    if (cached->second)
    {
        ++g_hd.used;
        if (g_hd.log)
            std::fprintf(stderr, "[HD] use %016llx-%016llx-%08x TBP %04x\n", (unsigned long long)key.tex,
                         (unsigned long long)key.clut, key.bits, uint32_t(t.TBP0));
    }
    return cached->second;
}
