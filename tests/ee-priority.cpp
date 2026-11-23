#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"
#include "Syscalls/Thread.h"
#include "Syscalls/Interrupt.h"
#include "Syscalls/Helpers/State.h"

#include <cstring>
#include <iostream>
#include <vector>

namespace
{
    void idleThread(uint8_t *, R5900Context *, PS2Runtime *) {}

    std::vector<int> g_interruptMaskTrace;

    constexpr uint32_t kMaskedIrqStartPc = 0x00230000u;
    constexpr uint32_t kMaskedIrqEnableEiePc = 0x00230010u;
    constexpr uint32_t kMaskedIrqEnableIePc = 0x00230020u;
    constexpr uint32_t kMaskedIrqFinishPc = 0x00230030u;
    constexpr uint32_t kMaskedIrqHandlerPc = 0x00230040u;

    void maskedIrqHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        g_interruptMaskTrace.push_back(4);
        ctx->pc = 0u;
    }

    void maskedIrqStart(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_interruptMaskTrace.push_back(1);
        EeScheduler &scheduler = runtime->eeScheduler();
        scheduler.addIrqHandler(false, 2u, kMaskedIrqHandlerPc, true, 0u, 0u, 0u);
        ctx->cop0_status &= ~0x00010000u;
        scheduler.dispatchIrq(false, 2u);
        scheduler.dispatchIrq(false, 2u);
        ctx->pc = kMaskedIrqEnableEiePc;
    }

    void maskedIrqEnableEie(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        g_interruptMaskTrace.push_back(2);
        ctx->cop0_status |= 0x00010000u;
        ctx->cop0_status &= ~0x00000001u;
        ctx->pc = kMaskedIrqEnableIePc;
    }

    void maskedIrqEnableIe(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        g_interruptMaskTrace.push_back(3);
        ctx->cop0_status |= 0x00000001u;
        ctx->pc = kMaskedIrqFinishPc;
    }

    void maskedIrqFinish(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_interruptMaskTrace.push_back(5);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void implicitCallReturn(uint8_t *, R5900Context *, PS2Runtime *) {}

    void checkpointResumeAtEntry(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        SET_GPR_U32(ctx, 29, getRegU32(ctx, 29) - 0x90u);
        SET_GPR_U32(ctx, 31, 0x001C3010u);
    }
}

