// Save-state appendix of the SIF stubs (tools/savestate.cmake).
#include "state_stream.h"
void suikodenSsSif(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    if (out)
    {
        out->u32(g_nextSifDmaTransferId);
        out->podMap(g_sifRegs);
        out->podMap(g_sifSregs);
        out->podMap(g_sifCmdHandlers);
        out->u32(g_sifCmdBuffer);
        out->u32(g_sifSysCmdBuffer);
        out->boolean(g_sifCmdInitialized);
    }
    else
    {
        g_nextSifDmaTransferId = in->u32();
        in->podMap(g_sifRegs);
        in->podMap(g_sifSregs);
        in->podMap(g_sifCmdHandlers);
        g_sifCmdBuffer = in->u32();
        g_sifSysCmdBuffer = in->u32();
        g_sifCmdInitialized = in->boolean();
    }
}
