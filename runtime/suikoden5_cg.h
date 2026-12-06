#ifndef SUIKODEN5_CG_H
#define SUIKODEN5_CG_H
// Register-locals form of translated code (tools/codegen_locals.py, run last by tools/project.py
// fix_generated_tree; DEVLOG "Game thread: register locals"). Adapted from God of War's PS2Recomp
// patch 08 (Vnnc1/gow-native-pc), itself from KillzoneRecomp's patch 0017 (drakolordx7/KillzoneRecomp).
//
// A rewritten function keeps the low 64 bits of every guest GPR it touches in a C++ local (gprN;
// gprhN holds the upper 64 bits of registers that 128-bit operations use), so the compiler can keep
// them in host registers instead of reloading ctx->r[] after every store through rdram (which may
// alias anything). The prologue loads them from ctx and defines, for that function:
//   PS2_FLUSH()   the locals the function writes -> ctx
//   PS2_RELOAD()  ctx -> every local
// Statements that hand ctx to other code (guest calls, returns, syscalls, stubs, runtime calls)
// stay in the classic form between PS2_FLUSH() and PS2_RELOAD(). ctx->pc stores are unchanged.

#include "ps2_runtime_macros.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"

#include <cstdint>
#include <cstring>

#if defined(_MSC_VER)
#define SUIKODEN_CG_INLINE __forceinline
#else
#define SUIKODEN_CG_INLINE inline __attribute__((always_inline))
#endif

#define L_GPR_U32(n) (static_cast<uint32_t>(gpr##n))
#define L_GPR_S32(n) (static_cast<int32_t>(static_cast<uint32_t>(gpr##n)))
#define L_GPR_U64(n) (static_cast<uint64_t>(gpr##n))
#define L_GPR_S64(n) (static_cast<int64_t>(gpr##n))
#define L_GPR_VEC(n) _mm_set_epi64x(static_cast<long long>(gprh##n), static_cast<long long>(gpr##n))

// The classic setters' values: 32-bit results sign-extend (ZE32 zero-extends) into the low 64
// bits; the upper 64 bits are left as they are.
#define L_SET_GPR_U32(n, v) do { gpr##n = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); } while (0)
#define L_SET_GPR_S32(n, v) L_SET_GPR_U32(n, v)
#define L_SET_GPR_ZE32(n, v) do { gpr##n = static_cast<uint64_t>(static_cast<uint32_t>(v)); } while (0)
#define L_SET_GPR_U64(n, v) do { gpr##n = static_cast<uint64_t>(static_cast<int64_t>(v)); } while (0)
#define L_SET_GPR_S64(n, v) L_SET_GPR_U64(n, v)
#define L_SET_GPR_VEC(n, v)                                                          \
    do                                                                               \
    {                                                                                \
        const __m128i _cgValue = (v);                                                \
        gpr##n = static_cast<uint64_t>(_mm_cvtsi128_si64(_cgValue));                 \
        gprh##n = static_cast<uint64_t>(_mm_cvtsi128_si64(_mm_unpackhi_epi64(_cgValue, _cgValue))); \
    } while (0)
#define PS2_DISCARD(v) ((void)(v))

// ctx->r[n] is a __m128i; its halves as two uint64_t, through memcpy: a uint64_t store into the
// __m128i object (the first version's reinterpret_cast) breaks C++ aliasing rules, and GCC at -O2
// dropped such write-backs (the game did not boot on Linux; DEVLOG "Register locals on Linux").
// memcpy of 8 bytes is one move on every compiler.
static SUIKODEN_CG_INLINE uint64_t suikodenCgLoad(const R5900Context *ctx, int n, int half)
{
    uint64_t v;
    std::memcpy(&v, reinterpret_cast<const char *>(&ctx->r[n]) + 8 * half, sizeof v);
    return v;
}
static SUIKODEN_CG_INLINE void suikodenCgStore(R5900Context *ctx, int n, int half, uint64_t v)
{
    std::memcpy(reinterpret_cast<char *>(&ctx->r[n]) + 8 * half, &v, sizeof v);
}
#define PS2_CG_LO(ctx_ptr, n) suikodenCgLoad((ctx_ptr), (n), 0)
#define PS2_CG_HI(ctx_ptr, n) suikodenCgLoad((ctx_ptr), (n), 1)
#define PS2_CG_SET_LO(ctx_ptr, n, v) suikodenCgStore((ctx_ptr), (n), 0, (v))
#define PS2_CG_SET_HI(ctx_ptr, n, v) suikodenCgStore((ctx_ptr), (n), 1, (v))

