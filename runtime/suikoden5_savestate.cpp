// Save states (DEVLOG "Save states", plan in private/notes/savestate-plan.md).
//
// A state is written at the top of the EE dispatcher loop (patched EeScheduler::run,
// tools/cmake/runtime-integration.cmake), where every guest thread is a register context,
// and only when no host closure is pending (thread wait/resume completions, nested
// or pending invocations): 92% of one-second samples on the Lordlake route qualify
// (private/attempts/saveprobe-492). Loading happens at the same point in a freshly
// booted process. Private members are readable here through
// runtime/savestate/open_access.h; state inside other .cpp files is serialized by
// appendices in those files (tools/cmake/savestate.cmake).
//
// Adapted from kayliox/transformers-armada-recomp (GPL-3.0), ps2_savestate.cpp of
// patches/ps2recomp/0005 at f3957b9c, for this runtime's classes.
//
//   script step save:NAME      write <capture dir>/NAME.state at the next clean point
//   SUIKODEN_LOAD_STATE=FILE   load FILE at the first clean point after boot
//
// Quick resume (DEVLOG "Quick resume"): closing the window saves the session to
// %LOCALAPPDATA%\Falena-Reborn\resume.state (resume-SLES_540.87.state for the European disc;
// SUIKODEN_RESUME_FILE overrides; written to .tmp, then renamed). At the next start the boot stops
// at its first clean point and the window asks "Resume / Title screen" (runtime/suikoden5_resume.cpp).
// Experimental, off unless SUIKODEN_RESUME=1 (environment or settings.ini; not in PC Settings):
// hidden for v0.1.0 (user decision 2026-11-28, DEVLOG "Quick resume and auto-save hidden for
// v0.1.0"); the auto-save below needs it too.

#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "suikoden5_i18n.h"
#include "savestate/open_access.h" // first: private members readable in this file only
#include "ps2_runtime.h"
#include "ps2_iop_host.h"
#include "runtime/ee_scheduler.h"
#include "ps2x/iop/iop_subsystem.h"
#include "savestate/state_stream.h"
#include "Kernel/Syscalls/Helpers/State.h"
#include "../tools/cmake/disc-voices.h" // Japanese voices
#include "suikoden5_paths.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <variant>
#include <vector>
#include <thread>
#include <future>
#include <ctime>
#include <filesystem>
#include <memory>

void suikodenRpcMarkIopPlaceholders(PS2Runtime *runtime); // EE RPC build copy (tools/cmake/runtime-integration.cmake)
void suikodenBattleHintReset(); // runtime/suikoden5_battle_hint.cpp
void suikodenEeTimerBatchReset() noexcept; // EE memory build copy (tools/cmake/dma-chain-log.cmake)

