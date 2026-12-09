// paraLLEl-GS beside the CPU rasteriser (ROADMAP "GPU renderer plan", step C: shadow mode;
// DEVLOG "GPU renderer: paraLLEl-GS").
//
// SUIKODEN_PGS=shadow feeds every GIF packet the GS front end processes
// (GS::processGIFPacket, tools/cmake/gs-packet-record.cmake) and, at every VBlank
// (VBlankStart on the EE thread, tools/cmake/runtime-integration.cmake), the privileged
// registers to a paraLLEl-GS instance on its own Vulkan device. The CPU rasteriser keeps
// drawing the picture the game sees and shows. While SUIKODEN_PRESENT_DUMP_AT is in its
// window, paraLLEl-GS's scanout of every VBlank is read back and written to <dump dir>/pgs-frames.bin in the --present-dump format
// ({u64 vsyncTick, u32 width, u32 height, RGBA}), so both can be compared frame by frame.
// SUIKODEN_PGS=present shows its picture in the window; SUIKODEN_PGS=gpu also stops the CPU
// rasteriser's drawing (DEVLOG "GPU renderer: paraLLEl-GS", GPU-only mode).
// SUIKODEN_PGS_SS=1|2|4|8|16 sets its supersampling (4 and up scan out at twice the size).
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include "suikoden5_disc.h" // s5disc::kUs (HD font aliases)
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
#include <cmath>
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
#include <thread>
#include <array>
#include <functional>
#include <vector>

extern std::atomic<uint64_t> g_suikodenFlipCount; // tools/cmake/runtime-integration.cmake
void suikodenLatencyNote(char kind, uint64_t tick);              // runtime/suikoden5_diagnostics.cpp
void suikodenLatencyNote2(char kind, uint64_t a, uint64_t b); // (the same)
bool suikodenLatencyLogOn();                                  // (the same)
extern uint8_t *g_suikodenWatchRdram; // EE RAM, set by runtime/suikoden5_diagnostics.cpp

#include "suikoden5_interp.h"
bool suikodenMovieHdActive(); // runtime/suikoden5_movie_hd.cpp
bool suikodenMpegPlaying();     // runtime/suikoden5_movie_hd.cpp
// Title subtitle rewrite (runtime/suikoden5_title_logo.cpp).
bool suikodenTitleLogoImage(const std::filesystem::path &path, std::vector<uint8_t> &bgra, uint32_t &width, uint32_t &height);
#include <condition_variable>
#include <deque>
#include <thread>

#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall CloseHandle(void *handle); // kernel32 (no windows.h here)
static void suikodenCloseHandle(void *handle) { CloseHandle(handle); }
#else
#include <unistd.h>
static void suikodenCloseHandle(void *handle) { close(static_cast<int>(reinterpret_cast<intptr_t>(handle))); }
#endif