int main()
{
    PS2Runtime runtime;
    R5900Context ctx{};
    if (!runtime.memory().initialize())
    {
        std::cerr << "EE memory initialization failed\n";
        return 1;
    }
    uint8_t *rdram = runtime.memory().getRDRAM();

    constexpr uint32_t implicitTarget = 0x00210000u;
    constexpr uint32_t resumeTarget = 0x00220000u;
    constexpr uint32_t callSource = 0x00200000u;
    constexpr uint32_t callFallthrough = 0x00200008u;
    runtime.registerFunction(implicitTarget, implicitCallReturn);
    runtime.registerFunction(resumeTarget, checkpointResumeAtEntry);
    R5900Context implicitCtx{};
    SET_GPR_U32(&implicitCtx, 29, 0x007A54C0u);
    SET_GPR_U32(&implicitCtx, 31, callFallthrough);
    if (!runtime.dispatchGuestBranch(rdram, &implicitCtx, implicitTarget,
                                     callSource, callFallthrough,
                                     PS2Runtime::GuestBranchKind::DirectCall,
                                     "implicit-return-regression") ||
        implicitCtx.pc != callFallthrough)
    {
        std::cerr << "EE implicit-call return normalization test failed\n";
        return 1;
    }
    R5900Context resumeCtx{};
    SET_GPR_U32(&resumeCtx, 29, 0x007A54C0u);
    SET_GPR_U32(&resumeCtx, 31, callFallthrough);
    if (runtime.dispatchGuestBranch(rdram, &resumeCtx, resumeTarget,
                                    callSource, callFallthrough,
                                    PS2Runtime::GuestBranchKind::DirectCall,
                                    "checkpoint-resume-regression") ||
        resumeCtx.pc != resumeTarget ||
        getRegU32(&resumeCtx, 29) != 0x007A5430u ||
        getRegU32(&resumeCtx, 31) != 0x001C3010u)
    {
        std::cerr << "EE checkpoint-resume dispatch test failed\n";
        return 1;
    }
    std::cout << "EE guest-call resume regression passed\n";

    const auto change = [&](uint32_t id, uint32_t priority, bool interruptSafe)
    {
        SET_GPR_U32(&ctx, 4, id);
        SET_GPR_U32(&ctx, 5, priority);
        if (interruptSafe)
            ps2_syscalls::iChangeThreadPriority(rdram, &ctx, &runtime);
        else
            ps2_syscalls::ChangeThreadPriority(rdram, &ctx, &runtime);
        return static_cast<int32_t>(getRegU32(&ctx, 2));
    };

    if (change(1, 24, false) != 0 ||
        change(1, 1, false) != 24 ||
        change(1, 24, false) != 1 ||
        change(1, 8, true) != 24 ||
        change(1, 24, true) != 8 ||
        change(1, 0, false) >= 0 ||
        change(999, 1, false) >= 0 ||
        runtime.eeScheduler().snapshot().threads.front().currentPriority != 24)
    {
        std::cerr << "EE priority syscall test failed\n";
        return 1;
    }
    std::cout << "EE priority syscall test passed\n";

    // A successful ResumeThread returns the thread ID; CRI ADX compares it
    // with the ID before waking its server threads.
    constexpr uint32_t paramAddress = 0x00100000u;
    constexpr uint32_t entry = 0x00200000u;
    runtime.registerFunction(entry, idleThread);
    ee_thread_t param{};
    param.func = entry;
    param.stack = 0x00300000u;
    param.stack_size = 0x1000;
    param.initial_priority = 64;
    std::memcpy(rdram + paramAddress, &param, sizeof(param));
    const auto call = [&](void (*syscall)(uint8_t *, R5900Context *, PS2Runtime *), uint32_t a0, uint32_t a1)
    {
        SET_GPR_U32(&ctx, 4, a0);
        SET_GPR_U32(&ctx, 5, a1);
        syscall(rdram, &ctx, &runtime);
        return static_cast<int32_t>(getRegU32(&ctx, 2));
    };
    const int32_t id = call(ps2_syscalls::CreateThread, paramAddress, 0u);
    const uint32_t uid = static_cast<uint32_t>(id);
    if (id <= 1 ||
        call(ps2_syscalls::StartThread, uid, 0u) < 0 ||
        call(ps2_syscalls::ResumeThread, uid, 0u) >= 0 ||
        call(ps2_syscalls::SuspendThread, uid, 0u) < 0 ||
        call(ps2_syscalls::ResumeThread, uid, 0u) != id ||
        call(ps2_syscalls::ResumeThread, uid, 0u) >= 0 ||
        call(ps2_syscalls::ResumeThread, 999u, 0u) >= 0)
    {
        std::cerr << "EE ResumeThread syscall test failed\n";
        return 1;
    }
    std::cout << "EE ResumeThread syscall test passed\n";

    // INTC causes start enabled. DisableIntc/EnableIntc report whether they
    // changed the state; the game re-enables VBLANK_S only on a 1 result.
    constexpr uint32_t vblankStart = 2u;
    if (call(ps2_syscalls::DisableIntc, vblankStart, 0u) != 1 ||
        call(ps2_syscalls::DisableIntc, vblankStart, 0u) != 0 ||
        call(ps2_syscalls::EnableIntc, vblankStart, 0u) != 1 ||
        call(ps2_syscalls::EnableIntc, vblankStart, 0u) != 0)
    {
        std::cerr << "EE INTC enable/disable syscall test failed\n";
        return 1;
    }
    std::cout << "EE INTC enable/disable syscall test passed\n";

    runtime.registerFunction(kMaskedIrqStartPc, maskedIrqStart);
    runtime.registerFunction(kMaskedIrqEnableEiePc, maskedIrqEnableEie);
    runtime.registerFunction(kMaskedIrqEnableIePc, maskedIrqEnableIe);
    runtime.registerFunction(kMaskedIrqFinishPc, maskedIrqFinish);
    runtime.registerFunction(kMaskedIrqHandlerPc, maskedIrqHandler);
    g_interruptMaskTrace.clear();
    R5900Context interruptContext{};
    interruptContext.pc = kMaskedIrqStartPc;
    runtime.eeScheduler().reset(rdram, interruptContext);
    runtime.eeScheduler().run();
    const std::vector<int> expectedInterruptTrace{1, 2, 3, 4, 5};
    if (g_interruptMaskTrace != expectedInterruptTrace)
    {
        std::cerr << "EE DI/EI interrupt masking test failed\n";
        return 1;
    }
    std::cout << "EE DI/EI interrupt masking test passed\n";
}
