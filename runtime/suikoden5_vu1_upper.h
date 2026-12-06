// Specialised VU upper (FMAC) instructions for the lean VU1 loop
// (tools/cmake/vu1-lean.cmake, DEVLOG "VU1 translated upper instructions").
//
// SuikodenVu1Upper::exec<WORD> is VU1Interpreter::execUpper(WORD) with the
// instruction decoded at compile time: the same float expressions under the
// caller's round-toward-zero mode, the same long double recomputation for
// MAC/status flags (calculateFmacExactResult + normalizeFmacExactResult), the
// same product sticky flags (calculateFmacProductSticky), the same flag queue
// (updateFmacFlags) and destination writes, evaluated only for the lanes the
// instruction writes. Words this header does not model return false and the
// caller falls back to execUpper. tests/vu1-replay.cpp checks the result call
// by call against the live interpreter.
//
// Requires the patched runtime/ps2_vu1.h that befriends SuikodenVu1Upper.
#pragma once

#include "runtime/ps2_vu1.h"

#include <cmath>
#include <algorithm>
#include "suikoden5_simd.h"
#include <cstdint>
#include <cstring>
#include <limits>

// Occupied MAC/status flag-queue slots per unit (index 1 = VU1), kept in step
// with VU1Interpreter::m_flagPipeline by the lean loop (tools/cmake/vu1-lean.cmake):
// pushFlags sets a bit, the lean commit clears it, and any other producer
// (execUpper/execLower fallbacks, CLIP, FSSET, FCSET) is followed by a resync.
extern uint8_t g_suikodenVu1FlagMask[2];
// Occupied store-queue slots per unit, maintained the same way (pushStore in
// SQ/SQI, lean commit, resync after other producers).
extern uint8_t g_suikodenVu1StoreMask[2];
// Queue bookkeeping per unit for the lean loop: occupied flag and store
// slots in push order (flag entries all have a 4-cycle latency and stores a
// 1-cycle latency, issued in cycle order, so push order is ready order; after
// a resync the rings are sorted by (readyCycle, slot), the interpreter's commit
// order) and the earliest cycle at which any queued flag/store/Q/P entry is
// due (minDue), so cycles with nothing due skip the commit.
struct SuikodenVu1Queues
{
    uint8_t flagRing[8];
    uint8_t flagHead, flagCount;
    uint8_t storeRing[8];
    uint8_t storeHead, storeCount;
    uint64_t minDue;
};
extern SuikodenVu1Queues g_suikodenVu1Queues[2];

// SIMD lane arithmetic in the FMAC templates; SUIKODEN_VU1_SIMD=0 keeps the
// scalar lane loop (tools/cmake/vu1-lean.cmake).
extern bool g_suikodenVu1Simd;

struct SuikodenVu1Upper
{
    static inline void resyncFlagMask(VU1Interpreter &v)
    {
        uint8_t mask = 0u;
        for (uint32_t slot = 0; slot < v.m_flagPipeline.size(); ++slot)
            if (v.m_flagPipeline[slot].valid)
                mask = static_cast<uint8_t>(mask | (1u << slot));
        uint8_t stores = 0u;
        for (uint32_t slot = 0; slot < v.m_storePipeline.size(); ++slot)
            if (v.m_storePipeline[slot].valid)
                stores = static_cast<uint8_t>(stores | (1u << slot));
        const int unit = v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0;
        g_suikodenVu1FlagMask[unit] = mask;
        g_suikodenVu1StoreMask[unit] = stores;
        SuikodenVu1Queues &q = g_suikodenVu1Queues[unit];
        auto fill = [](uint8_t *ring, uint8_t &head, uint8_t &count, uint8_t occupied, auto readyOf) {
            head = 0;
            count = 0;
            for (uint32_t slot = 0; slot < 8u; ++slot)
                if (occupied & (1u << slot))
                    ring[count++] = static_cast<uint8_t>(slot);
            // insertion sort by (readyCycle, slot): at most 8 entries
            for (uint32_t i = 1; i < count; ++i)
                for (uint32_t j = i; j > 0 && readyOf(ring[j]) < readyOf(ring[j - 1]); --j)
                    std::swap(ring[j], ring[j - 1]);
        };
        fill(q.flagRing, q.flagHead, q.flagCount, mask, [&](uint8_t slot) { return v.m_flagPipeline[slot].readyCycle; });
        fill(q.storeRing, q.storeHead, q.storeCount, stores, [&](uint8_t slot) { return v.m_storePipeline[slot].readyCycle; });
        recomputeMinDue(v);
    }

    static inline void recomputeMinDue(VU1Interpreter &v)
    {
        const int unit = v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0;
        SuikodenVu1Queues &q = g_suikodenVu1Queues[unit];
        uint64_t due = ~0ull;
        if (q.flagCount)
            due = std::min(due, v.m_flagPipeline[q.flagRing[q.flagHead]].readyCycle);
        if (q.storeCount)
            due = std::min(due, v.m_storePipeline[q.storeRing[q.storeHead]].readyCycle);
        if (v.m_fdiv.valid)
            due = std::min(due, v.m_fdiv.readyCycle);
        for (const auto &entry : v.m_efu)
            if (entry.valid)
                due = std::min(due, entry.readyCycle);
        q.minDue = due;
    }