// Scanout scale of the high-resolution output, 2 or 4 (read by the gs_renderer.cpp build copy,
// tools/cmake/parallel-gs.cmake).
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
            uint64_t frame = 0; // frame shown (frame interpolation's count of DISPFB1 writes)
            uint64_t tick = 0;  // VBlank of this readback
            // Shared with the window's OpenGL context (DEVLOG "Window thread: the picture in
            // shared GPU memory", runtime/suikoden5_pgs_share.cpp): a device-local buffer exported
            // as a Win32 handle instead of host memory; the window copies it into its texture on
            // the GPU. The slot's address identifies the picture where a mapped pointer would.
            bool shared = false;
            void *handle = nullptr;     // exported memory (closed when the buffer is replaced)
            uint64_t allocSize = 0;     // size of its dedicated allocation (the import size)
            uint32_t generation = 0;    // counts buffers made in this slot (the window re-imports)
        };
        Readback ring[4];
        uint32_t ringIndex = 0;
        // Frame interpolation (DEVLOG "Frame interpolation from GS packets"): this side
        // captures each frame's packets and hands the frame to the interpolation thread
        // (g_interp), which draws the in-between pictures with a second instance.
        ParallelGS::GSOptions options = {};
        bool interpCapturing = false;
        uint64_t frameId = 0;      // frames ended by the game's DISPFB1 writes
        uint64_t lastSwap = ~0ull; // DISPFB1 of the previous frame end
        int feedbackFrames = 0;    // > 0: frames read the previous picture (real frames redrawn)
        uint64_t statShown = 0;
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
    bool g_frameShared = false;          // g_framePtr is a shared slot (Pgs::Readback), not pixels
    std::atomic<bool> g_shareWanted{false}; // the window can import shared buffers (suikodenPgsShareRequest)
    uint32_t g_frameWidth = 0, g_frameHeight = 0;
    uint64_t g_frameSerial = 0;
    uint64_t g_frameFlip = 0;
    std::atomic<uint64_t> g_takenFlip{0};
    uint64_t g_takenSerial = ~0ull; // under g_frameMutex
    // suikodenPgsAcquireFrame: the window uploads straight from the mapped readback buffers. While
    // it does, the pictures it reads are pinned and the VBlank side waits before reusing their
    // slot (g_frameReleased). g_takenPtr is the picture taken last, while its slot is untouched
    // (the window's check for an unchanged repeat). All under g_frameMutex.
    const uint8_t *g_pinned[2] = {nullptr, nullptr};
    const uint8_t *g_takenPtr = nullptr;
    bool g_takenShared = false;
    uint64_t g_takenPtrFlip = ~0ull;
    std::condition_variable g_frameReleased;
    std::condition_variable g_framePublished; // a new picture for the window (variable refresh waits on it)
    // Interpolated picture shown before the latest one (g_framePtr), same mapping scheme.
    // Frame interpolation: the interpolation frame count of the latest published picture and of
    // the one the window took (the in-between picture after it is looked up by that count).
    uint64_t g_frameInterpFrame = 0, g_takenInterpFrame = 0;
    // VBlank at which the latest published game frame was first shown, and the one taken
    // (frame interpolation's pacing and SUIKODEN_SHOW_TIMES; under g_frameMutex).
    uint64_t g_frameFirstTick = 0, g_takenFirstTick = 0, g_frameFirstFlip = ~0ull;
    // VBlank of each frame end (the game's DISPFB1 write, in GS stream order) by interpolation frame
    // count: the game moves by elapsed VBlanks, so an in-between picture covers this many of them.
    constexpr size_t kFrameTicks = 64;
    std::atomic<uint64_t> g_frameEndId[kFrameTicks] = {}, g_frameEndTick[kFrameTicks] = {};
    // Frame interpolation wanted (window toggle) or forced by SUIKODEN_INTERP_TEST.
    std::atomic<bool> g_interpWanted{false};
    std::atomic<int> g_interpWantedMids{1}; // in-between pictures per frame the window can show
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
        const char *mode = suikodenSwitch(suikoden_switch::PGS);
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
            const char *v = suikodenSwitch(suikoden_switch::PGS_FRAME_CONTEXTS);
            const int n = v && v[0] ? std::atoi(v) : 8;
            state->device.init_frame_contexts(unsigned(std::max(2, std::min(8, n))));
        }
        ParallelGS::GSOptions options = {};
        // Supersampling: SUIKODEN_PGS_SS=1|2|4|8|16, default 16 when the GPU draws (free on an
        // RTX 5070 Ti at 30 fps, and the most even narrowed text in widescreen), 1 in shadow mode.
        const char *ss = suikodenSwitch(suikoden_switch::PGS_SS);
        const int factor = ss && ss[0] ? std::atoi(ss) : (std::strcmp(mode, "shadow") == 0 ? 1 : 16);
        options.super_sampling = ParallelGS::SuperSampling(factor == 2 || factor == 4 || factor == 8 || factor == 16 ? factor : 1);
        // Textures sampled per sample, not once per pixel (SUIKODEN_PGS_SS_TEXTURES=0 turns it
        // off): narrowed 2D in widescreen keeps every texel column (12 texels on 9 pixels =
        // 36 samples at 16x, 3 per texel) instead of losing a column in four.
        {
            const char *sst = suikodenSwitch(suikoden_switch::PGS_SS_TEXTURES);
            options.super_sampled_textures = !(sst && sst[0] == '0');
        }
        state->highResolution = static_cast<int>(options.super_sampling) >= 4;
        // 4x output (DEVLOG "4x output"): the scanout keeps all 16 samples of the ordered x16 grid
        // (2560x1792) instead of averaging them 2x2. Default with x16; SUIKODEN_PGS_4X=0 for 2x.
        {
            const char *v = suikodenSwitch(suikoden_switch::PGS_4X);
            const bool want = !(v && v[0] == '0');
            g_suikodenPgsOutputScale = want && factor == 16 ? 4 : 2;
            options.ordered_super_sampling = true;
            if (v && v[0] == '1' && factor != 16)
                std::fprintf(stderr, "[PGS] 4x output needs SUIKODEN_PGS_SS=16; staying at 2x\n");
        }
        state->options = options;
        state->present = std::strcmp(mode, "present") == 0 || std::strcmp(mode, "gpu") == 0;
        g_gpuOnly.store(std::strcmp(mode, "gpu") == 0, std::memory_order_release);
        if (!state->iface.init(&state->device, options))
        {
            std::fprintf(stderr, "[PGS] paraLLEl-GS init failed\n");
            return nullptr;
        }
        const char *window = suikodenSwitch(suikoden_switch::PRESENT_DUMP_AT);
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (window && window[0] && dir && dir[0])
        {
            char *end = nullptr;
            state->dumpStart = std::strtod(window, &end);
            state->dumpEnd = state->dumpStart + ((end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0);
            state->dump = std::fopen((std::string(dir) + "/pgs-frames.bin").c_str(), "wb");
        }
        if (const char *at = suikodenSwitch(suikoden_switch::PGS_DUMP_AT); at && at[0] && dir && dir[0])
        {
            char *end = nullptr;
            state->recStart = std::strtod(at, &end);
            state->recEnd = state->recStart + ((end && *end == ',') ? std::strtod(end + 1, nullptr) : 1.0);
        }
        // SUIKODEN_PGS_GPU_STATS=1 (debug): paraLLEl-GS's own GPU timestamps per stage, printed as
        // [PGSGPU] every 2 s (pgsGpuStats; DEVLOG "GPU renderer: time per stage").
        if (suikodenSwitchIs(suikoden_switch::PGS_GPU_STATS, "1"))
        {
            ParallelGS::DebugMode debug = {};
            debug.timestamps = true;
            state->iface.set_debug_mode(debug);
        }
        std::fprintf(stderr, "[PGS] paraLLEl-GS (%s) on %s, supersampling x%d%s\n",
                     std::strcmp(mode, "gpu") == 0 ? "GPU only" : std::strcmp(mode, "present") == 0 ? "shown, CPU rasteriser also drawing" : "shadow",
                     state->device.get_gpu_properties().deviceName, static_cast<int>(options.super_sampling),
                     state->dump ? ", dumping frames" : "");
        g_presenting = state->present;
        g_pgs = std::move(state);
        return g_pgs.get();
    }

    // SUIKODEN_LUMA_EEDUMP=1 (with SUIKODEN_LUMA_LOG=1): EE RAM snapshots along a fade-out, black,
    // second fade-out sequence (DEVLOG "Black flashes at scene changes"), written by a background
    // thread to <dump dir>/luma-<n>-<phase>.bin. The copy is taken one VBlank after the measured one.
    void lumaEeSnapshots(double mean, uint64_t tick)
    {
        static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::LUMA_EEDUMP); return v && v[0] == '1'; }();
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!on || !g_suikodenWatchRdram || !dir || !dir[0])
            return;
        static int phase = 0, count = 0, index = 0;
        const bool dark = mean < 3.0, bright = mean >= 120.0;
        auto snap = [&](const char *tag) {
            auto copy = std::make_shared<std::vector<uint8_t>>(g_suikodenWatchRdram, g_suikodenWatchRdram + 32u * 1024u * 1024u);
            const std::string path = std::string(dir) + "/luma-" + std::to_string(index++) + "-" + tag + ".bin";
            std::fprintf(stderr, "[LUMA] snapshot %s v=%llu m=%.1f\n", path.c_str(), static_cast<unsigned long long>(tick), mean);
            std::thread([copy, path] {
                if (FILE *f = std::fopen(path.c_str(), "wb"))
                {
                    std::fwrite(copy->data(), 1, copy->size(), f);
                    std::fclose(f);
                }
            }).detach();
        };
        ++count;
        switch (phase)
        {
        case 0: if (!bright && !dark) { snap("fade1-start"); phase = 1; count = 0; } break;
        case 1: if (count == 6) snap("fade1-mid"); if (dark) { snap("black-start"); phase = 2; count = 0; } break;
        case 2: if (count == 10) snap("black-mid"); if (!dark) { snap("fade2-start"); phase = 3; count = 0; } break;
        case 3: if (count == 6) snap("fade2-mid"); if (dark) { snap("black2-start"); phase = 4; } break;
        default: break;
        }
    }

    // SUIKODEN_LUMA_LOG=1 (diagnosis of black flashes, DEVLOG "Black flashes at scene changes"):
    // the mean brightness of every scanout, from 16 rows copied to the host and read one VBlank
    // later (no GPU wait, unlike --present-dump, which slowed transitions enough to change them).
    // Prints "[LUMA] v=VBLANK f=FLIP m=MEAN d=DARK%".
    void lumaLog(Pgs &p, const Vulkan::ImageHandle &image, uint64_t tick, const uint64_t *privRegs)
    {
        struct Slot
        {
            Vulkan::BufferHandle buffer;
            Vulkan::Fence fence;
            uint64_t tick = 0, flip = 0, pmode = 0, dispfb1 = 0, dispfb2 = 0, bg = 0;
            uint32_t w = 0;
        };
        static Slot slots[2];
        static unsigned next = 0;
        constexpr uint32_t kRows = 16;
        Slot &prev = slots[(next + 1) & 1];
        if (prev.fence)
        {
            prev.fence->wait();
            const auto *px = static_cast<const uint8_t *>(p.device.map_host_buffer(*prev.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            uint64_t sum = 0, dark = 0, n = 0;
            for (uint32_t i = 0; i < kRows * prev.w; ++i, ++n)
            {
                const uint32_t l = (px[i * 4] * 54u + px[i * 4 + 1] * 183u + px[i * 4 + 2] * 19u) >> 8;
                sum += l;
                dark += l < 12u;
            }
            p.device.unmap_host_buffer(*prev.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
            lumaEeSnapshots(n ? double(sum) / n : 0.0, prev.tick);
            std::fprintf(stderr, "[LUMA] v=%llu f=%llu m=%.1f d=%.0f pmode=%llx fb1=%llx fb2=%llx bg=%llx\n", static_cast<unsigned long long>(prev.tick),
                         static_cast<unsigned long long>(prev.flip), n ? double(sum) / n : 0.0, n ? 100.0 * dark / n : 0.0,
                         (unsigned long long)prev.pmode, (unsigned long long)prev.dispfb1, (unsigned long long)prev.dispfb2,
                         (unsigned long long)prev.bg);
            prev.fence.reset();
        }
        Slot &slot = slots[next & 1];
        const uint32_t w = image->get_width(), h = image->get_height();
        if (!slot.buffer || slot.w != w)
        {
            Vulkan::BufferCreateInfo info = {};
            info.domain = Vulkan::BufferDomain::CachedHost;
            info.size = VkDeviceSize(w) * kRows * 4u;
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            slot.buffer = p.device.create_buffer(info);
            slot.w = w;
        }
        auto cmd = p.device.request_command_buffer();
        for (uint32_t r = 0; r < kRows; ++r)
        {
            const int32_t y = int32_t((h * (2u * r + 1u)) / (2u * kRows));
            cmd->copy_image_to_buffer(*slot.buffer, *image, VkDeviceSize(r) * w * 4u, {0, y, 0}, {w, 1, 1}, 0, 0,
                                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        }
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                     VK_ACCESS_HOST_READ_BIT);
        p.device.submit(cmd, &slot.fence);
        slot.tick = tick;
        slot.flip = g_suikodenFlipCount.load(std::memory_order_relaxed);
        slot.pmode = privRegs[0];
        slot.dispfb1 = privRegs[7];
        slot.dispfb2 = privRegs[9];
        slot.bg = privRegs[14];
        ++next;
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
    std::atomic<uint64_t> g_pgsGifNs{0}; // host time inside gif_transfer, for [PGSGPU]
    // SUIKODEN_PGS_GPU_STATS=1: the host timers below run only then.
    bool pgsGpuStatsOn()
    {
        static const bool on = suikodenSwitchIs(suikoden_switch::PGS_GPU_STATS, "1");
        return on;
    }

    // Screen shading (SUIKODEN_SCREEN_SHADING, user request 2026-12-08; DEVLOG "Screen shading"):
    // the capital's maps (the palace inside and out, Sol-Falena) draw two camera-wide layers over
    // the scene, a light from the top drawn additively (ALPHA 0x48: Cs*As + Cd) and a shade from the
    // bottom drawn subtractively (ALPHA 0x42: Cd - Cs*As), both textured gradients (the palace hall:
    // textures 0x2FC0 and 0x2FE0, alpha 0x40, drop-2FE0-*). Not in Lordlake, on the world map or in
    // battle (survey-*). The HD pack redraws both gradients (kHdShadingFiles), with a hard edge in
    // the light's alpha: the arc the user saw. Modes: 0 as drawn (the pack's gradients with HD
    // textures on), 1 "original" (the game's own gradients, see suikodenPgsReplacement), 2 "0" (no
    // shade: a textured draw that covers the screen, 600 x 400 pixels or more, with the subtractive
    // blend gets alpha 0, Cd - Cs*0 leaving the picture as it is; fades are untextured and stay).
    std::atomic<int> g_screenShading{[] {
        const char *v = suikodenSwitch(suikoden_switch::SCREEN_SHADING);
        return v && std::strcmp(v, "original") == 0 ? 1 : v && v[0] == '0' ? 2 : 0;
    }()};
    void bottomShade(const void *&data, size_t size)
    {
        if (g_screenShading.load(std::memory_order_relaxed) != 2)
            return;
        // GS state across transfers (one GS worker thread sends them in order).
        static uint64_t alpha[2] = {0, 0}, prim = 0;
        static thread_local std::vector<uint8_t> copy;
        const uint8_t *in = static_cast<const uint8_t *>(data);
        bool copied = false;
        size_t off = 0;
        while (off + 16 <= size)
        {
            uint64_t lo, hi;
            std::memcpy(&lo, in + off, 8);
            std::memcpy(&hi, in + off + 8, 8);
            off += 16;
            const uint32_t nloop = uint32_t(lo & 0x7FFFu), flg = uint32_t((lo >> 58) & 3u);
            uint32_t nreg = uint32_t((lo >> 60) & 0xFu);
            if (nreg == 0)
                nreg = 16;
            const size_t bytes = flg == 0 ? size_t(nloop) * nreg * 16 : flg == 1 ? ((size_t(nloop) * nreg + 1) / 2) * 16 : size_t(nloop) * 16;
            if (off + bytes > size)
                break;
            if (flg == 0)
            {
                if ((lo >> 46) & 1u)
                    prim = (lo >> 47) & 0x7FFu;
                int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
                bool colours = false;
                for (uint32_t i = 0; i < nloop * nreg; ++i)
                {
                    const uint32_t reg = uint32_t((hi >> (4u * (i % nreg))) & 0xFu);
                    const uint8_t *q = in + off + i * 16u;
                    uint64_t v;
                    std::memcpy(&v, q, 8);
                    if (reg == 0xEu)
                    {
                        if (q[8] == 0x00u)
                            prim = v & 0x7FFu;
                        else if (q[8] == 0x42u || q[8] == 0x43u)
                            alpha[q[8] - 0x42u] = v;
                    }
                    else if (reg == 0x1u)
                        colours = true;
                    else if (reg == 0x4u || reg == 0x5u)
                    {
                        const int32_t x = int32_t(v & 0xFFFFu), y = int32_t((v >> 32) & 0xFFFFu);
                        x0 = std::min(x0, x);
                        y0 = std::min(y0, y);
                        x1 = std::max(x1, x);
                        y1 = std::max(y1, y);
                    }
                }
                const uint32_t type = uint32_t(prim & 7u);
                const bool textured = (prim >> 4) & 1u, blended = (prim >> 6) & 1u;
                const uint64_t a = alpha[(prim >> 9) & 1u] & 0xFFu;
                if (colours && textured && blended && type >= 3u && type <= 6u && a == 0x42u && x1 - x0 >= 600 * 16 && y1 - y0 >= 400 * 16)
                {
                    if (!copied)
                    {
                        copy.assign(in, in + size);
                        copied = true;
                    }
                    for (uint32_t i = 0; i < nloop * nreg; ++i)
                        if (((hi >> (4u * (i % nreg))) & 0xFu) == 0x1u)
                            copy[off + i * 16u + 12u] = 0;
                }
            }
            off += bytes;
        }
        if (copied)
            data = copy.data();
    }
}

int suikodenScreenShading() { return g_screenShading.load(std::memory_order_relaxed); }
void suikodenScreenShadingSet(int mode) { g_screenShading.store(mode >= 0 && mode <= 2 ? mode : 0, std::memory_order_relaxed); }

namespace
{
    void send(Pgs &p, const void *data, size_t size)
    {
        bottomShade(data, size);
        if (p.rec)
        {
            const uint8_t head[2] = {uint8_t(ParallelGS::GSDumpPacketType::Transfer), 3};
            const uint32_t bytes = static_cast<uint32_t>(size);
            std::fwrite(head, 1, 2, p.rec);
            std::fwrite(&bytes, 4, 1, p.rec);
            std::fwrite(data, 1, size, p.rec);
        }
        if (pgsGpuStatsOn())
        {
            const auto gifStart = std::chrono::steady_clock::now();
            p.iface.gif_transfer(3, data, size);
            g_pgsGifNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - gifStart).count()),
                                 std::memory_order_relaxed);
        }
        else
            p.iface.gif_transfer(3, data, size);
        if (p.interpCapturing)
            suikodenInterpCapture(data, size);
    }
}

bool suikodenGsEnqueueOrdered(std::function<void()> fn); // runtime/suikoden5_gs_async.cpp
void suikodenPgsFlushBatch();
void suikodenGsDrainOrdered();
bool suikodenGsOnWorker();

namespace
{
    // DEVLOG "60 fps: paraLLEl-GS front end on the GS worker": in GPU-only mode the
    // paraLLEl-GS work (GIF parsing, vertex kicks, scanout) runs on the GS worker, in order
    // with the CPU backend's texture uploads, instead of on the EE thread.
    // SUIKODEN_PGS_ASYNC=0 runs it on the calling thread as before.
    bool pgsAsync()
    {
        static const bool allowed = [] { const char *v = suikodenSwitch(suikoden_switch::PGS_ASYNC); return !(v && v[0] == '0'); }();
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
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::PGS_BATCH); return !(v && v[0] == '0'); }();
        return enabled;
    }
    std::mutex g_batchMutex;
    constexpr uint32_t kInterpMarker = 0x80000000u; // batch record: frame interpolation marker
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

    std::atomic<uint64_t> g_pgsJobLockNs{0}, g_pgsJobNs{0}; // for [PGSGPU]

    // Runs fn with g_pgsMutex held: on the GS worker when possible, else here.
    void pgsRun(std::function<void(Pgs &)> fn)
    {
        suikodenPgsFlushBatch();
        if (!pgsReady() || !g_pgs)
            return;
        auto job = [fn = std::move(fn)] {
            if (!pgsGpuStatsOn())
            {
                std::lock_guard<std::mutex> lock(g_pgsMutex);
                if (Pgs *p = pgs())
                    fn(*p);
                return;
            }
            const auto t0 = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(g_pgsMutex);
            const auto t1 = std::chrono::steady_clock::now();
            if (Pgs *p = pgs())
                fn(*p);
            const auto t2 = std::chrono::steady_clock::now();
            g_pgsJobLockNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()), std::memory_order_relaxed);
            g_pgsJobNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count()), std::memory_order_relaxed);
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
    // DEVLOG "60 fps: batched paraLLEl-GS packets": packets are appended to one buffer and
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

namespace
{
    void interpFrameEnd(Pgs &p, uint64_t dispfb);
    void interpStop(Pgs &p);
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
            if (size & kInterpMarker)
            {
                uint64_t value;
                std::memcpy(&value, at + 4u, 8);
                interpFrameEnd(p, value); // the game's DISPFB1 write (suikodenGsDispfbWrite)
                at += 12u;
                continue;
            }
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

    // ---- frame interpolation ---------------------------------------------------------------

