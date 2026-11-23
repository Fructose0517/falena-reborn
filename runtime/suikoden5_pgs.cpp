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

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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
        // of three host buffers; the copy made two VBlanks earlier (complete by then) becomes
        // the latest frame, which the window thread takes (suikodenPgsTakeFrame).
        struct Readback
        {
            Vulkan::BufferHandle buffer;
            Vulkan::Fence fence;
            uint32_t width = 0, height = 0;
        };
        Readback ring[3];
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
    std::vector<uint8_t> g_frame;
    uint32_t g_frameWidth = 0, g_frameHeight = 0;
    uint64_t g_frameSerial = 0;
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
        state->device.init_frame_contexts(4);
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

// Every GIF packet the GS front end processes (one GIF state, as the front end has).
void suikodenPgsGif(const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = pgs();
    if (p)
        send(*p, data, sizeBytes);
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
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = pgs();
    if (!p)
        return;
    std::vector<uint64_t> q;
    putAdTag(q, 1);
    q.push_back(value);
    q.push_back(regAddr);
    send(*p, q.data(), q.size() * 8u);
}

// GS::uploadImageNative (GIF DMA image chains taken by the runtime's fast path): the four
// transfer registers, then an IMAGE tag with the data, as the chain would have sent them.
void suikodenPgsImage(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir,
                      const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = pgs();
    if (!p || !data || sizeBytes < 16u)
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
    send(*p, packet.data(), packet.size());
}

// Each VBlankStart: the privileged registers (PMODE ... BGCOLOR, in the same order as
// GSRegisters), then a scanout. presented: the window latched a frame on this VBlank.
void suikodenGsGlobalRegisters(void *gsPointer, uint64_t out[9]); // runtime/suikoden5_savestate.cpp

void suikodenPgsVblank(void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds, bool presented)
{
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = pgs();
    if (!p)
        return;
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
        if (gs)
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
    if (p->dump && result.image && seconds >= p->dumpStart && seconds < p->dumpEnd)
        writeFrame(*p, result.image, tick);
    if (p->present && result.image)
    {
        auto &slot = p->ring[p->ringIndex];
        const uint32_t w = result.image->get_width(), h = result.image->get_height();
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
        p->device.submit(cmd, &slot.fence);
        auto &ready = p->ring[(p->ringIndex + 1u) % 3u]; // submitted two VBlanks ago
        if (ready.fence)
        {
            ready.fence->wait();
            const void *rgba = p->device.map_host_buffer(*ready.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
            {
                std::lock_guard<std::mutex> frameLock(g_frameMutex);
                g_frame.resize(size_t(ready.width) * ready.height * 4u);
                std::memcpy(g_frame.data(), rgba, g_frame.size());
                g_frameWidth = ready.width;
                g_frameHeight = ready.height;
                ++g_frameSerial;
            }
            p->device.unmap_host_buffer(*ready.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
            ready.fence.reset();
        }
        p->ringIndex = (p->ringIndex + 1u) % 3u;
    }
    p->device.next_frame_context();
    if (p->dump && seconds >= p->dumpEnd)
    {
        std::fclose(p->dump);
        p->dump = nullptr;
        std::fprintf(stderr, "[PGS] %llu frames written to pgs-frames.bin\n", static_cast<unsigned long long>(p->written));
    }
}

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
    if (g_frameSerial == serial || g_frame.empty())
        return false;
    rgba = g_frame;
    width = g_frameWidth;
    height = g_frameHeight;
    serial = g_frameSerial;
    return true;
}