// Defined in the appendices and our own files.
void suikodenIopSubsystemSave(ps2x::iop::IopSubsystem &subsystem, ps2x::StateWriter &out);
bool suikodenIopSubsystemLoad(ps2x::iop::IopSubsystem &subsystem, ps2x::StateReader &in);
bool suikodenGsBackendSave(GSRasterBackend *backend, ps2x::StateWriter &out); // runtime/suikoden5_gs_async.cpp
bool suikodenGsBackendLoad(GSRasterBackend *backend, ps2x::StateReader &in);
void suikoden5OverridesSave(ps2x::StateWriter &out); // runtime/suikoden5_overrides.cpp
void suikoden5OverridesLoad(ps2x::StateReader &in);
void suikodenGameVolumeChanged(); // runtime/suikoden5_options_page.cpp
// HLE library appendices (runtime/savestate/stub_*.inc).
void suikodenSsSif(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsCd(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsDma(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsAudio(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsPad(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsMc(ps2x::StateWriter *out, ps2x::StateReader *in);
void suikodenSsMpeg(ps2x::StateWriter *out, ps2x::StateReader *in);
bool suikodenSsMcBusy();
bool suikodenSsMpegBusy(uint64_t vsyncTick);

namespace
{
    constexpr char kMagic[8] = {'S', 'K', '5', 'S', 'T', 'A', 'T', 'E'};
    constexpr uint32_t kVersion = 1u;

    constexpr uint32_t tag(char a, char b, char c, char d)
    {
        return static_cast<uint32_t>(static_cast<uint8_t>(a)) | (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8u) |
               (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16u) | (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24u);
    }

    // Which guest functions the build translated (DEVLOG "Save states tied to their build"): a state
    // stores resume PCs and return addresses into the translated code, and a recompile with other
    // address lists can leave them without an entry point. States record this hash in a CODE section;
    // one from another code build is refused (SUIKODEN_STATE_ANY_BUILD=1, a debug switch, loads it
    // anyway). States written before 2026-11-29 have no CODE section and still load.
    // The hash covers the function starts only (SUIKODEN_CODE_STARTS_HASH, from the generated
    // ps2_recompiled_functions.h at configure time, tools/cmake/savestate.cmake): a translator that
    // adds resume points inside functions (upstream PS2Recomp registers every branch target) only
    // adds ways in, so states stay valid (DEVLOG "Save-state fingerprint on function starts").
#if !defined(SUIKODEN_GAME_HEAP_END) || !defined(SUIKODEN_RUNTIME_HEAP_BASE) || !defined(SUIKODEN_RUNTIME_HEAP_END) || \
    !defined(SUIKODEN_CALLBACK_STACK_TOP) || !defined(SUIKODEN_FIXED_POOLS_BASE)
#error "the guest memory layout comes from tools/cmake/savestate.cmake"
#endif
#ifndef SUIKODEN_CODE_STARTS_HASH
#error "SUIKODEN_CODE_STARTS_HASH comes from tools/cmake/savestate.cmake"
#endif
    constexpr uint64_t codeFingerprint() { return SUIKODEN_CODE_STARTS_HASH; }

    // The fingerprint states carried from 2026-11-29 to 2026-11-30: every guest address with a table
    // entry (resume points included). Still accepted when it matches this build, so a v0.2.0
    // player's quick-resume state loads after an update that recompiles the same code. Walking the
    // 1.8 million slots takes ~0.7 s, so it starts on a background thread with the first dispatcher
    // hook (startLegacyCodeFingerprint) and is only waited for when a state carries another value.
    std::shared_future<uint64_t> &legacyCodeFingerprintFuture()
    {
        static std::shared_future<uint64_t> future;
        return future;
    }
    void startLegacyCodeFingerprint(PS2Runtime &runtime)
    {
        static std::once_flag once;
        std::call_once(once, [&runtime] {
            // (a thread and a promise: MSVC's std::async needs the Concurrency Runtime, not linked)
            auto promise = std::make_shared<std::promise<uint64_t>>();
            legacyCodeFingerprintFuture() = promise->get_future().share();
            std::thread([&runtime, promise] {
                uint64_t h = 1469598103934665603ull;
                for (uint32_t address = 0x00100000u; address < 0x00800000u; address += 4u)
                    if (runtime.hasFunction(address))
                    {
                        h ^= address;
                        h *= 1099511628211ull;
                    }
                promise->set_value(h);
            }).detach();
        });
    }
    uint64_t legacyCodeFingerprint(PS2Runtime &runtime)
    {
        startLegacyCodeFingerprint(runtime);
        return legacyCodeFingerprintFuture().get();
    }

    // "": the state's code matches this build (or it predates CODE sections); else why not.
    std::string codeMismatch(PS2Runtime &runtime, const uint8_t *codeSection, size_t size)
    {
        if (!codeSection)
            return {};
        ps2x::StateReader code(codeSection, size);
        const uint64_t stored = code.u64();
        if (stored == codeFingerprint() || suikodenSwitchIs(suikoden_switch::STATE_ANY_BUILD, "1"))
            return {};
        if (stored == legacyCodeFingerprint(runtime))
        {
            static std::once_flag note;
            std::call_once(note, [&runtime] {
                std::fprintf(stderr, "[STATE] state with this build's old code fingerprint (0x%016llx, now 0x%016llx): loaded\n",
                             static_cast<unsigned long long>(legacyCodeFingerprint(runtime)),
                             static_cast<unsigned long long>(codeFingerprint()));
            });
            return {};
        }
        return "state made by a build with other translated code (a recompile since): load it in that build, "
               "or make a new state";
    }

    // Sizes of the structures stored as raw bytes: a build that lays one out
    // differently refuses the file.
    uint64_t layoutFingerprint()
    {
        const uint64_t sizes[] = {sizeof(R5900Context), sizeof(GSContext), sizeof(GSPrimReg), sizeof(GSVertex),
                                  sizeof(VU1State), sizeof(VIFRegisters), sizeof(DMARegisters), sizeof(GSBitBltBuf),
                                  sizeof(GSTrxPos), sizeof(EeAlarm), sizeof(EeIrqHandler), sizeof(EeEvent)};
        // The guest memory layout (tools/cmake/guest-layout.cmake): a state stores the runtime heap
        // and callback-stack bounds, so one made with another layout would place the runtime's
        // blocks inside the game's heap.
        const uint64_t layout[] = {SUIKODEN_GAME_HEAP_END, SUIKODEN_RUNTIME_HEAP_BASE, SUIKODEN_RUNTIME_HEAP_END,
                                   SUIKODEN_CALLBACK_STACK_TOP, SUIKODEN_FIXED_POOLS_BASE};
        uint64_t hash = 1469598103934665603ull;
        for (const uint64_t size : sizes)
            hash = (hash ^ size) * 1099511628211ull;
        for (const uint64_t address : layout)
            hash = (hash ^ address) * 1099511628211ull;
        return hash;
    }

    std::mutex g_requestMutex;
    std::string g_saveRequest;
    std::atomic<bool> g_saveRequested{false};
    std::atomic<bool> g_loadDone{false};
    std::atomic<bool> g_loadFinished{false};
    uint64_t g_saveRequestTick = 0;
}

// Set by the quit dialog (runtime/suikoden5_resume.cpp): the save-state hook holds the EE thread.
std::atomic<bool> g_suikodenPauseGame{false};
// Set while the window is in the background (Pause in background, runtime/suikoden5_resume.cpp);
// its own flag, so the dialogs that set and clear the one above never release it.
std::atomic<bool> g_suikodenPauseBackground{false};

// Quick resume and auto-save are experimental (hidden for v0.1.0): only SUIKODEN_RESUME=1 turns them on.
bool suikodenResumeExperimental()
{
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::RESUME); return v && std::strcmp(v, "1") == 0; }();
    return on;
}

namespace
{
    // Quick resume state. prompt: 0 none, 1 open (EE thread waiting), 2 resume, 3 title screen.
    // quitSave: 0 none, 1 requested, 2 saved, 3 failed.
    constexpr uint64_t kResumeMinTicks = 5u * 60u * 60u; // 5 emulated minutes

    struct Resume
    {
        std::atomic<bool> enabled{true};
        std::atomic<int> prompt{0};
        std::atomic<int> quitSave{0};
        std::atomic<bool> resumed{false};
        std::atomic<uint64_t> sessionTicks{0};
        std::string path;    // resume.state ("" when there is no data folder)
        std::string tmpPath; // resume.state.tmp
        std::string savedAt; // the file's time, for the prompt
        bool checked = false; // EE thread: the start decision has been made
        uint64_t sessionStart = 0;
        std::atomic<bool> autoWriting{false}; // an auto-save is being written (background thread)
        std::atomic<bool> autoSaved{false};   // this session made an auto-save
    };
    Resume &resumeState()
    {
        static Resume *r = [] {
            Resume *out = new Resume;
            out->enabled = suikodenResumeExperimental();
            if (const char *v = suikodenSwitch(suikoden_switch::RESUME_FILE); v && v[0])
                out->path = v;
            else if (const auto dir = suikodenDataDir(); !dir.empty())
                // The data folder is shared by every install on the PC: the European build keeps
                // its own file, so neither region overwrites the other's state (DEVLOG "European
                // disc (SLES-54087)").
                out->path = (dir / (s5disc::kUs ? std::string("resume.state")
                                                : std::string("resume-") + s5disc::kBootElf + ".state")).string();
            out->tmpPath = out->path.empty() ? std::string() : out->path + ".tmp";
            return out;
        }();
        return *r;
    }
}

// Auto-save after scene changes (DEVLOG "Auto-save"): only with the experimental quick resume
// (SUIKODEN_RESUME=1); then PC Settings > Gameplay > Auto-save, SUIKODEN_AUTOSAVE=0 off. Live.
std::atomic<bool> g_suikodenAutoSave{[] { const char *v = suikodenSwitch(suikoden_switch::AUTOSAVE); return !(v && v[0] == '0'); }()};
void suikodenAutoSaveSet(bool on)
{
    g_suikodenAutoSave.store(on, std::memory_order_release);
}

// On-screen message for the window (tools/cmake/runtime-integration.cmake draws it while
// the current host time is before g_suikodenToastUntilMs).
std::mutex g_suikodenToastMutex;
std::string g_suikodenToast;
std::atomic<int64_t> g_suikodenToastUntilMs{0};

static void suikodenToast(const std::string &text)
{
    {
        std::lock_guard<std::mutex> lock(g_suikodenToastMutex);
        g_suikodenToast = text;
    }
    g_suikodenToastUntilMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch()).count() + 2500,
                                 std::memory_order_release);
}

// Script step toast:TEXT (runtime/suikoden5_diagnostics.cpp): shows a message, for checking its look.
void suikodenShowToast(const std::string &text)
{
    suikodenToast(text);
}

// Window hotkeys (tools/cmake/runtime-integration.cmake): F5 saves <capture dir>/quick-N.state,
// F9 loads the latest (or the SUIKODEN_LOAD_STATE file when there is no quick state yet).
namespace
{
    std::atomic<bool> g_hotLoadRequested{false};
    std::string stateDir()
    {
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (dir && dir[0])
            return std::string(dir);
        // tools/probe.sh always gives the attempt folder through the pad recording path
        // (--free runs set no dump directory; F5 wrote into the build folder).
        if (const char *pad = suikodenSwitch(suikoden_switch::PAD_RECORD); pad && pad[0])
        {
            const std::string path(pad);
            const size_t slash = path.find_last_of("/\\");
            if (slash != std::string::npos)
                return path.substr(0, slash);
        }
        return std::string(".");
    }
}

namespace
{
    std::mutex g_quickMutex;
    std::string g_lastQuick; // the latest F5 file (F9 loads it)
}

// F5: quick-1.state, quick-2.state, ... (each F5 keeps its own file, so several spots can be
// saved in one session); F9 loads the latest.
void suikoden5HotkeySaveState()
{
    void suikoden5RequestSaveState(const std::string &path);
    std::string path;
    for (int n = 1; n < 1000; ++n)
    {
        path = stateDir() + "/quick-" + std::to_string(n) + ".state";
        if (!std::ifstream(path, std::ios::binary))
            break;
    }
    {
        std::lock_guard<std::mutex> lock(g_quickMutex);
        g_lastQuick = path;
    }
    suikoden5RequestSaveState(path);
}

void suikoden5HotkeyLoadState()
{
    g_hotLoadRequested.store(true, std::memory_order_release);
}

// Script step waitload: true once SUIKODEN_LOAD_STATE has been applied (or when none is set).
bool suikoden5StateLoadFinished()
{
    static const bool wanted = [] { const char *v = suikodenSwitch(suikoden_switch::LOAD_STATE); return v && v[0]; }();
    return !wanted || g_loadFinished.load(std::memory_order_acquire);
}

// Script step save:NAME (runtime/suikoden5_diagnostics.cpp).
void suikoden5RequestSaveState(const std::string &path)
{
    std::lock_guard<std::mutex> lock(g_requestMutex);
    g_saveRequest = path;
    g_saveRequestTick = 0;
    g_saveRequested.store(true, std::memory_order_release);
}

struct PS2StateAccess
{
    // ---------------------------------------------------------------- clean point
    static std::string busyReason(PS2Runtime &runtime, EeScheduler &s)
    {
        // Invocations are plain data unless they carry a host completion.
        for (const GuestInvocation &invocation : s.m_pendingInvocations)
            if (invocation.onComplete)
                return "a pending guest invocation has a host completion";
        for (const auto &[id, thread] : s.m_threads)
        {
            if (thread.wait.completion || thread.resumeCompletion)
                return "a thread waits with a host completion";
            for (const GuestInvocation &invocation : thread.invocations)
                if (invocation.onComplete)
                    return "a nested invocation has a host completion";
        }
        {
            std::lock_guard<std::mutex> lock(runtime.m_vfs.m_mutex);
            if (!runtime.m_vfs.m_descriptors.empty())
                return "EE files are open";
        }
        if (suikodenSsMpegBusy(s.m_vsyncTick))
            return "a movie decodes";
        if (suikodenSsMcBusy())
            return "memory-card files are open";
        return {};
    }

    // ---------------------------------------------------------------- EE memory
    static void saveMemory(PS2Runtime &runtime, ps2x::StateWriter &out)
    {
        PS2Memory &memory = runtime.m_memory;
        out.blob(memory.m_rdram, PS2_RAM_SIZE);
        out.blob(memory.m_scratchpad, PS2_SCRATCHPAD_SIZE);
        out.boolean(memory.m_seenGifCopy);
        out.podMap(memory.m_ioRegisters);
        const GSRegisters &gs = memory.gs_regs;
        const uint64_t privileged[] = {gs.pmode, gs.smode1, gs.smode2, gs.srfsh, gs.synch1, gs.synch2, gs.syncv,
                                       gs.dispfb1, gs.display1, gs.dispfb2, gs.display2, gs.extbuf, gs.extdata,
                                       gs.extwrite, gs.bgcolor, gs.csr.load(), gs.vsyncTick.load(), gs.imr,
                                       gs.busdir, gs.siglblid};
        out.pod(privileged);
        out.pod(memory.vif0_regs);
        out.pod(memory.vif1_regs);
        out.pod(memory.dma_regs);
        out.u64(memory.m_tlbEntries.size());
        for (const auto &entry : memory.m_tlbEntries)
            out.pod(entry);
        out.blob(memory.m_vu0Code, PS2_VU0_CODE_SIZE);
        out.blob(memory.m_vu0Data, PS2_VU0_DATA_SIZE);
        out.blob(memory.m_vu1Code, PS2_VU1_CODE_SIZE);
        out.blob(memory.m_vu1Data, PS2_VU1_DATA_SIZE);
        out.boolean(memory.m_path3Masked);
        out.u32(memory.m_vif1PendingPath2ImageQwc);
        out.boolean(memory.m_vif1PendingPath2DirectHl);
        out.u64(memory.m_path3MaskedFifo.size());
        for (const std::vector<uint8_t> &packet : memory.m_path3MaskedFifo)
            out.podVector(packet);
        for (const auto *transfers : {&memory.m_pendingGifTransfers, &memory.m_pendingVif0Transfers,
                                      &memory.m_pendingVif1Transfers})
        {
            out.u64(transfers->size());
            for (const auto &transfer : *transfers)
            {
                out.boolean(transfer.fromScratchpad);
                out.u32(transfer.srcAddr);
                out.u32(transfer.qwc);
                out.podVector(transfer.chainData);
            }
        }
        {
            std::lock_guard<std::mutex> lock(memory.m_completedDmacMutex);
            out.podVector(memory.m_completedDmacCauses);
        }
        memory.advanceEeTimers(0u); // flush batched timer cycles (tools/cmake/dma-chain-log.cmake)
        out.pod(memory.m_eeTimers);
        const GifArbiter &arbiter = runtime.m_gifArbiter;
        out.u64(arbiter.m_queue.size());
        for (const GifArbiterPacket &packet : arbiter.m_queue)
        {
            out.pod(packet.pathId);
            out.boolean(packet.path2DirectHl);
            out.boolean(packet.path3Image);
            out.podVector(packet.data);
        }
    }

    static void loadMemory(PS2Runtime &runtime, ps2x::StateReader &in)
    {
        PS2Memory &memory = runtime.m_memory;
        in.blob(memory.m_rdram, PS2_RAM_SIZE);
        in.blob(memory.m_scratchpad, PS2_SCRATCHPAD_SIZE);
        memory.m_seenGifCopy = in.boolean();
        in.podMap(memory.m_ioRegisters);
        uint64_t p[20] = {};
        in.pod(p);
        GSRegisters &gs = memory.gs_regs;
        gs.pmode = p[0]; gs.smode1 = p[1]; gs.smode2 = p[2]; gs.srfsh = p[3]; gs.synch1 = p[4];
        gs.synch2 = p[5]; gs.syncv = p[6]; gs.dispfb1 = p[7]; gs.display1 = p[8]; gs.dispfb2 = p[9];
        gs.display2 = p[10]; gs.extbuf = p[11]; gs.extdata = p[12]; gs.extwrite = p[13]; gs.bgcolor = p[14];
        gs.csr.store(p[15]);
        gs.vsyncTick.store(p[16]);
        gs.imr = p[17]; gs.busdir = p[18]; gs.siglblid = p[19];
        in.pod(memory.vif0_regs);
        in.pod(memory.vif1_regs);
        in.pod(memory.dma_regs);
        memory.m_tlbEntries.clear();
        const size_t tlb = in.count(4u);
        for (size_t i = 0; i < tlb && in.ok(); ++i)
            in.pod(memory.m_tlbEntries.emplace_back());
        in.blob(memory.m_vu0Code, PS2_VU0_CODE_SIZE);
        in.blob(memory.m_vu0Data, PS2_VU0_DATA_SIZE);
        in.blob(memory.m_vu1Code, PS2_VU1_CODE_SIZE);
        in.blob(memory.m_vu1Data, PS2_VU1_DATA_SIZE);
        memory.m_vu0CodeGeneration.fetch_add(1, std::memory_order_relaxed); // decoder caches key on these
        memory.m_vu1CodeGeneration.fetch_add(1, std::memory_order_relaxed);
        memory.m_path3Masked = in.boolean();
        memory.m_vif1PendingPath2ImageQwc = in.u32();
        memory.m_vif1PendingPath2DirectHl = in.boolean();
        memory.m_path3MaskedFifo.clear();
        const size_t masked = in.count(8u);
        for (size_t i = 0; i < masked && in.ok(); ++i)
            in.podVector(memory.m_path3MaskedFifo.emplace_back());
        for (auto *transfers : {&memory.m_pendingGifTransfers, &memory.m_pendingVif0Transfers,
                                &memory.m_pendingVif1Transfers})
        {
            transfers->clear();
            const size_t count = in.count(17u);
            for (size_t i = 0; i < count && in.ok(); ++i)
            {
                auto &transfer = transfers->emplace_back();
                transfer.fromScratchpad = in.boolean();
                transfer.srcAddr = in.u32();
                transfer.qwc = in.u32();
                in.podVector(transfer.chainData);
            }
        }
        {
            std::lock_guard<std::mutex> lock(memory.m_completedDmacMutex);
            in.podVector(memory.m_completedDmacCauses);
        }
        in.pod(memory.m_eeTimers);
        suikodenEeTimerBatchReset();
        GifArbiter &arbiter = runtime.m_gifArbiter;
        arbiter.m_queue.clear();
        const size_t queued = in.count(11u);
        for (size_t i = 0; i < queued && in.ok(); ++i)
        {
            GifArbiterPacket &packet = arbiter.m_queue.emplace_back();
            in.pod(packet.pathId);
            packet.path2DirectHl = in.boolean();
            packet.path3Image = in.boolean();
            in.podVector(packet.data);
        }
    }

    // ---------------------------------------------------------------- runtime kernel state
    static void saveKernel(PS2Runtime &runtime, ps2x::StateWriter &out)
    {
        out.pod(runtime.m_cpuContext);
        {
            std::lock_guard<std::mutex> lock(runtime.m_eeKernelStateMutex);
            const std::map<int, std::vector<PS2Runtime::EeExitHandlerRegistration>> handlers(
                runtime.m_eeExitHandlers.begin(), runtime.m_eeExitHandlers.end());
            out.u64(handlers.size());
            for (const auto &[thread, registrations] : handlers)
            {
                out.i32(thread);
                out.podVector(registrations);
            }
            out.podMap(runtime.m_eeSyscallOverrides);
            std::vector<uint32_t> mirrors(runtime.m_eeSyscallMirrorAddresses.begin(), runtime.m_eeSyscallMirrorAddresses.end());
            std::sort(mirrors.begin(), mirrors.end());
            out.podVector(mirrors);
        }
        {
            std::lock_guard<std::mutex> lock(runtime.m_guestHeapMutex);
            out.podVector(runtime.m_guestHeapBlocks);
            out.u32(runtime.m_guestHeapBase);
            out.u32(runtime.m_guestHeapEnd);
            out.u32(runtime.m_guestHeapLimit);
            out.u32(runtime.m_guestHeapSuggestedBase);
            out.boolean(runtime.m_guestHeapConfigured);
        }
        {
            std::lock_guard<std::mutex> lock(runtime.m_asyncCallbackStackMutex);
            out.u32(runtime.m_asyncCallbackStackFloor);
            out.u32(runtime.m_asyncCallbackStackTop);
        }
        out.u64(runtime.m_loadedModules.size());
        for (const auto &module : runtime.m_loadedModules)
        {
            out.string(module.name);
            out.u32(module.baseAddress);
            out.u64(module.size);
            out.boolean(module.active);
        }
    }

    static void loadKernel(PS2Runtime &runtime, ps2x::StateReader &in)
    {
        in.pod(runtime.m_cpuContext);
        {
            std::lock_guard<std::mutex> lock(runtime.m_eeKernelStateMutex);
            runtime.m_eeExitHandlers.clear();
            const size_t handlers = in.count(12u);
            for (size_t i = 0; i < handlers && in.ok(); ++i)
            {
                const int thread = in.i32();
                in.podVector(runtime.m_eeExitHandlers[thread]);
            }
            in.podMap(runtime.m_eeSyscallOverrides);
            std::vector<uint32_t> mirrors;
            in.podVector(mirrors);
            runtime.m_eeSyscallMirrorAddresses = std::unordered_set<uint32_t>(mirrors.begin(), mirrors.end());
        }
        {
            std::lock_guard<std::mutex> lock(runtime.m_guestHeapMutex);
            in.podVector(runtime.m_guestHeapBlocks);
            runtime.m_guestHeapBase = in.u32();
            runtime.m_guestHeapEnd = in.u32();
            runtime.m_guestHeapLimit = in.u32();
            runtime.m_guestHeapSuggestedBase = in.u32();
            runtime.m_guestHeapConfigured = in.boolean();
        }
        {
            std::lock_guard<std::mutex> lock(runtime.m_asyncCallbackStackMutex);
            runtime.m_asyncCallbackStackFloor = in.u32();
            runtime.m_asyncCallbackStackTop = in.u32();
        }
        runtime.m_loadedModules.clear();
        const size_t modules = in.count(17u);
        for (size_t i = 0; i < modules && in.ok(); ++i)
        {
            auto &module = runtime.m_loadedModules.emplace_back();
            module.name = in.string();
            module.baseAddress = in.u32();
            module.size = static_cast<size_t>(in.u64());
            module.active = in.boolean();
        }
    }

    // ---------------------------------------------------------------- scheduler
    static void saveWait(const EeWaitState &wait, ps2x::StateWriter &out)
    {
        out.pod(wait.reason);
        out.u8(static_cast<uint8_t>(wait.payload.index()));
        std::visit([&](const auto &payload) {
            using T = std::decay_t<decltype(payload)>;
            if constexpr (!std::is_same_v<T, std::monostate>)
                out.pod(payload);
        }, wait.payload);
    }

    static void loadWait(EeWaitState &wait, ps2x::StateReader &in)
    {
        in.pod(wait.reason);
        wait.completion = {};
        switch (in.u8())
        {
        case 1: { EeSemaphoreWait w{}; in.pod(w); wait.payload = w; break; }
        case 2: { EeEventFlagWait w{}; in.pod(w); wait.payload = w; break; }
        case 3: { EeVSyncWait w{}; in.pod(w); wait.payload = w; break; }
        case 4: { EeExternalWait w{}; in.pod(w); wait.payload = w; break; }
        default: wait.payload = std::monostate{}; break;
        }
    }

    static void saveInvocations(const std::vector<GuestInvocation> &list, ps2x::StateWriter &out)
    {
        out.u64(list.size());
        for (const GuestInvocation &invocation : list)
        {
            out.pod(invocation.kind);
            out.u64(invocation.sequence);
            out.u64(invocation.tag);
            out.pod(invocation.context);
        }
    }

    static void loadInvocations(std::vector<GuestInvocation> &list, ps2x::StateReader &in)
    {
        list.clear();
        const size_t count = in.count(17u);
        for (size_t i = 0; i < count && in.ok(); ++i)
        {
            GuestInvocation &invocation = list.emplace_back();
            in.pod(invocation.kind);
            invocation.sequence = in.u64();
            invocation.tag = in.u64();
            in.pod(invocation.context);
        }
    }

    static void saveScheduler(EeScheduler &s, ps2x::StateWriter &out)
    {
        for (const auto &queue : s.m_readyQueues)
            out.podVector(std::vector<int>(queue.begin(), queue.end()));
        const std::map<int, const GuestThread *> threads = [&] {
            std::map<int, const GuestThread *> m;
            for (const auto &[id, t] : s.m_threads)
                m.emplace(id, &t);
            return m;
        }();
        out.u64(threads.size());
        for (const auto &[id, t] : threads)
        {
            out.i32(id);
            out.i32(t->id);
            out.pod(t->context);
            out.u32(t->entry); out.u32(t->stack); out.u32(t->stackSize); out.u32(t->gp);
            out.u32(t->attr); out.u32(t->option); out.u32(t->arg);
            out.i32(t->initialPriority); out.i32(t->currentPriority);
            out.pod(t->status);
            out.i32(t->suspendCount);
            out.u32(t->wakeupCount);
            out.boolean(t->ownsStack);
            out.u32(t->tlsBase);
            saveWait(t->wait, out);
            saveInvocations(t->invocations, out);
        }
        auto saveObjects = [&](const auto &map, auto writeOne) {
            std::map<int, const typename std::decay_t<decltype(map)>::mapped_type *> ordered;
            for (const auto &[id, object] : map)
                ordered.emplace(id, &object);
            out.u64(ordered.size());
            for (const auto &[id, object] : ordered)
            {
                out.i32(id);
                writeOne(*object);
            }
        };
        saveObjects(s.m_semaphores, [&](const EeSemaphore &x) {
            out.i32(x.id); out.i32(x.count); out.i32(x.maxCount); out.i32(x.initCount);
            out.u32(x.attr); out.u32(x.option);
            out.podVector(std::vector<int>(x.waiters.begin(), x.waiters.end()));
        });
        saveObjects(s.m_eventFlags, [&](const EeEventFlag &x) {
            out.i32(x.id); out.u32(x.attr); out.u32(x.option); out.u32(x.initBits); out.u32(x.bits);
            out.podVector(std::vector<int>(x.waiters.begin(), x.waiters.end()));
        });
        out.podMap(s.m_alarms);
        out.podMap(s.m_intcHandlers);
        out.podMap(s.m_dmacHandlers);
        const int ints[] = {s.m_nextThreadId, s.m_nextInvocationThreadId, s.m_nextSemaphoreId, s.m_nextEventFlagId,
                            s.m_nextAlarmId, s.m_nextIntcHandlerId, s.m_nextDmacHandlerId, s.m_intcHeadOrder,
                            s.m_intcTailOrder, s.m_dmacHeadOrder, s.m_dmacTailOrder, s.m_currentThreadId};
        out.pod(ints);
        out.u32(s.m_enabledIntcMask);
        out.u32(s.m_enabledDmacMask);
        out.boolean(s.m_rescheduleRequested);
        out.boolean(s.m_timeSliceExpired);
        out.boolean(s.m_insideInterrupt);
        out.u32(s.m_pendingEeTimerInterrupts);
        out.u64(s.m_eeCycle);
        out.u64(s.m_sliceEndCycle);
        {
            std::lock_guard<std::mutex> lock(s.m_eventMutex);
            out.podVector(std::vector<EeEvent>(s.m_events.begin(), s.m_events.end()));
            // Host deadlines are kept relative to the moment of the save.
            const auto now = std::chrono::steady_clock::now();
            out.u64(s.m_deadlines.size());
            for (const auto &d : s.m_deadlines)
            {
                out.u64(d.deadlineCycle);
                out.i64(std::chrono::duration_cast<std::chrono::nanoseconds>(d.hostDeadline - now).count());
                out.pod(d.event);
                out.u64(d.sequence);
            }
            out.u64(s.m_eventSequence);
        }
        saveInvocations(std::vector<GuestInvocation>(s.m_pendingInvocations.begin(), s.m_pendingInvocations.end()), out);
        out.u64(s.m_invocationSequence);
        out.u64(s.m_vsyncTick);
        out.u32(s.m_vsyncFlagAddress);
        out.u32(s.m_vsyncTickAddress);
        out.u32(s.m_gsVSyncCallback);
        out.u32(s.m_gsVSyncCallbackGp);
        out.u32(s.m_gsVSyncCallbackSp);
        out.podMap(s.m_invocationStackTops);
    }

    static void loadScheduler(EeScheduler &s, ps2x::StateReader &in)
    {
        for (auto &queue : s.m_readyQueues)
        {
            std::vector<int> ids;
            in.podVector(ids);
            queue.assign(ids.begin(), ids.end());
        }
        s.m_threads.clear();
        const size_t threads = in.count(16u);
        for (size_t i = 0; i < threads && in.ok(); ++i)
        {
            const int key = in.i32();
            GuestThread &t = s.m_threads[key];
            t.id = in.i32();
            in.pod(t.context);
            t.entry = in.u32(); t.stack = in.u32(); t.stackSize = in.u32(); t.gp = in.u32();
            t.attr = in.u32(); t.option = in.u32(); t.arg = in.u32();
            t.initialPriority = in.i32(); t.currentPriority = in.i32();
            in.pod(t.status);
            t.suspendCount = in.i32();
            t.wakeupCount = in.u32();
            t.ownsStack = in.boolean();
            t.tlsBase = in.u32();
            loadWait(t.wait, in);
            t.resumeCompletion = {};
            loadInvocations(t.invocations, in);
        }
        s.m_semaphores.clear();
        const size_t semaphores = in.count(8u);
        for (size_t i = 0; i < semaphores && in.ok(); ++i)
        {
            EeSemaphore &x = s.m_semaphores[in.i32()];
            x.id = in.i32(); x.count = in.i32(); x.maxCount = in.i32(); x.initCount = in.i32();
            x.attr = in.u32(); x.option = in.u32();
            std::vector<int> waiters;
            in.podVector(waiters);
            x.waiters.assign(waiters.begin(), waiters.end());
        }
        s.m_eventFlags.clear();
        const size_t flags = in.count(8u);
        for (size_t i = 0; i < flags && in.ok(); ++i)
        {
            EeEventFlag &x = s.m_eventFlags[in.i32()];
            x.id = in.i32(); x.attr = in.u32(); x.option = in.u32(); x.initBits = in.u32(); x.bits = in.u32();
            std::vector<int> waiters;
            in.podVector(waiters);
            x.waiters.assign(waiters.begin(), waiters.end());
        }
        in.podMap(s.m_alarms);
        in.podMap(s.m_intcHandlers);
        in.podMap(s.m_dmacHandlers);
        int ints[12] = {};
        in.pod(ints);
        s.m_nextThreadId = ints[0]; s.m_nextInvocationThreadId = ints[1]; s.m_nextSemaphoreId = ints[2];
        s.m_nextEventFlagId = ints[3]; s.m_nextAlarmId = ints[4]; s.m_nextIntcHandlerId = ints[5];
        s.m_nextDmacHandlerId = ints[6]; s.m_intcHeadOrder = ints[7]; s.m_intcTailOrder = ints[8];
        s.m_dmacHeadOrder = ints[9]; s.m_dmacTailOrder = ints[10]; s.m_currentThreadId = ints[11];
        s.m_enabledIntcMask = in.u32();
        s.m_enabledDmacMask = in.u32();
        s.m_rescheduleRequested = in.boolean();
        s.m_timeSliceExpired = in.boolean();
        s.m_insideInterrupt = in.boolean();
        s.m_pendingEeTimerInterrupts = in.u32();
        s.m_eeCycle = in.u64();
        s.m_sliceEndCycle = in.u64();
        std::vector<EeEvent> restoredEvents;
        {
            std::lock_guard<std::mutex> lock(s.m_eventMutex);
            std::vector<EeEvent> events;
            in.podVector(events);
            s.m_events.clear();
            // Queued events are re-posted below (outside the lock): postEvent also sets
            // the scheduler's "events queued" flag (tools/cmake/runtime-integration.cmake).
            restoredEvents = std::move(events);
            const auto now = std::chrono::steady_clock::now();
            s.m_deadlines.clear();
            const size_t deadlines = in.count(24u);
            for (size_t i = 0; i < deadlines && in.ok(); ++i)
            {
                auto &d = s.m_deadlines.emplace_back();
                d.deadlineCycle = in.u64();
                d.hostDeadline = now + std::chrono::nanoseconds(in.i64());
                in.pod(d.event);
                d.sequence = in.u64();
            }
            s.m_eventSequence = in.u64();
            // As EeScheduler::updateNextDeadline (not called: see loadVu).
            uint64_t next = 0u;
            bool any = false;
            for (const auto &d : s.m_deadlines)
                if (!any || d.deadlineCycle < next)
                {
                    next = d.deadlineCycle;
                    any = true;
                }
            s.m_nextDeadlineCycle.store(any ? next : 0u, std::memory_order_release);
        }
        {
            std::vector<GuestInvocation> pending;
            loadInvocations(pending, in);
            s.m_pendingInvocations.clear();
            for (GuestInvocation &invocation : pending)
                s.m_pendingInvocations.push_back(std::move(invocation));
        }
        s.m_invocationSequence = in.u64();
        s.m_vsyncTick = in.u64();
        s.m_vsyncFlagAddress = in.u32();
        s.m_vsyncTickAddress = in.u32();
        s.m_gsVSyncCallback = in.u32();
        s.m_gsVSyncCallbackGp = in.u32();
        s.m_gsVSyncCallbackSp = in.u32();
        in.podMap(s.m_invocationStackTops);
        for (const EeEvent &event : restoredEvents)
            s.postEvent(event);
    }

    // ---------------------------------------------------------------- GS
    static bool saveGs(PS2Runtime &runtime, ps2x::StateWriter &out)
    {
        GS &gs = runtime.m_gs;
        std::lock_guard<std::recursive_mutex> lock(gs.m_stateMutex);
        if (!suikodenGsBackendSave(gs.m_backend.get(), out)) // drains the GS worker first
            return false;
        {
            void suikodenPgsCopyVram(uint8_t *dst, size_t size); // GPU-only mode: its VRAM is the real one
            suikodenPgsCopyVram(gs.m_localMemoryStorage, gs.m_localMemorySize);
        }
        out.blob(gs.m_localMemoryStorage, gs.m_localMemorySize);
        out.pod(gs.m_ctx);
        out.pod(gs.m_prim);
        out.pod(gs.m_primRegister);
        out.pod(gs.m_prmodeRegister);
        const uint8_t colors[] = {gs.m_curR, gs.m_curG, gs.m_curB, gs.m_curA, gs.m_curFog, gs.m_fogR, gs.m_fogG, gs.m_fogB};
        out.pod(colors);
        out.pod(gs.m_curQ); out.pod(gs.m_curS); out.pod(gs.m_curT);
        out.u16(gs.m_curU); out.u16(gs.m_curV);
        out.boolean(gs.m_prmodecont); out.boolean(gs.m_pabe);
        out.u64(gs.m_scanmsk); out.u64(gs.m_dimx); out.u64(gs.m_dthe); out.u64(gs.m_colclamp);
        out.pod(gs.m_texa); out.pod(gs.m_texclut); out.pod(gs.m_bitbltbuf); out.pod(gs.m_trxpos); out.pod(gs.m_trxreg);
        out.u32(gs.m_trxdir);
        out.pod(gs.m_vtxQueue);
        out.i32(gs.m_vtxCount); out.i32(gs.m_vtxIndex);
        out.u32(gs.m_lastDisplayBaseBytes);
        out.pod(gs.m_preferredDisplaySourceFrame);
        out.u32(gs.m_preferredDisplayDestFbp);
        out.boolean(gs.m_hasPreferredDisplaySource);
        return true;
    }

    static bool loadGs(PS2Runtime &runtime, ps2x::StateReader &in)
    {
        GS &gs = runtime.m_gs;
        std::lock_guard<std::recursive_mutex> lock(gs.m_stateMutex);
        if (!suikodenGsBackendLoad(gs.m_backend.get(), in))
            return false;
        in.blob(gs.m_localMemoryStorage, gs.m_localMemorySize);
        in.pod(gs.m_ctx);
        in.pod(gs.m_prim);
        in.pod(gs.m_primRegister);
        in.pod(gs.m_prmodeRegister);
        uint8_t c[8] = {};
        in.pod(c);
        gs.m_curR = c[0]; gs.m_curG = c[1]; gs.m_curB = c[2]; gs.m_curA = c[3];
        gs.m_curFog = c[4]; gs.m_fogR = c[5]; gs.m_fogG = c[6]; gs.m_fogB = c[7];
        in.pod(gs.m_curQ); in.pod(gs.m_curS); in.pod(gs.m_curT);
        gs.m_curU = in.u16(); gs.m_curV = in.u16();
        gs.m_prmodecont = in.boolean(); gs.m_pabe = in.boolean();
        gs.m_scanmsk = in.u64(); gs.m_dimx = in.u64(); gs.m_dthe = in.u64(); gs.m_colclamp = in.u64();
        in.pod(gs.m_texa); in.pod(gs.m_texclut); in.pod(gs.m_bitbltbuf); in.pod(gs.m_trxpos); in.pod(gs.m_trxreg);
        gs.m_trxdir = in.u32();
        in.pod(gs.m_vtxQueue);
        gs.m_vtxCount = in.i32(); gs.m_vtxIndex = in.i32();
        gs.m_lastDisplayBaseBytes = in.u32();
        in.pod(gs.m_preferredDisplaySourceFrame);
        gs.m_preferredDisplayDestFbp = in.u32();
        gs.m_hasPreferredDisplaySource = in.boolean();
        return true;
    }

    // ---------------------------------------------------------------- VU
    static void saveVu(PS2Runtime &runtime, ps2x::StateWriter &out)
    {
        for (const VU1Interpreter *unit : {&runtime.m_vu0, &runtime.m_vu1})
        {
            out.pod(unit->m_state);
            out.u64(unit->m_cycle);
        }
    }

    static void loadVu(PS2Runtime &runtime, ps2x::StateReader &in)
    {
        for (VU1Interpreter *unit : {&runtime.m_vu0, &runtime.m_vu1})
        {
            in.pod(unit->m_state);
            unit->m_cycle = in.u64();
            // A microprogram drains its pipelines when it ends (states are taken between
            // programs) and every MSCAL resets them. Private member functions are not
            // called from this file: MSVC mangles access into their names.
            unit->m_decodedCodeCacheValid = false;
        }
    }

    // ---------------------------------------------------------------- HLE libraries
    static void hle(ps2x::StateWriter *out, ps2x::StateReader *in)
    {
        suikodenSsSif(out, in);
        suikodenSsCd(out, in);
        suikodenSsDma(out, in);
        suikodenSsAudio(out, in);
        suikodenSsPad(out, in);
        suikodenSsMc(out, in);
        suikodenSsMpeg(out, in);
        // Syscall-level state (Kernel/Syscalls/Helpers/State.h), as in the transformers port.
        if (out)
        {
            {
                std::lock_guard<std::mutex> lock(g_rpc_mutex);
                out->podMap(g_rpc_servers);
                out->podMap(g_rpc_clients);
                out->boolean(g_rpc_initialized);
                out->u32(g_rpc_next_id);
                out->u32(g_rpc_packet_index);
                out->u32(g_rpc_server_index);
                out->u32(g_rpc_active_queue);
            }
            {
                std::lock_guard<std::mutex> lock(g_bootmode_mutex);
                out->boolean(g_bootmode_initialized);
                out->u32(g_bootmode_pool_offset);
                out->podMap(g_bootmode_addresses);
            }
            {
                std::lock_guard<std::mutex> lock(g_tls_mutex);
                out->u32(g_tls_index);
            }
            {
                std::lock_guard<std::mutex> lock(g_osd_mutex);
                out->boolean(g_osd_config_initialized);
                out->u32(g_osd_config_raw);
                out->u32(g_osd_config2_raw);
            }
            {
                std::lock_guard<std::mutex> lock(g_ps2_path_mutex);
                out->string(g_ps2_cwd_device);
            }
            std::lock_guard<std::mutex> lock(g_sif_module_mutex);
            const std::map<int32_t, const SifModuleRecord *> modules = [] {
                std::map<int32_t, const SifModuleRecord *> m;
                for (const auto &[id, record] : g_sif_modules_by_id)
                    m.emplace(id, &record);
                return m;
            }();
            out->u64(modules.size());
            for (const auto &[id, record] : modules)
            {
                out->i32(id);
                out->i32(record->id);
                out->string(record->path);
                out->string(record->pathKey);
                out->u32(record->refCount);
                out->boolean(record->loaded);
            }
            const std::map<std::string, int32_t> ids(g_sif_module_id_by_path.begin(), g_sif_module_id_by_path.end());
            out->u64(ids.size());
            for (const auto &[key, id] : ids)
            {
                out->string(key);
                out->i32(id);
            }
            out->i32(g_next_sif_module_id);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            in->podMap(g_rpc_servers);
            in->podMap(g_rpc_clients);
            g_rpc_initialized = in->boolean();
            g_rpc_next_id = in->u32();
            g_rpc_packet_index = in->u32();
            g_rpc_server_index = in->u32();
            g_rpc_active_queue = in->u32();
        }
        {
            std::lock_guard<std::mutex> lock(g_bootmode_mutex);
            g_bootmode_initialized = in->boolean();
            g_bootmode_pool_offset = in->u32();
            in->podMap(g_bootmode_addresses);
        }
        {
            std::lock_guard<std::mutex> lock(g_tls_mutex);
            g_tls_index = in->u32();
        }
        {
            std::lock_guard<std::mutex> lock(g_osd_mutex);
            g_osd_config_initialized = in->boolean();
            g_osd_config_raw = in->u32();
            g_osd_config2_raw = in->u32();
        }
        {
            std::lock_guard<std::mutex> lock(g_ps2_path_mutex);
            g_ps2_cwd_device = in->string();
        }
        std::lock_guard<std::mutex> lock(g_sif_module_mutex);
        g_sif_modules_by_id.clear();
        g_sif_module_id_by_path.clear();
        const size_t modules = in->count(21u);
        for (size_t i = 0; i < modules && in->ok(); ++i)
        {
            const int32_t id = in->i32();
            SifModuleRecord record;
            record.id = in->i32();
            record.path = in->string();
            record.pathKey = in->string();
            record.refCount = in->u32();
            record.loaded = in->boolean();
            g_sif_modules_by_id.emplace(id, std::move(record));
        }
        const size_t ids = in->count(8u);
        for (size_t i = 0; i < ids && in->ok(); ++i)
        {
            std::string key = in->string();
            const int32_t id = in->i32();
            g_sif_module_id_by_path.emplace(std::move(key), id);
        }
        g_next_sif_module_id = in->i32();
    }

    // ---------------------------------------------------------------- whole machine
    using Sections = std::vector<std::pair<uint32_t, ps2x::StateWriter>>;

    static bool save(PS2Runtime &runtime, EeScheduler &scheduler, const std::string &path, std::string &reason)
    {
        Sections sections;
        if (!serialize(runtime, scheduler, sections, reason))
            return false;
        return writeFile(path, sections, reason);
    }

    // The machine's state in memory (EE thread, the game stopped at the dispatcher).
    static bool serialize(PS2Runtime &runtime, EeScheduler &scheduler, Sections &sections, std::string &reason)
    {
        auto section = [&](uint32_t t) -> ps2x::StateWriter & { return sections.emplace_back(t, ps2x::StateWriter{}).second; };
        {
            auto &info = section(tag('I', 'N', 'F', 'O'));
            info.u64(layoutFingerprint());
            info.u64(scheduler.m_vsyncTick);
        }
        section(tag('C', 'O', 'D', 'E')).u64(codeFingerprint());
        saveMemory(runtime, section(tag('E', 'E', 'M', 'M')));
        saveKernel(runtime, section(tag('E', 'E', 'K', 'N')));
        saveScheduler(scheduler, section(tag('S', 'C', 'H', 'D')));
        if (!saveGs(runtime, section(tag('G', 'S', ' ', ' '))))
        {
            reason = "the GS backend cannot be saved";
            return false;
        }
        saveVu(runtime, section(tag('V', 'U', ' ', ' ')));
        suikodenIopSubsystemSave(*runtime.m_iopSubsystem, section(tag('I', 'O', 'P', ' ')));
        hle(&section(tag('H', 'L', 'E', ' ')), nullptr);
        suikoden5OverridesSave(section(tag('O', 'V', 'R', 'D')));
        return true;
    }

    // Any thread: the serialized sections to a file.
    static bool writeFile(const std::string &path, const Sections &sections, std::string &reason)
    {
        std::ofstream file(path, std::ios::binary);
        if (!file)
        {
            reason = "cannot write " + path;
            return false;
        }
        file.write(kMagic, sizeof(kMagic));
        file.write(reinterpret_cast<const char *>(&kVersion), sizeof(kVersion));
        const uint32_t count = static_cast<uint32_t>(sections.size());
        file.write(reinterpret_cast<const char *>(&count), sizeof(count));
        for (const auto &[t, writer] : sections)
        {
            const uint64_t size = writer.data().size();
            file.write(reinterpret_cast<const char *>(&t), sizeof(t));
            file.write(reinterpret_cast<const char *>(&size), sizeof(size));
            file.write(reinterpret_cast<const char *>(writer.data().data()), static_cast<std::streamsize>(size));
        }
        return static_cast<bool>(file);
    }

    // false with `started` still false: the file was refused before anything was restored (not a
    // state, another version, layout or translated code) and the machine runs on unchanged; false
    // with `started` true: a section failed half-way and the machine must not run on.
    static bool load(PS2Runtime &runtime, EeScheduler &scheduler, const std::string &path, std::string &reason, bool &started)
    {
        started = false;
        std::ifstream file(path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (bytes.size() < 16u || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0)
        {
            reason = "not a state file: " + path;
            return false;
        }
        uint32_t version = 0, count = 0;
        std::memcpy(&version, bytes.data() + 8, 4);
        std::memcpy(&count, bytes.data() + 12, 4);
        if (version != kVersion)
        {
            reason = "state version " + std::to_string(version) + ", this build reads " + std::to_string(kVersion);
            return false;
        }
        std::map<uint32_t, std::pair<const uint8_t *, size_t>> sections;
        size_t position = 16u;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (bytes.size() - position < 12u)
            {
                reason = "truncated state";
                return false;
            }
            uint32_t t = 0;
            uint64_t size = 0;
            std::memcpy(&t, bytes.data() + position, 4);
            std::memcpy(&size, bytes.data() + position + 4, 8);
            position += 12u;
            if (size > bytes.size() - position)
            {
                reason = "truncated state";
                return false;
            }
            sections[t] = {bytes.data() + position, static_cast<size_t>(size)};
            position += static_cast<size_t>(size);
        }
        auto reader = [&](uint32_t t) {
            const auto it = sections.find(t);
            return it == sections.end() ? ps2x::StateReader{} : ps2x::StateReader(it->second.first, it->second.second);
        };
        {
            auto info = reader(tag('I', 'N', 'F', 'O'));
            if (info.u64() != layoutFingerprint())
            {
                reason = "state made by a build with another structure layout";
                return false;
            }
            const auto code = sections.find(tag('C', 'O', 'D', 'E'));
            reason = code == sections.end() ? std::string() : codeMismatch(runtime, code->second.first, code->second.second);
            if (!reason.empty())
                return false;
        }
        bool ok = true;
        started = true;
        auto apply = [&](uint32_t t, const char *name, auto read) {
            auto in = reader(t);
            read(in);
            if (!in.ok() || !in.atEnd())
            {
                std::fprintf(stderr, "[STATE] section %s did not load cleanly (%zu bytes left)\n", name, in.remaining());
                ok = false;
            }
        };
        apply(tag('E', 'E', 'M', 'M'), "EEMM", [&](ps2x::StateReader &in) { loadMemory(runtime, in); });
        apply(tag('E', 'E', 'K', 'N'), "EEKN", [&](ps2x::StateReader &in) { loadKernel(runtime, in); });
        apply(tag('S', 'C', 'H', 'D'), "SCHD", [&](ps2x::StateReader &in) { loadScheduler(scheduler, in); });
        apply(tag('G', 'S', ' ', ' '), "GS", [&](ps2x::StateReader &in) { if (!loadGs(runtime, in)) in.fail(); });
        apply(tag('V', 'U', ' ', ' '), "VU", [&](ps2x::StateReader &in) { loadVu(runtime, in); });
        apply(tag('I', 'O', 'P', ' '), "IOP", [&](ps2x::StateReader &in) { suikodenIopSubsystemLoad(*runtime.m_iopSubsystem, in); });
        apply(tag('H', 'L', 'E', ' '), "HLE", [&](ps2x::StateReader &in) { hle(nullptr, &in); });
        apply(tag('O', 'V', 'R', 'D'), "OVRD", [&](ps2x::StateReader &in) { suikoden5OverridesLoad(in); });
        {
            // The frame counter compares DISPFB1 with its value at the last VBlank.
            extern std::atomic<uint64_t> g_suikodenLastDispfb;
            g_suikodenLastDispfb.store(runtime.m_memory.gs_regs.dispfb1, std::memory_order_relaxed);
        }
        suikoden::discVoicesFixTable(runtime.m_memory.m_rdram, PS2_RAM_SIZE); // DEVLOG "Japanese voices"
        if (!ok)
            reason = "some sections did not load cleanly";
        return ok;
    }

    // Checks a state file without applying it: header, version, sections, structure layout and code.
    static bool compatible(PS2Runtime &runtime, const std::string &path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (bytes.size() < 16u || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0)
            return false;
        uint32_t version = 0, count = 0;
        std::memcpy(&version, bytes.data() + 8, 4);
        std::memcpy(&count, bytes.data() + 12, 4);
        if (version != kVersion)
            return false;
        size_t position = 16u;
        bool layoutOk = false;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (bytes.size() - position < 12u)
                return false;
            uint32_t t = 0;
            uint64_t size = 0;
            std::memcpy(&t, bytes.data() + position, 4);
            std::memcpy(&size, bytes.data() + position + 4, 8);
            position += 12u;
            if (size > bytes.size() - position)
                return false;
            if (t == tag('I', 'N', 'F', 'O'))
            {
                ps2x::StateReader info(bytes.data() + position, static_cast<size_t>(size));
                layoutOk = info.u64() == layoutFingerprint();
            }
            if (t == tag('C', 'O', 'D', 'E') && !codeMismatch(runtime, bytes.data() + position, static_cast<size_t>(size)).empty())
                return false;
            position += static_cast<size_t>(size);
        }
        return layoutOk;
    }

    // Quick resume at boot (EE thread). Returns true while the hook must not go on this time.
    static bool resumeAtBoot(PS2Runtime &runtime, EeScheduler &scheduler, bool loadStateGiven)
    {
        Resume &r = resumeState();
        if (r.checked)
            return false;
        auto finish = [&] {
            r.checked = true;
            r.sessionStart = scheduler.m_vsyncTick;
        };
        static const bool candidate = [&] {
            if (loadStateGiven || !r.enabled.load() || r.path.empty())
                return false;
            if (!std::ifstream(r.path, std::ios::binary))
                return false;
            if (!compatible(runtime, r.path))
            {
                std::fprintf(stderr, "[RESUME] %s is from another build: ignored\n", r.path.c_str());
                return false;
            }
            std::error_code ec;
            const auto when = std::filesystem::last_write_time(r.path, ec);
            if (!ec)
            {
                const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                    when - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
                const std::time_t t = std::chrono::system_clock::to_time_t(sys);
                char text[64] = {};
                if (const std::tm *tm = std::localtime(&t))
                    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", tm);
                r.savedAt = text;
            }
            return true;
        }();
        if (!candidate)
        {
            finish();
            return false;
        }
        if (!busyReason(runtime, scheduler).empty())
            return true; // wait for a clean point (the first one comes early in the boot)
        // The boot waits here, with the IOP (driven by EE cycles), until the player answers.
        // SUIKODEN_RESUME_AUTO=resume|title answers at once (probes).
        r.prompt.store(1, std::memory_order_release);
        if (const char *a = suikodenSwitch(suikoden_switch::RESUME_AUTO); a && a[0])
            r.prompt.store(std::strcmp(a, "resume") == 0 ? 2 : 3, std::memory_order_release);
        std::fprintf(stderr, "[RESUME] asking (state of %s)\n", r.savedAt.c_str());
        std::fflush(stderr);
        while (r.prompt.load(std::memory_order_acquire) == 1 && !runtime.isStopRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (r.prompt.load(std::memory_order_acquire) == 1)
            r.prompt.store(3, std::memory_order_release); // window closed while asking
        if (r.prompt.load(std::memory_order_acquire) == 2)
        {
            // Renamed while loading: a state that crashes the load is not offered again.
            const std::string loading = r.path + ".loading";
            std::error_code ec;
            std::filesystem::remove(loading, ec);
            std::filesystem::rename(r.path, loading, ec);
            const std::string from = ec ? r.path : loading;
            std::string reason;
            bool started = false;
            const bool ok = load(runtime, scheduler, from, reason, started);
            std::fprintf(stderr, "[RESUME] load %s: %s\n", from.c_str(), ok ? "ok" : reason.c_str());
            std::fflush(stderr);
            if (!ok && started)
                std::abort(); // a half-loaded machine must not run on
            if (!ok)
            {
                // Refused before anything was restored (compatible() checked the file when it was
                // offered, so only a file changed meanwhile gets here): of no use to this build;
                // the game starts as if the title was chosen.
                std::filesystem::remove(from, ec);
                suikodenToast(suikodenTr("Quick resume: the saved place is from another version and was not loaded"));
                finish();
                return true;
            }
            if (!ec)
                std::filesystem::rename(loading, r.path, ec);
            suikodenRpcMarkIopPlaceholders(&runtime);
            suikodenBattleHintReset();
            r.resumed.store(true, std::memory_order_release);
            suikodenToast(suikodenTr("Resumed from the auto-save"));
        }
        else
            std::fprintf(stderr, "[RESUME] title screen chosen\n");
        finish();
        return true;
    }

    // Called at the top of every EE dispatcher loop iteration.
    // Auto-save (DEVLOG "Auto-save"): every scene change loads an event file whose name the game
    // keeps at 0x493E70 ("VOL_USR:ev000_0_800_00r.rom"). Two seconds after a change (past the
    // fade-in), once the machine can be saved, its state goes to resume.state, the file the next
    // start offers to resume: serialized here (EE thread, ~20 ms), written on a thread of its own
    // to resume.state.auto.tmp, then renamed. At most one auto-save per 30 s; a change seen
    // meanwhile waits. The first name seen after boot or a state load is the starting point, not
    // a change. Off with the setting, in probes (quick resume off) and during the quit save.
    static void autoSavePoll(PS2Runtime &runtime, EeScheduler &scheduler)
    {
        constexpr uint32_t kEventName = s5disc::A(0x00493E70u);
        constexpr uint64_t kSettle = 120u, kMinInterval = 1800u; // VBlanks
        Resume &r = resumeState();
        static uint64_t lastTick = ~0ull;
        const uint64_t tick = scheduler.m_vsyncTick;
        if (tick == lastTick)
            return;
        lastTick = tick;
        static std::string lastEvent;
        static bool seen = false, pending = false;
        static uint64_t changedAt = 0, lastSave = 0;
        if (!g_suikodenAutoSave.load(std::memory_order_acquire) || !r.enabled.load() || r.path.empty() ||
            r.prompt.load() == 1 || r.quitSave.load() != 0)
            return;
        char name[65] = {};
        std::memcpy(name, runtime.m_memory.m_rdram + kEventName, 64);
        const std::string event(name);
        if (tick < changedAt)
            seen = false; // a state load moved the clock back: start again from its scene
        if (event != lastEvent || !seen)
        {
            if (seen && !event.empty())
            {
                pending = true;
                changedAt = tick;
            }
            else if (!seen)
                changedAt = tick;
            seen = true;
            lastEvent = event;
        }
        if (!pending || tick < changedAt + kSettle || (lastSave != 0 && tick < lastSave + kMinInterval && tick >= lastSave) ||
            r.autoWriting.load())
            return;
        if (!busyReason(runtime, scheduler).empty())
            return;
        pending = false;
        lastSave = tick;
        auto sections = std::make_shared<Sections>();
        std::string reason;
        const auto start = std::chrono::steady_clock::now();
        if (!serialize(runtime, scheduler, *sections, reason))
        {
            std::fprintf(stderr, "[AUTOSAVE] not saved: %s\n", reason.c_str());
            return;
        }
        const long long serializeMs = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
        r.autoWriting.store(true, std::memory_order_release);
        r.autoSaved.store(true, std::memory_order_release);
        std::fprintf(stderr, "[AUTOSAVE] %s (VBlank %llu): serialized in %lld ms\n", event.c_str(),
                     static_cast<unsigned long long>(tick), serializeMs);
        std::fflush(stderr);
        std::thread([sections, path = r.path]() {
            const std::string tmp = path + ".auto.tmp";
            std::string why;
            const auto t0 = std::chrono::steady_clock::now();
            bool ok = writeFile(tmp, *sections, why);
            std::error_code ec;
            if (ok)
            {
                std::filesystem::rename(tmp, path, ec);
                ok = !ec;
                if (ec)
                    why = "rename failed";
            }
            else
                std::filesystem::remove(tmp, ec);
            std::fprintf(stderr, "[AUTOSAVE] %s (%lld ms)\n", ok ? "written" : why.c_str(),
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
            std::fflush(stderr);
            suikodenToast(ok ? suikodenTr("Auto-saved") : suikodenTr("Auto-save failed: ") + why);
            resumeState().autoWriting.store(false, std::memory_order_release);
        }).detach();
    }

    static void hook(EeScheduler &scheduler)
    {
        PS2Runtime &runtime = scheduler.m_runtime;
        startLegacyCodeFingerprint(runtime); // (once; a background thread, for states saved before 2026-11-30)
        static const std::string loadPath = [] { const char *v = suikodenSwitch(suikoden_switch::LOAD_STATE); return std::string(v ? v : ""); }();
        // The quit dialog and the background pause hold the game (EE and, through EE cycles, the IOP) while they last.
        // The VBlank deadlines are chained in host time: they move by the pause, or the scheduler
        // would run the missed VBlanks back to back afterwards (qol-quit-keep-1999: 104 VBlanks/s
        // for a second).
        const auto pausing = [] { return g_suikodenPauseGame.load(std::memory_order_acquire) ||
                                         g_suikodenPauseBackground.load(std::memory_order_acquire); };
        if (pausing())
        {
            const auto pausedAt = std::chrono::steady_clock::now();
            while (pausing() && !runtime.isStopRequested())
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            const auto paused = std::chrono::steady_clock::now() - pausedAt;
            std::unique_lock lock(scheduler.m_eventMutex);
            for (auto &d : scheduler.m_deadlines)
                d.hostDeadline += std::chrono::duration_cast<std::chrono::steady_clock::duration>(paused);
        }
        if (resumeAtBoot(runtime, scheduler, !loadPath.empty()))
            return;
        {
            Resume &r = resumeState();
            if (scheduler.m_vsyncTick < r.sessionStart)
                r.sessionStart = scheduler.m_vsyncTick; // a state load moved the clock back
            r.sessionTicks.store(scheduler.m_vsyncTick - r.sessionStart, std::memory_order_relaxed);
        }
        autoSavePoll(runtime, scheduler);
        if (!loadPath.empty() && !g_loadDone.load(std::memory_order_relaxed))
        {
            if (!busyReason(runtime, scheduler).empty())
                return;
            g_loadDone.store(true, std::memory_order_relaxed);
            std::string reason;
            const auto start = std::chrono::steady_clock::now();
            bool started = false;
            const bool ok = load(runtime, scheduler, loadPath, reason, started);
            if (ok)
            {
                suikodenRpcMarkIopPlaceholders(&runtime); // restored IOP binds re-checked (DEVLOG "Save states")
                suikodenBattleHintReset();
                suikodenGameVolumeChanged(); // the state's levels: the PC settings' instead
            }
            extern std::atomic<uint64_t> g_suikodenFlipCount;
            std::fprintf(stderr, "[STATE] load %s: %s (%lld ms, VBlank %llu, frame %llu)\n", loadPath.c_str(), ok ? "ok" : reason.c_str(),
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()),
                         static_cast<unsigned long long>(scheduler.m_vsyncTick), static_cast<unsigned long long>(g_suikodenFlipCount.load()));
            std::fflush(stderr);
            if (!ok && started)
                std::abort(); // a half-loaded machine must not run on
            if (!ok)
            {
                // Refused before anything was restored (DEVLOG "Refused save states: no abort"):
                // the run asked for that place and is of no use without it; it stops without
                // abort(), whose crash dump would land in the player's crashes folder.
                std::fprintf(stderr, "[STATE] load refused: stopping\n");
                std::fflush(stderr);
                runtime.requestStop(); // waitload never ends: no script step runs on the wrong place
                return;
            }
            resumeState().sessionStart = scheduler.m_vsyncTick; // the session starts at the loaded place
            g_loadFinished.store(true, std::memory_order_release);
            return;
        }
        if (g_hotLoadRequested.load(std::memory_order_acquire) && busyReason(runtime, scheduler).empty())
        {
            g_hotLoadRequested.store(false, std::memory_order_release);
            std::string path;
            {
                std::lock_guard<std::mutex> lock(g_quickMutex);
                path = g_lastQuick.empty() ? stateDir() + "/quick.state" : g_lastQuick;
            }
            if (!std::ifstream(path, std::ios::binary) && !loadPath.empty())
                path = loadPath;
            std::string reason;
            // No state yet (F9 before any F5), or a file of another kind or version: nothing
            // has been touched, so tell the player and play on instead of aborting.
            {
                std::ifstream head(path, std::ios::binary);
                char header[12] = {};
                head.read(header, sizeof(header));
                uint32_t version = 0;
                std::memcpy(&version, header + 8, 4);
                const char *problem = !head ? "no quick state yet (F5 saves one)"
                                    : std::memcmp(header, kMagic, sizeof(kMagic)) != 0 ? "not a state file"
                                    : version != kVersion ? "state made by another build" : nullptr;
                if (problem)
                {
                    std::fprintf(stderr, "[STATE] hotkey load %s: %s\n", path.c_str(), problem);
                    suikodenToast(std::string("State not loaded: ") + problem);
                    std::fflush(stderr);
                    return;
                }
            }
            bool started = false;
            const bool ok = load(runtime, scheduler, path, reason, started);
            if (ok)
            {
                suikodenRpcMarkIopPlaceholders(&runtime);
                suikodenBattleHintReset();
                suikodenGameVolumeChanged(); // the state's levels: the PC settings' instead
            }
            extern std::atomic<uint64_t> g_suikodenFlipCount;
            std::fprintf(stderr, "[STATE] hotkey load %s: %s (frame %llu)\n", path.c_str(), ok ? "ok" : reason.c_str(),
                         static_cast<unsigned long long>(g_suikodenFlipCount.load()));
            suikodenToast(ok ? "State loaded" : "State load failed: " + reason);
            resumeState().sessionStart = scheduler.m_vsyncTick;
            std::fflush(stderr);
            if (!ok && started)
                std::abort(); // a half-loaded machine must not run on
            return; // refused before anything was restored: the game runs on, the toast says why
        }
        if (!g_saveRequested.load(std::memory_order_acquire))
            return;
        std::string path;
        {
            std::lock_guard<std::mutex> lock(g_requestMutex);
            path = g_saveRequest;
            if (g_saveRequestTick == 0)
                g_saveRequestTick = scheduler.m_vsyncTick + 1u;
        }
        const std::string busy = busyReason(runtime, scheduler);
        static uint64_t reportedFor = 0;
        if (!busy.empty() && scheduler.m_vsyncTick > g_saveRequestTick + 120u && reportedFor != g_saveRequestTick)
        {
            reportedFor = g_saveRequestTick;
            std::fprintf(stderr, "[STATE] save %s waiting: %s\n", path.c_str(), busy.c_str());
        }
        if (!busy.empty())
        {
            if (scheduler.m_vsyncTick > g_saveRequestTick + 600u)
            {
                std::fprintf(stderr, "[STATE] save %s refused: %s for 600 VBlanks\n", path.c_str(), busy.c_str());
                suikodenToast("State not saved: " + busy);
                g_saveRequested.store(false, std::memory_order_release);
                if (path == resumeState().tmpPath)
                    resumeState().quitSave.store(3, std::memory_order_release);
            }
            return;
        }
        g_saveRequested.store(false, std::memory_order_release);
        std::string reason;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = save(runtime, scheduler, path, reason);
        extern std::atomic<uint64_t> g_suikodenFlipCount;
        std::fprintf(stderr, "[STATE] save %s: %s (%lld ms, VBlank %llu, frame %llu)\n", path.c_str(), ok ? "ok" : reason.c_str(),
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()),
                     static_cast<unsigned long long>(scheduler.m_vsyncTick), static_cast<unsigned long long>(g_suikodenFlipCount.load()));
        std::fflush(stderr);
        if (path == resumeState().tmpPath)
        {
            resumeState().quitSave.store(ok ? 2 : 3, std::memory_order_release);
            return;
        }
        const size_t slash = path.find_last_of("/\\");
        suikodenToast(ok ? "State saved: " + path.substr(slash == std::string::npos ? 0 : slash + 1) : "State not saved: " + reason);
    }
};

