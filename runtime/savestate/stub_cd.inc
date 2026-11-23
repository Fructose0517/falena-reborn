// Save-state appendix of the CD stubs (tools/savestate.cmake).
#include "state_stream.h"
void suikodenSsCd(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    if (out)
        out->pod(g_cdStreamTiming);
    else
        in->pod(g_cdStreamTiming);
}
