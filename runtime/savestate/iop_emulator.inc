// Save-state appendix of the IOP emulator build copy (tools/savestate.cmake): the
// emulator's Impl and its components. Host-side pieces (the host, lastError) stay.
#define SUIKODEN_SS_IOP_EMULATOR
#include "iop_access.h"

namespace ps2x::iop::detail
{
    void suikodenIopCdvdSave(IopCdvd &cdvd, ps2x::StateWriter &out);
    void suikodenIopCdvdLoad(IopCdvd &cdvd, ps2x::StateReader &in);

    constexpr uint32_t kRpcPriorityMarker = 0x50435052u; // "RPCP"

    void suikodenIopEmulatorSave(IopEmulator &emulator, ps2x::StateWriter &out)
    {
        auto &e = *SuikodenIopStateAccess::emulatorImpl(emulator);
        SuikodenIopStateAccess::save(e.memory, out);
        SuikodenIopStateAccess::save(e.kernel, out);
        SuikodenIopStateAccess::save(e.rpc, out);
        SuikodenIopStateAccess::save(e.timrman, out);
        SuikodenIopStateAccess::save(e.intrman, out);
        SuikodenIopStateAccess::save(e.ioman, out);
        SuikodenIopStateAccess::save(e.imports, out);
        suikodenIopCdvdSave(e.cdvd, out);
        out.u64(e.modules.size());
        for (const auto &[id, module] : e.modules)
        {
            out.i32(id);
            out.i32(module.id);
            out.string(module.path);
            out.string(module.name);
            out.u32(module.base);
            out.u32(module.size);
            out.u32(module.entry);
            out.u32(module.gp);
            out.boolean(module.resident);
        }
        out.podMap(e.pendingDmaInterrupts);
        out.podVector(std::vector<int>(e.suspendedBlockedThreads.begin(), e.suspendedBlockedThreads.end()));
        out.boolean(e.reportedSuspendedSpin);
        out.u64(e.vpls.size());
        for (const auto &[id, vpl] : e.vpls)
        {
            out.i32(id);
            out.u32(vpl.attr);
            out.u32(vpl.option);
            out.u32(vpl.size);
            out.u32(vpl.used);
            out.podMap(vpl.blocks);
        }
        out.i32(e.nextVplId);
        out.u64(e.pendingGuestCallbacks.size());
        for (const auto &[cycle, callback] : e.pendingGuestCallbacks)
        {
            out.u64(cycle);
            out.pod(callback);
        }
        out.u32(e.nextModuleId);
        out.u32(e.moduleCursor);
        out.u64(e.totalCycles);
        out.u64(e.totalInstructions);
        out.u64(e.eeCycleCarry);
        out.boolean(e.servicingDmaInterrupts);
        out.boolean(e.servicingGuestCallbacks);
        out.u32(e.callDepth);
        out.pod(e.secrMcCommandHandler);
        out.pod(e.secrMcDevIdHandler);
        out.pod(e.checkKelfPathCallback);
        // SPU2 model (tools/spu2.cmake): present only when it ran (SUIKODEN_SPU2=1).
        const bool spu2 = g_suikodenSpu2 == &e.spu2;
        out.boolean(spu2);
        if (spu2)
        {
            e.spu2.advance(e.totalCycles);
            e.spu2.saveState(out);
            e.spu2.saveReverbState(out);
            out.u64(e.spu2Due);
        }
        // RPC server priorities (DEVLOG "Palace freeze: RPC server priority").
        out.u32(kRpcPriorityMarker);
        out.podMap(e.rpcServerPriority);
    }

