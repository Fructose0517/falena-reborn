// SPU2 emulation (opt-in, SUIKODEN_SPU2=1; DEVLOG "Sound: SPU2 model"). The model
// is the transformers-armada-recomp port's IopSpu2 (third_party/.../spu2, GPL-3.0).
// Its instance lives in the IOP emulator's Impl (tools/cmake/spu2.cmake); the IOP memory
// build copy reaches it through these globals, so no IOP header changes layout.
#include "iop_spu2.h"

#include <cstdlib>

namespace ps2x::iop::detail
{
    IopSpu2 *g_suikodenSpu2 = nullptr;              // set by the emulator when enabled
    const uint64_t *g_suikodenSpu2Cycle = nullptr;  // the IOP clock (Impl::totalCycles)

    bool suikodenSpu2Enabled()
    {
        static const bool enabled = [] { const char *v = std::getenv("SUIKODEN_SPU2"); return v && v[0] == '1'; }();
        return enabled;
    }
}

// Host playback (runtime/suikoden5_audio.cpp): interleaved stereo 16-bit at 48 kHz.
void (*g_suikodenAudioSink)(const int16_t *samples, size_t frames) = nullptr;
