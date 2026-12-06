// Host playback of the SPU2 model's output (on by default, SUIKODEN_SPU2=0 off; SUIKODEN_AUDIO=0 keeps the
// device closed; SUIKODEN_AUDIO_DUMP=FILE also writes the raw samples). The IOP emulator hands interleaved stereo 16-bit samples at 48 kHz to
// g_suikodenAudioSink (runtime/suikoden5_spu2_glue.cpp) in bursts, at the emulated
// machine's pace; a raylib audio stream pulls them steadily.
//
// Latency (DEVLOG "Sound: output latency"): the machine produces ~1.5% more than 48,000
// samples per host second, so a plain FIFO filled up to its cap and every sound played
// ~250 ms behind the picture (voices late against mouths and text in the boat scene). The
// pull side now resamples with linear interpolation at a ratio steered (PI control) to
// keep about SUIKODEN_AUDIO_LATENCY_MS (default 60) queued. The ratio stays within +-0.5%
// (inaudible): a +-4% range changed pitch and tempo audibly when the game slowed down and
// caught up (user report, boat scene start). Larger deviations are handled as before:
// beyond 3x the target (catch-up after a stall, --speed N) the oldest samples are dropped
// back to the target; when the machine falls behind, the stream plays silence.
//
// De-click (DEVLOG "Sound: clicks at underruns and drops"): every break in the stream (an
// underrun, samples dropped on overflow, the end of fast-forward) is bridged by a 2 ms
// crossfade from the last sample played, instead of a step that is heard as a click.
// SUIKODEN_AUDIO_OUT_DUMP=FILE writes what the device plays (raw 48 kHz stereo s16le).
#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "ps2_runtime.h"
#include "game_overrides.h"

extern void (*g_suikodenAudioSink)(const int16_t *samples, size_t frames);
extern std::atomic<uint64_t> g_suikodenFlipCount; // tools/cmake/runtime-integration.cmake
namespace ps2x::iop::detail
{
    bool suikodenSpu2Enabled();
}