    // VU1Interpreter::queueStore, inlined: same first-free slot and fields.
    static inline void pushStore(VU1Interpreter &v, uint32_t address, const uint32_t words[4], uint8_t laneMask)
    {
        static_assert(VU1Interpreter::kMaxPendingStores == 8u, "store mask holds 8 slots");
        uint8_t &mask = g_suikodenVu1StoreMask[v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0];
        if (mask == 0xFFu)
        {
            v.queueStore(address, words, laneMask); // full: same error path
            resyncFlagMask(v);
            return;
        }
        uint32_t slot = 0;
        while (mask & (1u << slot))
            ++slot;
        auto &store = v.m_storePipeline[slot];
        mask = static_cast<uint8_t>(mask | (1u << slot));
        store.valid = true;
        store.readyCycle = v.m_cycle + 1u;
        store.address = address;
        store.laneMask = laneMask;
        store.words = {words[0], words[1], words[2], words[3]};
        SuikodenVu1Queues &q = g_suikodenVu1Queues[v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0];
        q.storeRing[(q.storeHead + q.storeCount) & 7u] = static_cast<uint8_t>(slot);
        ++q.storeCount;
        q.minDue = std::min(q.minDue, store.readyCycle);
    }

    enum Form : uint8_t
    {
        Unsupported,
        Nop,
        Add,
        Sub,
        Mul,
        Madd,
        Msub,
        OpMsub, // ACC - cross product (OPMSUB)
        OpMula, // cross product into ACC (OPMULA)
        Max,
        Mini,
        Itof,
        Ftoi,
        Abs,
        Clip
    };
    enum Source : uint8_t
    {
        FromBc,
        FromQ,
        FromI,
        FromVt
    };
    struct Decoded
    {
        Form form = Unsupported;
        Source source = FromVt;
        bool toAcc = false;
        bool productSum = false;
        uint8_t shift = 0; // ITOF/FTOI scale selector
    };

    static constexpr Decoded decode(uint32_t w)
    {
        Decoded d{};
        const uint32_t op = w & 0x3Fu;
        auto bcForm = [&](Form form) { d.form = form; d.source = FromBc; };
        if (op < 0x3Cu)
        {
            if (op <= 0x03u) bcForm(Add);
            else if (op <= 0x07u) bcForm(Sub);
            else if (op <= 0x0Bu) { bcForm(Madd); d.productSum = true; }
            else if (op <= 0x0Fu) { bcForm(Msub); d.productSum = true; }
            else if (op <= 0x13u) bcForm(Max);
            else if (op <= 0x17u) bcForm(Mini);
            else if (op <= 0x1Bu) bcForm(Mul);
            else
            {
                switch (op)
                {
                case 0x1Cu: d.form = Mul; d.source = FromQ; break;
                case 0x1Du: d.form = Max; d.source = FromI; break;
                case 0x1Eu: d.form = Mul; d.source = FromI; break;
                case 0x1Fu: d.form = Mini; d.source = FromI; break;
                case 0x20u: d.form = Add; d.source = FromQ; break;
                case 0x21u: d.form = Madd; d.source = FromQ; d.productSum = true; break;
                case 0x22u: d.form = Add; d.source = FromI; break;
                case 0x23u: d.form = Madd; d.source = FromI; d.productSum = true; break;
                case 0x24u: d.form = Sub; d.source = FromQ; break;
                case 0x25u: d.form = Msub; d.source = FromQ; d.productSum = true; break;
                case 0x26u: d.form = Sub; d.source = FromI; break;
                case 0x27u: d.form = Msub; d.source = FromI; d.productSum = true; break;
                case 0x28u: d.form = Add; break;
                case 0x29u: d.form = Madd; d.productSum = true; break;
                case 0x2Au: d.form = Mul; break;
                case 0x2Bu: d.form = Max; break;
                case 0x2Cu: d.form = Sub; break;
                case 0x2Du: d.form = Msub; d.productSum = true; break;
                case 0x2Eu: d.form = OpMsub; d.productSum = true; break;
                case 0x2Fu: d.form = Mini; break;
                default: d.form = Unsupported; break;
                }
            }
            return d;
        }
        const uint32_t sp = (w & 3u) | ((w >> 4) & 0x7Cu);
        d.toAcc = true;
        if (sp <= 0x03u) bcForm(Add);
        else if (sp <= 0x07u) bcForm(Sub);
        else if (sp <= 0x0Bu) { bcForm(Madd); d.productSum = true; }
        else if (sp <= 0x0Fu) { bcForm(Msub); d.productSum = true; }
        else if (sp <= 0x13u) { d.toAcc = false; d.form = Itof; d.shift = static_cast<uint8_t>(sp & 3u); }
        else if (sp <= 0x17u) { d.toAcc = false; d.form = Ftoi; d.shift = static_cast<uint8_t>(sp & 3u); }
        else if (sp <= 0x1Bu) bcForm(Mul);
        else
        {
            switch (sp)
            {
            case 0x1Cu: d.form = Mul; d.source = FromQ; break;
            case 0x1Du: d.toAcc = false; d.form = Abs; break;
            case 0x1Eu: d.form = Mul; d.source = FromI; break;
            case 0x1Fu: d.toAcc = false; d.form = Clip; break;
            case 0x20u: d.form = Add; d.source = FromQ; break;
            case 0x21u: d.form = Madd; d.source = FromQ; d.productSum = true; break;
            case 0x22u: d.form = Add; d.source = FromI; break;
            case 0x23u: d.form = Madd; d.source = FromI; d.productSum = true; break;
            case 0x24u: d.form = Sub; d.source = FromQ; break;
            case 0x25u: d.form = Msub; d.source = FromQ; d.productSum = true; break;
            case 0x26u: d.form = Sub; d.source = FromI; break;
            case 0x27u: d.form = Msub; d.source = FromI; d.productSum = true; break;
            case 0x28u: d.form = Add; break;
            case 0x29u: d.form = Madd; d.productSum = true; break;
            case 0x2Au: d.form = Mul; break;
            case 0x2Cu: d.form = Sub; break;
            case 0x2Du: d.form = Msub; d.productSum = true; break;
            case 0x2Eu: d.form = OpMula; break;
            case 0x2Fu:
            case 0x30u: d.toAcc = false; d.form = Nop; break;
            default: d.toAcc = false; d.form = Unsupported; break;
            }
        }
        return d;
    }

