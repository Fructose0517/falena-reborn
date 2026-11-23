// Save-state appendix of the DMA stubs (tools/savestate.cmake).
#include "state_stream.h"
void suikodenSsDma(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    if (out)
        out->pod(g_dmaCurrentEnv);
    else
        in->pod(g_dmaCurrentEnv);
}
