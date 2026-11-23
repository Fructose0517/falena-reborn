// Save-state appendix of the IOP CDVD build copy (tools/savestate.cmake). The disc
// image handle, the virtual-ISO nodes and the metadata cache belong to the host
// process and are rebuilt there, so they are not saved.
#define SUIKODEN_SS_IOP_CDVD
#include "iop_access.h"

namespace ps2x::iop::detail
{
    void suikodenIopCdvdSave(IopCdvd &cdvd, ps2x::StateWriter &out)
    {
        const auto &d = *SuikodenIopStateAccess::cdvdImpl(cdvd);
        out.pod(d.callback);
        out.boolean(d.completionCallback.has_value());
        if (d.completionCallback)
            out.pod(*d.completionCallback);
        out.boolean(d.initialized);
        out.u32(d.mediaMode);
        out.u32(d.currentLsn);
        out.u32(d.lastError);
        out.u32(d.streamFlag);
        out.u32(d.lastReadTimeout);
        out.i32(d.interruptEventFlagId);
        out.u32(d.fsvBuffer);
    }

    void suikodenIopCdvdLoad(IopCdvd &cdvd, ps2x::StateReader &in)
    {
        auto &d = *SuikodenIopStateAccess::cdvdImpl(cdvd);
        in.pod(d.callback);
        d.completionCallback.reset();
        if (in.boolean())
        {
            IopCdvd::CompletionCallback callback{};
            in.pod(callback);
            d.completionCallback = callback;
        }
        d.initialized = in.boolean();
        d.mediaMode = in.u32();
        d.currentLsn = in.u32();
        d.lastError = in.u32();
        d.streamFlag = in.u32();
        d.lastReadTimeout = in.u32();
        d.interruptEventFlagId = in.i32();
        d.fsvBuffer = in.u32();
    }
}