    static constexpr bool supported(uint32_t w) { return decode(w).form != Unsupported; }

    // VU1Interpreter::normalizeOperand
    static inline float operand(float value)
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // VU1Interpreter::normalizeFmacExactResult
    static inline uint8_t exactFlags(float &value, long double exactResult)
    {
        // std::signbit(long double) is an out-of-line call (_dsign) with MSVC,
        // where long double is the 64-bit double: test the sign bit directly
        // (same result, including -0).
        static_assert(sizeof(long double) == sizeof(uint64_t), "long double must be a 64-bit double");
        uint64_t exactBits = 0;
        std::memcpy(&exactBits, &exactResult, sizeof(exactBits));
        const bool negative = (exactBits >> 63) != 0u;
        const long double magnitude = std::fabs(exactResult);
        const long double maximum = static_cast<long double>(std::numeric_limits<float>::max());
        const long double minimum = static_cast<long double>(std::numeric_limits<float>::min());
        uint8_t flags = negative ? 0x2u : 0u;
        uint32_t bits = negative ? 0x80000000u : 0u;
        if (magnitude == 0.0L)
        {
            flags |= 0x1u;
            std::memcpy(&value, &bits, sizeof(value));
        }
        else if (magnitude > maximum)
        {
            flags |= 0x8u;
            bits |= 0x7F7FFFFFu;
            std::memcpy(&value, &bits, sizeof(value));
        }
        else if (magnitude < minimum)
        {
            flags |= 0x5u;
            std::memcpy(&value, &bits, sizeof(value));
        }
        return flags;
    }

    // VU1Interpreter::updateFmacFlags for a non-zero dest, inlined: same MAC
    // and status bits, same first-free flag queue slot.
    static inline void pushFlags(VU1Interpreter &v, const uint8_t laneFlags[4], uint8_t dest, uint32_t extraSticky)
    {
        if (dest == 0u)
            return;
        uint32_t mac = 0u;
        uint32_t status = 0u;
        for (uint32_t component = 0; component < 4u; ++component)
        {
            const uint32_t lane = 1u << (3u - component);
            if ((dest & lane) == 0u)
                continue;
            const uint32_t flags = laneFlags[component];
            if (flags & 0x1u) mac |= lane;
            if (flags & 0x2u) mac |= lane << 4;
            if (flags & 0x4u) mac |= lane << 8;
            if (flags & 0x8u) mac |= lane << 12;
            status |= flags;
        }
        static_assert(VU1Interpreter::kMaxFlagEntries == 8u, "flag mask holds 8 slots");
        uint8_t &mask = g_suikodenVu1FlagMask[v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0];
        if (mask != 0xFFu)
        {
            uint32_t slot = 0;
            while (mask & (1u << slot))
                ++slot;
            auto &entry = v.m_flagPipeline[slot];
            mask = static_cast<uint8_t>(mask | (1u << slot));
            entry = {};
            entry.valid = true;
            entry.issueCycle = v.m_cycle;
            entry.readyCycle = v.m_cycle + VU1Interpreter::kFmacLatency;
            entry.mac = mac;
            entry.status = status;
            entry.extraSticky = extraSticky;
            entry.writesMac = true;
            entry.writesStatus = true;
            SuikodenVu1Queues &q = g_suikodenVu1Queues[v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0];
            q.flagRing[(q.flagHead + q.flagCount) & 7u] = static_cast<uint8_t>(slot);
            ++q.flagCount;
            q.minDue = std::min(q.minDue, entry.readyCycle);
            return;
        }
        v.updateFmacFlags(laneFlags, dest, extraSticky); // queue full: same error path
        resyncFlagMask(v);
    }