bool suikodenFastForwarding(); // runtime/suikoden5_turbo.cpp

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

    size_t targetFrames()
    {
        static const size_t target = [] {
            const char *v = suikodenSwitch(suikoden_switch::AUDIO_LATENCY_MS);
            const double ms = v && v[0] ? std::atof(v) : 60.0;
            return size_t(std::clamp(ms, 5.0, 200.0) * kRate / 1000.0);
        }();
        return target;
    }

    double g_frac = 0.0;     // position between g_read and the next frame
    double g_integral = 0.0; // PI controller state (the steady rate mismatch)
    double g_ratio = 1.0;    // input frames consumed per output frame
    uint64_t g_readIndex = 0; // index (in produced frames) of the next frame the device takes

    // De-click state (pull side, under g_mutex).
    constexpr int kFadeFrames = 96;   // 2 ms
    float g_lastOut[2] = {0.0f, 0.0f}; // last frame handed to the device
    float g_fadeFrom[2] = {0.0f, 0.0f};
    int g_fadeLeft = 0;                // frames of the current crossfade still to play
    bool g_jump = false;               // the sink dropped samples since the last pull
    bool g_starved = false;            // the last frame played was an underrun (or fast-forward)
    uint64_t g_declicks = 0;
    FILE *g_outDump = nullptr;         // SUIKODEN_AUDIO_OUT_DUMP

    void startFade()
    {
        static const bool off = [] { const char *v = suikodenSwitch(suikoden_switch::AUDIO_DECLICK); return v && v[0] == '0'; }();
        if (off)
            return;
        g_fadeFrom[0] = g_lastOut[0];
        g_fadeFrom[1] = g_lastOut[1];
        g_fadeLeft = kFadeFrames;
        ++g_declicks;
    }

    // One output frame: the stream's frame (or silence), crossfaded from the last one played
    // while a fade runs.
    void emit(int16_t *out, float l, float r)
    {
        if (g_fadeLeft > 0)
        {
            const float w = 1.0f - float(g_fadeLeft) / float(kFadeFrames + 1);
            l = g_fadeFrom[0] + (l - g_fadeFrom[0]) * w;
            r = g_fadeFrom[1] + (r - g_fadeFrom[1]) * w;
            --g_fadeLeft;
        }
        g_lastOut[0] = l;
        g_lastOut[1] = r;
        out[0] = int16_t(std::clamp(std::lround(l), -32768l, 32767l));
        out[1] = int16_t(std::clamp(std::lround(r), -32768l, 32767l));
    }

    void pull(void *buffer, unsigned int frames)
    {
        auto *out = static_cast<int16_t *>(buffer);
        std::lock_guard<std::mutex> lock(g_mutex);
        // Fast-forward / cutscene skip (runtime/suikoden5_turbo.cpp): silence, and the queue
        // kept at its target so normal-speed sound resumes without a backlog.
        if (suikodenFastForwarding())
        {
            if (!g_starved)
            {
                startFade(); // fade out to the silence below
                g_starved = true;
            }
            for (unsigned int k = 0; k < frames; ++k)
                emit(out + size_t(k) * 2u, 0.0f, 0.0f);
            const size_t keep = targetFrames();
            if (g_count > keep)
            {
                const size_t drop = g_count - keep;
                g_read = (g_read + drop) % kCapacityFrames;
                g_count = keep;
                g_readIndex += drop;
            }
            return;
        }
        const double target = double(targetFrames());
        const double err = (double(g_count) - target) / target;
        g_integral = std::clamp(g_integral + err * 0.0001, -0.004, 0.004);
        g_ratio = 1.0 + std::clamp(0.002 * err + g_integral, -0.005, 0.005);
        if (g_jump && g_count >= 2u)
        {
            startFade(); // samples were dropped: bridge the jump
            g_jump = false;
        }
        if (g_starved && g_count >= 2u)
        {
            startFade(); // sound resumes after silence
            g_starved = false;
        }
        size_t i = 0;
        for (; i < frames && g_count >= 2u; ++i)
        {
            const size_t a = g_read, b = (g_read + 1u) % kCapacityFrames;
            const double f = g_frac;
            emit(out + i * 2u, float(g_ring[a * 2u] * (1.0 - f) + g_ring[b * 2u] * f),
                 float(g_ring[a * 2u + 1u] * (1.0 - f) + g_ring[b * 2u + 1u] * f));
            g_frac += g_ratio;
            const size_t step = std::min<size_t>(size_t(g_frac), g_count - 1u);
            g_frac -= double(step);
            g_read = (g_read + step) % kCapacityFrames;
            g_count -= step;
            g_readIndex += step;
        }
        // SUIKODEN_AV_HOST_LOG=1: host time and the produced-sample index being played, every
        // ~100 ms (with <dump>.sync, the game frame whose sound reaches the device).
        static const bool hostLog = [] { const char *v = suikodenSwitch(suikoden_switch::AV_HOST_LOG); return v && v[0] == '1'; }();
        if (hostLog)
        {
            static uint64_t lastLogged = 0;
            if (g_readIndex - lastLogged >= kRate / 10u)
            {
                lastLogged = g_readIndex;
                std::fprintf(stderr, "[AVHOST] audio %.1f sample %llu queued %zu\n",
                             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                             (unsigned long long)g_readIndex, g_count);
            }
        }
        if (i < frames)
        {
            if (!g_starved)
            {
                startFade(); // fade to silence instead of stopping on a step
                g_starved = true;
            }
            for (; i < frames; ++i)
                emit(out + i * 2u, 0.0f, 0.0f);
            ++g_underruns;
        }
        if (g_outDump)
            std::fwrite(out, sizeof(int16_t), size_t(frames) * 2u, g_outDump);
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
    FILE *g_sync = nullptr; // FILE.sync beside it
    uint64_t g_dumped = 0;

    void sink(const int16_t *samples, size_t frames)
    {
        if (!g_started.exchange(true))
        {
            static const char *audio = suikodenSwitch(suikoden_switch::AUDIO);
            if (!(audio && audio[0] == '0'))
                start();
        }
        if (g_dump)
        {
            std::fwrite(samples, sizeof(int16_t), frames * 2u, g_dump);
            std::fflush(g_dump);
            // <dump>.sync: "SAMPLES FLIPS" before each burst, so the dump lines up with the
            // game's frame clock (pad.txt presses, captures).
            if (g_sync)
            {
                std::fprintf(g_sync, "%llu %llu\n", (unsigned long long)g_dumped,
                             (unsigned long long)g_suikodenFlipCount.load(std::memory_order_relaxed));
                std::fflush(g_sync);
            }
            g_dumped += frames;
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        for (size_t i = 0; i < frames; ++i)
        {
            if (g_count == kCapacityFrames)
            {
                g_read = (g_read + 1u) % kCapacityFrames;
                --g_count;
                ++g_dropped;
                ++g_readIndex;
                g_jump = true;
            }
            const size_t at = (g_read + g_count) % kCapacityFrames;
            g_ring[at * 2u] = samples[i * 2u];
            g_ring[at * 2u + 1u] = samples[i * 2u + 1u];
            ++g_count;
        }
        if (g_count > 3u * targetFrames())
            while (g_count > targetFrames())
            {
                g_read = (g_read + 1u) % kCapacityFrames;
                --g_count;
                ++g_dropped;
                ++g_readIndex;
                g_jump = true;
            }
        while (g_count > kMaxQueuedFrames)
        {
            g_read = (g_read + 1u) % kCapacityFrames;
            --g_count;
            ++g_dropped;
            ++g_readIndex;
            g_jump = true;
        }
        // SUIKODEN_AUDIO_STATS=1: once per host second, how much sound waits in the ring
        // (min/avg/max ms after each burst), underruns and dropped frames.
        static const bool stats = [] { const char *v = suikodenSwitch(suikoden_switch::AUDIO_STATS); return v && v[0] == '1'; }();
        if (stats)
        {
            static auto last = std::chrono::steady_clock::now();
            static size_t minQ = ~size_t(0), maxQ = 0, sumQ = 0, n = 0, produced = 0;
            static uint64_t lastUnder = 0, lastDropped = 0;
            minQ = std::min(minQ, g_count);
            maxQ = std::max(maxQ, g_count);
            sumQ += g_count;
            ++n;
            produced += frames;
            const auto now = std::chrono::steady_clock::now();
            const double secs = std::chrono::duration<double>(now - last).count();
            if (secs >= 1.0)
            {
                std::fprintf(stderr, "[AUDIOQ] queued ms min %.0f avg %.0f max %.0f | produced %.0f Hz | ratio %.4f | underruns %llu dropped %llu | declicks %llu\n",
                             minQ * 1000.0 / kRate, (sumQ / double(n)) * 1000.0 / kRate, maxQ * 1000.0 / kRate,
                             produced / secs, g_ratio, (unsigned long long)(g_underruns - lastUnder),
                             (unsigned long long)(g_dropped - lastDropped), (unsigned long long)g_declicks);
                last = now;
                minQ = ~size_t(0), maxQ = 0, sumQ = 0, n = 0, produced = 0;
                lastUnder = g_underruns, lastDropped = g_dropped;
            }
        }
    }

    void applyAudio(PS2Runtime &)
    {
        if (!ps2x::iop::detail::suikodenSpu2Enabled())
            return;
        if (const char *dump = suikodenSwitch(suikoden_switch::AUDIO_DUMP); dump && dump[0])
        {
            g_dump = std::fopen(dump, "wb");
            g_sync = std::fopen((std::string(dump) + ".sync").c_str(), "w");
        }
        if (const char *dump = suikodenSwitch(suikoden_switch::AUDIO_OUT_DUMP); dump && dump[0])
            g_outDump = std::fopen(dump, "wb");
        g_suikodenAudioSink = sink; // SUIKODEN_AUDIO=0: dump only, no device
    }
}

PS2_REGISTER_GAME_OVERRIDE("Suikoden V (SLUS-21291) SPU2 host playback",
                           s5disc::kBootElf, s5disc::A(0x00100008u), 0u, &applyAudio)