    std::vector<uint8_t> readImage(Vulkan::Device &device, const Vulkan::ImageHandle &image)
    {
        const uint32_t w = image->get_width(), h = image->get_height();
        Vulkan::BufferCreateInfo info = {};
        info.domain = Vulkan::BufferDomain::CachedHost;
        info.size = VkDeviceSize(w) * h * 4u;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        auto buffer = device.create_buffer(info);
        auto cmd = device.request_command_buffer();
        cmd->copy_image_to_buffer(*buffer, *image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                     VK_ACCESS_HOST_READ_BIT);
        Vulkan::Fence fence;
        device.submit(cmd, &fence);
        fence->wait();
        const auto *rgba = static_cast<const uint8_t *>(device.map_host_buffer(*buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
        std::vector<uint8_t> out(rgba, rgba + size_t(w) * h * 4u);
        device.unmap_host_buffer(*buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
        out.push_back(uint8_t(w & 0xFF)); // trailing size, for the test's PPM files
        out.push_back(uint8_t(w >> 8));
        out.push_back(uint8_t(h & 0xFF));
        out.push_back(uint8_t(h >> 8));
        return out;
    }

    double psnrRgba(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
    {
        if (a.size() != b.size() || a.size() < 8u)
            return 0.0;
        const size_t n = (a.size() - 4u) / 4u;
        double se = 0.0;
        for (size_t i = 0; i < n; ++i)
            for (int c = 0; c < 3; ++c)
            {
                const double d = double(a[i * 4 + c]) - double(b[i * 4 + c]);
                se += d * d;
            }
        const double mse = se / (double(n) * 3.0);
        return mse <= 0.0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
    }

    void writePpm(const std::string &path, const std::vector<uint8_t> &rgba)
    {
        if (rgba.size() < 8u)
            return;
        const size_t e = rgba.size();
        const uint32_t w = rgba[e - 4] | (uint32_t(rgba[e - 3]) << 8), h = rgba[e - 2] | (uint32_t(rgba[e - 1]) << 8);
        std::FILE *f = std::fopen(path.c_str(), "wb");
        if (!f)
            return;
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (size_t i = 0; i < size_t(w) * h; ++i)
            for (int c = 0; c < 3; ++c)
                rgb[i * 3u + c] = rgba[i * 4u + c];
        std::fwrite(rgb.data(), 1, rgb.size(), f); // one write: row writes over the WSL share are slow
        std::fclose(f);
    }

    // SUIKODEN_INTERP_TEST=N (with SUIKODEN_VRAM_DUMP_DIR): flips N and N+2 after the second
    // instance starts are interpolated at the midpoint (instead of N+1 and N+2) and compared
    // with the real flip N+1; PSNR printed, PPM pictures written.
    // SUIKODEN_INTERP_TEST=N[,COUNT]: COUNT tests (default 1) at N, N+4, N+8...: frames F and F+2
    // interpolated at the midpoint against the real F+1. Returns the test's first frame for a
    // frame inside one (F..F+2), else 0.
    uint64_t interpTestBase(uint64_t frameId);
    uint64_t interpTestAt()
    {
        static const uint64_t at = [] {
            const char *v = suikodenSwitch(suikoden_switch::INTERP_TEST);
            return v && v[0] ? std::strtoull(v, nullptr, 10) : 0ull;
        }();
        return at;
    }
    uint64_t interpTestCount()
    {
        static const uint64_t n = [] {
            const char *v = suikodenSwitch(suikoden_switch::INTERP_TEST);
            const char *c = v ? std::strchr(v, ',') : nullptr;
            return c ? std::max<uint64_t>(1u, std::strtoull(c + 1, nullptr, 10)) : 1ull;
        }();
        return n;
    }
    uint64_t interpTestBase(uint64_t frameId)
    {
        const uint64_t at = interpTestAt();
        if (at == 0u || frameId < at)
            return 0u;
        const uint64_t i = (frameId - at) / 4u;
        if (i >= interpTestCount() || (frameId - at) % 4u > 2u)
            return 0u;
        return at + i * 4u;
    }

    ParallelGS::VSyncInfo vsyncInfo(bool highResolution, uint64_t tick)
    {
        ParallelGS::VSyncInfo info = {};
        info.phase = static_cast<uint32_t>(tick & 1u);
        info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
        info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
        info.force_progressive = true;
        info.anti_blur = true;
        info.adapt_to_internal_horizontal_resolution = true;
        info.high_resolution_scanout = highResolution;
        return info;
    }

    // One unit of work for the interpolation thread, queued by the GS worker in stream order.
    struct InterpJob
    {
        enum class Kind
        {
            Init,  // start from the main instance's VRAM, registers and CPU VRAM
            Frame, // a completed frame
            Stop,  // interpolation switched off
        } kind = Kind::Frame;
        SuikodenInterpFrame *frame = nullptr;
        uint64_t dispfb = 0, frameId = 0, tick = 0;
        ParallelGS::PrivRegisterState priv = {};
        bool redraw = false;
        bool drawMid = true; // false when the thread is behind: the frame is only drawn as is
        std::vector<uint8_t> gpuVram, cpuVram; // Init
        ParallelGS::RegisterState regs = {};    // Init
        std::vector<uint8_t> cpuCheck;          // SUIKODEN_INTERP_MIRROR_CHECK: CPU VRAM at this frame end
    };

    // The size the window draws the whole game picture at (suikodenPgsSetMidTarget), 0 unknown.
    std::atomic<uint32_t> g_midTargetW{0}, g_midTargetH{0};

    struct MidSlot
    {
        Vulkan::BufferHandle buffer;
        Vulkan::ImageHandle shrunk; // the picture shrunk to the window's drawn size (g_midTarget*)
        uint32_t width = 0, height = 0;
        uint64_t frame = 0; // the in-between pictures before this frame (after frame - 1)
        int index = 0, count = 1; // picture index of count, at (index + 1) / (count + 1) of the way
        bool ready = false; // readback submitted (fence); slots are guarded by g_frameMutex
        Vulkan::Fence fence;
        uint64_t staticCells[18] = {}; // static 2D cells (SuikodenInterpStats::staticCells)
    };

    // The interpolation thread (DEVLOG "Frame interpolation from GS packets"). It owns the second
    // paraLLEl-GS instance on a Vulkan device of its own (sharing the main device's frame
    // contexts across two recording threads made per-frame garbage pile up to all 16 GB of the
    // GPU, perf-bridge-c4-1224), the previous frame (runtime/suikoden5_interp.cpp) and a CPU copy
    // of VRAM for the HD texture hook.
    struct Interp
    {
        Pgs *pgs = nullptr;
        std::unique_ptr<Vulkan::Context> context2;
        std::unique_ptr<Vulkan::Device> device2;
        std::thread thread;
        std::mutex mutex;
        std::condition_variable cv;
        std::deque<InterpJob> jobs;
        std::atomic<bool> failed{false};
        std::unique_ptr<ParallelGS::GSInterface> iface2;
        bool ready = false, highResolution = false;
        SuikodenVramMirror mirror;
        std::vector<uint8_t> mirrorSave;
        MidSlot mids[24];
        uint32_t midNext = 0;
        std::vector<uint8_t> midStreams[3], realStream;
        std::vector<uint8_t> testA, testTruth;
        double costPair = 0.002, costMid = 0.004; // seconds, smoothed (choice of the picture count)
        uint64_t statFrames = 0, statPackets = 0, statMatched = 0, statBlended = 0, statRejected = 0, statSnapped = 0, statPartial = 0;
        uint64_t statUvVertices = 0, statUvMatched = 0, statRedrawn = 0, statMids = 0, statSkipped = 0, statMidPictures = 0, statRisky = 0, statStill = 0;
        double statSince = 0.0, statBusy = 0.0;
        double timeMatch = 0.0, timeFeed = 0.0, timeScan = 0.0, timeRest = 0.0, timePublish = 0.0;
        // Adaptive quality of the in-between pictures (interpAdaptSs below).
        ParallelGS::GSOptions options2{};
        bool adaptive = false;         // the real frames are x16 and SUIKODEN_INTERP_SS is not set
        std::atomic<int> wantSs{0};    // set on the game thread
        int currentSs = 0;             // the second instance's, on the interpolation thread
    };
    Interp g_interp;

    // The VRAM the HD texture hook hashes on this thread (the interpolation thread's copy).
    thread_local const uint8_t *t_hdVram = nullptr;

    double nowSeconds()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // Adaptive quality of the in-between pictures (user: "the interpolation stops" in the palace
    // hall, eye-hall-video). The in-between pictures take the real frames' x16
    // (DEVLOG "Interpolation: in-between pictures as sharp as the frames"), and the second instance
    // also draws every real frame: in heavy scenes (the hall's reflective floor, ~2,500 packets)
    // the thread fell behind and drew an in-between picture for ~44 frames in 120; at x4, 99.
    // So: x16 while the thread keeps up; x4 when it was behind for more than a fifth of the last
    // 60 frames; back to x16 after 4 s without falling behind, then 8, 16... s more if it falls
    // behind again at once (at most 64 s), so a heavy scene does not switch back and forth.
    void interpAdaptSs(size_t backlog)
    {
        if (!g_interp.adaptive)
            return;
        static int window = 0, behind = 0, cleanWindows = 0, waitWindows = 4;
        static int lastRaise = -1000; // window count when x16 was last restored
        static int windows = 0;
        ++window;
        if (backlog > 0u)
            ++behind;
        if (window < 60)
            return;
        ++windows;
        const int want = g_interp.wantSs.load(std::memory_order_relaxed);
        if (want == 16 && behind * 5 > window)
        {
            g_interp.wantSs.store(4, std::memory_order_relaxed);
            // Behind again right after going back up: wait longer next time.
            waitWindows = windows - lastRaise <= 2 ? std::min(waitWindows * 2, 64) : 4;
            cleanWindows = 0;
        }
        else if (want == 4)
        {
            cleanWindows = behind == 0 ? cleanWindows + 1 : 0;
            if (cleanWindows >= waitWindows)
            {
                g_interp.wantSs.store(16, std::memory_order_relaxed);
                lastRaise = windows;
                cleanWindows = 0;
            }
        }
        window = 0;
        behind = 0;
    }

    void interpPost(InterpJob &&job)
    {
        {
            std::lock_guard<std::mutex> lock(g_interp.mutex);
            g_interp.jobs.push_back(std::move(job));
        }
        g_interp.cv.notify_one();
    }

    // Feeds [u32 size][data] records to the second instance, keeping the CPU VRAM copy in step.
    void feed2(const std::vector<uint8_t> &stream)
    {
        const uint8_t *at = stream.data();
        const uint8_t *end = at + stream.size();
        while (at + 4u <= end)
        {
            uint32_t size;
            std::memcpy(&size, at, 4);
            suikodenInterpMirrorPacket(g_interp.mirror, at + 4u, size);
            g_interp.iface2->gif_transfer(3, at + 4u, size);
            at += 4u + size;
        }
    }

    ParallelGS::ScanoutResult scan2(const InterpJob &job)
    {
        g_interp.iface2->get_priv_register_state() = job.priv;
        g_interp.iface2->flush();
        return g_interp.iface2->vsync(vsyncInfo(g_interp.highResolution, job.tick));
    }

    void interpInit(InterpJob &job)
    {
        Pgs &p = *g_interp.pgs;
        if (!g_interp.device2)
        {
            auto context = std::make_unique<Vulkan::Context>();
            context->set_num_thread_indices(1);
            if (!context->init_instance_and_device(nullptr, 0, nullptr, 0, Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT))
            {
                std::fprintf(stderr, "[INTERP] second Vulkan device failed to start\n");
                g_interp.failed = true;
                return;
            }
            auto device = std::make_unique<Vulkan::Device>();
            device->set_context(*context);
            device->init_frame_contexts(4);
            g_interp.context2 = std::move(context);
            g_interp.device2 = std::move(device);
        }
        if (!g_interp.iface2)
        {
            g_interp.iface2 = std::make_unique<ParallelGS::GSInterface>();
            // SUIKODEN_INTERP_SS: supersampling of the in-between pictures. x4 gives a 2x picture
            // (1280x896) that the window scales up; x16 like the main instance gives the 4x output
            // (2560x1792, the scanout program per device in tools/cmake/parallel-gs.cmake), so thin
            // detail matches the real frames (DEVLOG "Frame interpolation: blinking grass").
            ParallelGS::GSOptions options2 = p.options;
            // The same as the real frames (DEVLOG "Interpolation: in-between pictures as sharp as the
            // frames"): at Picture quality High (x16) thin detail such as the Withered Forest's grass
            // blinked between sharp frames and x4 in-between pictures; x16 in-between pictures cost
            // ~1.8 ms more each since the window stopped copying pictures. Medium/Low follow it down.
            // SUIKODEN_INTERP_SS=4 (debug) restores the old x4.
            int factor = static_cast<int>(p.options.super_sampling);
            const char *ssSwitch = suikodenSwitch(suikoden_switch::INTERP_SS);
            if (ssSwitch && ssSwitch[0])
                factor = std::atoi(ssSwitch);
            g_interp.adaptive = !(ssSwitch && ssSwitch[0]) && factor == 16;
            if (factor == 1 || factor == 2 || factor == 4 || factor == 8 || factor == 16)
                options2.super_sampling = ParallelGS::SuperSampling(factor);
            g_interp.highResolution = int(options2.super_sampling) >= 4;
            g_interp.options2 = options2;
            g_interp.currentSs = int(options2.super_sampling);
            g_interp.wantSs.store(g_interp.currentSs, std::memory_order_relaxed);
            if (!g_interp.iface2->init(g_interp.device2.get(), options2))
            {
                std::fprintf(stderr, "[INTERP] second paraLLEl-GS instance failed to start\n");
                g_interp.iface2.reset();
                g_interp.failed = true;
                return;
            }
        }
        constexpr size_t kVram = 4u * 1024u * 1024u;
        std::memcpy(g_interp.iface2->map_vram_write(0, kVram), job.gpuVram.data(), kVram);
        g_interp.iface2->end_vram_write(0, kVram);
        g_interp.iface2->get_register_state() = job.regs;
        g_interp.iface2->clobber_register_state();
        g_interp.iface2->write_register(ParallelGS::RegisterAddr::TEXFLUSH, uint64_t(0));
        g_interp.mirror = SuikodenVramMirror{};
        g_interp.mirror.vram = std::move(job.cpuVram);
        g_interp.mirror.vram.resize(kVram);
        suikodenInterpResetPrev();
        g_interp.ready = true;
        g_interp.statSince = nowSeconds();
        std::fprintf(stderr, "[INTERP] second paraLLEl-GS instance ready (own thread)\n");
    }

    // Copies the in-between picture into the next slot. The window takes it once the copy is
    // done (suikodenPgsTakeMid checks the fence): this thread does not wait for the GPU.
    void interpPublish(const Vulkan::ImageHandle &mid, uint64_t frameId, int index, int count, const uint64_t *staticCells)
    {
        Vulkan::Device &device = *g_interp.device2;
        MidSlot &slot = g_interp.mids[g_interp.midNext];
        g_interp.midNext = (g_interp.midNext + 1u) % 24u;
        {
            std::lock_guard<std::mutex> frameLock(g_frameMutex);
            slot.ready = false;
        }
        // A 4x in-between picture (SUIKODEN_INTERP_SS=16) larger than the window draws it is shrunk
        // here, bilinearly like the window shrinks the real frames: the window copies and uploads
        // each picture on its own thread, and 2560x1792 pictures (18 MB) at three per frame held it
        // at ~100-150 fps (DEVLOG "Frame interpolation: blinking grass").
        auto cmd = device.request_command_buffer();
        const Vulkan::Image *src = mid.get();
        {
            const uint32_t tw = g_midTargetW.load(std::memory_order_relaxed), th = g_midTargetH.load(std::memory_order_relaxed);
            const uint32_t mw = mid->get_width(), mh = mid->get_height();
            if (tw > 0u && th > 0u && tw < mw && th < mh && mw > 1280u)
            {
                if (!slot.shrunk || slot.shrunk->get_width() != tw || slot.shrunk->get_height() != th)
                {
                    Vulkan::ImageCreateInfo info = {};
                    info.width = tw;
                    info.height = th;
                    info.format = mid->get_format();
                    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                    info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                    slot.shrunk = device.create_image(info);
                }
                if (slot.shrunk)
                {
                    cmd->image_barrier(*slot.shrunk, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, 0,
                                       VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    cmd->blit_image(*slot.shrunk, *mid, {0, 0, 0}, {int32_t(tw), int32_t(th), 1}, {0, 0, 0},
                                    {int32_t(mw), int32_t(mh), 1}, 0, 0, 0, 0, 1, VK_FILTER_LINEAR);
                    cmd->image_barrier(*slot.shrunk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                       VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                    src = slot.shrunk.get();
                }
            }
        }
        const uint32_t w = src->get_width(), h = src->get_height();
        if (!slot.buffer || slot.width != w || slot.height != h)
        {
            Vulkan::BufferCreateInfo binfo = {};
            binfo.domain = Vulkan::BufferDomain::CachedHost;
            binfo.size = VkDeviceSize(w) * h * 4u;
            binfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            slot.buffer = device.create_buffer(binfo);
            slot.width = w;
            slot.height = h;
        }
        cmd->copy_image_to_buffer(*slot.buffer, *src, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                     VK_ACCESS_HOST_READ_BIT);
        Vulkan::Fence fence;
        device.submit(cmd, &fence);
        std::lock_guard<std::mutex> frameLock(g_frameMutex);
        slot.fence = fence;
        slot.frame = frameId;
        slot.index = index;
        slot.count = count;
        std::memcpy(slot.staticCells, staticCells, sizeof(slot.staticCells));
        slot.ready = true;
        ++g_interp.statMids;
        if (index == 0)
        {
            // SUIKODEN_LATENCY_LOG: when the first in-between picture before frame frameId exists
            // (submitted, then done on the GPU; the wait only while logging).
            suikodenLatencyNote2('m', frameId, 0u);
            if (suikodenLatencyLogOn())
            {
                fence->wait();
                suikodenLatencyNote2('M', frameId, 0u);
            }
        }
    }

    void interpFrame(InterpJob &job)
    {
        // Adaptive quality (interpAdaptSs): the second instance switches between x16 and x4 here,
        // between frames, as the parallel-gs replayer switches live.
        if (g_interp.iface2)
        {
            const int want = g_interp.wantSs.load(std::memory_order_relaxed);
            if (want != 0 && want != g_interp.currentSs)
            {
                g_interp.iface2->set_super_sampling_rate(ParallelGS::SuperSampling(want), g_interp.options2.ordered_super_sampling,
                                                        g_interp.options2.super_sampled_textures);
                std::fprintf(stderr, "[INTERP] in-between pictures at x%d (%s)\n", want,
                             want < g_interp.currentSs ? "the thread fell behind" : "time to spare again");
                g_interp.currentSs = want;
            }
        }
        const uint64_t testAt = interpTestBase(job.frameId);
        const bool testing = testAt != 0u;
        bool keepPrev = false;
        float t = 0.5f;
        if (testing && job.frameId < testAt + 2u)
        {
            t = 1.0f; // frames N and N+1 drawn as they are
            keepPrev = job.frameId == testAt + 1u; // the previous frame stays N
        }
        if (!job.drawMid && !testing)
        {
            t = 1.0f;
            ++g_interp.statSkipped;
        }
        // In-between pictures per frame: what the window wants for its refresh rate (1-3), as many
        // as fit in about three quarters of a 60 fps frame at this scene's measured cost.
        // Pictures must split the frame evenly on the refresh grid: with r refreshes per frame,
        // count + 1 divides r (240 Hz at 60 fps: 1 or 3, never 2).
        int count = 1;
        if (t < 1.0f && !testing)
        {
            // SUIKODEN_INTERP_MAX (default 3): at most this many per frame. At 240 Hz, three in the
            // save-point menu gave 213-215 distinct pictures/s (multi-menu-1316).
            static const int maxCount = [] {
                const char *v = suikodenSwitch(suikoden_switch::INTERP_MAX);
                return v && v[0] ? std::clamp(std::atoi(v), 1, 3) : 3;
            }();
            const int refreshes = std::clamp(std::min(g_interpWantedMids.load(std::memory_order_relaxed), maxCount) + 1, 2, 4);
            const double budget = 0.85 / 60.0;
            const int affordable = std::max(1, int((budget - g_interp.costPair) / std::max(1e-4, g_interp.costMid)));
            for (int c = std::min(refreshes - 1, affordable); c >= 1; --c)
                if (refreshes % (c + 1) == 0)
                {
                    count = c;
                    break;
                }
        }
        float ts[3];
        for (int k = 0; k < count; ++k)
            ts[k] = t < 1.0f ? float(k + 1) / float(count + 1) : 1.0f;
        const double t0 = nowSeconds();
        SuikodenInterpStats st;
        const bool had = suikodenInterpEndFrameMulti(job.frame, g_interp.midStreams, ts, count, &st, keepPrev);
        const bool mid = had && t < 1.0f && !st.riskSkipped;
        if (had && t < 1.0f && st.riskSkipped)
            ++(st.still ? g_interp.statStill : g_interp.statRisky);
        const double t1 = nowSeconds();
        // Each stream is fed from the frame's start state of the CPU VRAM copy (HD texture hook).
        if (count > 1 || (mid && job.redraw))
            g_interp.mirrorSave = g_interp.mirror.vram;
        t_hdVram = g_interp.mirror.vram.data();
        Vulkan::ImageHandle image;
        const double t2 = nowSeconds();
        double t3 = t2;
        for (int k = 0; k < count; ++k)
        {
            if (k > 0)
            {
                std::memcpy(g_interp.mirror.vram.data(), g_interp.mirrorSave.data(), g_interp.mirror.vram.size());
                g_interp.mirror.active = false;
            }
            feed2(g_interp.midStreams[k]);
            if (!mid)
                continue;
            Vulkan::ImageHandle picture = scan2(job).image;
            if (k == 0)
                image = picture; // the test compares the first one
            if (picture && !testing)
                interpPublish(picture, job.frameId, k, count, st.staticCells);
        }
        t3 = nowSeconds();
        if (mid)
        {
            g_interp.costPair = 0.9 * g_interp.costPair + 0.1 * (t1 - t0);
            g_interp.costMid = 0.9 * g_interp.costMid + 0.1 * ((t3 - t1) / count);
            g_interp.statMidPictures += uint64_t(count);
            // The game blends the previous frame's picture into each new one (interp-bridge-1192):
            // with SUIKODEN_INTERP_REDRAW=1 the real frame is drawn again over the in-between one,
            // so that this instance holds what the main one holds. Its image transfers replay from
            // the frame's start.
            if (job.redraw)
            {
                g_interp.mirror.vram.swap(g_interp.mirrorSave);
                g_interp.mirror.active = false;
                suikodenInterpLastFrame(g_interp.realStream);
                feed2(g_interp.realStream);
                ++g_interp.statRedrawn;
            }
        }
        t_hdVram = nullptr;
        if (!job.cpuCheck.empty() && job.cpuCheck.size() == g_interp.mirror.vram.size())
        {
            size_t diff = 0;
            for (size_t i = 0; i < job.cpuCheck.size(); ++i)
                diff += job.cpuCheck[i] != g_interp.mirror.vram[i];
            std::fprintf(stderr, "[INTERP] mirror check at frame %llu: %zu bytes differ from the CPU VRAM\n",
                         (unsigned long long)job.frameId, diff);
        }
        ++g_interp.statFrames;
        g_interp.statPackets += st.packets;
        g_interp.statMatched += st.matched;
        g_interp.statBlended += st.blended;
        g_interp.statRejected += st.rejected;
        g_interp.statSnapped += st.snapped;
        g_interp.statPartial += st.partial;
        g_interp.statUvVertices += st.uvVertices;
        g_interp.statUvMatched += st.uvMatched;
        if (testing)
        {
            // SUIKODEN_INTERP_TEST=N: frames N and N+2 blended at the midpoint against the real
            // frame N+1, all drawn by the second instance.
            Vulkan::Device &device = *g_interp.device2;
            if (job.frameId == testAt)
                g_interp.testA = readImage(device, scan2(job).image);
            else if (job.frameId == testAt + 1u)
                g_interp.testTruth = readImage(device, scan2(job).image);
            else if (image)
            {
                const std::vector<uint8_t> m = readImage(device, image);
                const std::vector<uint8_t> b = readImage(device, scan2(job).image);
                const std::vector<uint8_t> &tr = g_interp.testTruth, &a = g_interp.testA;
                std::vector<uint8_t> blendAB = b;
                if (a.size() == b.size())
                    for (size_t i = 0; i + 4u < b.size(); ++i)
                        blendAB[i] = uint8_t((unsigned(a[i]) + b[i] + 1u) / 2u);
                // Artifacts: pixels unlike the real middle picture and unlike both neighbours by
                // more than 60 (sum of RGB): not explained by motion (a crack, a wedge, a line).
                uint64_t odd = 0, pixels = 0;
                if (a.size() == m.size() && b.size() == m.size() && tr.size() == m.size())
                    for (size_t i = 0; i + 3u < m.size(); i += 4u)
                    {
                        auto diff = [&](const std::vector<uint8_t> &o) {
                            return std::abs(int(m[i]) - o[i]) + std::abs(int(m[i + 1]) - o[i + 1]) + std::abs(int(m[i + 2]) - o[i + 2]);
                        };
                        ++pixels;
                        if (diff(tr) > 60 && diff(a) > 60 && diff(b) > 60)
                            ++odd;
                    }
                const double oddPct = pixels ? 100.0 * double(odd) / double(pixels) : 0.0;
                std::fprintf(stderr, "[INTERPTEST] frame %llu interp %.2f blend %.2f repeatA %.2f repeatB %.2f artifacts %.4f%% risk %.2f%% scenery %.2f%% moving %.2f%% matched %u packets %u blended %u rejected %u uvpaired %u/%u\n",
                             (unsigned long long)testAt, psnrRgba(m, tr), psnrRgba(blendAB, tr), psnrRgba(a, tr), psnrRgba(b, tr), oddPct,
                             st.riskArea, st.riskScenery, st.movingArea, st.matched, st.packets, st.blended, st.rejected, st.uvMatched, st.uvVertices);
                // Pictures of tests with artifacts above SUIKODEN_INTERP_TEST_SAVE percent (default
                // 0.05; a single test always writes them).
                static const double saveAbove = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_TEST_SAVE); return v && v[0] ? std::atof(v) : 0.05; }();
                if (interpTestCount() == 1u || oddPct >= saveAbove)
                {
                    const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
                    const std::string base = std::string(dir ? dir : ".") + "/interp-test-" +
                                             (interpTestCount() == 1u ? std::string() : std::to_string(testAt) + "-");
                    writePpm(base + "mid.ppm", m);
                    writePpm(base + "truth.ppm", tr);
                    if (interpTestCount() == 1u)
                    {
                        writePpm(base + "a.ppm", a);
                        writePpm(base + "b.ppm", b);
                    }
                }
            }
        }
        const double t4 = nowSeconds();
        if (image && testing)
            interpPublish(image, job.frameId, 0, 1, st.staticCells);
        const double t5 = nowSeconds();
        g_interp.timeMatch += t1 - t0;
        g_interp.timeFeed += t2 - t1;
        g_interp.timeScan += t3 - t2;
        g_interp.timeRest += t4 - t3;
        g_interp.timePublish += t5 - t4;
    }

    void interpThreadMain()
    {
        Util::register_thread_index(0); // its own Granite device
        for (;;)
        {
            InterpJob job;
            size_t backlog;
            {
                std::unique_lock<std::mutex> lock(g_interp.mutex);
                g_interp.cv.wait(lock, [] { return !g_interp.jobs.empty(); });
                job = std::move(g_interp.jobs.front());
                g_interp.jobs.pop_front();
                backlog = g_interp.jobs.size();
            }
            const double start = nowSeconds();
            {
                switch (job.kind)
                {
                case InterpJob::Kind::Init:
                    if (!g_interp.failed)
                        interpInit(job);
                    break;
                case InterpJob::Kind::Stop:
                    g_interp.ready = false;
                    suikodenInterpResetPrev();
                    break;
                case InterpJob::Kind::Frame:
                    if (g_interp.ready)
                        interpFrame(job);
                    break;
                }
                if (g_interp.iface2)
                    g_interp.iface2->flush();
            }
            suikodenInterpFree(job.frame);
            const double now = nowSeconds();
            g_interp.statBusy += now - start;
            if (g_interp.ready && now - g_interp.statSince >= 2.0)
            {
                const double span = now - g_interp.statSince;
                const uint64_t n = g_interp.statFrames;
                std::fprintf(stderr, "[INTERP] %llu frames in %.1f s: packets/frame %.0f, matched %.1f%%, blended %.0f/frame, rejected %.1f/frame, partly blended %.1f/frame, snapped %.1f/frame, unmatched-packet vertices paired %.0f%%, in-between pictures %llu (%.2f per frame, window wants %d, cost %.1f+%.1f ms; frames without: %llu, behind or movie; %llu risky; %llu still), real redrawn %llu, thread busy %.0f%%, backlog %zu\n",
                             (unsigned long long)n, span, n ? double(g_interp.statPackets) / n : 0.0,
                             g_interp.statPackets ? 100.0 * double(g_interp.statMatched) / g_interp.statPackets : 0.0,
                             n ? double(g_interp.statBlended) / n : 0.0, n ? double(g_interp.statRejected) / n : 0.0, n ? double(g_interp.statPartial) / n : 0.0, n ? double(g_interp.statSnapped) / n : 0.0,
                             g_interp.statUvVertices ? 100.0 * double(g_interp.statUvMatched) / double(g_interp.statUvVertices) : 0.0,
                             (unsigned long long)g_interp.statMids, n ? double(g_interp.statMidPictures) / n : 0.0, g_interpWantedMids.load(), g_interp.costPair * 1000.0, g_interp.costMid * 1000.0, (unsigned long long)g_interp.statSkipped, (unsigned long long)g_interp.statRisky, (unsigned long long)g_interp.statStill, (unsigned long long)g_interp.statRedrawn, 100.0 * g_interp.statBusy / span,
                             backlog);
                const double ms = n ? 1000.0 / double(n) : 0.0;
                std::fprintf(stderr, "[INTERP] per frame: pairing %.1f ms, feeding %.1f, scanout %.1f, redraw/test %.1f, readback %.1f\n",
                             g_interp.timeMatch * ms, g_interp.timeFeed * ms, g_interp.timeScan * ms,
                             g_interp.timeRest * ms, g_interp.timePublish * ms);
                g_interp.timeMatch = g_interp.timeFeed = g_interp.timeScan = g_interp.timeRest = g_interp.timePublish = 0.0;
                g_interp.statSince = now;
                g_interp.statFrames = g_interp.statPackets = g_interp.statMatched = g_interp.statBlended = g_interp.statRejected = g_interp.statSnapped = g_interp.statPartial = 0;
                g_interp.statUvVertices = g_interp.statUvMatched = g_interp.statRedrawn = g_interp.statMids = g_interp.statSkipped = g_interp.statMidPictures = g_interp.statRisky = g_interp.statStill = 0;
                g_interp.statBusy = 0.0;
            }
        }
    }

    // GS worker: interpolation switched off.
    void interpStop(Pgs &p)
    {
        p.interpCapturing = false;
        suikodenInterpDiscard();
        InterpJob job;
        job.kind = InterpJob::Kind::Stop;
        interpPost(std::move(job));
    }

    // A DISPFB1 write by the game (in stream order, GS worker): the frame drawn since the last
    // one is complete and will be shown from the next VBlank on (the VBlank latch reads DISPFB1
    // before the game's VSync handler writes it). The interpolation thread draws the picture
    // halfway between the previous frame and this one, to be shown after the previous one.
    void interpFrameEnd(Pgs &p, uint64_t dispfb)
    {
        const uint64_t testAt = interpTestAt();
        const bool want = !g_interp.failed && (g_interpWanted.load(std::memory_order_acquire) || testAt != 0u);
        if (!want)
        {
            if (p.interpCapturing)
                interpStop(p);
            return;
        }
        if (!p.interpCapturing)
        {
            if (!g_interp.pgs)
            {
                g_interp.pgs = &p;
                g_interp.thread = std::thread(interpThreadMain);
                g_interp.thread.detach();
            }
            // Same starting point as the main instance: VRAM (single-sampled), registers and
            // the CPU VRAM the HD hook hashes.
            InterpJob job;
            job.kind = InterpJob::Kind::Init;
            constexpr size_t kVram = 4u * 1024u * 1024u;
            p.iface.flush();
            const auto *src = static_cast<const uint8_t *>(p.iface.map_vram_read(0, kVram));
            job.gpuVram.assign(src, src + kVram);
            job.regs = p.iface.get_register_state();
            if (const uint8_t *cpu = g_gsPointer ? suikodenGsDrainedVram(g_gsPointer) : nullptr)
                job.cpuVram.assign(cpu, cpu + kVram);
            interpPost(std::move(job));
            p.interpCapturing = true;
            suikodenInterpDiscard();
            p.frameId = 0;
            p.lastSwap = ~0ull;
            return;
        }
        // A rewrite of the same buffer with nothing drawn is not a frame.
        if (suikodenInterpPending() == 0u)
            return;
        ++p.frameId;
        g_frameEndTick[p.frameId % kFrameTicks].store(p.lastTick, std::memory_order_relaxed);
        g_frameEndId[p.frameId % kFrameTicks].store(p.frameId, std::memory_order_release);
        // Does this frame read the buffer shown while it was drawn (the previous swap)? Then the
        // real frames are redrawn after the in-between ones; kept on for 30 frames after.
        {
            const uint32_t prevFbp = uint32_t(p.lastSwap & 0x1FFu);
            const uint32_t fbw = uint32_t((p.lastSwap >> 9) & 0x3Fu);
            const uint32_t blocks = std::max(1u, fbw) * 512u; // up to 512 lines of FBW*64 32-bit pixels
            if (p.lastSwap != ~0ull && suikodenInterpReadsBlocks(prevFbp * 32u, blocks))
                p.feedbackFrames = 30;
            else if (p.feedbackFrames > 0)
                --p.feedbackFrames;
            p.lastSwap = dispfb;
        }
        size_t backlog;
        {
            std::lock_guard<std::mutex> lock(g_interp.mutex);
            backlog = g_interp.jobs.size();
        }
        // Behind: frames are drawn as they are (cheaper, no in-between picture) until it catches
        // up. Far behind (a long stall): start again from the current state.
        if (backlog > 120u)
        {
            std::fprintf(stderr, "[INTERP] thread %zu frames behind: restarting\n", backlog);
            interpStop(p);
            return;
        }
        interpAdaptSs(backlog);
        const bool movieFrame = suikodenInterpHasMovie() && suikodenMpegPlaying(); // read before the frame is taken
        InterpJob job;
        job.kind = InterpJob::Kind::Frame;
        job.frame = suikodenInterpTake();
        job.dispfb = dispfb;
        job.frameId = p.frameId;
        job.tick = p.lastTick;
        // SUIKODEN_INTERP_REDRAW=1: redraw the real frame after the in-between one when frames
        // read the previous picture. Off by default: it doubles the thread's work, and on the
        // street the thread then ran at 100%, in-between pictures came late and the game fell to
        // ~51 fps with uneven frame times (aud-street-r1-1239 against aud-street-r0-1238).
        // Without it, in-between pictures blend the previous in-between picture instead.
        static const bool redrawAllowed = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_REDRAW); return v && v[0] == '1'; }();
        static const bool testRedraw = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_TEST_REDRAW); return !(v && v[0] == '0'); }();
        job.redraw = (redrawAllowed && p.feedbackFrames > 0) || (testAt != 0u && testRedraw);
        // Only when the thread is not behind: one frame behind, an in-between picture is ready
        // only after its frame has been replaced, and at 100% load the thread then stayed one
        // frame behind for good, with none shown (the bridge: showdump-b3-snap-1365). Skipping
        // one lets it catch up.
        job.drawMid = backlog == 0u;
        // No in-between picture for a frame that draws a movie picture. The movie is a flat picture
        // that only changes with the game's frames, so blended characters slid against a panning
        // movie background several times per frame (the boat scene's camera pans: the user's
        // "jittering", freeze-replay-1325 video). HD movie frames (opt-in) are also swapped in by
        // the main instance only, so every other picture would be the original.
        // SUIKODEN_INTERP_MOVIE=1 keeps in-between pictures over original movies.
        static const bool movieMids = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_MOVIE); return v && v[0] == '1'; }();
        if (movieFrame && (!movieMids || suikodenMovieHdActive()))
            job.drawMid = false;
        job.priv = p.iface.get_priv_register_state();
        // The new buffer (FBP, FBW, PSM: bits 0-19) goes to both display circuits when they read
        // the same buffer, each keeping its own DBX/DBY. The game's field display blends circuit 2,
        // one line lower in the same buffer, 50% over circuit 1 (PMODE 0x8067, DISPFB2 DBY 1;
        // privlog-1342). Only circuit 1 used to move, so every in-between picture was half the
        // previous frame: doubled cobblestones and a dark wedge on the bridge (showdump-1334).
        {
            constexpr uint64_t kBuffer = 0xFFFFFull;
            uint64_t &fb1 = job.priv.qwords_lo[7 * 2];
            uint64_t &fb2 = job.priv.qwords_lo[9 * 2];
            if ((fb2 & kBuffer) == (fb1 & kBuffer))
                fb2 = (fb2 & ~kBuffer) | (dispfb & kBuffer);
            fb1 = (fb1 & ~kBuffer) | (dispfb & kBuffer);
        }
        static const uint64_t checkEvery = [] {
            const char *v = suikodenSwitch(suikoden_switch::INTERP_MIRROR_CHECK);
            return v && v[0] ? std::strtoull(v, nullptr, 10) : 0ull;
        }();
        if (checkEvery && p.frameId % checkEvery == 0u)
            if (const uint8_t *cpu = g_gsPointer ? suikodenGsDrainedVram(g_gsPointer) : nullptr)
                job.cpuCheck.assign(cpu, cpu + 4u * 1024u * 1024u);
        interpPost(std::move(job));
    }
}