    // operand() on four lanes: exponent 0 -> signed zero, exponent 255 ->
    // signed 0x7F7FFFFF.
    static inline __m128 operand4(__m128 x)
    {
        const __m128i bits = _mm_castps_si128(x);
        const __m128i expMask = _mm_set1_epi32(0x7F800000);
        const __m128i exp = _mm_and_si128(bits, expMask);
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128i zeroExp = _mm_cmpeq_epi32(exp, _mm_setzero_si128());
        const __m128i maxExp = _mm_cmpeq_epi32(exp, expMask);
        __m128i r = _mm_or_si128(_mm_andnot_si128(zeroExp, bits), _mm_and_si128(zeroExp, sign));
        r = _mm_or_si128(_mm_andnot_si128(maxExp, r),
                         _mm_and_si128(maxExp, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF))));
        return _mm_castsi128_ps(r);
    }

    // exactFlags() classification of four exact (double) results, as 4-bit
    // component masks (bit c = component c): negative, zero, overflow,
    // underflow (underflow excludes zero, as in exactFlags).
    struct Classes
    {
        uint32_t neg, zero, over, under;
    };
    static inline Classes classify4(__m128d lo, __m128d hi)
    {
        const __m128d absMask = _mm_castsi128_pd(_mm_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
        const __m128d maxF = _mm_set1_pd(static_cast<double>(std::numeric_limits<float>::max()));
        const __m128d minF = _mm_set1_pd(static_cast<double>(std::numeric_limits<float>::min()));
        const __m128d zero = _mm_setzero_pd();
        const __m128d mlo = _mm_and_pd(lo, absMask);
        const __m128d mhi = _mm_and_pd(hi, absMask);
        Classes c;
        c.neg = static_cast<uint32_t>(_mm_movemask_pd(lo) | (_mm_movemask_pd(hi) << 2));
        c.zero = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmpeq_pd(mlo, zero)) | (_mm_movemask_pd(_mm_cmpeq_pd(mhi, zero)) << 2));
        c.over = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmpgt_pd(mlo, maxF)) | (_mm_movemask_pd(_mm_cmpgt_pd(mhi, maxF)) << 2));
        c.under = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmplt_pd(mlo, minF)) | (_mm_movemask_pd(_mm_cmplt_pd(mhi, minF)) << 2)) & ~c.zero;
        return c;
    }

    static inline __m128i laneMask4(uint32_t components)
    {
        return _mm_set_epi32((components & 8u) ? -1 : 0, (components & 4u) ? -1 : 0,
                             (components & 2u) ? -1 : 0, (components & 1u) ? -1 : 0);
    }

    // vuFloatToInt (ps2_vu1_upper.cpp)
    static inline int32_t floatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }

    template <uint32_t W>
    static bool exec(VU1Interpreter &v)
    {
        constexpr Decoded d = decode(W);
        if constexpr (d.form == Unsupported)
        {
            return false;
        }
        else
        {
            constexpr uint8_t dest = static_cast<uint8_t>((W >> 21) & 0xFu);
            constexpr uint8_t ft = static_cast<uint8_t>((W >> 16) & 0x1Fu);
            constexpr uint8_t fs = static_cast<uint8_t>((W >> 11) & 0x1Fu);
            constexpr uint8_t fd = static_cast<uint8_t>((W >> 6) & 0x1Fu);
            constexpr uint8_t bc = static_cast<uint8_t>(W & 3u);
            constexpr uint8_t crossLeft[4] = {1u, 2u, 0u, 3u};
            constexpr uint8_t crossRight[4] = {2u, 0u, 1u, 3u};
            auto lane = [](uint32_t c) { return static_cast<uint8_t>(1u << (3u - c)); };
            VU1State &s = v.m_state;
            v.m_currentUpperInstruction = W;

            if constexpr (d.form == Nop)
            {
                return true;
            }
            else if constexpr (d.form == Clip)
            {
                uint32_t wBits = 0u;
                std::memcpy(&wBits, &s.vf[ft][3], sizeof(wBits));
                const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
                auto exceeds = [limit](float value, uint32_t signMask) {
                    uint32_t bits = 0u;
                    std::memcpy(&bits, &value, sizeof(bits));
                    bits ^= signMask;
                    int32_t ordered = 0;
                    std::memcpy(&ordered, &bits, sizeof(ordered));
                    return ordered > limit;
                };
                uint32_t flags = 0u;
                if (exceeds(s.vf[fs][0], 0x00000000u)) flags |= 0x01u;
                if (exceeds(s.vf[fs][0], 0x80000000u)) flags |= 0x02u;
                if (exceeds(s.vf[fs][1], 0x00000000u)) flags |= 0x04u;
                if (exceeds(s.vf[fs][1], 0x80000000u)) flags |= 0x08u;
                if (exceeds(s.vf[fs][2], 0x00000000u)) flags |= 0x10u;
                if (exceeds(s.vf[fs][2], 0x80000000u)) flags |= 0x20u;
                v.queueClip(flags);
                resyncFlagMask(v);
                return true;
            }
            else if constexpr (d.form == Itof || d.form == Ftoi || d.form == Abs)
            {
                float result[4]{};
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if ((dest & lane(c)) == 0u)
                        continue;
                    if constexpr (d.form == Itof)
                    {
                        constexpr float divisor = d.shift == 0 ? 1.0f : d.shift == 1 ? 16.0f : d.shift == 2 ? 4096.0f : 32768.0f;
                        int32_t iv;
                        std::memcpy(&iv, &s.vf[fs][c], 4);
                        if constexpr (d.shift == 0)
                            result[c] = static_cast<float>(iv);
                        else
                            result[c] = static_cast<float>(iv) / divisor;
                    }
                    else if constexpr (d.form == Ftoi)
                    {
                        constexpr float scale = d.shift == 0 ? 1.0f : d.shift == 1 ? 16.0f : d.shift == 2 ? 4096.0f : 32768.0f;
                        const int32_t iv = floatToInt(operand(s.vf[fs][c]), scale);
                        std::memcpy(&result[c], &iv, 4);
                    }
                    else
                    {
                        result[c] = std::fabs(operand(s.vf[fs][c]));
                    }
                }
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((dest & lane(c)) != 0u)
                        s.vf[ft][c] = result[c];
                return true;
            }
            else
            {
                if constexpr (d.form == Add || d.form == Sub || d.form == Mul || d.form == Madd || d.form == Msub ||
                              d.form == Max || d.form == Mini)
                {
                    if (g_suikodenVu1Simd)
                    {
                        // Same per-lane operations as the scalar loop below, on
                        // four lanes; float results under the caller's rounding
                        // mode, exact results as doubles (long double on MSVC).
                        const __m128 a = operand4(_mm_loadu_ps(s.vf[fs]));
                        __m128 b;
                        if constexpr (d.source == FromBc)
                            b = _mm_set1_ps(operand(s.vf[ft][bc]));
                        else if constexpr (d.source == FromQ)
                            b = _mm_set1_ps(operand(s.q));
                        else if constexpr (d.source == FromI)
                            b = _mm_set1_ps(operand(s.i));
                        else
                            b = operand4(_mm_loadu_ps(s.vf[ft]));
                        constexpr uint32_t destComponents = ((dest >> 3) & 1u) | (((dest >> 2) & 1u) << 1) |
                                                            (((dest >> 1) & 1u) << 2) | ((dest & 1u) << 3);
                        alignas(16) float out[4];
                        if constexpr (d.form == Max || d.form == Mini)
                        {
                            const __m128 pick = d.form == Max ? _mm_cmpgt_ps(a, b) : _mm_cmplt_ps(a, b);
                            _mm_store_ps(out, _mm_or_ps(_mm_and_ps(pick, a), _mm_andnot_ps(pick, b)));
                            for (uint32_t c = 0; c < 4u; ++c)
                                if ((dest & lane(c)) != 0u)
                                    s.vf[fd][c] = out[c];
                            return true;
                        }
                        else
                        {
                            const __m128d alo = _mm_cvtps_pd(a), ahi = _mm_cvtps_pd(_mm_movehl_ps(a, a));
                            const __m128d blo = _mm_cvtps_pd(b), bhi = _mm_cvtps_pd(_mm_movehl_ps(b, b));
                            __m128 result;
                            __m128d elo, ehi;
                            if constexpr (d.form == Add)
                            {
                                result = _mm_add_ps(a, b);
                                elo = _mm_add_pd(alo, blo);
                                ehi = _mm_add_pd(ahi, bhi);
                            }
                            else if constexpr (d.form == Sub)
                            {
                                result = _mm_sub_ps(a, b);
                                elo = _mm_sub_pd(alo, blo);
                                ehi = _mm_sub_pd(ahi, bhi);
                            }
                            else if constexpr (d.form == Mul)
                            {
                                result = _mm_mul_ps(a, b);
                                elo = _mm_mul_pd(alo, blo);
                                ehi = _mm_mul_pd(ahi, bhi);
                            }
                            else
                            {
                                const __m128 acc = operand4(_mm_loadu_ps(s.acc));
                                const __m128d clo = _mm_cvtps_pd(acc), chi = _mm_cvtps_pd(_mm_movehl_ps(acc, acc));
                                if constexpr (d.form == Madd)
                                {
                                    result = _mm_add_ps(acc, _mm_mul_ps(a, b));
                                    elo = _mm_add_pd(clo, _mm_mul_pd(alo, blo));
                                    ehi = _mm_add_pd(chi, _mm_mul_pd(ahi, bhi));
                                }
                                else
                                {
                                    result = _mm_sub_ps(acc, _mm_mul_ps(a, b));
                                    elo = _mm_sub_pd(clo, _mm_mul_pd(alo, blo));
                                    ehi = _mm_sub_pd(chi, _mm_mul_pd(ahi, bhi));
                                }
                            }
                            const Classes cls = classify4(elo, ehi);
                            uint32_t sticky = 0u;
                            if constexpr (d.productSum)
                            {
                                const Classes p = classify4(_mm_mul_pd(alo, blo), _mm_mul_pd(ahi, bhi));
                                const uint32_t pz = (p.zero | p.under) & destComponents;
                                sticky = (pz ? 1u : 0u) | ((p.neg & destComponents) ? 2u : 0u) |
                                         ((p.under & destComponents) ? 4u : 0u) | ((p.over & destComponents) ? 8u : 0u);
                            }
                            // exactFlags value fix-ups: zero/underflow -> signed zero,
                            // overflow -> signed 0x7F7FFFFF (sign of the exact result).
                            const __m128i signBits = _mm_and_si128(laneMask4(cls.neg), _mm_set1_epi32(static_cast<int>(0x80000000u)));
                            __m128i bits = _mm_castps_si128(result);
                            const __m128i toZero = laneMask4(cls.zero | cls.under);
                            bits = _mm_or_si128(_mm_andnot_si128(toZero, bits), _mm_and_si128(toZero, signBits));
                            const __m128i toMax = laneMask4(cls.over);
                            bits = _mm_or_si128(_mm_andnot_si128(toMax, bits),
                                                _mm_and_si128(toMax, _mm_or_si128(signBits, _mm_set1_epi32(0x7F7FFFFF))));
                            _mm_store_ps(out, _mm_castsi128_ps(bits));
                            uint8_t laneFlags[4]{};
                            for (uint32_t c = 0; c < 4u; ++c)
                            {
                                const uint32_t bit = 1u << c;
                                laneFlags[c] = static_cast<uint8_t>(((cls.neg & bit) ? 2u : 0u) | ((cls.zero & bit) ? 1u : 0u) |
                                                                    ((cls.over & bit) ? 8u : 0u) | ((cls.under & bit) ? 5u : 0u));
                            }
                            pushFlags(v, laneFlags, dest, sticky);
                            float *target = d.toAcc ? s.acc : s.vf[fd];
                            for (uint32_t c = 0; c < 4u; ++c)
                                if ((dest & lane(c)) != 0u)
                                    target[c] = out[c];
                            return true;
                        }
                    }
                }
                // Second operand (normalised), as execUpper's broadcast/q/i/vt.
                auto second = [&](uint32_t c) -> float {
                    if constexpr (d.source == FromBc)
                        return operand(s.vf[ft][bc]);
                    else if constexpr (d.source == FromQ)
                        return operand(s.q);
                    else if constexpr (d.source == FromI)
                        return operand(s.i);
                    else
                        return operand(s.vf[ft][c]);
                };
                float result[4]{};
                uint8_t laneFlags[4]{};
                uint32_t sticky = 0u;
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if ((dest & lane(c)) == 0u)
                        continue;
                    if constexpr (d.form == Max || d.form == Mini)
                    {
                        const float a = operand(s.vf[fs][c]);
                        const float b = second(c);
                        if constexpr (d.form == Max)
                            result[c] = (a > b) ? a : b;
                        else
                            result[c] = (a < b) ? a : b;
                    }
                    else if constexpr (d.form == OpMsub || d.form == OpMula)
                    {
                        const float a = operand(s.vf[fs][crossLeft[c]]);
                        const float b = operand(s.vf[ft][crossRight[c]]);
                        long double exact;
                        if constexpr (d.form == OpMsub)
                        {
                            const float acc = operand(s.acc[c]);
                            result[c] = c == 3u ? 0.0f : acc - a * b;
                            exact = c == 3u ? 0.0L : static_cast<long double>(acc) - static_cast<long double>(a) * static_cast<long double>(b);
                        }
                        else
                        {
                            result[c] = c == 3u ? 0.0f : a * b;
                            exact = c == 3u ? 0.0L : static_cast<long double>(a) * static_cast<long double>(b);
                        }
                        laneFlags[c] = exactFlags(result[c], exact);
                        if constexpr (d.productSum)
                        {
                            // calculateFmacProductSticky: OPMSUB uses the cross
                            // operands, including lane w (vs.w * vt.w).
                            const float left = operand(s.vf[fs][crossLeft[c]]);
                            const float right = operand(s.vf[ft][crossRight[c]]);
                            float product = left * right;
                            sticky |= exactFlags(product, static_cast<long double>(left) * static_cast<long double>(right)) & 0xFu;
                        }
                    }
                    else
                    {
                        const float a = operand(s.vf[fs][c]);
                        const float b = second(c);
                        long double exact;
                        if constexpr (d.form == Add)
                        {
                            result[c] = a + b;
                            exact = static_cast<long double>(a) + static_cast<long double>(b);
                        }
                        else if constexpr (d.form == Sub)
                        {
                            result[c] = a - b;
                            exact = static_cast<long double>(a) - static_cast<long double>(b);
                        }
                        else if constexpr (d.form == Mul)
                        {
                            result[c] = a * b;
                            exact = static_cast<long double>(a) * static_cast<long double>(b);
                        }
                        else
                        {
                            const float acc = operand(s.acc[c]);
                            if constexpr (d.form == Madd)
                            {
                                result[c] = acc + a * b;
                                exact = static_cast<long double>(acc) + static_cast<long double>(a) * static_cast<long double>(b);
                            }
                            else
                            {
                                result[c] = acc - a * b;
                                exact = static_cast<long double>(acc) - static_cast<long double>(a) * static_cast<long double>(b);
                            }
                        }
                        laneFlags[c] = exactFlags(result[c], exact);
                        if constexpr (d.productSum)
                        {
                            float product = a * b;
                            sticky |= exactFlags(product, static_cast<long double>(a) * static_cast<long double>(b)) & 0xFu;
                        }
                    }
                }
                if constexpr (d.form == Max || d.form == Mini)
                {
                    for (uint32_t c = 0; c < 4u; ++c)
                        if ((dest & lane(c)) != 0u)
                            s.vf[fd][c] = result[c];
                }
                else
                {
                    pushFlags(v, laneFlags, dest, sticky);
                    float *target = d.toAcc ? s.acc : s.vf[fd];
                    for (uint32_t c = 0; c < 4u; ++c)
                        if ((dest & lane(c)) != 0u)
                            target[c] = result[c];
                }
                return true;
            }
        }
    }
};