    void suikodenIopEmulatorLoad(IopEmulator &emulator, ps2x::StateReader &in)
    {
        auto &e = *SuikodenIopStateAccess::emulatorImpl(emulator);
        SuikodenIopStateAccess::load(e.memory, in);
        SuikodenIopStateAccess::load(e.kernel, in);
        SuikodenIopStateAccess::load(e.rpc, in);
        SuikodenIopStateAccess::load(e.timrman, in);
        SuikodenIopStateAccess::load(e.intrman, in);
        SuikodenIopStateAccess::load(e.ioman, in);
        SuikodenIopStateAccess::load(e.imports, in);
        suikodenIopCdvdLoad(e.cdvd, in);
        e.modules.clear();
        const size_t modules = in.count(30u);
        for (size_t i = 0; i < modules && in.ok(); ++i)
        {
            const int key = in.i32();
            auto &module = e.modules[key];
            module.id = in.i32();
            module.path = in.string();
            module.name = in.string();
            module.base = in.u32();
            module.size = in.u32();
            module.entry = in.u32();
            module.gp = in.u32();
            module.resident = in.boolean();
        }
        in.podMap(e.pendingDmaInterrupts);
        std::vector<int> suspended;
        in.podVector(suspended);
        e.suspendedBlockedThreads = std::set<int>(suspended.begin(), suspended.end());
        e.reportedSuspendedSpin = in.boolean();
        e.vpls.clear();
        const size_t vpls = in.count(28u);
        for (size_t i = 0; i < vpls && in.ok(); ++i)
        {
            const int id = in.i32();
            auto &vpl = e.vpls[id];
            vpl.attr = in.u32();
            vpl.option = in.u32();
            vpl.size = in.u32();
            vpl.used = in.u32();
            in.podMap(vpl.blocks);
        }
        e.nextVplId = in.i32();
        e.pendingGuestCallbacks.clear();
        const size_t callbacks = in.count(20u);
        for (size_t i = 0; i < callbacks && in.ok(); ++i)
        {
            const uint64_t cycle = in.u64();
            typename std::remove_reference_t<decltype(e.pendingGuestCallbacks)>::mapped_type callback{};
            in.pod(callback);
            e.pendingGuestCallbacks.emplace(cycle, callback);
        }
        e.nextModuleId = in.u32();
        e.moduleCursor = in.u32();
        e.totalCycles = in.u64();
        e.totalInstructions = in.u64();
        e.eeCycleCarry = in.u64();
        e.servicingDmaInterrupts = in.boolean();
        e.servicingGuestCallbacks = in.boolean();
        e.callDepth = in.u32();
        in.pod(e.secrMcCommandHandler);
        in.pod(e.secrMcDevIdHandler);
        in.pod(e.checkKelfPathCallback);
        // States from before the SPU2 model end here (remaining() == 0).
        if (in.remaining() > 0 && in.boolean())
        {
            if (g_suikodenSpu2 == &e.spu2)
            {
                e.spu2.loadState(in);
                e.spu2.loadReverbState(in);
                e.spu2.setIopRam(e.memory.m_ram.data(), e.memory.m_ram.size());
                e.spu2Due = in.u64();
            }
            else
            {
                // A state made with the SPU2 model, loaded without it: skip its section.
                SuikodenSpu2 scratch;
                scratch.loadState(in);
                scratch.loadReverbState(in);
                (void)in.u64();
                std::fprintf(stderr, "[STATE] state has SPU2 data; run with SUIKODEN_SPU2=1 to use it\n");
            }
        }
        else if (g_suikodenSpu2 == &e.spu2)
        {
            // The game sets the SPU2's mixer, master/effect volumes and reverb once, at
            // boot; without them a state made without the model stays muted for good
            // (spu2-palace2-lat-625: master volume 0 for 140 s). These are the values of
            // both model states (solfalena-spu2, lordlake-street-spu2: identical). Voice
            // registers, key on/off and transfer registers are left alone. Core 0's AutoDMA
            // bit is set too: the CRI ADX music stream runs there in both states, and without
            // it libsd's loop of 2,048-byte transfers completed at once, 8,700 interrupts per
            // second instead of 94, and the IOP ran flat out (DEVLOG "Sound: DelayThread
            // latency", iophist2-sound-635).
            static constexpr uint16_t kGameSettings[][2] = {
                {0x188u,0xFFFFu},{0x18Au,0x00FFu},{0x18Cu,0xFFFFu},{0x18Eu,0x00FFu},{0x190u,0xFFFFu},{0x192u,0x00FFu},
                {0x194u,0xFFFFu},{0x196u,0x00FFu},{0x198u,0x0FF0u},{0x19Au,0xC080u},{0x2E0u,0x000Eu},{0x2E2u,0xC810u},
                {0x2E6u,0x038Cu},{0x2EAu,0x02A4u},{0x2EEu,0x37ECu},{0x2F2u,0x2D60u},{0x2F6u,0x3424u},{0x2FAu,0x28F0u},
                {0x2FEu,0x2F64u},{0x302u,0x25CCu},{0x306u,0x2D64u},{0x30Au,0x2368u},{0x30Eu,0x2364u},{0x312u,0x17A4u},
                {0x316u,0x1FB0u},{0x31Au,0x12C0u},{0x31Eu,0x1BBCu},{0x322u,0x0F48u},{0x326u,0x17A8u},{0x32Au,0x0C74u},
                {0x32Eu,0x0C70u},{0x332u,0x08E0u},{0x336u,0x0550u},{0x33Au,0x02A8u},{0x33Cu,0x000Eu},{0x588u,0xFFFFu},
                {0x58Au,0x00FFu},{0x58Cu,0xFFFBu},{0x58Eu,0x00FFu},{0x590u,0xFFFFu},{0x592u,0x00FFu},{0x594u,0xFFFBu},
                {0x596u,0x00FFu},{0x598u,0x0FFCu},{0x59Au,0xC081u},{0x6E0u,0x000Fu},{0x6E2u,0xC810u},{0x6E6u,0x038Cu},
                {0x6EAu,0x02A4u},{0x6EEu,0x37ECu},{0x6F2u,0x2D60u},{0x6F6u,0x3424u},{0x6FAu,0x28F0u},{0x6FEu,0x2F64u},
                {0x702u,0x25CCu},{0x706u,0x2D64u},{0x70Au,0x2368u},{0x70Eu,0x2364u},{0x712u,0x17A4u},{0x716u,0x1FB0u},
                {0x71Au,0x12C0u},{0x71Eu,0x1BBCu},{0x722u,0x0F48u},{0x726u,0x17A8u},{0x72Au,0x0C74u},{0x72Eu,0x0C70u},
                {0x732u,0x08E0u},{0x736u,0x0550u},{0x73Au,0x02A8u},{0x73Cu,0x000Fu},{0x760u,0x3FFFu},{0x762u,0x3FFFu},
                {0x764u,0x060Cu},{0x766u,0x060Cu},{0x76Cu,0x7FFFu},{0x76Eu,0x7FFFu},{0x774u,0x6F60u},{0x776u,0x4FA8u},
                {0x778u,0xBCE0u},{0x77Au,0x4510u},{0x77Cu,0xBEF0u},{0x77Eu,0xA680u},{0x780u,0x5680u},{0x782u,0x52C0u},
                {0x784u,0x8000u},{0x786u,0x8000u},{0x788u,0x3FFFu},{0x78Au,0x3FFFu},{0x78Cu,0x060Cu},{0x78Eu,0x060Cu},
                {0x790u,0x7FFFu},{0x792u,0x7FFFu},{0x79Cu,0x6F60u},{0x79Eu,0x4FA8u},{0x7A0u,0xBCE0u},{0x7A2u,0x4510u},
                {0x7A4u,0xBEF0u},{0x7A6u,0xA680u},{0x7A8u,0x5680u},{0x7AAu,0x52C0u},{0x7ACu,0x8000u},{0x7AEu,0x8000u},
                {0x1B0u,0x0001u}};
            e.spu2.setCycle(e.totalCycles);
            e.spu2.setIopRam(e.memory.m_ram.data(), e.memory.m_ram.size());
            for (const auto &setting : kGameSettings)
                e.spu2.write(setting[0], setting[1], e.totalCycles);
            std::fprintf(stderr, "[STATE] state made without the SPU2 model: game mixer settings restored, "
                                 "SPU2 memory starts empty (sounds return as the game reloads them)\n");
        }
        e.rpcServerPriority.clear();
        if (in.remaining() >= 4u && in.u32() == kRpcPriorityMarker)
            in.podMap(e.rpcServerPriority);
        else
        {
            // Older states: each server's thread is the one asleep right after its
            // sceSifRpcLoop call (sifcmd 22), in the module of the server function.
            const auto &threads = SuikodenIopStateAccess::threads(e.kernel);
            for (const auto &[sid, server] : SuikodenIopStateAccess::servers(e.rpc))
            {
                const uint32_t function = IopMemory::physicalAddress(server.function);
                for (const auto &[id, module] : e.modules)
                {
                    if (function < module.base || function >= module.base + module.size)
                        continue;
                    for (const auto &[tid, thread] : threads)
                    {
                        const uint32_t pc = IopMemory::physicalAddress(thread.cpu.pc);
                        if (thread.state != IopThreadState::Sleep || pc < module.base + 8u || pc >= module.base + module.size)
                            continue;
                        const uint32_t call = e.memory.read32(pc - 8u);
                        if ((call >> 26) != 3u)
                            continue;
                        const uint32_t stub = ((pc - 8u) & 0xF0000000u) | ((call & 0x03FFFFFFu) << 2);
                        if (e.memory.read32(stub) == 0x03E00008u && e.memory.read32(stub + 4u) == 0x24000016u)
                            e.rpcServerPriority[sid] = thread.priority;
                    }
                }
            }
        }
        for (const auto &[sid, priority] : e.rpcServerPriority)
            std::fprintf(stderr, "[STATE] RPC server sid 0x%x thread priority %u\n", sid, priority);
    }
}
