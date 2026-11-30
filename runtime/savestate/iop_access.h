// Save-state access to the IOP emulator's components (tools/cmake/savestate.cmake gives
// these classes `friend struct SuikodenIopStateAccess;` in copies of their headers
// seen only by the save-state appendices). Included by runtime/savestate/*.inc.
#pragma once

#include "state_stream.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ps2x::iop::detail
{
    struct SuikodenIopStateAccess
    {
        // Each appendix enables the part whose classes its translation unit has
        // complete (and with the friend line): SUIKODEN_SS_IOP_EMULATOR,
        // SUIKODEN_SS_IOP_CDVD or SUIKODEN_SS_IOP_MODULES.
#ifdef SUIKODEN_SS_IOP_CDVD
        static auto *cdvdImpl(IopCdvd &c) { return c.m_impl.get(); }
#endif
#ifdef SUIKODEN_SS_IOP_EMULATOR
        static auto *emulatorImpl(IopEmulator &e) { return e.m_impl.get(); }
        static const auto &threads(const IopKernel &k) { return k.m_threads; }
        static const auto &servers(const IopRpcBridge &r) { return r.m_servers; }
        // ------------------------------------------------------------- memory
        static void save(const IopMemory &m, ps2x::StateWriter &out)
        {
            out.podVector(m.m_ram);
            out.podVector(m.m_owned);
            out.podVector(m.m_scratch);
            out.podMap(m.m_hardware);
            out.podVector(m.m_allocations);
            out.u32(m.m_interruptStatus);
            out.u32(m.m_interruptMask);
            out.u32(m.m_interruptControl);
            out.podVector(std::vector<IopMemory::DmaStart>(m.m_dmaStarts.begin(), m.m_dmaStarts.end()));
            // Not saved (upstream PS2Recomp ccc1655; DEVLOG "Upstream move: IOP save states"): the SIO2
            // controller (m_sio2: the game reaches the memory card and pad through the EE-side HLE, so it
            // stays idle) and upstream's own SPU2 (m_spu2: idle while ours runs, tools/cmake/spu2.cmake).
        }
        static void load(IopMemory &m, ps2x::StateReader &in)
        {
            in.podVector(m.m_ram);
            in.podVector(m.m_owned);
            in.podVector(m.m_scratch);
            in.podMap(m.m_hardware);
            in.podVector(m.m_allocations);
            m.m_interruptStatus = in.u32();
            m.m_interruptMask = in.u32();
            m.m_interruptControl = in.u32();
            std::vector<IopMemory::DmaStart> starts;
            in.podVector(starts);
            m.m_dmaStarts.assign(starts.begin(), starts.end());
        }

        // ------------------------------------------------------------- kernel
        static void save(const IopKernel &k, ps2x::StateWriter &out)
        {
            out.podMap(k.m_threads);
            out.podMap(k.m_semaphores);
            out.podMap(k.m_eventFlags);
            out.u32(k.m_nextThreadId);
            out.u32(k.m_nextSemaphoreId);
            out.u32(k.m_nextEventFlagId);
            out.i32(k.m_currentThread ? k.m_currentThread->id : 0);
            out.boolean(k.m_maybeDeadThreads);
        }
        static void load(IopKernel &k, ps2x::StateReader &in)
        {
            in.podMap(k.m_threads);
            in.podMap(k.m_semaphores);
            in.podMap(k.m_eventFlags);
            k.m_nextThreadId = in.u32();
            k.m_nextSemaphoreId = in.u32();
            k.m_nextEventFlagId = in.u32();
            const int current = in.i32();
            const auto it = k.m_threads.find(current);
            k.m_currentThread = it == k.m_threads.end() ? nullptr : &it->second;
            k.m_maybeDeadThreads = in.boolean();
        }

        // ------------------------------------------------------------- RPC bridge
        static void save(const IopRpcBridge &r, ps2x::StateWriter &out)
        {
            out.podMap(r.m_servers);
            out.u32(r.m_nextDmaId);
            out.boolean(r.m_sifInitialized);
        }
        static void load(IopRpcBridge &r, ps2x::StateReader &in)
        {
            in.podMap(r.m_servers);
            r.m_nextDmaId = in.u32();
            r.m_sifInitialized = in.boolean();
        }

        // ------------------------------------------------------------- timers
        static void save(const IopTimrman &t, ps2x::StateWriter &out)
        {
            out.pod(t.m_timers);
            out.u32(t.m_holdMode);
            out.boolean(t.m_servicing);
        }
        static void load(IopTimrman &t, ps2x::StateReader &in)
        {
            in.pod(t.m_timers);
            t.m_holdMode = in.u32();
            t.m_servicing = in.boolean();
        }

        // ------------------------------------------------------------- interrupt handlers
        static void save(const IopIntrman &i, ps2x::StateWriter &out)
        {
            out.podMap(i.m_handlers);
            out.podMap(i.m_enabled);
        }
        static void load(IopIntrman &i, ps2x::StateReader &in)
        {
            in.podMap(i.m_handlers);
            in.podMap(i.m_enabled);
        }

        // ------------------------------------------------------------- I/O devices
        static void save(const IopIoman &io, ps2x::StateWriter &out)
        {
            out.u64(io.m_devices.size());
            for (const auto &device : io.m_devices)
            {
                out.u32(device.address);
                out.u32(device.gp);
                out.string(device.name);
            }
        }
        static void load(IopIoman &io, ps2x::StateReader &in)
        {
            io.m_devices.clear();
            const size_t count = in.count(12u);
            for (size_t i = 0; i < count && in.ok(); ++i)
            {
                auto &device = io.m_devices.emplace_back();
                device.address = in.u32();
                device.gp = in.u32();
                device.name = in.string();
            }
        }

        // ------------------------------------------------------------- export libraries
        static void save(const IopImportRegistry &r, ps2x::StateWriter &out)
        {
            out.u64(r.m_libraries.size());
            for (const auto &[key, library] : r.m_libraries)
            {
                out.u32(key);
                out.u32(library.tableAddress);
                out.u16(library.version);
                out.string(library.name);
                out.podVector(library.functions);
            }
        }
        static void load(IopImportRegistry &r, ps2x::StateReader &in)
        {
            r.m_decodedStubs.clear(); // (a cache of import stubs decoded from RAM: stale after a load)
            r.m_libraries.clear();
            const size_t count = in.count(18u);
            for (size_t i = 0; i < count && in.ok(); ++i)
            {
                const uint32_t key = in.u32();
                auto &library = r.m_libraries[key];
                library.tableAddress = in.u32();
                library.version = in.u16();
                library.name = in.string();
                in.podVector(library.functions);
            }
        }

#endif
#ifdef SUIKODEN_SS_IOP_MODULES
        // ------------------------------------------------------------- HLE module records
        static void save(const IopModuleManager &m, ps2x::StateWriter &out)
        {
            const std::set<std::string> builtin(m.m_builtinKeys.begin(), m.m_builtinKeys.end());
            const std::set<std::string> service(m.m_serviceKeys.begin(), m.m_serviceKeys.end());
            for (const auto *keys : {&builtin, &service})
            {
                out.u64(keys->size());
                for (const std::string &key : *keys)
                    out.string(key);
            }
            const std::map<int32_t, IopModuleManager::Record> records(m.m_records.begin(), m.m_records.end());
            out.u64(records.size());
            for (const auto &[id, record] : records)
            {
                out.i32(id);
                out.string(record.key);
                out.u32(record.references);
                out.boolean(record.physical);
            }
            const std::map<std::string, int32_t> ids(m.m_hleIdsByKey.begin(), m.m_hleIdsByKey.end());
            out.u64(ids.size());
            for (const auto &[key, id] : ids)
            {
                out.string(key);
                out.i32(id);
            }
            const std::map<std::string, uint32_t> refs(m.m_loadedKeyReferences.begin(), m.m_loadedKeyReferences.end());
            out.u64(refs.size());
            for (const auto &[key, count] : refs)
            {
                out.string(key);
                out.u32(count);
            }
            out.i32(m.m_nextHleId);
        }
        static void load(IopModuleManager &m, ps2x::StateReader &in)
        {
            for (auto *keys : {&m.m_builtinKeys, &m.m_serviceKeys})
            {
                keys->clear();
                const size_t count = in.count(4u);
                for (size_t i = 0; i < count && in.ok(); ++i)
                    keys->insert(in.string());
            }
            m.m_records.clear();
            const size_t records = in.count(13u);
            for (size_t i = 0; i < records && in.ok(); ++i)
            {
                const int32_t id = in.i32();
                IopModuleManager::Record record;
                record.key = in.string();
                record.references = in.u32();
                record.physical = in.boolean();
                m.m_records.emplace(id, std::move(record));
            }
            m.m_hleIdsByKey.clear();
            const size_t ids = in.count(8u);
            for (size_t i = 0; i < ids && in.ok(); ++i)
            {
                std::string key = in.string();
                m.m_hleIdsByKey.emplace(std::move(key), in.i32());
            }
            m.m_loadedKeyReferences.clear();
            const size_t refs = in.count(8u);
            for (size_t i = 0; i < refs && in.ok(); ++i)
            {
                std::string key = in.string();
                m.m_loadedKeyReferences.emplace(std::move(key), in.u32());
            }
            m.m_nextHleId = in.i32();
        }
#endif
    };
}