// Specialised lower instructions: VU1Interpreter::execLower(WORD) for the
// frequent integer, load/store, move and branch forms, decoded at compile time.
// Other words return false and the caller uses execLower.
struct SuikodenVu1Lower
{
    enum Form : uint8_t
    {
        Unsupported,
        Nop,
        Lq,
        Sq,
        Ilw,
        Iaddiu,
        Isubiu,
        Fmand,
        B,
        Ibeq,
        Ibne,
        Iadd,
        Isub,
        Iaddi,
        Iand,
        Ior,
        Move,
        Mr32,
        Lqi,
        Sqi,
        Isw,
        Fcand,
        Fcor,
        Fcget,
        Ibgez,
        Div,
        Mfir,
        Xtop,
        Xitop
    };

    static constexpr Form decode(uint32_t w)
    {
        if (w == 0x00000000u || w == 0x8000033Cu)
            return Nop;
        switch ((w >> 25) & 0x7Fu)
        {
        case 0x00u: return Lq;
        case 0x01u: return Sq;
        case 0x04u: return Ilw;
        case 0x05u: return Isw;
        case 0x12u: return Fcand;
        case 0x13u: return Fcor;
        case 0x1Cu: return Fcget;
        case 0x2Fu: return Ibgez;
        case 0x08u: return Iaddiu;
        case 0x09u: return Isubiu;
        case 0x1Au: return Fmand;
        case 0x20u: return B;
        case 0x28u: return Ibeq;
        case 0x29u: return Ibne;
        case 0x40u:
            switch (w & 0x3Fu)
            {
            case 0x30u: return Iadd;
            case 0x31u: return Isub;
            case 0x32u: return Iaddi;
            case 0x34u: return Iand;
            case 0x35u: return Ior;
            case 0x3Cu:
            case 0x3Du:
            case 0x3Eu:
            case 0x3Fu:
                switch ((w & 0x3u) | ((w >> 4) & 0x7Cu))
                {
                case 0x30u: return Move;
                case 0x31u: return Mr32;
                case 0x34u: return Lqi;
                case 0x35u: return Sqi;
                case 0x38u: return Div;
                case 0x3Du: return Mfir;
                case 0x68u: return Xtop;
                case 0x69u: return Xitop;
                default: return Unsupported;
                }
            default: return Unsupported;
            }
        default: return Unsupported;
        }
    }