void suikodenSaveStateHook(EeScheduler &scheduler)
{
    PS2StateAccess::hook(scheduler);
}

// For the quit dialog: whether quitting now writes an auto-save (0 yes, 1 auto-save off,
// 2 session too short), and the age in seconds of the current resume.state (-1: none).
int suikodenResumeQuitPlan()
{
    Resume &r = resumeState();
    if (!r.enabled.load() || r.path.empty())
        return 1;
    if (r.prompt.load() == 1 || (!r.resumed.load() && !r.autoSaved.load() && r.sessionTicks.load() < kResumeMinTicks))
        return 2;
    return 0;
}
long long suikodenResumeAgeSeconds()
{
    Resume &r = resumeState();
    std::error_code ec;
    if (r.path.empty() || !std::filesystem::exists(r.path, ec))
        return -1;
    const auto when = std::filesystem::last_write_time(r.path, ec);
    if (ec)
        return -1;
    return std::chrono::duration_cast<std::chrono::seconds>(std::filesystem::file_time_type::clock::now() - when).count();
}

// Script step close (runtime/suikoden5_diagnostics.cpp): behaves like closing the window.
std::atomic<bool> g_suikodenCloseRequested{false};
std::atomic<bool> g_suikodenCloseAsk{false}; // script step closeask (the quit dialog)
bool suikodenCloseRequested()
{
    return g_suikodenCloseRequested.load(std::memory_order_acquire);
}

