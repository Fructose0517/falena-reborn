// Save-state appendix of the IOP subsystem (tools/savestate.cmake): the HLE module
// records, then the emulator. The HLE services keep only log counters; their RPC
// routes are rebuilt from the module records.
#define SUIKODEN_SS_IOP_MODULES
#include "iop_access.h"

namespace ps2x::iop
{
    struct SuikodenIopStateAccess
    {
        static IopSubsystem::Impl &impl(IopSubsystem &subsystem) { return *subsystem.m_impl; }
    };
}

namespace ps2x::iop::detail
{
    void suikodenIopEmulatorSave(IopEmulator &emulator, ps2x::StateWriter &out);
    void suikodenIopEmulatorLoad(IopEmulator &emulator, ps2x::StateReader &in);
}

void suikodenIopSubsystemSave(ps2x::iop::IopSubsystem &subsystem, ps2x::StateWriter &out)
{
    auto &impl = ps2x::iop::SuikodenIopStateAccess::impl(subsystem);
    ps2x::iop::detail::SuikodenIopStateAccess::save(impl.moduleManager, out);
    ps2x::iop::detail::suikodenIopEmulatorSave(impl.emulator, out);
}

bool suikodenIopSubsystemLoad(ps2x::iop::IopSubsystem &subsystem, ps2x::StateReader &in)
{
    auto &impl = ps2x::iop::SuikodenIopStateAccess::impl(subsystem);
    ps2x::iop::detail::SuikodenIopStateAccess::load(impl.moduleManager, in);
    ps2x::iop::detail::suikodenIopEmulatorLoad(impl.emulator, in);
    impl.rebuildRoutes();
    return in.ok();
}
