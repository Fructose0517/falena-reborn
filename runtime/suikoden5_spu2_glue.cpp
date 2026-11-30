// SPU2 emulation (default; SUIKODEN_SPU2=0 off; DEVLOG "Sound: SPU2 model"). The model
// is the transformers-armada-recomp port's SuikodenSpu2 (third_party/.../spu2, GPL-3.0).
// Its instance lives in the IOP emulator's Impl (tools/cmake/spu2.cmake); the IOP memory
// build copy reaches it through these globals, so no IOP header changes layout.
#include "suikoden5_switch.h"
#include "suikoden_spu2.h"

#include <cstdlib>

namespace ps2x::iop::detail
{
    SuikodenSpu2 *g_suikodenSpu2 = nullptr;              // set by the emulator when enabled
    const uint64_t *g_suikodenSpu2Cycle = nullptr;  // the IOP clock (Impl::totalCycles)

    bool suikodenSpu2Enabled()
    {
        // On by default (2026-11-28: players had no sound, only tools/probe.sh set it);
        // SUIKODEN_SPU2=0 keeps the silent HLE stubs.
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::SPU2); return !(v && v[0] == '0'); }();
        return enabled;
    }
}

// Host playback (runtime/suikoden5_audio.cpp): interleaved stereo 16-bit at 48 kHz.
void (*g_suikodenAudioSink)(const int16_t *samples, size_t frames) = nullptr;
