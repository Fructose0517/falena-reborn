// Save-state appendix of the libpad stubs (tools/savestate.cmake). The game reads
// its pad through libpad2 overrides (runtime/suikoden5_overrides.cpp); these ports
// are kept for completeness.
#include "state_stream.h"
void suikodenSsPad(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    std::lock_guard<std::mutex> lock(g_padStateMutex);
    if (out)
        out->pod(g_padPorts);
    else
        in->pod(g_padPorts);
}