// Loads as plain inline functions: the classic READn macros are [&] lambdas that evaluate their
// address inside the lambda, which would capture the register locals by reference.
static SUIKODEN_CG_INLINE uint8_t suikodenCgRead8(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a)
{
    return PS2Runtime::isSpecialAddress(a) ? runtime->Load8(rdram, ctx, a) : FAST_READ8(a);
}
static SUIKODEN_CG_INLINE uint16_t suikodenCgRead16(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a)
{
    return PS2Runtime::isSpecialAddress(a) ? runtime->Load16(rdram, ctx, a) : FAST_READ16(a);
}
static SUIKODEN_CG_INLINE uint32_t suikodenCgRead32(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a)
{
    return PS2Runtime::isSpecialAddress(a) ? runtime->Load32(rdram, ctx, a) : FAST_READ32(a);
}
static SUIKODEN_CG_INLINE uint64_t suikodenCgRead64(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a)
{
    return PS2Runtime::isSpecialAddress(a) ? runtime->Load64(rdram, ctx, a) : FAST_READ64(a);
}
static SUIKODEN_CG_INLINE __m128i suikodenCgRead128(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t a)
{
    return PS2Runtime::isSpecialAddress(a) ? runtime->Load128(rdram, ctx, a) : FAST_READ128(a);
}
#define L_READ8(addr) suikodenCgRead8(rdram, ctx, runtime, static_cast<uint32_t>(addr))
#define L_READ16(addr) suikodenCgRead16(rdram, ctx, runtime, static_cast<uint32_t>(addr))
#define L_READ32(addr) suikodenCgRead32(rdram, ctx, runtime, static_cast<uint32_t>(addr))
#define L_READ64(addr) suikodenCgRead64(rdram, ctx, runtime, static_cast<uint32_t>(addr))
#define L_READ128(addr) suikodenCgRead128(rdram, ctx, runtime, static_cast<uint32_t>(addr))

// Guest calls (JAL, JALR) without the full dispatch (DEVLOG "Game thread: write-backs and direct
// calls"; after God of War's PS2Recomp patches 28-29): the same steps as dispatchGuestBranch with
// tools/cmake/runtime-integration.cmake's return check, minus the second table lookup and the
// dispatch history ring (used only in error reports). Targets outside the main table (overlays,
// missing functions) take the full dispatch, so its reports and policies still apply. Overrides
// (runtime.replaceFunction) live in the table and are honoured.
inline bool suikodenCallGuest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t target,
                              uint32_t source, uint32_t fallthrough, PS2Runtime::GuestBranchKind kind,
                              const char *name)
{
    PS2Runtime::RecompiledFunction fn = nullptr;
    const uint32_t offset = target - g_ps2RecompiledFunctionTableBase;
    if ((target & 3u) == 0u && target >= g_ps2RecompiledFunctionTableBase && target < g_ps2RecompiledFunctionTableEnd &&
        (offset >> 2) < g_ps2RecompiledFunctionTableSlotCount)
        fn = g_ps2RecompiledFunctionTable[offset >> 2];
    if (fn == nullptr)
        return runtime->dispatchGuestBranch(rdram, ctx, target, source, fallthrough, kind, name);
    ctx->pc = target;
    // (made once with the runtime, never replaced)
    static EeScheduler &scheduler = runtime->eeScheduler();
    if (scheduler.checkpointDue(EeScheduler::kGuestDispatchCycles))
        return false;
    const uint32_t entrySp = static_cast<uint32_t>(PS2_CG_LO(ctx, 29));
    const uint32_t entryRa = static_cast<uint32_t>(PS2_CG_LO(ctx, 31));
    fn(rdram, ctx, runtime);
    if (runtime->isStopRequested() || ctx->pc == 0u)
        return false;
    if (ctx->pc == target && static_cast<uint32_t>(PS2_CG_LO(ctx, 29)) == entrySp &&
        static_cast<uint32_t>(PS2_CG_LO(ctx, 31)) == entryRa)
        ctx->pc = fallthrough;
    return ctx->pc == fallthrough;
}

#endif // SUIKODEN5_CG_H