void suikodenPgsVblank(void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds, bool presented)
{
    suikodenLatencyNote('v', tick);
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
// Host time the GS worker spends blocked in the VBlank path, for [PGSGPU] (nanoseconds).
std::atomic<uint64_t> g_pgsWaitRingNs{0}, g_pgsWaitContextNs{0}, g_pgsWaitVsyncNs{0}, g_pgsWaitPinNs{0};
struct PgsWaitTimer // (times only with SUIKODEN_PGS_GPU_STATS=1)
{
    std::atomic<uint64_t> &total;
    bool on = pgsGpuStatsOn();
    std::chrono::steady_clock::time_point start = on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    ~PgsWaitTimer()
    {
        if (on)
            total.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
                            std::memory_order_relaxed);
    }
};
// SUIKODEN_PGS_GPU_STATS=1: GPU time of each paraLLEl-GS stage, from its own timestamps (accumulated
// as flushes complete), as milliseconds per second of host time and per scanout, every 2 s.
// Shading is the rasteriser (the supersampled pixels); Readback is the picture copy to the host;
// VSync the scanout. The totals grow with completed work, so the first line after a load is high.
void pgsGpuStats(Pgs &p)
{
    if (!pgsGpuStatsOn())
        return;
    using Type = ParallelGS::TimestampType;
    static const Type types[] = {Type::TriangleSetup, Type::Binning, Type::Shading, Type::TextureUpload,
                                 Type::PaletteUpdate, Type::CopyVRAM, Type::SyncHostToVRAM, Type::Readback,
                                 Type::VSync};
    static const char *const names[] = {"setup", "binning", "shading", "textures", "palettes", "vram-copies",
                                        "host-sync", "readback", "scanout"};
    constexpr size_t count = sizeof(types) / sizeof(types[0]);
    static double last[count] = {};
    static uint64_t lastFrames = 0;
    static auto lastAt = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - lastAt).count();
    if (elapsed < 2.0)
        return;
    const double frames = double(p.frames - lastFrames);
    char line[512];
    int used = std::snprintf(line, sizeof(line), "[PGSGPU] GPU ms/s");
    double total = 0.0;
    for (size_t i = 0; i < count; ++i)
    {
        const double seconds = p.iface.get_accumulated_timestamps(types[i]);
        const double ms = (seconds - last[i]) * 1000.0;
        last[i] = seconds;
        total += ms;
        used += std::snprintf(line + used, sizeof(line) - size_t(used), " %s %.1f", names[i], ms / elapsed);
    }
    // Host side: the GS worker blocked in flush+vsync, on the readback ring's fence, and in
    // next_frame_context (Granite waiting for the frame context it reuses).
    static uint64_t lastRing = 0, lastContext = 0, lastVsync = 0, lastGif = 0, lastPin = 0, lastJobLock = 0, lastJob = 0;
    const uint64_t jobLock = g_pgsJobLockNs.load(std::memory_order_relaxed), job = g_pgsJobNs.load(std::memory_order_relaxed);
    const uint64_t pin = g_pgsWaitPinNs.load(std::memory_order_relaxed);
    const uint64_t gif = g_pgsGifNs.load(std::memory_order_relaxed);
    const uint64_t ring = g_pgsWaitRingNs.load(std::memory_order_relaxed);
    const uint64_t context = g_pgsWaitContextNs.load(std::memory_order_relaxed);
    const uint64_t vsync = g_pgsWaitVsyncNs.load(std::memory_order_relaxed);
    std::fprintf(stderr, "%s | total %.1f ms/s, %.2f ms per scanout (%.1f scanouts/s) | host ms/s: flush+vsync %.1f, "
                         "ring fence %.1f, frame context %.1f, GIF packets %.1f, window copy %.1f; jobs %.1f, their lock %.1f\n",
                 line, total / elapsed, frames > 0.0 ? total / frames : 0.0, frames / elapsed,
                 double(vsync - lastVsync) / 1e6 / elapsed, double(ring - lastRing) / 1e6 / elapsed,
                 double(context - lastContext) / 1e6 / elapsed, double(gif - lastGif) / 1e6 / elapsed,
                 double(pin - lastPin) / 1e6 / elapsed, double(job - lastJob) / 1e6 / elapsed,
                 double(jobLock - lastJobLock) / 1e6 / elapsed);
    lastJob = job;
    lastJobLock = jobLock;
    lastGif = gif;
    lastPin = pin;
    lastRing = ring;
    lastContext = context;
    lastVsync = vsync;
    lastFrames = p.frames;
    lastAt = now;
}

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
        p->interpCapturing = false; // the interpolating instance restarts from this VRAM
        suikodenInterpDiscard();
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
    if (p->interpCapturing && !g_interpWanted.load(std::memory_order_acquire) && interpTestAt() == 0u)
        interpStop(*p); // frame interpolation switched off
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
        const std::string path = std::string(suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR)) + "/pgs-dump.gs";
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
    ParallelGS::ScanoutResult result;
    {
        PgsWaitTimer timer{g_pgsWaitVsyncNs};
        p->iface.flush();
        result = p->iface.vsync(info);
    }
    ++p->frames;
    pgsGpuStats(*p);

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
    {
        static const bool luma = [] { const char *v = suikodenSwitch(suikoden_switch::LUMA_LOG); return v && v[0] == '1'; }();
        if (luma && result.image && p == g_pgs.get())
            lumaLog(*p, result.image, tick, privRegs);
    }
    if (p->present && result.image)
    {
        auto &slot = p->ring[p->ringIndex];
        const uint32_t w = result.image->get_width(), h = result.image->get_height();
        // This slot was published two VBlanks ago at the latest; a newer one has been published
        // since, and the lock waits for a window copy of it that might still be running.
        if (slot.buffer)
        {
            const uint8_t *id = slot.shared ? reinterpret_cast<const uint8_t *>(&slot)
                                            : static_cast<const uint8_t *>(p->device.map_host_buffer(*slot.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            std::unique_lock<std::mutex> frameLock(g_frameMutex);
            // (the window holds a slot only for one upload: a few milliseconds; a shared slot until
            // its OpenGL copy has run, checked at the window's next refresh)
            {
                PgsWaitTimer timer{g_pgsWaitPinNs};
                g_frameReleased.wait(frameLock, [id] { return g_pinned[0] != id && g_pinned[1] != id; });
            }
            if (g_framePtr == id)
                g_framePtr = nullptr;
            if (g_takenPtr == id)
                g_takenPtr = nullptr;
        }
        const bool wantShared = g_shareWanted.load(std::memory_order_acquire);
        if (!slot.buffer || slot.width != w || slot.height != h || slot.shared != wantShared)
        {
            if (slot.handle)
            {
                suikodenCloseHandle(slot.handle); // the window's import keeps its own reference
                slot.handle = nullptr;
            }
            slot.buffer.reset();
            slot.shared = false;
            Vulkan::BufferCreateInfo binfo = {};
            binfo.size = VkDeviceSize(w) * h * 4u;
            binfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if (wantShared)
            {
                binfo.domain = Vulkan::BufferDomain::Device;
                binfo.misc = Vulkan::BUFFER_MISC_EXTERNAL_MEMORY_BIT;
                slot.buffer = p->device.create_buffer(binfo);
                if (slot.buffer)
                {
                    Vulkan::ExternalHandle exported = slot.buffer->export_handle();
                    if (exported)
                    {
                        slot.shared = true;
                        slot.handle = reinterpret_cast<void *>(exported.handle);
                        slot.allocSize = slot.buffer->get_allocation().get_size();
                        ++slot.generation;
                    }
                    else
                        slot.buffer.reset();
                }
                if (!slot.shared)
                {
                    std::fprintf(stderr, "[PGSSHARE] exporting the picture buffer failed: readback to host memory\n");
                    g_shareWanted.store(false, std::memory_order_release);
                }
            }
            if (!slot.buffer)
            {
                binfo.domain = Vulkan::BufferDomain::CachedHost;
                binfo.misc = 0;
                slot.buffer = p->device.create_buffer(binfo);
            }
            slot.width = w;
            slot.height = h;
        }
        auto cmd = p->device.request_command_buffer();
        cmd->copy_image_to_buffer(*slot.buffer, *result.image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        if (slot.shared) // OpenGL reads it after the fence (the VBlank side waits on it before publishing)
            cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT);
        else
            cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_ACCESS_HOST_READ_BIT);
        slot.fence.reset();
        slot.flip = g_suikodenFlipCount.load(std::memory_order_relaxed);
        slot.tick = tick;
        p->device.submit(cmd, &slot.fence);
        slot.frame = p->frameId;
        // The picture for the window (DEVLOG "Input delay: the newest finished picture"): the readback
        // submitted one VBlank ago when the GPU has finished it (~2.5 ms of GPU per scanout on an
        // RTX 5070 Ti, so nearly always), else the one submitted two VBlanks ago, waited for as
        // before. That took ~17 ms off the input delay. A published slot's fence is reset, so an
        // older picture never follows a newer one. Also with frame interpolation: the first
        // in-between picture after a frame is done ~13-16 ms after its VBlank, in time for a frame
        // shown one VBlank after it (DEVLOG "Interpolation delay"). SUIKODEN_PGS_RING_DELAY=2
        // (debug) keeps the old delay.
        static const bool oneBack = [] { const char *v = suikodenSwitch(suikoden_switch::PGS_RING_DELAY); return !(v && v[0] == '2'); }();
        uint32_t readyIndex = (p->ringIndex + 2u) % 4u; // submitted two VBlanks ago
        if (oneBack)
        {
            auto &previous = p->ring[(p->ringIndex + 3u) % 4u]; // submitted one VBlank ago
            if (previous.fence && previous.fence->wait_timeout(0))
                readyIndex = (p->ringIndex + 3u) % 4u;
        }
        auto &ready = p->ring[readyIndex];
        if (ready.fence)
        {
            {
                PgsWaitTimer timer{g_pgsWaitRingNs};
                ready.fence->wait();
            }
            // The in-between picture after this frame (drawn when the next frame ended).
            const auto *rgba = ready.shared ? reinterpret_cast<const uint8_t *>(&ready)
                                            : static_cast<const uint8_t *>(p->device.map_host_buffer(*ready.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            {
                std::lock_guard<std::mutex> frameLock(g_frameMutex);
                g_framePtr = rgba;
                g_frameShared = ready.shared;
                g_frameWidth = ready.width;
                g_frameHeight = ready.height;
                g_frameFlip = ready.flip;
                if (ready.flip != g_frameFirstFlip)
                {
                    g_frameFirstFlip = ready.flip;
                    g_frameFirstTick = ready.tick;
                    suikodenLatencyNote('p', ready.tick);
                    suikodenLatencyNote2('P', ready.tick, ready.frame);
                }
                ++g_frameSerial;
                g_framePublished.notify_all();
                g_frameInterpFrame = p->interpCapturing ? ready.frame : 0u;
                // SUIKODEN_TEXT_INK=1: bright pixels in the dialogue text area of each picture
                // (1280x896 output, widescreen box), to time new lines against the movie.
                static const bool ink = [] { const char *v = suikodenSwitch(suikoden_switch::TEXT_INK); return v && v[0] == '1'; }();
                if (ink && !ready.shared && ready.width == 1280 && ready.height == 896)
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
    {
        PgsWaitTimer timer{g_pgsWaitContextNs};
        p->device.next_frame_context();
    }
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

// The window thread (tools/cmake/runtime-integration.cmake): true while SUIKODEN_PGS=present runs;
// copies the latest paraLLEl-GS frame (RGBA) when it is newer than *serial.
bool suikodenPgsPresenting()
{
    return g_presenting;
}

// Variable refresh (DEVLOG "Variable refresh"): the window waits here after its swap until the
// renderer publishes a picture it has not taken (one per emulated VBlank), at most timeoutMs.
void suikodenPgsWaitPublished(int timeoutMs)
{
    std::unique_lock<std::mutex> frameLock(g_frameMutex);
    g_framePublished.wait_for(frameLock, std::chrono::milliseconds(timeoutMs),
                              [] { return g_frameSerial != g_takenSerial; });
}

bool suikodenPgsTakeFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, uint64_t &serial)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    if (g_frameSerial == serial || !g_framePtr || g_frameShared) // (shared pictures stay in GPU memory)
        return false;
    rgba.assign(g_framePtr, g_framePtr + size_t(g_frameWidth) * g_frameHeight * 4u);
    // SUIKODEN_AV_HOST_LOG=1: host time at which the window takes each picture, with the
    // game frame it shows (DEVLOG "Movie sound behind the picture", host side).
    static const bool hostLog = [] { const char *v = suikodenSwitch(suikoden_switch::AV_HOST_LOG); return v && v[0] == '1'; }();
    if (hostLog)
        std::fprintf(stderr, "[AVHOST] video %.1f flip %llu\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                     (unsigned long long)g_frameFlip);
    width = g_frameWidth;
    height = g_frameHeight;
    serial = g_frameSerial;
    g_takenSerial = g_frameSerial;
    g_takenInterpFrame = g_frameInterpFrame;
    g_takenFirstTick = g_frameFirstTick;
    g_takenFlip.store(g_frameFlip, std::memory_order_relaxed);
    return true;
}

// The game's DISPFB1 writes (build copy of ps2_memory.cpp, tools/cmake/dma-chain-log.cmake): frame
// interpolation's frame boundary, queued in order with the GS packets.
void suikodenGsRecordMarker(uint8_t code, uint32_t value); // tools/cmake/gs-packet-record.cmake

void suikodenGsDispfbWrite(uint64_t value)
{
    suikodenGsRecordMarker(9u, static_cast<uint32_t>(value)); // GS recorder: the game's display swap
    static const bool log = [] { const char *v = suikodenSwitch(suikoden_switch::INTERP_LOG); return v && v[0] == '1'; }();
    static int logged = 0;
    if (log && logged < 40)
    {
        ++logged;
        std::fprintf(stderr, "[INTERPLOG] DISPFB1 write %llx\n", (unsigned long long)value);
    }
    if (!g_interpWanted.load(std::memory_order_relaxed) && interpTestAt() == 0u)
        return;
    if (!pgsReady() || !g_pgs)
        return;
    // Called from the game's swap code (sometimes inside its VSync handler): never wait here.
    // The marker rides in the packet batch (size word with the top bit set), in stream order.
    if (pgsAsync() && pgsBatchEnabled())
    {
        std::lock_guard<std::mutex> lock(g_batchMutex);
        const size_t at = g_batch.size();
        const uint32_t marker = kInterpMarker | 8u;
        g_batch.resize(at + 12u);
        std::memcpy(g_batch.data() + at, &marker, 4);
        std::memcpy(g_batch.data() + at + 4u, &value, 8);
        return;
    }
    if (!pgsAsync())
    {
        std::lock_guard<std::mutex> lock(g_pgsMutex);
        if (Pgs *p = pgs())
            interpFrameEnd(*p, value);
    }
}

// The window thread's take without a copy: *pixels is the latest picture in its mapped readback
// buffer, *previous the picture taken last when its buffer is untouched (else null), both readable
// until suikodenPgsReleaseFrame(), which the window calls right after its upload. Same bookkeeping
// as suikodenPgsTakeFrame.
bool suikodenPgsAcquireFrame(const uint8_t *&pixels, const uint8_t *&previous, uint64_t &previousFlip,
                             uint32_t &width, uint32_t &height, uint64_t &serial)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    if (g_frameSerial == serial || !g_framePtr)
        return false;
    static const bool hostLog = [] { const char *v = suikodenSwitch(suikoden_switch::AV_HOST_LOG); return v && v[0] == '1'; }();
    if (hostLog)
        std::fprintf(stderr, "[AVHOST] video %.1f flip %llu\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                     (unsigned long long)g_frameFlip);
    pixels = g_framePtr;
    // (a shared picture is no pixels: the window never compares with one)
    previous = g_takenPtr != g_framePtr && !g_takenShared && !g_frameShared ? g_takenPtr : nullptr;
    previousFlip = g_takenPtrFlip;
    g_pinned[0] = pixels;
    g_pinned[1] = previous;
    g_takenPtr = g_framePtr;
    g_takenShared = g_frameShared;
    g_takenPtrFlip = g_frameFlip;
    width = g_frameWidth;
    height = g_frameHeight;
    serial = g_frameSerial;
    g_takenSerial = g_frameSerial;
    g_takenInterpFrame = g_frameInterpFrame;
    g_takenFirstTick = g_frameFirstTick;
    g_takenFlip.store(g_frameFlip, std::memory_order_relaxed);
    return true;
}

void suikodenPgsReleaseFrame()
{
    {
        std::lock_guard<std::mutex> frameLock(g_frameMutex);
        g_pinned[0] = g_pinned[1] = nullptr;
    }
    g_frameReleased.notify_all();
}

// Pictures in shared GPU memory (runtime/suikoden5_pgs_share.cpp, DEVLOG "Window thread: the picture
// in shared GPU memory"). The window asks for them once it knows its OpenGL context can import
// this Vulkan device's memory; slots switch over as they are reused.
void suikodenPgsShareRequest(bool on)
{
    g_shareWanted.store(on, std::memory_order_release);
}

// The Vulkan device's and driver's UUIDs (to match the OpenGL context's); false without
// external memory support.
bool suikodenPgsShareDevice(uint8_t deviceUuid[16], uint8_t driverUuid[16])
{
    std::lock_guard<std::mutex> lock(g_pgsMutex);
    Pgs *p = g_pgs.get();
    if (!p)
        return false;
    const auto &features = p->device.get_device_features();
    if (!features.supports_external)
        return false;
    std::memcpy(deviceUuid, features.vk11_props.deviceUUID, 16);
    std::memcpy(driverUuid, features.vk11_props.driverUUID, 16);
    return true;
}

// For a picture suikodenPgsAcquireFrame returned (still pinned): true when it is a shared slot,
// with its exported memory. The window imports each (slot, generation) once.
bool suikodenPgsSharedFrame(const uint8_t *pixels, void *&handle, uint64_t &allocSize, uint32_t &slotIndex,
                            uint32_t &generation)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    Pgs *p = g_pgs.get();
    if (!p || !pixels || (pixels != g_pinned[0] && pixels != g_pinned[1]))
        return false;
    for (uint32_t i = 0; i < 4u; ++i)
    {
        const auto &slot = p->ring[i];
        if (pixels != reinterpret_cast<const uint8_t *>(&slot))
            continue;
        if (!slot.shared)
            return false;
        handle = slot.handle;
        allocSize = slot.allocSize;
        slotIndex = i;
        generation = slot.generation;
        return true;
    }
    return false;
}

// The in-between picture to show after the picture suikodenPgsTakeFrame returned last (frame
// interpolation). False while it is not drawn and read back yet: the window asks again on
// each refresh of that picture.
// Static 2D cells of the in-between picture last taken (window thread).
namespace { uint64_t g_takenMidCells[18] = {}; }
void suikodenPgsMidStaticCells(uint64_t *out)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    std::memcpy(out, g_takenMidCells, sizeof(g_takenMidCells));
}

bool suikodenPgsTakeMid(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, int index, int &count)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    if (g_takenInterpFrame == 0u || !g_interp.device2)
        return false;
    for (MidSlot &m : g_interp.mids)
        if (m.ready && m.frame == g_takenInterpFrame + 1u)
            count = m.count; // how many this frame has, even when the one asked for is not there
    for (MidSlot &m : g_interp.mids)
        if (m.ready && m.frame == g_takenInterpFrame + 1u && m.index == index)
        {
            if (m.fence && !m.fence->wait_timeout(0))
                return false;
            const auto *src = static_cast<const uint8_t *>(g_interp.device2->map_host_buffer(*m.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            rgba.assign(src, src + size_t(m.width) * m.height * 4u);
            width = m.width;
            height = m.height;
            std::memcpy(g_takenMidCells, m.staticCells, sizeof(g_takenMidCells));
            return true;
        }
    return false;
}

// The size the window draws the whole game picture at: larger in-between pictures are shrunk to
// it on the GPU before the copy (interpPublish).
void suikodenPgsSetMidTarget(uint32_t width, uint32_t height)
{
    g_midTargetW.store(width, std::memory_order_relaxed);
    g_midTargetH.store(height, std::memory_order_relaxed);
}

// Whether in-between picture index of the frame after the taken one is read back (log only).
bool suikodenPgsMidReady(int index)
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    if (g_takenInterpFrame == 0u || !g_interp.device2)
        return false;
    for (MidSlot &m : g_interp.mids)
        if (m.ready && m.frame == g_takenInterpFrame + 1u && m.index == index)
            return !m.fence || m.fence->wait_timeout(0);
    return false;
}

// VBlanks between the frame the window took and the next one (both frame ends, GS stream order):
// the span of game time the in-between pictures after it cover. 0 while unknown.
int suikodenPgsMidSpan()
{
    uint64_t taken;
    {
        std::lock_guard<std::mutex> frameLock(g_frameMutex);
        taken = g_takenInterpFrame;
    }
    if (taken == 0u)
        return 0;
    const auto tickOf = [](uint64_t id, uint64_t &tick) {
        if (g_frameEndId[id % kFrameTicks].load(std::memory_order_acquire) != id)
            return false;
        tick = g_frameEndTick[id % kFrameTicks].load(std::memory_order_relaxed);
        return g_frameEndId[id % kFrameTicks].load(std::memory_order_acquire) == id;
    };
    uint64_t a = 0, b = 0;
    if (!tickOf(taken, a) || !tickOf(taken + 1u, b) || b <= a || b - a > 60u)
        return 0;
    return int(b - a);
}

// VBlank at which the game frame the window took was first shown (SUIKODEN_SHOW_TIMES).
uint64_t suikodenPgsTakenTick()
{
    std::lock_guard<std::mutex> frameLock(g_frameMutex);
    return g_takenFirstTick;
}

// Window toggle of frame interpolation (runtime/suikoden5_framegen.cpp).
void suikodenPgsSetInterpolation(bool on)
{
    g_interpWanted.store(on, std::memory_order_release);
}

// In-between pictures per game frame the window can show (its refresh rate over the frame rate,
// minus one): 1 at 120/144 Hz, 3 at 240 Hz.
void suikodenPgsSetInterpolationCount(int count)
{
    g_interpWantedMids.store(std::clamp(count, 1, 3), std::memory_order_relaxed);
}

// Game frame (flip count) of the picture last returned by suikodenPgsTakeFrame (frame
// generation, runtime/suikoden5_framegen.cpp).
uint64_t suikodenPgsTakenFlip()
{
    return g_takenFlip.load(std::memory_order_relaxed);
}

// ---- HD texture replacement (DEVLOG "HD textures") ----------------------------------------
//
// A PCSX2 replacement pack (default %LOCALAPPDATA%\Falena-Reborn\textures\SLUS-21291\replacements,
// SUIKODEN_HD_TEXTURES=DIR elsewhere, =0 off) names each file after PCSX2's texture key:
// <TEX0Hash>[-<CLUTHash>]-<bits>.dds. paraLLEl-GS calls suikodenPgsReplacement() before it
// decodes a texture into its cache (build copy of gs_interface.cpp, tools/cmake/parallel-gs.cmake);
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
        std::unordered_map<HdKey, Vulkan::ImageHandle, HdKeyHash> images2; // the interpolation thread's device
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
        const char *log = suikodenSwitch(suikoden_switch::HD_LOG);
        g_hd.log = log && log[0] == '1';
        std::filesystem::path dir;
        const char *env = suikodenSwitch(suikoden_switch::HD_TEXTURES);
        if (env && env[0] == '0' && env[1] == 0)
            return;
        if (env && env[0])
            dir = env;
        else if (const auto data = suikodenDataDir(); !data.empty())
            dir = data / "textures" / "SLUS-21291" / "replacements";
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec))
            return;
        size_t skipped = 0, portraits = 0;
        // UI/Widescreen_portraits: portraits pre-squeezed for PCSX2's widescreen patch; our
        // widescreen HUD pass already narrows 2D to 4:3 (runtime/suikoden5_widescreen_hud.cpp),
        // so used as they are they would be squeezed twice. Since 2026-11-25 they are used,
        // unsqueezed when loaded (hdUnsqueeze);
        // SUIKODEN_HD_WIDESCREEN_PORTRAITS=0 skips them (original portraits).
        const char *wsp = suikodenSwitch(suikoden_switch::HD_WIDESCREEN_PORTRAITS);
        const bool keepPortraits = !(wsp && wsp[0] == '0');
        // The pack's font (TEX0 hashes below, every palette): at the old 1280x896 output its
        // 1-texel strokes came out thinner and fainter than the game's own font (DEVLOG "HD
        // textures"); at the 4x output (2560x1792) they are close (hdfont0-1455/1-1456), and it is
        // the default since 2026-11-25 (user decision). SUIKODEN_HD_FONT=0 keeps the game's font.
        const char *font = suikodenSwitch(suikoden_switch::HD_FONT);
        const bool keepFont = !(font && font[0] == '0');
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
            // SUIKODEN_HD_SKIP=HASH[,HASH...] (TEX0 hashes, hex) leaves pack files out, to find which
            // one causes a problem (bisection, DEVLOG "Black floor at the end of the audience"). The
            // palace floor files once skipped here were textures the game renders into: paraLLEl-GS
            // no longer asks for a replacement there (tools/cmake/parallel-gs.cmake).
            static const std::vector<uint64_t> skipList = [] {
                std::vector<uint64_t> v;
                if (const char *e = suikodenSwitch(suikoden_switch::HD_SKIP); e[0])
                    for (const char *q = e; *q;)
                    {
                        char *end = nullptr;
                        const uint64_t x = std::strtoull(q, &end, 16);
                        if (end == q)
                            break;
                        v.push_back(x);
                        q = *end == ',' ? end + 1 : end;
                    }
                return v;
            }();
            if (std::find(skipList.begin(), skipList.end(), key.tex) != skipList.end())
            {
                ++skipped;
                continue;
            }
            if (!keepFont && (key.tex == 0xd2e41745c8547fa8ull || key.tex == 0xeee4ff343ceb3219ull))
            {
                ++fonts;
                continue;
            }
            g_hd.files.emplace(key, path);
            g_hd.bits.insert(key.bits);
        }
        // The pack was made on the US disc. The European disc's font (COMMON/L_FNT.ROM, two 4-bit
        // 256x256 pages) has every glyph in the same cell, a few pixels retouched in 55 of them,
        // and another palette, so its keys differ; they take the US pages' files (DEVLOG "HD
        // texture pack on the European disc"). Every other texture matches by its own key.
        if constexpr (!s5disc::kUs)
        {
            struct Alias { HdKey disc, us; };
            static const Alias kAliases[] = {
                {{0x29dc306129d2f41cull, 0x3d95a437cd721a9eull, 0x2214u}, {0xeee4ff343ceb3219ull, 0xa5afe48bc10e5f03ull, 0x2214u}},
                {{0xad045cef7678a557ull, 0x3d95a437cd721a9eull, 0x2214u}, {0xd2e41745c8547fa8ull, 0xa5afe48bc10e5f03ull, 0x2214u}},
            };
            for (const Alias &a : kAliases)
                if (const auto us = g_hd.files.find(a.us); us != g_hd.files.end())
                    g_hd.files.emplace(a.disc, us->second);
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

    // The pack's UI/Widescreen_portraits are its HD portraits squeezed to 75% width against the
    // left edge, for PCSX2's widescreen patch, which stretches all 2D by 4/3. We do not stretch
    // 2D (our widescreen mode keeps it in a centred 4:3 layer), so the left 75% of the image is
    // blitted, stretched, into an uncompressed image of the same size (wsp-ws-1458, wsp-43-1459:
    // squeezed portraits). Empty handle when the format cannot be blitted.
    Vulkan::ImageHandle hdUnsqueeze(Vulkan::Device &device, const Vulkan::ImageHandle &src)
    {
        if (!src)
            return {};
        const VkFormat srcFormat = src->get_format();
        if (!device.image_format_is_supported(srcFormat, VK_FORMAT_FEATURE_2_BLIT_SRC_BIT) ||
            !device.image_format_is_supported(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_FEATURE_2_BLIT_DST_BIT))
            return {};
        const uint32_t w = src->get_width(), h = src->get_height();
        Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(w, h, VK_FORMAT_B8G8R8A8_UNORM);
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        Vulkan::ImageHandle dst = device.create_image(info);
        if (!dst)
            return {};
        auto cmd = device.request_command_buffer();
        cmd->image_barrier(*src, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        cmd->image_barrier(*dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        cmd->blit_image(*dst, *src, {0, 0, 0}, {int32_t(w), int32_t(h), 1}, {0, 0, 0}, {int32_t(w * 3u / 4u), int32_t(h), 1}, 0, 0);
        cmd->image_barrier(*dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        device.submit(cmd);
        return dst;
    }
}

// CBP and CSM of the texture being set up (paraLLEl-GS clears them in its descriptor).
thread_local uint32_t g_suikodenPgsTexCbp = 0, g_suikodenPgsTexCsm = 0;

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
            !suikodenMovieHdActive() || t_hdVram)
            return {}; // not on the interpolation thread (the movie lookup tracks frames)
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

// Textures whose last lookup had an HD replacement, for the 2D pass
// (runtime/suikoden5_widescreen_hud.cpp: replaced flat 2D is drawn per sample). Keyed by TBP,
// PSM, TW and TH, not by TBP alone: streamed 3D textures without a replacement share the
// font's and the portraits' addresses, and each of their lookups had switched the per-sample
// drawing of the font off until its next lookup (pixelated text "at times", DEVLOG
// "HD 2D detail: keyed by texture").
namespace
{
    std::mutex g_hdReplacedMutex;
    std::unordered_map<uint64_t, bool> g_hdReplaced;
    uint64_t hdReplacedKey(uint64_t tex0)
    {
        // TBP0 (0-13), PSM (20-25), TW (26-29), TH (30-33). Not CBP: paraLLEl-GS's descriptor
        // does not keep the game's CBP (it caches palettes separately), so the keys never met.
        return tex0 & ((0x3FFFull) | (0x3Full << 20) | (0xFull << 26) | (0xFull << 30));
    }
}
bool suikodenHdReplacedTex(uint64_t tex0)
{
    std::lock_guard<std::mutex> lock(g_hdReplacedMutex);
    const auto it = g_hdReplaced.find(hdReplacedKey(tex0));
    return it != g_hdReplaced.end() && it->second;
}
namespace
{
    void markReplacedTex(uint64_t tex0, bool replaced)
    {
        std::lock_guard<std::mutex> lock(g_hdReplacedMutex);
        g_hdReplaced[hdReplacedKey(tex0)] = replaced;
    }
}

Vulkan::ImageHandle suikodenPgsReplacement(const ParallelGS::TextureDescriptor &desc)
{
    // Called from the GS worker and from the interpolation thread (its own CPU VRAM copy).
    static std::mutex hdMutex;
    std::lock_guard<std::mutex> hdLock(hdMutex);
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
    const uint8_t *vram = t_hdVram ? t_hdVram : suikodenGsDrainedVram(g_gsPointer);
    if (!vram || !hdTextureHash(vram, uint32_t(t.TBP0), uint32_t(t.TBW), psm, 1u << tw, 1u << th, key.tex))
        return {};
    if ((psm == kPsmt8 || psm == kPsmt4) &&
        !hdClutHash(vram, g_suikodenPgsTexCbp, uint32_t(t.CPSM), g_suikodenPgsTexCsm, psm, key.clut))
        return {};
    // Screen shading "Original": the pack's two shading gradients (the light from the top, the shade
    // from the bottom; the capital's maps, every scene checked: hdtr-bridge, hdtrace-front,
    // lay-hdon-shon) are not used.
    static constexpr uint64_t kHdShadingFiles[2] = {0xfeb6b27d1ada0237ull, 0x422b0212ba62bb91ull};
    if (g_screenShading.load(std::memory_order_relaxed) == 1 && (key.tex == kHdShadingFiles[0] || key.tex == kHdShadingFiles[1]))
    {
        markReplacedTex(desc.tex0.bits, false);
        return {};
    }
    ++g_hd.hashed;
    // Images belong to the device of the instance asking (the interpolation thread has its own).
    const bool second = t_hdVram != nullptr && g_interp.device2;
    auto &images = second ? g_hd.images2 : g_hd.images;
    Vulkan::Device &device = second ? *g_interp.device2 : g_pgs->device;
    auto cached = images.find(key);
    if (cached == images.end())
    {
        const auto file = g_hd.files.find(key);
        if (file == g_hd.files.end())
        {
            if (g_hd.log && g_hd.missed.insert(key).second)
                std::fprintf(stderr, "[HD] miss %016llx-%016llx-%08x TBP %04x TBW %u CBP %04x CSA %u\n", (unsigned long long)key.tex,
                             (unsigned long long)key.clut, key.bits, uint32_t(t.TBP0), uint32_t(t.TBW), g_suikodenPgsTexCbp, uint32_t(t.CSA));
            markReplacedTex(desc.tex0.bits, false);
            return {};
        }
        // The pack's title logo gets the edition subtitle (runtime/suikoden5_title_logo.cpp).
        Vulkan::ImageHandle image;
        std::vector<uint8_t> titleLogo;
        uint32_t titleW = 0, titleH = 0;
        if (suikodenTitleLogoImage(file->second, titleLogo, titleW, titleH))
        {
            Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(titleW, titleH, VK_FORMAT_B8G8R8A8_UNORM);
            Vulkan::ImageInitialData initial = {titleLogo.data(), 0, 0};
            image = device.create_image(info, &initial);
        }
        else
            image = hdLoadDds(device, file->second);
        if (image && file->second.string().find("Widescreen_portraits") != std::string::npos)
        {
            Vulkan::ImageHandle wide = hdUnsqueeze(device, image);
            if (!second && !wide)
                std::fprintf(stderr, "[HD] cannot unsqueeze %s: original portrait kept\n", file->second.filename().string().c_str());
            image = wide;
        }
        ++g_hd.loaded;
        if (!second)
            std::fprintf(stderr, "[HD] %s %s (%ux%u texture)\n", image ? "loaded" : "FAILED to load",
                         file->second.filename().string().c_str(), 1u << tw, 1u << th);
        cached = images.emplace(key, image).first;
    }
    if (cached->second)
    {
        ++g_hd.used;
        if (g_hd.log)
            std::fprintf(stderr, "[HD] use %016llx-%016llx-%08x TBP %04x\n", (unsigned long long)key.tex,
                         (unsigned long long)key.clut, key.bits, uint32_t(t.TBP0));
    }
    markReplacedTex(desc.tex0.bits, bool(cached->second));
    // SUIKODEN_HD_TRACE=1 (probe.sh --free sets it): one line whenever the replacement used at a
    // TBP changes, with the game frame, so a wrong texture seen in play can be traced to the
    // moment and the file it came from (DEVLOG "Queen's face: the Prince's outfit").
    static const bool trace = [] { const char *v = suikodenSwitch(suikoden_switch::HD_TRACE); return v && v[0] == '1'; }();
    if (trace && cached->second && !second)
    {
        static std::unordered_map<uint32_t, HdKey> lastAt;
        auto it = lastAt.find(uint32_t(t.TBP0));
        if (it == lastAt.end() || !(it->second == key))
        {
            lastAt[uint32_t(t.TBP0)] = key;
            const auto file = g_hd.files.find(key);
            std::fprintf(stderr, "[HDTRACE] flip %llu TBP %04x TBW %u %ux%u psm %02x CBP %04x -> %s\n",
                         (unsigned long long)g_suikodenFlipCount.load(std::memory_order_relaxed), uint32_t(t.TBP0),
                         uint32_t(t.TBW), 1u << tw, 1u << th, psm, g_suikodenPgsTexCbp,
                         file != g_hd.files.end() ? file->second.filename().string().c_str() : "?");
        }
    }
    return cached->second;
}
