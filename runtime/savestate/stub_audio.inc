// Save-state appendix of the libsd stubs (tools/savestate.cmake).
#include "state_stream.h"
void suikodenSsAudio(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    std::lock_guard<std::mutex> lock(g_audio_stub_mutex);
    if (out)
        out->pod(g_audio_stub_state);
    else
        in->pod(g_audio_stub_state);
}
