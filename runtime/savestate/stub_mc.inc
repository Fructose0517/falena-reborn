// Save-state appendix of the memory-card stubs (tools/savestate.cmake). Open card
// files are host FILE handles: a state is refused while any is open.
#include "state_stream.h"
bool suikodenSsMcBusy()
{
    using namespace ps2_stubs;
    std::lock_guard<std::mutex> lock(g_mcStateMutex);
    return !g_mcFiles.empty() || g_mcCommandPending;
}
void suikodenSsMc(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    std::lock_guard<std::mutex> lock(g_mcStateMutex);
    if (out)
    {
        out->i32(g_mcNextFd);
        out->i32(g_mcLastCmd);
        out->boolean(g_mcCommandPending);
        out->i32(g_mcLastResult);
        for (const auto &port : g_mcPorts)
        {
            out->string(port.currentDir);
            out->boolean(port.formatted);
        }
        out->i32(g_cvMcFileCursor);
    }
    else
    {
        g_mcNextFd = in->i32();
        g_mcLastCmd = in->i32();
        g_mcCommandPending = in->boolean();
        g_mcLastResult = in->i32();
        for (auto &port : g_mcPorts)
        {
            port.currentDir = in->string();
            port.formatted = in->boolean();
        }
        g_cvMcFileCursor = in->i32();
    }
}