// ---- Quick resume, window side (runtime/suikoden5_resume.cpp, the window loop's close check) ----
// True while the boot waits for the player's answer.
bool suikodenResumePromptOpen()
{
    return resumeState().prompt.load(std::memory_order_acquire) == 1;
}
std::string suikodenResumeSavedAt()
{
    return resumeState().savedAt;
}
void suikodenResumeAnswer(bool resume)
{
    int expected = 1;
    resumeState().prompt.compare_exchange_strong(expected, resume ? 2 : 3, std::memory_order_acq_rel);
}

// Window thread, every frame after the window was asked to close: false while the session is
// being saved for the next start, then for 1.5 s while a message tells the player whether the
// auto-save was created. Sessions that did not resume and ran less than 5 emulated
// minutes keep the previous file: a look at the title (boot to title is ~40 s, qol-resume-c-1996
// replaced a Lordlake state with a title-screen one at the first 60 s limit) must not replace the
// player's place. TODO: detect the title screen itself instead of a time limit. A save that
// cannot be made in 5 s (a movie playing) removes the old file: it would no longer be where the
// player left off.
int suikodenResumeQuitPlan();
bool suikodenResumeQuitReady()
{
    Resume &r = resumeState();
    static int stage = 0;
    static std::chrono::steady_clock::time_point start;
    if (stage == 0)
    {
        if (r.autoWriting.load(std::memory_order_acquire))
            return false; // an auto-save is still being written: it must not land after this one
        stage = 2;
        if (suikodenResumeQuitPlan() != 0)
            return true;
        std::fprintf(stderr, "[RESUME] saving the session to %s\n", r.path.c_str());
        r.quitSave.store(1, std::memory_order_release);
        suikoden5RequestSaveState(r.tmpPath);
        suikodenToast(suikodenTr("Saving your place..."));
        start = std::chrono::steady_clock::now();
        stage = 1;
        return false;
    }
    if (stage == 2)
        return true;
    if (stage == 3)
        return std::chrono::steady_clock::now() >= start; // the outcome message has been shown
    const int q = r.quitSave.load(std::memory_order_acquire);
    const bool late = std::chrono::steady_clock::now() - start > std::chrono::seconds(5);
    if (q == 1 && !late)
        return false;
    std::error_code ec;
    if (q == 2)
    {
        std::filesystem::rename(r.tmpPath, r.path, ec);
        std::fprintf(stderr, "[RESUME] saved%s\n", ec ? " (rename failed)" : "");
        suikodenToast(ec ? "Auto-save failed: the file could not be written" : "Auto-save created: choose Resume at the next start");
    }
    else
    {
        std::filesystem::remove(r.tmpPath, ec);
        std::filesystem::remove(r.path, ec);
        std::fprintf(stderr, "[RESUME] not saved (%s): previous resume state removed\n", q == 3 ? "refused" : "timed out");
        suikodenToast("No auto-save: the game could not be saved at this moment");
    }
    std::fflush(stderr);
    // The window stays open 1.5 s more so the player can read the outcome.
    start = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    stage = 3;
    return false;
}

