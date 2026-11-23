// Host playback of the SPU2 model's output (SUIKODEN_SPU2=1; SUIKODEN_AUDIO=0 keeps the
// device closed; SUIKODEN_AUDIO_DUMP=FILE also writes the raw samples). The IOP emulator hands interleaved stereo 16-bit samples at 48 kHz to
// g_suikodenAudioSink (runtime/suikoden5_spu2_glue.cpp) in bursts, at the emulated
// machine's pace; a raylib audio stream pulls them steadily. The ring keeps at most
// ~250 ms: when the machine runs ahead (--speed N) the oldest samples are dropped, when
// it falls behind the stream plays silence.
#include "raylib.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "ps2_runtime.h"
#include "game_overrides.h"

extern void (*g_suikodenAudioSink)(const int16_t *samples, size_t frames);
namespace ps2x::iop::detail
{
    bool suikodenSpu2Enabled();
}

namespace
{
    constexpr unsigned kRate = 48000u;
    constexpr size_t kCapacityFrames = kRate / 2u;   // ring size
    constexpr size_t kMaxQueuedFrames = kRate / 4u;  // latency cap

    std::mutex g_mutex;
    std::vector<int16_t> g_ring(kCapacityFrames * 2u);
    size_t g_read = 0, g_count = 0; // in frames
    uint64_t g_underruns = 0, g_dropped = 0;
    std::atomic<bool> g_started{false};
    AudioStream g_stream{};

    void pull(void *buffer, unsigned int frames)
    {
        auto *out = static_cast<int16_t *>(buffer);
        std::lock_guard<std::mutex> lock(g_mutex);
        const size_t take = std::min<size_t>(frames, g_count);
        for (size_t i = 0; i < take; ++i)
        {
            const size_t at = (g_read + i) % kCapacityFrames;
            out[i * 2u] = g_ring[at * 2u];
            out[i * 2u + 1u] = g_ring[at * 2u + 1u];
        }
        g_read = (g_read + take) % kCapacityFrames;
        g_count -= take;
        if (take < frames)
        {
            std::memset(out + take * 2u, 0, (frames - take) * 2u * sizeof(int16_t));
            ++g_underruns;
        }
    }

    void start()
    {
        // The runtime opens the device at startup (ps2_runtime.cpp). A second
        // InitAudioDevice replaces the running miniaudio device under its worker
        // thread, which then crashes in ma_device_stop__wasapi (spu2-stall-604).
        if (!IsAudioDeviceReady())
            InitAudioDevice();
        if (!IsAudioDeviceReady())
        {
            std::fprintf(stderr, "[AUDIO] no audio device\n");
            return;
        }
        SetAudioStreamBufferSizeDefault(1024);
        g_stream = LoadAudioStream(kRate, 16, 2);
        SetAudioStreamCallback(g_stream, pull);
        PlayAudioStream(g_stream);
        std::fprintf(stderr, "[AUDIO] playing the SPU2 output at %u Hz\n", kRate);
    }

    FILE *g_dump = nullptr; // SUIKODEN_AUDIO_DUMP=FILE: raw 48 kHz stereo s16le

    void sink(const int16_t *samples, size_t frames)
    {
        if (!g_started.exchange(true))
        {
            static const char *audio = std::getenv("SUIKODEN_AUDIO");
            if (!(audio && audio[0] == '0'))
                start();
        }
        if (g_dump)
        {
            std::fwrite(samples, sizeof(int16_t), frames * 2u, g_dump);
            std::fflush(g_dump);
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        for (size_t i = 0; i < frames; ++i)
        {
            if (g_count == kCapacityFrames)
            {
                g_read = (g_read + 1u) % kCapacityFrames;
                --g_count;
                ++g_dropped;
            }
            const size_t at = (g_read + g_count) % kCapacityFrames;
            g_ring[at * 2u] = samples[i * 2u];
            g_ring[at * 2u + 1u] = samples[i * 2u + 1u];
            ++g_count;
        }
        while (g_count > kMaxQueuedFrames)
        {
            g_read = (g_read + 1u) % kCapacityFrames;
            --g_count;
            ++g_dropped;
        }
    }

    void applyAudio(PS2Runtime &)
    {
        if (!ps2x::iop::detail::suikodenSpu2Enabled())
            return;
        if (const char *dump = std::getenv("SUIKODEN_AUDIO_DUMP"); dump && dump[0])
            g_dump = std::fopen(dump, "wb");
        g_suikodenAudioSink = sink; // SUIKODEN_AUDIO=0: dump only, no device
    }
}

PS2_REGISTER_GAME_OVERRIDE("Suikoden V (SLUS-21291) SPU2 host playback",
                           "SLUS_212.91", 0x00100008u, 0u, &applyAudio)