    template <uint32_t W>
    static bool exec(VU1Interpreter &v, uint8_t *vuData, uint32_t dataSize)
    {
        constexpr Form form = decode(W);
        if constexpr (form == Unsupported)
        {
            return false;
        }
        else
        {
            VU1State &s = v.m_state;
            constexpr uint8_t vfT = static_cast<uint8_t>((W >> 16) & 0x1Fu);
            constexpr uint8_t vfS = static_cast<uint8_t>((W >> 11) & 0x1Fu);
            constexpr uint8_t viT = static_cast<uint8_t>((W >> 16) & 0xFu);
            constexpr uint8_t viS = static_cast<uint8_t>((W >> 11) & 0xFu);
            constexpr uint8_t viD = static_cast<uint8_t>((W >> 6) & 0xFu);
            constexpr uint8_t dest = static_cast<uint8_t>((W >> 21) & 0xFu);
            constexpr int16_t imm11 = static_cast<int16_t>(static_cast<int32_t>(W << 21) >> 21);
            auto applyDest = [](float *dst, const float *src) {
                if (dest & 0x8u) dst[0] = src[0];
                if (dest & 0x4u) dst[1] = src[1];
                if (dest & 0x2u) dst[2] = src[2];
                if (dest & 0x1u) dst[3] = src[3];
            };
            auto branchTo = [&]() {
                s.branchPending = true;
                s.branchTarget = (s.pc + 8 + imm11 * 8) & v.microAddressMask();
                s.branchDelay = 1;
            };
            if constexpr (form == Nop)
            {
            }
            else if constexpr (form == Lq)
            {
                uint32_t addr = ((uint32_t)(int32_t)(s.vi[viS] + imm11)) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    float tmp[4];
                    std::memcpy(tmp, vuData + addr, 16);
                    applyDest(s.vf[vfT], tmp);
                }
            }
            else if constexpr (form == Sq)
            {
                uint32_t addr = ((uint32_t)(int32_t)(s.vi[viT] + imm11)) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    uint32_t words[4]{};
                    std::memcpy(words, s.vf[vfS], sizeof(words));
                    SuikodenVu1Upper::pushStore(v, addr, words, dest);
                }
            }
            else if constexpr (form == Ilw)
            {
                uint32_t addr = ((uint32_t)(int32_t)(s.vi[viS] + imm11)) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    constexpr int comp = (dest & 0x8) ? 0 : (dest & 0x4) ? 1 : (dest & 0x2) ? 2 : 3;
                    uint32_t value;
                    std::memcpy(&value, vuData + addr + comp * 4, 4);
                    if constexpr (viT != 0)
                        s.vi[viT] = (int32_t)(int16_t)(value & 0xFFFF);
                }
            }
            else if constexpr (form == Iaddiu || form == Isubiu)
            {
                const int16_t imm = (int16_t)(W & 0x7FF) | ((W >> 10) & 0x7800);
                if constexpr (viT != 0)
                {
                    if constexpr (form == Iaddiu)
                        s.vi[viT] = (int16_t)(s.vi[viS] + imm);
                    else
                        s.vi[viT] = (int16_t)(s.vi[viS] - imm);
                }
            }
            else if constexpr (form == Fmand)
            {
                if constexpr (viT != 0)
                    s.vi[viT] = (int32_t)(s.mac & (uint32_t)(uint16_t)s.vi[viS]);
            }
            else if constexpr (form == B)
            {
                branchTo();
            }
            else if constexpr (form == Ibeq)
            {
                if ((int16_t)v.readBranchVi(viS) == (int16_t)v.readBranchVi(viT))
                    branchTo();
            }
            else if constexpr (form == Ibne)
            {
                if ((int16_t)v.readBranchVi(viS) != (int16_t)v.readBranchVi(viT))
                    branchTo();
            }
            else if constexpr (form == Iadd)
            {
                if constexpr (viD != 0)
                    s.vi[viD] = (int16_t)(s.vi[viS] + s.vi[viT]);
            }
            else if constexpr (form == Isub)
            {
                if constexpr (viD != 0)
                    s.vi[viD] = (int16_t)(s.vi[viS] - s.vi[viT]);
            }
            else if constexpr (form == Iaddi)
            {
                const int16_t imm5 = (int16_t)((int32_t)((W >> 6) & 0x1F) << 27 >> 27);
                if constexpr (viT != 0)
                    s.vi[viT] = (int16_t)(s.vi[viS] + imm5);
            }
            else if constexpr (form == Iand)
            {
                if constexpr (viD != 0)
                    s.vi[viD] = s.vi[viS] & s.vi[viT];
            }
            else if constexpr (form == Ior)
            {
                if constexpr (viD != 0)
                    s.vi[viD] = s.vi[viS] | s.vi[viT];
            }
            else if constexpr (form == Move)
            {
                float tmp[4];
                std::memcpy(tmp, s.vf[vfS], 16);
                applyDest(s.vf[vfT], tmp);
            }
            else if constexpr (form == Mr32)
            {
                float tmp[4] = {s.vf[vfS][1], s.vf[vfS][2], s.vf[vfS][3], s.vf[vfS][0]};
                applyDest(s.vf[vfT], tmp);
            }
            else if constexpr (form == Lqi)
            {
                uint32_t addr = ((uint32_t)(uint16_t)s.vi[viS]) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    float tmp[4];
                    std::memcpy(tmp, vuData + addr, 16);
                    applyDest(s.vf[vfT], tmp);
                }
                if constexpr (viS != 0)
                    s.vi[viS] = (int16_t)(s.vi[viS] + 1);
            }
            else if constexpr (form == Isw)
            {
                uint32_t addr = ((uint32_t)(int32_t)(s.vi[viS] + imm11)) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    const uint32_t val = static_cast<uint32_t>(static_cast<uint16_t>(s.vi[viT] & 0xFFFF));
                    const uint32_t words[4] = {val, val, val, val};
                    SuikodenVu1Upper::pushStore(v, addr, words, dest);
                }
            }
            else if constexpr (form == Fcand)
            {
                s.vi[1] = ((s.clip & (W & 0xFFFFFFu)) != 0) ? 1 : 0;
            }
            else if constexpr (form == Fcor)
            {
                s.vi[1] = ((s.clip | (W & 0xFFFFFFu)) == 0xFFFFFF) ? 1 : 0;
            }
            else if constexpr (form == Fcget)
            {
                if constexpr (viT != 0)
                    s.vi[viT] = static_cast<int32_t>(s.clip & 0x0FFFu);
            }
            else if constexpr (form == Ibgez)
            {
                if ((int16_t)v.readBranchVi(viS) >= 0)
                    branchTo();
            }
            else if constexpr (form == Div)
            {
                constexpr int fsf = (W >> 21) & 0x3;
                constexpr int ftf = (W >> 23) & 0x3;
                const float num = v.normalizeOperand(s.vf[vfS][fsf]);
                const float den = v.normalizeOperand(s.vf[vfT][ftf]);
                uint32_t statusDi = 0u;
                float result = 0.0f;
                if (den == 0.0f)
                {
                    statusDi = num == 0.0f ? 0x10u : 0x20u;
                    result = std::signbit(num) != std::signbit(den)
                                 ? -std::numeric_limits<float>::max()
                                 : std::numeric_limits<float>::max();
                }
                else
                {
                    result = num / den;
                }
                uint32_t ignoredFlags = 0u;
                result = v.normalizeResult(result, ignoredFlags);
                v.queueQ(result, 7u, statusDi);
                SuikodenVu1Queues &q = g_suikodenVu1Queues[v.m_unit == VU1Interpreter::Unit::VU1 ? 1 : 0];
                q.minDue = std::min(q.minDue, v.m_fdiv.readyCycle);
            }
            else if constexpr (form == Mfir)
            {
                float result[4];
                int32_t val = (int32_t)(int16_t)(s.vi[viS] & 0xFFFF);
                std::memcpy(&result[0], &val, 4);
                result[1] = result[0];
                result[2] = result[0];
                result[3] = result[0];
                applyDest(s.vf[vfT], result);
            }
            else if constexpr (form == Xtop)
            {
                if constexpr (viT != 0)
                    s.vi[viT] = (int32_t)(s.top & 0x3FFu);
            }
            else if constexpr (form == Xitop)
            {
                if constexpr (viT != 0)
                    s.vi[viT] = (int32_t)(s.itop & 0x3FFu);
            }
            else if constexpr (form == Sqi)
            {
                uint32_t addr = ((uint32_t)(uint16_t)s.vi[viT]) * 16u;
                addr &= (dataSize - 1);
                if (addr + 16 <= dataSize)
                {
                    uint32_t words[4]{};
                    std::memcpy(words, s.vf[vfS], sizeof(words));
                    SuikodenVu1Upper::pushStore(v, addr, words, dest);
                }
                if constexpr (viT != 0)
                    s.vi[viT] = (int16_t)(s.vi[viT] + 1);
            }
            return true;
        }
    }
};

// Tables produced by tools/vu1/vu1_translate.py (private/generated/vu1); words
// without an entry use execUpper/execLower.
using SuikodenVu1UpperFn = bool (*)(VU1Interpreter &);
SuikodenVu1UpperFn suikodenFindVu1Upper(uint32_t word);
using SuikodenVu1LowerFn = bool (*)(VU1Interpreter &, uint8_t *, uint32_t);
SuikodenVu1LowerFn suikodenFindVu1Lower(uint32_t word);