// For runtime/suikoden5_pgs.cpp (paraLLEl-GS shadow mode): the GS front end's global
// registers as raw GS register values, to give a paraLLEl-GS started mid-game (after a
// state load) the settings the game wrote at boot. Order: PRMODECONT, COLCLAMP, DIMX, DTHE,
// PABE, SCANMSK, TEXA, TEXCLUT, FOGCOL.
void suikodenGsGlobalRegisters(void *gsPointer, uint64_t out[9])
{
    GS &gs = *static_cast<GS *>(gsPointer);
    std::lock_guard<std::recursive_mutex> lock(gs.m_stateMutex);
    out[0] = gs.m_prmodecont ? 1u : 0u;
    out[1] = gs.m_colclamp;
    out[2] = gs.m_dimx;
    out[3] = gs.m_dthe;
    out[4] = gs.m_pabe ? 1u : 0u;
    out[5] = gs.m_scanmsk;
    out[6] = uint64_t(gs.m_texa.ta0) | (uint64_t(gs.m_texa.aem ? 1u : 0u) << 15) | (uint64_t(gs.m_texa.ta1) << 32);
    out[7] = uint64_t(gs.m_texclut.cbw) | (uint64_t(gs.m_texclut.cou) << 6) | (uint64_t(gs.m_texclut.cov) << 12);
    out[8] = uint64_t(gs.m_fogR) | (uint64_t(gs.m_fogG) << 8) | (uint64_t(gs.m_fogB) << 16);
}

// HD texture replacement (runtime/suikoden5_pgs.cpp): the front end's VRAM with every queued
// upload applied (the asynchronous backend drained), for hashing textures as PCSX2 does.
bool suikodenGsOnWorker(); // runtime/suikoden5_gs_async.cpp

const uint8_t *suikodenGsDrainedVram(void *gsPointer)
{
    GS &gs = *static_cast<GS *>(gsPointer);
    // On the GS worker (GPU renderer work queued in order, runtime/suikoden5_pgs.cpp) the
    // VRAM is already that of this point of the stream. Neither drain (it would wait for this
    // thread) nor take the state lock (the EE thread may hold it while waiting for queue room).
    if (suikodenGsOnWorker())
        return gs.m_localMemoryStorage;
    std::lock_guard<std::recursive_mutex> lock(gs.m_stateMutex);
    if (gs.m_backend)
    {
        gs.m_backend->Flush();
        gs.m_backend->Sync(GSSyncReason::DebugReadback);
    }
    return gs.m_localMemoryStorage;
}
