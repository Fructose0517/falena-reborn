// VU1 JIT for AArch64 (Apple silicon), built on xbyak_aarch64. Included by ps2_vu1_fast.cpp
// inside its anonymous namespace, after the decoder and the instruction handlers, in place of
// ps2_vu1_jit.inl (the x86-64 JIT, whose block model this follows: see the comments there).
//
// A compiled block runs the pairs from an entry pc up to a branch (or E bit) and its delay
// slot. It keeps the fast engine's model exactly - PS2X_VU1_VERIFY=1 checks it against the
// reference interpreter - but resolves at compile time what the interpreter loop decides for
// every pair: operands, lane masks, latencies, program flow, which register interlocks can
// stall at all, and which operands need no clamp ("Lanes known to be finite"). Q, P and the
// flag pipeline keep the interpreter's state; flag producers, DIV/SQRT/EFU, flag readers,
// XGKICK and the rarer instructions go through the interpreter's handlers.
//
// The block runs in the VU float mode run() sets (FPCR round to zero, flush to zero).
//
// Register use inside a block:
//   x19 = Engine *, x20 = VU1State *, x21 = VU data memory, x22 = current cycle,
//   x23 = cycle budget end, x24 = target of the block's branch (~0 = not taken),
//   x25 = the Engine's jitConst table.
//   v16 holds the upper instruction's result until the lower instruction has run;
//   v0..v7 are scratch (v6, v7 hold constants for a moment).

    constexpr uint32_t kJitMaxPairs = 128u;
    constexpr size_t kJitArenaBytes = size_t(32) << 20;
    constexpr uint32_t kJitDataMask = 0x3FFFu;

    enum JitExit : uint32_t
    {
        JitContinue = 0,     // state.pc is the next pair to run
        JitInterpretOne = 1, // the interpreter runs the pair at state.pc first
        JitProgramEnded = 2, // the E bit's delay slot ran: the program is over
    };

    bool jitEnabled()
    {
        static const bool enabled = []()
        {
            const char *env = std::getenv("PS2X_VU1_JIT");
            return !(env && env[0] == '0');
        }();
        return enabled;
    }

    void jitInitEngine(Engine &e)
    {
        const auto bits = [&](JitConst index, uint32_t value)
        { e.jitConst[index] = _mm_set1_epi32(static_cast<int>(value)); };
        const auto real = [&](JitConst index, float value)
        { e.jitConst[index] = _mm_castps_si128(_mm_set1_ps(value)); };
        bits(JcExp, 0x7F800000u);
        bits(JcSign, 0x80000000u);
        bits(JcMaxMagnitude, 0x7F7FFFFFu);
        bits(JcNegMax, 0xFF7FFFFFu);
        e.jitConst[JcXyz] = _mm_castps_si128(kXyzMask);
        real(JcFtoiLimit, 2147483648.0f);
        bits(JcIntMax, 0x7FFFFFFFu);
        real(JcItof4, 1.0f / 16.0f);
        real(JcItof12, 1.0f / 4096.0f);
        real(JcItof15, 1.0f / 32768.0f);
        real(JcFtoi4, 16.0f);
        real(JcFtoi12, 4096.0f);
        real(JcFtoi15, 32768.0f);
        e.jitConst[JcFlagLimits] = _mm_castpd_si128(_mm_set_pd(static_cast<double>(kFloatMax), -0.0));
        e.jitConst[JcFlagMin] = _mm_castpd_si128(_mm_set_pd(0.0, static_cast<double>(std::numeric_limits<float>::min())));
        real(JcOne, 1.0f);
        for (uint32_t dest = 0; dest < 16u; ++dest)
            e.jitConst[JcLanes + dest] = _mm_castps_si128(kDestMask[dest]);
    }

    // Entry points the generated code calls.
    // commitEvents with a loop of its own for the usual case, flags only (no Q or EFU result pending).
    void jitCommitEvents(Engine *ep)
    {
        Engine &e = *ep;
        const uint64_t now = e.cycle;
        if (e.qPending || e.efu[0].valid || e.efu[1].valid)
        {
            commitEvents(e, now);
            return;
        }
        VU1State &st = *e.st;
        while (e.flagCount != 0u && e.flags[e.flagHead].ready <= now)
        {
            const FlagEntry &entry = e.flags[e.flagHead];
            if (entry.writesMac)
                st.mac = entry.mac;
            if (entry.writesStatus)
            {
                const uint32_t current = entry.status & 0xFu;
                st.status = (st.status & 0xFF0u) | current | ((current | entry.extraSticky) << 6);
            }
            if (entry.writesSticky)
                st.status = (st.status & 0x03Fu) | (entry.status & 0xFC0u);
            if (entry.writesClip)
                st.clip = entry.clip;
            e.flagHead = (e.flagHead + 1u) & 15u;
            --e.flagCount;
        }
        e.nextEvent = e.flagCount != 0u ? e.flags[e.flagHead].ready : kNever;
    }
    void jitFlagOverflow(Engine *e) { reportFlagOverflow(*e); }
    uint64_t jitKickCompletion(Engine *e) { return kickCompletion(*e); }
    void jitStore(Engine *e, uint32_t address, const uint32_t *words, uint32_t dest)
    {
        storeToVu(*e, address, words, static_cast<uint8_t>(dest));
    }

    inline uint32_t laneCount(uint8_t lanes)
    {
        return ((lanes >> 3) & 1u) + ((lanes >> 2) & 1u) + ((lanes >> 1) & 1u) + (lanes & 1u);
    }

    // vblendps immediate that takes the lanes in `lanes` (x = 8) from the second source.
    inline uint8_t blendImm(uint8_t lanes)
    {
        return static_cast<uint8_t>(((lanes >> 3) & 1u) | (((lanes >> 2) & 1u) << 1) | (((lanes >> 1) & 1u) << 2) |
                                    ((lanes & 1u) << 3));
    }

    inline bool backupProducer(const Pair &p) { return (p.flags & PfBranchBackup) && p.viWriteReg != 0u; }

    Pair &jitPairAt(Engine &e, const uint8_t *code, uint32_t pc)
    {
        Pair &p = e.pairs[pc >> 3];
        if (p.epoch != e.epoch)
            decodePair(e, p, code, pc);
        return p;
    }

    // Number of pairs a block starting at `pc` runs (0: the interpreter runs this pair).
    uint32_t jitBlockPairs(Engine &e, const uint8_t *code, uint32_t pc, bool &endsProgram)
    {
        endsProgram = false;
        const auto delaySlotOk = [&](uint32_t at)
        {
            if (at + 8u > kCodeBytes)
                return false;
            const Pair &slot = jitPairAt(e, code, at);
            return !(slot.flags & (PfReserved | PfDBit | PfTBit | PfBranch | PfEBit));
        };
        uint32_t count = 0;
        for (uint32_t at = pc; at + 8u <= kCodeBytes && count < kJitMaxPairs; at += 8u)
        {
            const Pair &p = jitPairAt(e, code, at);
            if (p.flags & (PfReserved | PfDBit | PfTBit))
                break;
            if (p.flags & (PfBranch | PfEBit))
            {
                if ((p.flags & PfBranch) && (p.flags & PfEBit))
                    break;
                if (!delaySlotOk(at + 8u))
                    break;
                endsProgram = (p.flags & PfEBit) != 0u;
                return count + 2u;
            }
            ++count;
        }
        return count;
    }

    // pushFmacFlags (the flags of an FMAC result from the exact result in double precision) in
    // NEON: the lane masks are built with the flag registers' bit order (x is bit 3), so the
    // dest bits and the results need no reordering, and nothing goes through sse2neon's
    // emulated movemask.
    VU1_INLINE float32x4_t jitNormFull(float32x4_t value)
    {
        const uint32x4_t bits = vreinterpretq_u32_f32(value);
        const uint32x4_t exponent = vandq_u32(bits, vdupq_n_u32(0x7F800000u));
        const uint32x4_t sign = vandq_u32(bits, vdupq_n_u32(0x80000000u));
        uint32x4_t out = vbslq_u32(vceqzq_u32(exponent), sign, bits);
        out = vbslq_u32(vceqq_u32(exponent, vdupq_n_u32(0x7F800000u)), vorrq_u32(sign, vdupq_n_u32(0x7F7FFFFFu)), out);
        return vreinterpretq_f32_u32(out);
    }

    // The MAC flags of four exact results: bit 3 - c of each nibble is component c's zero (nibble 0),
    // sign (1), underflow (2) and overflow (3), for the components in `destLanes` (all ones per lane).
    VU1_INLINE uint32_t jitMacFlags(float64x2_t xy, float64x2_t zw, uint32x4_t destLanes)
    {
        const float64x2_t fmax = vdupq_n_f64(static_cast<double>(kFloatMax));
        const float64x2_t fmin = vdupq_n_f64(static_cast<double>(std::numeric_limits<float>::min()));
        const float64x2_t mxy = vabsq_f64(xy), mzw = vabsq_f64(zw);
        const auto narrow = [](uint64x2_t a, uint64x2_t b)
        { return vuzp1q_u32(vreinterpretq_u32_u64(a), vreinterpretq_u32_u64(b)); };
        const uint32x4_t tiny = narrow(vcltq_f64(mxy, fmin), vcltq_f64(mzw, fmin)); // zero or underflow
        const uint32x4_t zero = narrow(vceqzq_f64(mxy), vceqzq_f64(mzw));
        const uint32x4_t sign = narrow(vcltzq_s64(vreinterpretq_s64_f64(xy)), vcltzq_s64(vreinterpretq_s64_f64(zw)));
        const uint32x4_t over = narrow(vcgtq_f64(mxy, fmax), vcgtq_f64(mzw, fmax));
        static const uint32_t kWeights[4] = {8u, 4u, 2u, 1u};
        const uint32x4_t weight = vld1q_u32(kWeights);
        uint32x4_t bits = vandq_u32(tiny, weight);
        bits = vorrq_u32(bits, vandq_u32(sign, vshlq_n_u32(weight, 4)));
        bits = vorrq_u32(bits, vandq_u32(vbicq_u32(tiny, zero), vshlq_n_u32(weight, 8)));
        bits = vorrq_u32(bits, vandq_u32(over, vshlq_n_u32(weight, 12)));
        return vaddvq_u32(vandq_u32(bits, destLanes));
    }

    VU1_INLINE uint32_t jitStatusOf(uint32_t mac)
    {
        return ((mac & 0x000Fu) ? 0x1u : 0u) | ((mac & 0x00F0u) ? 0x2u : 0u) | ((mac & 0x0F00u) ? 0x4u : 0u) |
               ((mac & 0xF000u) ? 0x8u : 0u);
    }

    void jitFmacFlags(Engine *ep, const Pair *pp)
    {
        Engine &e = *ep;
        const Pair &p = *pp;
        const VU1State &st = *e.st;
        const float32x4_t vs = jitNormFull(vld1q_f32(st.vf[p.fs]));
        float32x4_t right;
        switch (p.operand)
        {
        case OBc:
            right = vdupq_n_f32(normScalar(st.vf[p.ft][p.bc]));
            break;
        case OQ:
            right = vdupq_n_f32(normScalar(st.q));
            break;
        case OI:
            right = vdupq_n_f32(normScalar(st.i));
            break;
        default:
            right = jitNormFull(vld1q_f32(st.vf[p.ft]));
            break;
        }
        float32x4_t left = vs;
        const bool outer = p.arith == AOpmula || p.arith == AOpmsub;
        if (outer)
        {
            static const uint8_t kLeft[16] = {4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15};  // y z x w
            static const uint8_t kRight[16] = {8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15}; // z x y w
            left = vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(vs), vld1q_u8(kLeft)));
            right = vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(right), vld1q_u8(kRight)));
        }
        const float64x2_t leftXy = vcvt_f64_f32(vget_low_f32(left)), leftZw = vcvt_high_f64_f32(left);
        const float64x2_t rightXy = vcvt_f64_f32(vget_low_f32(right)), rightZw = vcvt_high_f64_f32(right);
        const float64x2_t productXy = vmulq_f64(leftXy, rightXy), productZw = vmulq_f64(leftZw, rightZw);
        const bool usesAcc = p.arith == AMadd || p.arith == AMsub || p.arith == AOpmsub;
        float64x2_t accXy = vdupq_n_f64(0.0), accZw = vdupq_n_f64(0.0);
        if (usesAcc)
        {
            const float32x4_t acc = jitNormFull(vld1q_f32(st.acc));
            accXy = vcvt_f64_f32(vget_low_f32(acc));
            accZw = vcvt_high_f64_f32(acc);
        }
        float64x2_t exactXy = vdupq_n_f64(0.0), exactZw = vdupq_n_f64(0.0);
        switch (p.arith)
        {
        case AAdd:
            exactXy = vaddq_f64(leftXy, rightXy);
            exactZw = vaddq_f64(leftZw, rightZw);
            break;
        case ASub:
            exactXy = vsubq_f64(leftXy, rightXy);
            exactZw = vsubq_f64(leftZw, rightZw);
            break;
        case AMul:
            exactXy = productXy;
            exactZw = productZw;
            break;
        case AMadd:
            exactXy = vaddq_f64(accXy, productXy);
            exactZw = vaddq_f64(accZw, productZw);
            break;
        case AMsub:
            exactXy = vsubq_f64(accXy, productXy);
            exactZw = vsubq_f64(accZw, productZw);
            break;
        case AOpmula:
            exactXy = productXy;
            exactZw = vsetq_lane_f64(0.0, productZw, 1); // w = +0
            break;
        case AOpmsub:
            exactXy = vsubq_f64(accXy, productXy);
            exactZw = vsetq_lane_f64(0.0, vsubq_f64(accZw, productZw), 1);
            break;
        default:
            break;
        }
        // dest (x is bit 3) as per-lane masks.
        static const uint32_t kLaneBits[4] = {8u, 4u, 2u, 1u};
        const uint32x4_t destLanes = vtstq_u32(vdupq_n_u32(p.dest & 0xFu), vld1q_u32(kLaneBits));
        const uint32_t mac = jitMacFlags(exactXy, exactZw, destLanes);
        const uint32_t status = jitStatusOf(mac);
        const uint32_t sticky = usesAcc ? jitStatusOf(jitMacFlags(productXy, productZw, destLanes)) : 0u;
        if (FlagEntry *entry = pushFlag(e))
        {
            entry->mac = mac;
            entry->status = status;
            entry->extraSticky = sticky;
            entry->writesMac = true;
            entry->writesStatus = true;
        }
    }

    class JitBlockCompiler : public Xbyak_aarch64::CodeGenerator
    {
        using XReg = Xbyak_aarch64::XReg;
        using WReg = Xbyak_aarch64::WReg;
        using VReg = Xbyak_aarch64::VReg;
        using QReg = Xbyak_aarch64::QReg;
        using Label = Xbyak_aarch64::Label;

    public:
        JitBlockCompiler(Engine &e, const uint8_t *code, uint32_t pc, uint32_t count, bool endsProgram,
                         uint8_t *where, size_t room)
            : Xbyak_aarch64::CodeGenerator(room, where), m_e(e), m_pc0(pc), m_n(count), m_endsProgram(endsProgram)
        {
            for (uint32_t i = 0; i < m_n; ++i)
                m_p.push_back(&jitPairAt(e, code, m_pc0 + 8u * i));
            measureOffsets();
            analyze();
            emitBlock();
        }

        // Frame: [0, 16) x29/x30, [16, 80) x19..x26, then the slots.
        static constexpr int kFrame = 144;

        // The block's entry for the block before it (emitChain()).
        const uint8_t *chainEntry() const { return m_chainEntryAddr; }

    private:
        static constexpr int kSpillUp = 80;    // v16 across calls
        static constexpr int kStoreData = 96;  // qword pair handed to jitStore
        static constexpr int kReady = 112;     // stall cycle across the XGKICK helper
        static constexpr int kBackup = 120;    // VI value a branch backup producer replaced
        static constexpr int kShadow = 128;    // VF the upper writes, across a lower handler

        const uint8_t *m_chainEntryAddr = nullptr;
        Engine &m_e;
        const uint32_t m_pc0;
        const uint32_t m_n;
        const bool m_endsProgram;
        std::vector<const Pair *> m_p;

        // Engine field offsets (Engine is not standard layout: measured on the instance).
        int m_cycle = 0, m_st = 0, m_data = 0, m_vfReady = 0, m_viReady = 0, m_cycleBase = 0;
        int m_lastWriteReady = 0, m_qPending = 0, m_qReady = 0, m_efuResourceReady = 0;
        int m_efuValid[2] = {}, m_efuReady[2] = {}, m_efuValue[2] = {};
        int m_kickActive = 0, m_nextEvent = 0, m_backupValid = 0, m_backupReg = 0, m_backupValue = 0;
        int m_kickSource = 0, m_kickWatch = 0;
        int m_sequential = 0, m_stop = 0, m_upResult = 0, m_const = 0;
        int m_qValue = 0, m_qStatusDi = 0, m_flags = 0, m_flagHead = 0, m_flagCount = 0, m_workingClip = 0;
        int m_loopPairs = 0, m_slots = 0;

        // Per-pair analysis.
        std::vector<uint8_t> m_regCheck;  // register interlocks can stall this pair
        std::vector<uint8_t> m_check;     // any stall check (registers or a resource)
        std::vector<uint8_t> m_callsOut;  // runs a handler that can request a stop
        std::vector<uint8_t> m_exitNear;  // an exit point lies within 3 pairs after it
        // A block that goes round on itself has a second copy of its first three pairs for
        // the way round, where the three pairs before are its own last ones: their register
        // checks there (m_loopRegCheck) are those that can find a write not yet done.
        bool m_loopHead = false;
        std::vector<uint8_t> m_loopRegCheck;
        bool m_emittingLoopHead = false;

        // The VF register cache. Registers the block uses most live in xmm6 + slot from the
        // block's start (loaded after the prologue, kept while it goes round on itself) to
        // the epilogue, which every way out passes through; ACC counts as register kAcc.
        // xmm6..xmm15 are callee-saved on Windows, so calls keep them: a register the
        // block writes is written back to the state at the epilogue and before a handler
        // (which reads the state), and one a lower handler can write is read again after.
        static constexpr uint32_t kAcc = 32u;
        static constexpr uint32_t kCacheSlots = 10u;
        int8_t m_slot[33] = {};
        uint8_t m_cached[kCacheSlots] = {};
        uint32_t m_cachedCount = 0u;
        bool m_cacheWrites[33] = {};

        // Lanes known to be finite. The clamp of an operand (emitNorm) only changes lanes
        // with exponent 255, so a lane known to hold none is read as it is: VF0; what the
        // block's arithmetic writes (in the VU float mode a result is finite: its operands
        // are clamped and overflow rounds to FLT_MAX); ITOF and ABS results; copies of such
        // lanes (MOVE, MR32, MAX/MINI of two of them); I after a LOI of a finite immediate.
        // A block that goes round on itself checks at its start that the lanes it reads
        // before writing them are finite (the interpreter runs its first pair if not), so
        // those count too, all the way round; in other blocks what comes from before the
        // block is unknown.
        static constexpr uint32_t kRegI = 33u; // I, for clampedReads()
        struct FiniteLanes
        {
            uint8_t vf[33] = {}; // by register (x = 8), ACC as kAcc
            bool i = false;
            bool operator==(const FiniteLanes &other) const
            {
                return std::memcmp(vf, other.vf, sizeof(vf)) == 0 && i == other.i;
            }
            void meet(const FiniteLanes &other)
            {
                for (uint32_t r = 0; r < 33u; ++r)
                    vf[r] &= other.vf[r];
                i = i && other.i;
            }
        };
        std::vector<FiniteLanes> m_finite;        // before each pair, on the way in
        FiniteLanes m_finiteHead[3];              // before the way round's copy of the first pairs
        FiniteLanes m_entryChecked;               // what the start of a block that goes round checks
        const FiniteLanes *m_finiteNow = nullptr; // before the pair being emitted

        template <typename T>
        int offsetOf(const T &field) const
        {
            return static_cast<int>(reinterpret_cast<const uint8_t *>(&field) - reinterpret_cast<const uint8_t *>(&m_e));
        }

        void measureOffsets()
        {
            m_cycle = offsetOf(m_e.cycle);
            m_st = offsetOf(m_e.st);
            m_data = offsetOf(m_e.data);
            m_vfReady = offsetOf(m_e.vfReady);
            m_viReady = offsetOf(m_e.viReady);
            m_cycleBase = offsetOf(m_e.cycleBase);
            m_lastWriteReady = offsetOf(m_e.lastWriteReady);
            m_qPending = offsetOf(m_e.qPending);
            m_qReady = offsetOf(m_e.qReady);
            m_efuResourceReady = offsetOf(m_e.efuResourceReady);
            for (int k = 0; k < 2; ++k)
            {
                m_efuValid[k] = offsetOf(m_e.efu[k].valid);
                m_efuReady[k] = offsetOf(m_e.efu[k].ready);
                m_efuValue[k] = offsetOf(m_e.efu[k].value);
            }
            m_kickActive = offsetOf(m_e.kickActive);
            m_kickSource = offsetOf(m_e.kickSource);
            m_kickWatch = offsetOf(m_e.kickWatch);
            m_nextEvent = offsetOf(m_e.nextEvent);
            m_backupValid = offsetOf(m_e.backupValid);
            m_backupReg = offsetOf(m_e.backupReg);
            m_backupValue = offsetOf(m_e.backupValue);
            m_sequential = offsetOf(m_e.sequential);
            m_stop = offsetOf(m_e.stop);
            m_upResult = offsetOf(m_e.upResult);
            m_const = offsetOf(m_e.jitConst);
            m_qValue = offsetOf(m_e.qValue);
            m_qStatusDi = offsetOf(m_e.qStatusDi);
            m_flags = offsetOf(m_e.flags);
            m_flagHead = offsetOf(m_e.flagHead);
            m_flagCount = offsetOf(m_e.flagCount);
            m_workingClip = offsetOf(m_e.workingClip);
            m_loopPairs = offsetOf(m_e.jitLoopPairs);
            m_slots = offsetOf(m_e.jitSlots);
        }
        bool readsVf(const Pair &p, uint8_t reg, uint8_t lanes) const
        {
            for (uint32_t r = 0; r < p.readCount; ++r)
                if (p.readReg[r] == reg && (p.readLanes[r] & lanes))
                    return true;
            return false;
        }

        // A write at pair i must reach vfReady/viReady only if a later pair can still
        // stall on it: one of the next three pairs of the block reads it, or the block
        // ends before its latency has passed.
        bool recordVf(uint32_t i, uint8_t reg, uint8_t lanes) const
        {
            if (i + 3u >= m_n)
                return true;
            for (uint32_t j = i + 1u; j <= i + 3u; ++j)
                if (readsVf(*m_p[j], reg, lanes))
                    return true;
            return false;
        }

        bool recordVi(uint32_t i, uint8_t reg) const
        {
            if (i + 3u >= m_n)
                return true;
            for (uint32_t j = i + 1u; j <= i + 3u; ++j)
                if (m_p[j]->viReads & (1u << reg))
                    return true;
            return false;
        }

        // The latency with which pair `w` writes something pair `r` reads (0: nothing).
        static uint32_t readLatency(const Pair &w, const Pair &r)
        {
            uint32_t latency = 0u;
            for (uint32_t k = 0; k < r.readCount; ++k)
            {
                if (w.upTarget == UtVf && w.upReg != 0u && w.upReg == r.readReg[k] && (w.dest & r.readLanes[k]))
                    latency = std::max(latency, kFmacLatency);
                if (w.loWriteReg != 0u && w.loWriteReg == r.readReg[k] && (w.loWriteLanes & r.readLanes[k]))
                    latency = std::max<uint32_t>(latency, w.loLatency);
            }
            if (w.viWriteReg != 0u && (r.viReads & (1u << w.viWriteReg)))
                latency = std::max<uint32_t>(latency, w.viLatency);
            return latency;
        }

        // Whether pair `i` can find a register write of the three pairs before it not yet
        // done; `before(d, i)` is the index of the pair d before it (~0: not the block's).
        template <typename Before>
        bool mayStall(uint32_t i, Before before) const
        {
            for (uint32_t d = 1u; d <= 3u; ++d)
            {
                const uint32_t w = before(d, i);
                if (w >= m_n)
                    return true;
                if (readLatency(*m_p[w], *m_p[i]) > d)
                    return true;
            }
            return false;
        }

        // PS2X_VU1_JIT_DEBUG bits (bisecting a difference PS2X_VU1_VERIFY reports): 1 arithmetic
        // uppers, 2 ABS/ITOF/FTOI, 4 the non-branch lowers go through their handlers.
        static uint32_t debugMask()
        {
            static const uint32_t mask = []()
            {
                const char *env = std::getenv("PS2X_VU1_JIT_DEBUG");
                return env ? static_cast<uint32_t>(std::strtoul(env, nullptr, 0)) : 0u;
            }();
            return mask;
        }

        static bool lowerIsInline(const Pair &p)
        {
            if ((debugMask() & 4u) && !(p.flags & PfBranch) && p.lower != &lowerNop)
                return false;
            static const OpFn inlined[] = {
                &lowerNop, &lowerLoi, &lowerLq, &lowerSq, &lowerIlw, &lowerIsw, &lowerIaddiu, &lowerIsubiu,
                &lowerIaddi, &lowerIadd, &lowerIsub, &lowerIand, &lowerIor, &lowerMove, &lowerMr32, &lowerLqi,
                &lowerSqi, &lowerLqd, &lowerSqd, &lowerMtir, &lowerMfir, &lowerIlwr, &lowerIswr, &lowerMfp,
                &lowerXtop, &lowerXitop, &lowerB, &lowerBal, &lowerJr, &lowerJalr, &lowerIbeq, &lowerIbne,
                &lowerIbltz, &lowerIbgtz, &lowerIblez, &lowerIbgez};
            for (OpFn fn : inlined)
                if (p.lower == fn)
                    return true;
            return false;
        }

        // Whether SQRT, RSQRT and the EFU instructions efuCode() names are compiled inline
        // (PS2X_VU1_JIT_QP=0: through their handlers).
        static bool inlineQp() { return false; } // DIV/SQRT/EFU run through their handlers

        // The EFU instruction the pair's lower is, if the block computes it inline (0: not
        // one of those; the trigonometric and exponential ones go through their handlers).
        static uint8_t efuCode(const Pair &p)
        {
            static const struct
            {
                OpFn fn;
                uint8_t code;
            } inlined[] = {{&lowerEfu<0x70>, 0x70u}, {&lowerEfu<0x71>, 0x71u}, {&lowerEfu<0x72>, 0x72u},
                           {&lowerEfu<0x73>, 0x73u}, {&lowerEfu<0x76>, 0x76u}, {&lowerEfu<0x78>, 0x78u},
                           {&lowerEfu<0x79>, 0x79u}, {&lowerEfu<0x7A>, 0x7Au}};
            if (!inlineQp())
                return 0u;
            for (const auto &op : inlined)
                if (p.lower == op.fn)
                    return op.code;
            return 0u;
        }

        void analyze()
        {
            m_regCheck.assign(m_n, 0u);
            m_check.assign(m_n, 0u);
            m_callsOut.assign(m_n, 0u);
            m_exitNear.assign(m_n, 0u);
            for (uint32_t i = 0; i < m_n; ++i)
            {
                const Pair &p = *m_p[i];
                const bool reads = p.readCount != 0u || p.viReads != 0u;
                // Past the third pair, the three pairs before are the block's own: a check
                // only where one of them writes what this one reads with a latency longer
                // than the pairs in between (a stall only puts them further apart).
                m_regCheck[i] = reads && (i < 3u || mayStall(i, [this](uint32_t d, uint32_t at) { return at >= d ? at - d : ~0u; }));
                m_check[i] = m_regCheck[i] || p.resource != ResNone;
                // (an inline EFU instruction runs its handler when the pipeline is full)
                m_callsOut[i] = !upperIsInline(p) || !lowerIsInline(p) || efuCode(p) != 0u;
            }
            // The way round: before pair k < 3 come pairs k-1.. and then the block's last.
            m_loopHead = m_n >= 6u && loopsOnItself();
            m_loopRegCheck.assign(m_n, 0u);
            if (m_loopHead)
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    const Pair &p = *m_p[i];
                    const bool reads = p.readCount != 0u || p.viReads != 0u;
                    m_loopRegCheck[i] = reads && mayStall(i, [this](uint32_t d, uint32_t at) { return at >= d ? at - d : m_n + at - d; });
                }
            // Exits: before a pair that can stall (to the interpreter), after one that can
            // request a stop, and at the end of the block.
            std::vector<uint8_t> exitBefore(m_n + 1u, 0u);
            exitBefore[m_n] = 1u;
            for (uint32_t k = 0; k < m_n; ++k)
            {
                if (m_check[k])
                    exitBefore[k] = 1u;
                if (m_callsOut[k])
                    exitBefore[k + 1u] = 1u;
            }
            for (uint32_t i = 0; i < m_n; ++i)
                for (uint32_t k = i + 1u; k <= std::min(i + 3u, m_n); ++k)
                    if (exitBefore[k])
                        m_exitNear[i] = 1u;
            chooseCached();
            analyzeFinite();
        }

        // ---- Lanes known to be finite (see m_finite) ----
        static bool isArith(const Pair &p)
        {
            return p.upper == arithHandler(static_cast<Arith>(p.arith), static_cast<Operand>(p.operand));
        }

        static bool isFtoi(const Pair &p)
        {
            return p.upper == &upperFtoi<0> || p.upper == &upperFtoi<4> || p.upper == &upperFtoi<12> ||
                   p.upper == &upperFtoi<15>;
        }

        static bool isItof(const Pair &p)
        {
            return p.upper == &upperItof<0> || p.upper == &upperItof<4> || p.upper == &upperItof<12> ||
                   p.upper == &upperItof<15>;
        }

        // Whether the upper writes a register (emitUpper() emits nothing otherwise).
        static bool upperWrites(const Pair &p)
        {
            return (p.upTarget == UtVf && p.upReg != 0u && p.dest != 0u) || (p.upTarget == UtAcc && p.dest != 0u);
        }

        // The lanes of an arithmetic upper's operands that its result keeps.
        static uint8_t keptLanes(const Pair &p)
        {
            return (p.arith == AOpmula || p.arith == AOpmsub) ? 0xEu : static_cast<uint8_t>(p.dest & 0xFu);
        }

        bool isFinite(uint32_t reg, uint8_t lanes) const
        {
            return reg == kRegI ? m_finiteNow->i : (m_finiteNow->vf[reg] & lanes) == lanes;
        }

        // The operand lanes the pair clamps unless known finite: visit(reg, lanes), I as kRegI.
        template <typename Visit>
        void clampedReads(const Pair &p, Visit visit) const
        {
            if (upperIsInline(p) && upperWrites(p))
            {
                if (isArith(p) && p.arith != AMax && p.arith != AMini)
                {
                    const uint8_t kept = keptLanes(p);
                    visit(p.fs, kept);
                    if (p.operand == OBc)
                        visit(p.ft, laneBit(p.bc));
                    else if (p.operand == OVec)
                        visit(p.ft, kept);
                    else if (p.operand == OI)
                        visit(kRegI, 0xFu);
                    if (p.arith == AMadd || p.arith == AMsub || p.arith == AOpmsub)
                        visit(kAcc, kept);
                }
                else if (isFtoi(p) || p.upper == &upperAbs)
                {
                    visit(p.fs, p.dest);
                }
            }
            const bool rsqrt = inlineQp() && p.lower == &lowerRsqrt;
            if (p.lower == &lowerDiv || rsqrt)
                visit(p.lfs, laneBit(p.fsf));
            if (p.lower == &lowerDiv || rsqrt || (inlineQp() && p.lower == &lowerSqrt))
                visit(p.lft, laneBit(p.ftf));
            switch (efuCode(p))
            {
            case 0x70u:
            case 0x71u:
            case 0x72u:
            case 0x73u:
                visit(p.lfs, 0xEu);
                break;
            case 0x76u:
                visit(p.lfs, 0xFu);
                break;
            case 0x78u:
            case 0x79u:
            case 0x7Au:
                visit(p.lfs, laneBit(p.fsf));
                break;
            default:
                break;
            }
        }

        // The pair's register writes: write(reg, lanes, finite lanes among them), I as kRegI.
        template <typename Write>
        static void pairWrites(const Pair &p, const FiniteLanes &before, Write write)
        {
            // The lower's VF write is lost when the upper writes the same register.
            const bool loVfWrite = !((p.flags & PfShadow) && p.loWriteReg == p.upReg);
            if (loVfWrite && p.loWriteReg != 0u && p.loWriteLanes != 0u)
            {
                uint8_t finite = 0u;
                if (p.lower == &lowerMove)
                    finite = before.vf[p.lfs];
                else if (p.lower == &lowerMr32) // x <- y, y <- z, z <- w, w <- x
                    finite = static_cast<uint8_t>(((before.vf[p.lfs] << 1) & 0xEu) | ((before.vf[p.lfs] >> 3) & 1u));
                write(p.loWriteReg, p.loWriteLanes, finite);
            }
            if (p.flags & PfIBit)
                write(kRegI, 0xFu, ((p.lowerWord >> 23) & 0xFFu) != 0xFFu ? 0xFu : 0u);
            if (upperWrites(p))
            {
                uint8_t finite = 0u;
                if (!upperIsInline(p) || isFtoi(p))
                    finite = 0u;
                else if (isArith(p) && (p.arith == AMax || p.arith == AMini))
                {
                    // One of the two operands, as bits.
                    uint8_t other = 0u;
                    if (p.operand == OVec)
                        other = before.vf[p.ft];
                    else if (p.operand == OBc)
                        other = (before.vf[p.ft] & laneBit(p.bc)) ? 0xFu : 0u;
                    else if (p.operand == OI)
                        other = before.i ? 0xFu : 0u;
                    finite = before.vf[p.fs] & other;
                }
                else if (isArith(p) || isItof(p) || p.upper == &upperAbs)
                    finite = 0xFu;
                write(p.upTarget == UtAcc ? kAcc : p.upReg, p.dest, finite);
            }
        }

        static void finiteStep(const Pair &p, FiniteLanes &s)
        {
            const FiniteLanes before = s;
            pairWrites(p, before, [&](uint32_t reg, uint8_t lanes, uint8_t finite)
                       {
                           if (reg == kRegI)
                               s.i = finite != 0u;
                           else if (reg != 0u)
                               s.vf[reg] = static_cast<uint8_t>((s.vf[reg] & ~lanes) | (finite & lanes)); });
            s.vf[0] = 0xFu;
        }

        void analyzeFinite()
        {
            static const bool enabled = []()
            {
                const char *env = std::getenv("PS2X_VU1_JIT_FINITE"); // 0: every operand clamped
                return !env || env[0] != '0';
            }();
            FiniteLanes entry{};
            entry.vf[0] = 0xFu;
            m_entryChecked = FiniteLanes{};
            const bool loops = loopsOnItself();
            if (enabled && loops)
            {
                // What the first time round reads before writing it.
                FiniteLanes written{};
                for (uint32_t i = 0; i < m_n; ++i)
                {
                    const Pair &p = *m_p[i];
                    clampedReads(p, [&](uint32_t reg, uint8_t lanes)
                                 {
                                     if (reg == kRegI)
                                         m_entryChecked.i = m_entryChecked.i || !written.i;
                                     else if (reg != 0u)
                                         m_entryChecked.vf[reg] |= static_cast<uint8_t>(lanes & ~written.vf[reg]); });
                    pairWrites(p, written, [&](uint32_t reg, uint8_t lanes, uint8_t)
                               {
                                   if (reg == kRegI)
                                       written.i = true;
                                   else
                                       written.vf[reg] |= lanes; });
                }
                for (uint32_t r = 1; r < 33u; ++r)
                    entry.vf[r] = m_entryChecked.vf[r];
                entry.i = m_entryChecked.i;
            }
            m_finite.assign(m_n, FiniteLanes{});
            if (!enabled)
            {
                for (FiniteLanes &head : m_finiteHead)
                    head = FiniteLanes{};
                return;
            }
            // The way in, then (a block that goes round) the way round, whose state meets
            // the way in's at the start of the code both share, until nothing changes.
            const uint32_t shared = m_loopHead ? 3u : 0u;
            FiniteLanes in = entry;
            for (uint32_t i = 0; i < shared; ++i)
            {
                m_finite[i] = in;
                finiteStep(*m_p[i], in);
            }
            FiniteLanes start = in;
            for (;;)
            {
                FiniteLanes s = start;
                for (uint32_t i = shared; i < m_n; ++i)
                {
                    m_finite[i] = s;
                    finiteStep(*m_p[i], s);
                }
                if (!loops)
                    break;
                for (uint32_t i = 0; i < shared; ++i)
                {
                    m_finiteHead[i] = s;
                    finiteStep(*m_p[i], s);
                }
                FiniteLanes next = in;
                next.meet(s);
                if (next == start)
                    break;
                start = next;
            }
        }

        // Which registers the cache keeps: in a block that goes round on itself every one
        // it uses (each use saves a load or a store every time round), in a long one those
        // used at least three times; the most used first, up to the slots there are.
        void chooseCached()
        {
            std::fill(std::begin(m_slot), std::end(m_slot), static_cast<int8_t>(-1));
            std::fill(std::begin(m_cacheWrites), std::end(m_cacheWrites), false);
            m_cachedCount = 0u;
            static const bool enabled = []()
            {
                const char *env = std::getenv("PS2X_VU1_JIT_CACHE"); // 0: VF registers in memory
                return !env || env[0] != '0';
            }();
            const bool loops = loopsOnItself();
            (void)enabled;
            (void)loops;
            if (true) // no VF register cache in this JIT
                return;
            uint32_t uses[33] = {};
            bool writes[33] = {};
            for (uint32_t i = 0; i < m_n; ++i)
            {
                const Pair &p = *m_p[i];
                for (uint32_t r = 0; r < p.readCount; ++r)
                    ++uses[p.readReg[r]];
                const bool arithmetic = p.upper == arithHandler(static_cast<Arith>(p.arith), static_cast<Operand>(p.operand));
                if (arithmetic && (p.arith == AMadd || p.arith == AMsub || p.arith == AOpmsub))
                    ++uses[kAcc];
                if (p.upTarget == UtVf && p.upReg != 0u && p.dest != 0u)
                {
                    ++uses[p.upReg];
                    writes[p.upReg] = true;
                }
                if (p.upTarget == UtAcc && p.dest != 0u)
                {
                    ++uses[kAcc];
                    writes[kAcc] = true;
                }
                if (p.loWriteReg != 0u && p.loWriteLanes != 0u)
                {
                    ++uses[p.loWriteReg];
                    writes[p.loWriteReg] = true;
                }
            }
            const uint32_t least = loops ? 1u : 3u;
            for (uint32_t taken = 0; taken < kCacheSlots; ++taken)
            {
                uint32_t best = 33u;
                for (uint32_t reg = 0; reg < 33u; ++reg)
                    if (m_slot[reg] < 0 && uses[reg] >= least && (best == 33u || uses[reg] > uses[best]))
                        best = reg;
                if (best == 33u)
                    break;
                m_slot[best] = static_cast<int8_t>(m_cachedCount);
                m_cached[m_cachedCount++] = static_cast<uint8_t>(best);
                m_cacheWrites[best] = writes[best] && best != 0u;
            }
        }

        static bool upperIsInline(const Pair &p)
        {
            if (p.upper == &upperNop || p.upper == &upperClip)
                return true;
            if (p.upper == &upperAbs)
                return !(debugMask() & 2u);
            static const OpFn converts[] = {&upperItof<0>, &upperItof<4>, &upperItof<12>, &upperItof<15>,
                                            &upperFtoi<0>, &upperFtoi<4>, &upperFtoi<12>, &upperFtoi<15>};
            for (OpFn fn : converts)
                if (p.upper == fn)
                    return !(debugMask() & 2u);
            return p.upper == arithHandler(static_cast<Arith>(p.arith), static_cast<Operand>(p.operand));
        }

        // ---------------------------------------------------------------------------
        // Registers and memory access
        // ---------------------------------------------------------------------------
        const XReg &rE() const { return x19; }
        const XReg &rS() const { return x20; }
        const XReg &rD() const { return x21; }
        const XReg &rCyc() const { return x22; }
        const XReg &rBud() const { return x23; }
        const XReg &rTgt() const { return x24; }
        const WReg &wTgt() const { return w24; }
        const XReg &rCon() const { return x25; }

        static constexpr int kUp = 16; // v16: the upper's result

        static Xbyak_aarch64::VReg4S s4(int n) { return VReg(static_cast<uint32_t>(n)).s4; }
        static Xbyak_aarch64::VReg16B b16(int n) { return VReg(static_cast<uint32_t>(n)).b16; }
        static QReg qr(int n) { return QReg(static_cast<uint32_t>(n)); }

        // The register an access of `scale` bytes at base + off goes through: the base itself
        // when the scaled offset fits, else x17 = base + off.
        const XReg &ea(const XReg &base, int &off, int scale)
        {
            if (off >= 0 && off % scale == 0 && off / scale < 4096)
                return base;
            mov(x17, static_cast<uint64_t>(static_cast<int64_t>(off)));
            add(x17, base, x17);
            off = 0;
            return x17;
        }
        void ldrW(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 4); ldr(r, ptr(a, static_cast<uint32_t>(off))); }
        void strW(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 4); str(r, ptr(a, static_cast<uint32_t>(off))); }
        void ldrX(const XReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 8); ldr(r, ptr(a, static_cast<uint32_t>(off))); }
        void strX(const XReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 8); str(r, ptr(a, static_cast<uint32_t>(off))); }
        void ldrB(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 1); ldrb(r, ptr(a, static_cast<uint32_t>(off))); }
        void strB(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 1); strb(r, ptr(a, static_cast<uint32_t>(off))); }
        void ldrH(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 2); ldrh(r, ptr(a, static_cast<uint32_t>(off))); }
        void ldrSH(const WReg &r, const XReg &b, int off) { const XReg &a = ea(b, off, 2); ldrsh(r, ptr(a, static_cast<uint32_t>(off))); }
        void ldrQ(int v, const XReg &b, int off) { const XReg &a = ea(b, off, 16); ldr(qr(v), ptr(a, static_cast<uint32_t>(off))); }
        void strQ(int v, const XReg &b, int off) { const XReg &a = ea(b, off, 16); str(qr(v), ptr(a, static_cast<uint32_t>(off))); }
        // Every lane of v from the word at base + off.
        void ld1rW(int v, const XReg &b, int off)
        {
            if (off == 0)
            {
                ld1r(s4(v), ptr(b));
                return;
            }
            mov(x17, static_cast<uint64_t>(off));
            add(x17, b, x17);
            ld1r(s4(v), ptr(x17));
        }

        void movImm(const WReg &r, uint32_t value) { mov(r, static_cast<uint64_t>(value)); }
        void cmpImm(const WReg &r, uint32_t value)
        {
            if (value < 4096u)
            {
                cmp(r, value);
                return;
            }
            movImm(w17, value);
            cmp(r, w17);
        }
        void addImmX(const XReg &d, const XReg &s, uint32_t value)
        {
            if (value < 4096u)
            {
                add(d, s, value);
                return;
            }
            mov(x17, static_cast<uint64_t>(value));
            add(d, s, x17);
        }
        void addImmW(const WReg &d, const WReg &s, int32_t value)
        {
            if (value >= 0 && value < 4096)
                add(d, s, static_cast<uint32_t>(value));
            else if (value < 0 && value > -4096)
                sub(d, s, static_cast<uint32_t>(-value));
            else
            {
                movImm(w17, static_cast<uint32_t>(value));
                add(d, s, w17);
            }
        }

        static int vfOff(uint32_t reg, uint32_t lane = 0u) { return static_cast<int>(offsetof(VU1State, vf) + reg * 16u + lane * 4u); }
        static int viOff(uint32_t reg) { return static_cast<int>(offsetof(VU1State, vi) + reg * 4u); }
        static int stOff(size_t offset) { return static_cast<int>(offset); }
        static int stateOf(uint32_t reg) { return reg == kAcc ? stOff(offsetof(VU1State, acc)) : vfOff(reg); }
        int constOff(uint32_t index) const { return static_cast<int>(index * 16u); }
        int vfReadyOff(uint32_t reg, uint32_t lane) const { return m_vfReady + static_cast<int>(reg * 16u + lane * 4u); }

        Label &newLabel()
        {
            m_labels.emplace_back();
            return m_labels.back();
        }
        std::deque<Label> m_labels;
        std::vector<std::function<void()>> m_cold;
        std::vector<std::pair<uint32_t, Label *>> m_stallExits, m_stopExits;
        Label m_epilogue;
        Label m_loopEntry;
        bool m_upLive = false;

        void callFunction(const void *fn)
        {
            mov(x16, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fn)));
            blr(x16);
        }

        void spill(bool upLive)
        {
            if (upLive)
                strQ(kUp, sp, kSpillUp);
        }

        void reload(bool upLive)
        {
            if (upLive)
                ldrQ(kUp, sp, kSpillUp);
        }

        // Runs an interpreter handler for the pair (it sees the current cycle and pc).
        void callHandler(OpFn fn, const Pair &p, uint32_t pc) { callHandler(fn, p, pc, m_upLive); }

        void callHandler(OpFn fn, const Pair &p, uint32_t pc, bool upLive)
        {
            spill(upLive);
            strX(rCyc(), rE(), m_cycle);
            movImm(w9, pc);
            strW(w9, rS(), stOff(offsetof(VU1State, pc)));
            mov(x0, rE());
            mov(x1, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&p)));
            callFunction(reinterpret_cast<const void *>(fn));
            reload(upLive);
        }

        // norm(): exponent 255 reads as +/-FLT_MAX (denormals are zero through flush-to-zero). On
        // the bits as integers: a negative value's clamped (unsigned) to those of -FLT_MAX, then
        // a positive value's (signed; the negative ones are below it) to those of FLT_MAX.
        void emitNorm(int v)
        {
            // v6 = max magnitude (JcMaxMagnitude), v7 = bits of -FLT_MAX (JcNegMax): adjacent entries.
            ldp(qr(6), qr(7), ptr(rCon(), static_cast<int32_t>(constOff(JcMaxMagnitude))));
            umin(s4(v), s4(v), s4(7));
            smin(s4(v), s4(v), s4(6));
        }

        // The lanes of dest (x = 8) of `value` into VF `reg`, `temp` as scratch.
        void storeVfAt(int stateOffset, int value, uint8_t dest, int temp)
        {
            if (dest == 0xFu)
            {
                strQ(value, rS(), stateOffset);
                return;
            }
            ldrQ(temp, rS(), stateOffset);
            if (laneCount(dest) == 1u)
            {
                const uint32_t c = dest == 8u ? 0u : dest == 4u ? 1u : dest == 2u ? 2u : 3u;
                ins(VReg(static_cast<uint32_t>(temp)).s[c], VReg(static_cast<uint32_t>(value)).s[c]);
            }
            else
            {
                ldrQ(6, rCon(), constOff(JcLanes + dest));
                bit(b16(temp), b16(value), b16(6));
            }
            strQ(temp, rS(), stateOffset);
        }

        void storeVf(uint32_t reg, int value, uint8_t dest, int temp)
        {
            if (reg == 0u || dest == 0u)
                return;
            storeVfAt(vfOff(reg), value, dest, temp);
        }

        void storeAcc(int value, uint8_t dest, int temp)
        {
            if (dest == 0u)
                return;
            storeVfAt(stOff(offsetof(VU1State, acc)), value, dest, temp);
        }

        // VF `reg` (four lanes) into v`target`.
        void loadVf(int target, uint32_t reg) { ldrQ(target, rS(), vfOff(reg)); }

        // VF `reg` (or ACC) as an operand in v`scratch`, clamped (emitNorm) when `clamp`.
        int operandVf(int scratch, uint32_t reg, bool clamp)
        {
            ldrQ(scratch, rS(), stateOf(reg));
            if (clamp)
                emitNorm(scratch);
            return scratch;
        }

        // Lane `lane` of VF `reg` in every lane of v`target`.
        void loadVfLane(int target, uint32_t reg, uint32_t lane) { ld1rW(target, rS(), vfOff(reg, lane)); }

        // writeVi(): sign-extends the low 16 bits of `value` into VI `reg`.
        void storeVi(uint32_t reg, const WReg &value)
        {
            if (reg == 0u)
                return;
            sxth(value, value);
            strW(value, rS(), viOff(reg));
        }

        // w9 = (VI[base] + offset) * 16 & mask, or with the base as unsigned 16 bits.
        void vuAddressSigned(uint32_t base, int32_t offset)
        {
            ldrW(w9, rS(), viOff(base));
            if (offset != 0)
                addImmW(w9, w9, offset);
            lsl(w9, w9, 4);
            and_(w9, w9, static_cast<uint64_t>(kJitDataMask));
        }

        void vuAddressUnsigned(uint32_t base)
        {
            ldrH(w9, rS(), viOff(base));
            lsl(w9, w9, 4);
            and_(w9, w9, static_cast<uint64_t>(kJitDataMask));
        }

        // storeToVu() with the address in w9 and the value in v`value`: the plain write inline, a
        // store into the packet of an XGKICK transfer in flight (Engine::kickWatch) through the handler.
        void emitStore(int value, uint8_t dest, uint32_t pc)
        {
            Label &slow = newLabel();
            Label &done = newLabel();
            ldrW(w10, rE(), m_kickSource);
            sub(w10, w9, w10);
            and_(w10, w10, static_cast<uint64_t>(kJitDataMask));
            ldrW(w11, rE(), m_kickWatch);
            cmp(w10, w11);
            b(Xbyak_aarch64::LO, slow);
            if (dest == 0xFu)
            {
                str(qr(value), ptr(rD(), x9));
            }
            else if (dest != 0u)
            {
                ldr(qr(2), ptr(rD(), x9));
                ldrQ(6, rCon(), constOff(JcLanes + dest));
                bit(b16(2), b16(value), b16(6));
                str(qr(2), ptr(rD(), x9));
            }
            L(done);
            const bool upLive = m_upLive;
            m_cold.push_back([this, &slow, &done, value, dest, pc, upLive]()
                             {
                                 L(slow);
                                 strQ(value, sp, kStoreData);
                                 spill(upLive);
                                 strX(rCyc(), rE(), m_cycle);
                                 movImm(w10, pc);
                                 strW(w10, rS(), stOff(offsetof(VU1State, pc)));
                                 mov(w1, w9);
                                 mov(x0, rE());
                                 add(x2, sp, static_cast<uint32_t>(kStoreData));
                                 movImm(w3, static_cast<uint32_t>(dest));
                                 callFunction(reinterpret_cast<const void *>(&jitStore));
                                 reload(upLive);
                                 b(done); });
        }

        // commitEvents() at the current cycle, then on to `back`.
        void emitCommit(Label &back)
        {
            strX(rCyc(), rE(), m_cycle);
            mov(x0, rE());
            callFunction(reinterpret_cast<const void *>(&jitCommitEvents));
            b(back);
        }

        // ---------------------------------------------------------------------------
        // Stalls
        // ---------------------------------------------------------------------------

        // x9 = max(x9, x10) unsigned.
        void maxInto9() { cmp(x9, x10); csel(x9, x10, x9, Xbyak_aarch64::LO); }

        void emitStallCheck(uint32_t i)
        {
            const Pair &p = *m_p[i];
            if (m_emittingLoopHead ? m_loopRegCheck[i] : m_regCheck[i])
            {
                mov(w9, 0u);
                bool vector = false;
                for (uint32_t r = 0; r < p.readCount; ++r)
                {
                    const uint8_t reg = p.readReg[r];
                    const uint8_t lanes = p.readLanes[r];
                    if (laneCount(lanes) <= 2u)
                    {
                        for (uint32_t c = 0; c < 4u; ++c)
                        {
                            if (!(lanes & laneBit(c)))
                                continue;
                            ldrW(w10, rE(), vfReadyOff(reg, c));
                            maxInto9();
                        }
                        continue;
                    }
                    const int target = vector ? 1 : 0;
                    ldrQ(target, rE(), m_vfReady + static_cast<int>(reg * 16u));
                    if (lanes != 0xFu)
                    {
                        ldrQ(6, rCon(), constOff(JcLanes + lanes));
                        and_(b16(target), b16(target), b16(6));
                    }
                    if (vector)
                        umax(s4(0), s4(0), s4(1));
                    vector = true;
                }
                if (vector)
                {
                    umaxv(Xbyak_aarch64::SReg(0), s4(0));
                    fmov(w10, Xbyak_aarch64::SReg(0));
                    maxInto9();
                }
                for (uint32_t reads = p.viReads; reads != 0u; reads &= reads - 1u)
                {
                    uint32_t reg = 0;
                    while (!(reads & (1u << reg)))
                        ++reg;
                    ldrW(w10, rE(), m_viReady + static_cast<int>(reg * 4u));
                    maxInto9();
                }
                ldrX(x10, rE(), m_cycleBase);
                add(x9, x9, x10);
            }
            else
            {
                mov(w9, 0u);
            }

            switch (p.resource)
            {
            case ResFdiv:
            case ResWaitQ:
            {
                Label &skip = newLabel();
                ldrB(w10, rE(), m_qPending);
                cbz(w10, skip);
                ldrX(x10, rE(), m_qReady);
                maxInto9();
                L(skip);
                break;
            }
            case ResEfu:
                ldrX(x10, rE(), m_efuResourceReady);
                maxInto9();
                break;
            case ResWaitP:
                for (int k = 0; k < 2; ++k)
                {
                    Label &skip = newLabel();
                    ldrB(w10, rE(), m_efuValid[k]);
                    cbz(w10, skip);
                    ldrX(x10, rE(), m_efuReady[k]);
                    maxInto9();
                    L(skip);
                }
                break;
            case ResXgkick:
            {
                Label &skip = newLabel();
                ldrB(w10, rE(), m_kickActive);
                cbz(w10, skip);
                strX(x9, sp, kReady);
                mov(x0, rE());
                callFunction(reinterpret_cast<const void *>(&jitKickCompletion));
                ldrX(x9, sp, kReady);
                mov(x10, x0);
                maxInto9();
                L(skip);
                break;
            }
            default:
                break;
            }

            Label &stall = newLabel();
            Label &resume = newLabel();
            cmp(x9, rCyc());
            b(Xbyak_aarch64::HI, stall);
            L(resume);
            Label &exit = stallExit(i);
            const uint32_t remaining = m_n - i;
            m_cold.push_back([this, &stall, &resume, &exit, remaining]()
                             {
                                 L(stall);
                                 // Past the budget: the interpreter stalls (or stops) there.
                                 addImmX(x10, x9, remaining);
                                 cmp(x10, rBud());
                                 b(Xbyak_aarch64::HI, exit);
                                 mov(rCyc(), x9);
                                 ldrX(x10, rE(), m_nextEvent);
                                 cmp(rCyc(), x10);
                                 b(Xbyak_aarch64::LO, resume);
                                 emitCommit(resume); });
        }

        // A block that goes round on itself counts on the lanes it reads before writing them
        // being finite (m_entryChecked): if one is not, the interpreter runs its first pair.
        void emitEntryCheck()
        {
            bool any = false;
            for (uint32_t reg = 1; reg < 33u; ++reg)
            {
                const uint8_t lanes = m_entryChecked.vf[reg];
                if (lanes == 0u)
                    continue;
                ldrQ(0, rS(), stateOf(reg));
                ldrQ(6, rCon(), constOff(JcExp));
                and_(b16(0), b16(0), b16(6));
                cmeq(s4(0), s4(0), s4(6)); // exponent 255
                if (lanes != 0xFu)
                {
                    ldrQ(7, rCon(), constOff(JcLanes + lanes));
                    and_(b16(0), b16(0), b16(7));
                }
                if (any)
                    orr(b16(1), b16(1), b16(0));
                else
                    mov(b16(1), b16(0));
                any = true;
            }
            if (any)
            {
                umaxv(Xbyak_aarch64::SReg(1), s4(1));
                fmov(w9, Xbyak_aarch64::SReg(1));
                cbnz(w9, stallExit(0u));
            }
            if (m_entryChecked.i)
            {
                ldrW(w9, rS(), stOff(offsetof(VU1State, i)));
                and_(w9, w9, 0x7F800000ull);
                movImm(w10, 0x7F800000u);
                cmp(w9, w10);
                b(Xbyak_aarch64::EQ, stallExit(0u));
            }
        }

        // Whether a block that ends goes on into the next compiled one itself rather than
        // through run() (PS2X_VU1_JIT_CHAIN=0: never; nor while PS2X_VU1_PROFILE counts blocks).
        static bool chaining()
        {
            static const bool enabled = []()
            {
                const char *env = std::getenv("PS2X_VU1_JIT_CHAIN");
                return (!env || env[0] != '0') && std::getenv("PS2X_VU1_PROFILE") == nullptr;
            }();
            return enabled;
        }

        // At the end of the block, with state.pc the next pair and the state written back as
        // for a return: goes on into the block compiled there when run() would call it next
        // (no stop asked for, within the cycle budget), at its entry after the prologue's
        // saves - every block has the same frame. Falls through otherwise.
        void emitChain()
        {
            Label &no = newLabel();
            ldrX(x9, rE(), m_stop);
            ldrB(w9, x9, 0);
            cbnz(w9, no);
            ldrW(w9, rS(), stOff(offsetof(VU1State, pc)));
            lsr(w9, w9, 3);
            movImm(w10, static_cast<uint32_t>(sizeof(JitSlot)));
            mul(w9, w9, w10);
            ldrX(x10, rE(), m_slots);
            add(x9, x10, x9);
            ldrB(w10, x9, static_cast<int>(offsetof(JitSlot, state)));
            cmp(w10, static_cast<uint32_t>(JitCompiled));
            b(Xbyak_aarch64::NE, no);
            ldrH(w10, x9, static_cast<int>(offsetof(JitSlot, pairs)));
            add(x10, x10, rCyc());
            cmp(x10, rBud());
            b(Xbyak_aarch64::HI, no);
            ldrX(x16, x9, static_cast<int>(offsetof(JitSlot, chain)));
            br(x16);
            L(no);
        }

        Label &stallExit(uint32_t k)
        {
            Label &label = newLabel();
            m_stallExits.emplace_back(k, &label);
            return label;
        }

        Label &stopExit(uint32_t k)
        {
            Label &label = newLabel();
            m_stopExits.emplace_back(k, &label);
            return label;
        }

        // ---------------------------------------------------------------------------
        // Upper instructions (result in v16; returns whether it must be written back)
        // ---------------------------------------------------------------------------

        // dst lanes from src lanes as vshufps(dst, src, src, imm) (dst != src).
        void shuffle4(int dst, int src, uint32_t imm)
        {
            for (uint32_t k = 0; k < 4u; ++k)
                ins(VReg(static_cast<uint32_t>(dst)).s[k], VReg(static_cast<uint32_t>(src)).s[(imm >> (2u * k)) & 3u]);
        }

        bool emitUpper(const Pair &p, uint32_t pc)
        {
            const bool writes = (p.upTarget == UtVf && p.upReg != 0u && p.dest != 0u) ||
                                (p.upTarget == UtAcc && p.dest != 0u);
            if (!writes)
                return false;
            if (!upperIsInline(p))
            {
                callHandler(p.upper, p, pc);
                ldrQ(kUp, rE(), m_upResult);
                return true;
            }
            if (p.upper == &upperAbs)
            {
                const int value = operandVf(0, p.fs, !isFinite(p.fs, p.dest));
                ldrQ(6, rCon(), constOff(JcSign));
                bic(b16(kUp), b16(value), b16(6));
                ldrQ(6, rCon(), constOff(JcExp));
                and_(b16(1), b16(kUp), b16(6)); // denormals pass through as +0
                cmeq(s4(1), s4(1), 0);
                bic(b16(kUp), b16(kUp), b16(1));
                return true;
            }
            static const OpFn itofs[] = {&upperItof<0>, &upperItof<4>, &upperItof<12>, &upperItof<15>};
            static const OpFn ftois[] = {&upperFtoi<0>, &upperFtoi<4>, &upperFtoi<12>, &upperFtoi<15>};
            static const uint32_t itofScale[] = {0u, JcItof4, JcItof12, JcItof15};
            static const uint32_t ftoiScale[] = {0u, JcFtoi4, JcFtoi12, JcFtoi15};
            for (uint32_t k = 0; k < 4u; ++k)
            {
                if (p.upper == itofs[k])
                {
                    loadVf(kUp, p.fs);
                    scvtf(s4(kUp), s4(kUp));
                    if (k != 0u)
                    {
                        ldrQ(6, rCon(), constOff(itofScale[k]));
                        fmul(s4(kUp), s4(kUp), s4(6));
                    }
                    return true;
                }
                if (p.upper == ftois[k])
                {
                    int value = operandVf(0, p.fs, !isFinite(p.fs, p.dest));
                    if (k != 0u)
                    {
                        ldrQ(6, rCon(), constOff(ftoiScale[k]));
                        fmul(s4(0), s4(value), s4(6));
                        value = 0;
                    }
                    fcvtzs(s4(kUp), s4(value)); // saturates like the x86 clamp to 0x7FFFFFFF
                    return true;
                }
            }
            emitArith(p);
            return true;
        }

        void emitArith(const Pair &p)
        {
            const bool raw = p.arith == AMax || p.arith == AMini; // compared as bits
            const uint8_t kept = keptLanes(p);
            const int a = operandVf(0, p.fs, !raw && !isFinite(p.fs, kept));
            int b = 1;
            switch (p.operand)
            {
            case OBc:
                loadVfLane(1, p.ft, p.bc);
                if (!raw && !isFinite(p.ft, laneBit(p.bc)))
                    emitNorm(1);
                break;
            case OQ:
                ld1rW(1, rS(), stOff(offsetof(VU1State, q)));
                if (!raw)
                    emitNorm(1);
                break;
            case OI:
                ld1rW(1, rS(), stOff(offsetof(VU1State, i)));
                if (!raw && !isFinite(kRegI, 0xFu))
                    emitNorm(1);
                break;
            default:
                b = operandVf(1, p.ft, !raw && !isFinite(p.ft, kept));
                break;
            }
            switch (p.arith)
            {
            case AAdd:
                fadd(s4(kUp), s4(a), s4(b));
                break;
            case ASub:
                fsub(s4(kUp), s4(a), s4(b));
                break;
            case AMul:
                fmul(s4(kUp), s4(a), s4(b));
                break;
            case AMadd:
            case AMsub:
            {
                const int acc = operandVf(2, kAcc, !isFinite(kAcc, kept));
                fmul(s4(3), s4(a), s4(b));
                if (p.arith == AMadd)
                    fadd(s4(kUp), s4(acc), s4(3));
                else
                    fsub(s4(kUp), s4(acc), s4(3));
                break;
            }
            case AMax:
            case AMini:
                smax(s4(2), s4(a), s4(b));
                smin(s4(3), s4(a), s4(b));
                and_(b16(kUp), b16(a), b16(b));
                sshr(s4(kUp), s4(kUp), 31);
                // both negative: the smaller one as the larger (bits compare as sign-magnitude)
                if (p.arith == AMax)
                    bsl(b16(kUp), b16(3), b16(2));
                else
                    bsl(b16(kUp), b16(2), b16(3));
                break;
            default: // OPMULA / OPMSUB
                shuffle4(2, a, 0xC9u);  // y z x
                shuffle4(4, b, 0xD2u);  // z x y
                fmul(s4(3), s4(2), s4(4));
                if (p.arith == AOpmula)
                {
                    ldrQ(6, rCon(), constOff(JcXyz));
                    and_(b16(kUp), b16(3), b16(6));
                }
                else
                {
                    const int acc = operandVf(2, kAcc, !isFinite(kAcc, kept));
                    fsub(s4(kUp), s4(acc), s4(3));
                    ldrQ(6, rCon(), constOff(JcXyz));
                    and_(b16(kUp), b16(kUp), b16(6));
                }
                break;
            }
        }

        // ---------------------------------------------------------------------------
        // Lower instructions
        // ---------------------------------------------------------------------------

        // branchVi(): a branch right after an IALU write of the same VI reads its old value.
        void loadBranchVi(uint32_t i, const WReg &target, uint8_t reg)
        {
            if (reg == 0u)
            {
                mov(target, 0u);
                return;
            }
            if (i > 0u)
            {
                const Pair &previous = *m_p[i - 1u];
                if (backupProducer(previous) && previous.viWriteReg == reg)
                    ldrW(target, sp, kBackup);
                else
                    ldrW(target, rS(), viOff(reg));
                return;
            }
            Label &normal = newLabel();
            Label &done = newLabel();
            ldrB(w17, rE(), m_backupValid);
            cbz(w17, normal);
            ldrB(w17, rE(), m_backupReg);
            cmp(w17, static_cast<uint32_t>(reg));
            b(Xbyak_aarch64::NE, normal);
            ldrW(target, rE(), m_backupValue);
            b(done);
            L(normal);
            ldrW(target, rS(), viOff(reg));
            L(done);
        }

        void emitBranch(uint32_t i, const Pair &p, uint32_t pc)
        {
            const uint32_t target = (pc + 8u + static_cast<uint32_t>(p.imm * 8)) & 0x3FFFu;
            const uint32_t link = (pc + 16u) / 8u;
            const auto conditional = [&](bool twoRegs, Xbyak_aarch64::Cond takeIf)
            {
                loadBranchVi(i, w9, p.lis);
                sxth(w9, w9);
                if (twoRegs)
                {
                    loadBranchVi(i, w10, p.lit);
                    sxth(w10, w10);
                }
                mov(wTgt(), 0xFFFFFFFFull);
                movImm(w11, target);
                if (twoRegs)
                    cmp(w9, w10);
                else
                    cmp(w9, 0u);
                csel(wTgt(), w11, wTgt(), takeIf);
            };
            if (p.lower == &lowerB)
            {
                movImm(wTgt(), target);
            }
            else if (p.lower == &lowerBal)
            {
                movImm(wTgt(), target);
                if (p.lit != 0u)
                {
                    movImm(w9, link);
                    strW(w9, rS(), viOff(p.lit));
                }
            }
            else if (p.lower == &lowerJr || p.lower == &lowerJalr)
            {
                loadBranchVi(i, w9, p.lis);
                uxth(w9, w9);
                lsl(w9, w9, 3);
                and_(wTgt(), w9, static_cast<uint64_t>(0x3FFFu));
                if (p.lower == &lowerJalr && p.lit != 0u)
                {
                    movImm(w9, link);
                    strW(w9, rS(), viOff(p.lit));
                }
            }
            else if (p.lower == &lowerIbeq)
                conditional(true, Xbyak_aarch64::EQ);
            else if (p.lower == &lowerIbne)
                conditional(true, Xbyak_aarch64::NE);
            else if (p.lower == &lowerIbltz)
                conditional(false, Xbyak_aarch64::LT);
            else if (p.lower == &lowerIbgtz)
                conditional(false, Xbyak_aarch64::GT);
            else if (p.lower == &lowerIblez)
                conditional(false, Xbyak_aarch64::LE);
            else
                conditional(false, Xbyak_aarch64::GE);
        }

        // `vfWrite`: false when the lower's VF write is discarded (the upper writes the
        // same register in this pair).
        void emitLower(uint32_t i, const Pair &p, uint32_t pc, bool vfWrite)
        {
            const OpFn fn = p.lower;
            const bool loadsVf = vfWrite && p.lft != 0u && p.ldest != 0u;
            if (fn == &lowerNop)
                return;
            if (p.flags & PfBranch)
            {
                emitBranch(i, p, pc);
                return;
            }
            if (fn == &lowerLoi)
            {
                movImm(w9, p.lowerWord);
                strW(w9, rS(), stOff(offsetof(VU1State, i)));
            }
            else if (fn == &lowerLq)
            {
                vuAddressSigned(p.lis, p.imm);
                if (loadsVf)
                {
                    ldr(qr(1), ptr(rD(), x9));
                    storeVf(p.lft, 1, p.ldest, 2);
                }
            }
            else if (fn == &lowerSq)
            {
                vuAddressSigned(p.lit, p.imm);
                loadVf(1, p.lfs);
                emitStore(1, p.ldest, pc);
            }
            else if (fn == &lowerIlw || fn == &lowerIlwr)
            {
                if (fn == &lowerIlw)
                    vuAddressSigned(p.lis, p.imm);
                else
                    vuAddressUnsigned(p.lis);
                if (p.lit != 0u)
                {
                    add(x10, rD(), x9);
                    ldrSH(w11, x10, static_cast<int>(lane(p) * 4u));
                    strW(w11, rS(), viOff(p.lit));
                }
            }
            else if (fn == &lowerIsw || fn == &lowerIswr)
            {
                if (fn == &lowerIsw)
                    vuAddressSigned(p.lis, p.imm);
                else
                    vuAddressUnsigned(p.lis);
                ldrH(w11, rS(), viOff(p.lit));
                dup(s4(1), w11);
                emitStore(1, p.ldest, pc);
            }
            else if (fn == &lowerIaddiu || fn == &lowerIsubiu || fn == &lowerIaddi)
            {
                if (p.lit != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lis));
                    addImmW(w9, w9, fn == &lowerIsubiu ? -p.imm : p.imm);
                    storeVi(p.lit, w9);
                }
            }
            else if (fn == &lowerIadd || fn == &lowerIsub)
            {
                if (p.lid != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lis));
                    ldrW(w10, rS(), viOff(p.lit));
                    if (fn == &lowerIadd)
                        add(w9, w9, w10);
                    else
                        sub(w9, w9, w10);
                    storeVi(p.lid, w9);
                }
            }
            else if (fn == &lowerIand || fn == &lowerIor)
            {
                if (p.lid != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lis));
                    ldrW(w10, rS(), viOff(p.lit));
                    if (fn == &lowerIand)
                        and_(w9, w9, w10);
                    else
                        orr(w9, w9, w10);
                    strW(w9, rS(), viOff(p.lid));
                }
            }
            else if (fn == &lowerMove || fn == &lowerMr32)
            {
                if (loadsVf)
                {
                    loadVf(1, p.lfs);
                    if (fn == &lowerMr32)
                        ext(b16(1), b16(1), b16(1), 4u); // y z w x
                    storeVf(p.lft, 1, p.ldest, 2);
                }
            }
            else if (fn == &lowerLqi || fn == &lowerLqd)
            {
                if (fn == &lowerLqd && p.lis != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lis));
                    sub(w9, w9, 1u);
                    storeVi(p.lis, w9);
                }
                vuAddressUnsigned(p.lis);
                if (loadsVf)
                {
                    ldr(qr(1), ptr(rD(), x9));
                    storeVf(p.lft, 1, p.ldest, 2);
                }
                if (fn == &lowerLqi && p.lis != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lis));
                    add(w9, w9, 1u);
                    storeVi(p.lis, w9);
                }
            }
            else if (fn == &lowerSqi || fn == &lowerSqd)
            {
                if (fn == &lowerSqd && p.lit != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lit));
                    sub(w9, w9, 1u);
                    storeVi(p.lit, w9);
                }
                vuAddressUnsigned(p.lit);
                loadVf(1, p.lfs);
                emitStore(1, p.ldest, pc);
                if (fn == &lowerSqi && p.lit != 0u)
                {
                    ldrW(w9, rS(), viOff(p.lit));
                    add(w9, w9, 1u);
                    storeVi(p.lit, w9);
                }
            }
            else if (fn == &lowerMtir)
            {
                if (p.lit != 0u)
                {
                    ldrSH(w9, rS(), vfOff(p.lfs, p.fsf));
                    strW(w9, rS(), viOff(p.lit));
                }
            }
            else if (fn == &lowerMfir)
            {
                if (loadsVf)
                {
                    ldrSH(w9, rS(), viOff(p.lis));
                    dup(s4(1), w9);
                    storeVf(p.lft, 1, p.ldest, 2);
                }
            }
            else if (fn == &lowerMfp)
            {
                if (loadsVf)
                {
                    ld1rW(1, rS(), stOff(offsetof(VU1State, p)));
                    storeVf(p.lft, 1, p.ldest, 2);
                }
            }
            else if (fn == &lowerXtop || fn == &lowerXitop)
            {
                if (p.lit != 0u)
                {
                    ldrW(w9, rS(), stOff(fn == &lowerXtop ? offsetof(VU1State, top) : offsetof(VU1State, itop)));
                    and_(w9, w9, 0x3FFull);
                    strW(w9, rS(), viOff(p.lit));
                }
            }
            else
            {
                // Handler: DIV, SQRT, RSQRT, EFU, the flag readers, XGKICK, FCSET/FSSET, R register.
                const bool keepUpper = !vfWrite && p.loWriteReg != 0u;
                if (keepUpper)
                {
                    loadVf(0, p.upReg);
                    strQ(0, sp, kShadow);
                }
                callHandler(fn, p, pc);
                if (keepUpper)
                {
                    ldrQ(0, sp, kShadow);
                    strQ(0, rS(), vfOff(p.upReg));
                }
            }
        }

        // ---------------------------------------------------------------------------
        // Pairs and the block
        // ---------------------------------------------------------------------------

        void emitBookkeeping(uint32_t i, const Pair &p, bool loVfWrite)
        {
            const bool upVf = p.upTarget == UtVf && p.upReg != 0u && p.dest != 0u;
            const bool loVf = loVfWrite && p.loWriteReg != 0u && p.loWriteLanes != 0u;
            const bool recUp = upVf && recordVf(i, p.upReg, p.dest);
            const bool recLo = loVf && recordVf(i, p.loWriteReg, p.loWriteLanes);
            const bool recVi = p.viWriteReg != 0u && recordVi(i, p.viWriteReg);
            if (recUp || recLo || recVi)
            {
                ldrW(w12, rE(), m_cycleBase);
                sub(w11, w22, w12);
            }
            const auto lanes = [&](uint8_t reg, uint8_t mask, uint32_t latency)
            {
                addImmW(w9, w11, static_cast<int32_t>(latency));
                for (uint32_t c = 0; c < 4u; ++c)
                    if (mask & laneBit(c))
                        strW(w9, rE(), vfReadyOff(reg, c));
            };
            if (recUp)
                lanes(p.upReg, p.dest, kFmacLatency);
            if (recLo)
                lanes(p.loWriteReg, p.loWriteLanes, p.loLatency);
            if (recVi)
            {
                addImmW(w9, w11, static_cast<int32_t>(p.viLatency));
                strW(w9, rE(), m_viReady + static_cast<int>(p.viWriteReg * 4u));
            }
            // lastWriteReady only decides when an ending program is flushed: writes with
            // latency 1 never outlast the pair after them, and latency-4 writes only
            // matter within three pairs of the point the block (or program) can end.
            const bool longWrite = upVf || (loVf && p.loLatency > 1u) || (p.viWriteReg != 0u && p.viLatency > 1u);
            if (longWrite && m_exitNear[i])
            {
                Label &skip = newLabel();
                add(x9, rCyc(), 4u);
                ldrX(x10, rE(), m_lastWriteReady);
                cmp(x9, x10);
                b(Xbyak_aarch64::LS, skip);
                strX(x9, rE(), m_lastWriteReady);
                L(skip);
            }
        }

        void emitPair(uint32_t i)
        {
            const Pair &p = *m_p[i];
            const uint32_t pc = m_pc0 + 8u * i;
            m_finiteNow = m_emittingLoopHead ? &m_finiteHead[i] : &m_finite[i];

            if (m_emittingLoopHead ? (m_loopRegCheck[i] || p.resource != ResNone) : m_check[i])
                emitStallCheck(i);

            // Flag producers read the state before the pair, like the upper itself.
            if (p.flags & PfFmacFlags)
            {
                strX(rCyc(), rE(), m_cycle);
                mov(x0, rE());
                mov(x1, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&p)));
                callFunction(reinterpret_cast<const void *>(&jitFmacFlags));
            }
            if (p.upper == &upperClip)
                callHandler(p.upper, p, pc, false);

            m_upLive = emitUpper(p, pc);

            if (backupProducer(p))
            {
                ldrW(w9, rS(), viOff(p.viWriteReg));
                strW(w9, sp, kBackup);
            }

            // A lower write to the register the upper writes in the same pair is lost.
            const bool loVfWrite = !((p.flags & PfShadow) && p.loWriteReg == p.upReg);
            emitLower(i, p, pc, loVfWrite);

            if (m_upLive)
            {
                if (p.upTarget == UtVf)
                    storeVf(p.upReg, kUp, p.dest, 0);
                else
                    storeAcc(kUp, p.dest, 0);
                m_upLive = false;
            }

            emitBookkeeping(i, p, loVfWrite);

            if (p.flags & PfEBit)
            {
                mov(w9, 1u);
                strB(w9, rS(), stOff(offsetof(VU1State, ebit)));
            }

            // The events due by the next cycle are committed before a pair that can see
            // them, and before the block is left; the others wait (committing later changes
            // nothing as long as nothing reads what they bring up to date).
            add(rCyc(), rCyc(), 1u);
            if (i + 1u >= m_n || needsEventsBefore(*m_p[i + 1u]))
            {
                Label &event = newLabel();
                Label &back = newLabel();
                ldrX(x9, rE(), m_nextEvent);
                cmp(rCyc(), x9);
                b(Xbyak_aarch64::HS, event);
                L(back);
                m_cold.push_back([this, &event, &back]()
                                 {
                                     L(event);
                                     emitCommit(back); });
            }

            if (m_callsOut[i] && i + 1u < m_n)
            {
                ldrX(x9, rE(), m_stop);
                ldrB(w9, x9, 0);
                cbnz(w9, stopExit(i + 1u));
            }
        }
        // Whether a pair reads or replaces what commitEvents() brings up to date - Q, P and
        // the MAC, status and clip flags - or pushes onto the flag pipeline (16 entries), or
        // runs a handler, which sees the whole state.
        bool needsEventsBefore(const Pair &p) const
        {
            if (!upperIsInline(p) || !lowerIsInline(p))
                return true;
            // (FMAC and CLIP flags are not committed here: pushFlag commits what is due when the pipeline fills)
            if (p.upper == arithHandler(static_cast<Arith>(p.arith), static_cast<Operand>(p.operand)) && p.operand == OQ)
                return true;
            // (SQRT and RSQRT replace Q as DIV does; an EFU instruction takes a free entry
            // of the P pipeline, which a due result still holds until committed.)
            static const OpFn readers[] = {&lowerDiv, &lowerSqrt, &lowerRsqrt, &lowerMfp, &lowerFcand, &lowerFceq,
                                           &lowerFcor, &lowerFcget, &lowerFsand, &lowerFsor, &lowerFseq, &lowerFmand,
                                           &lowerFmor, &lowerFmeq};
            return efuCode(p) != 0u || std::find(std::begin(readers), std::end(readers), p.lower) != std::end(readers);
        }

        // Whether the block ends with a branch (and its delay slot) whose target is the
        // block's own first pair: b or a conditional branch, which link nothing.
        bool loopsOnItself() const
        {
            if (m_n < 2u || m_endsProgram)
                return false;
            const Pair &p = *m_p[m_n - 2u];
            if (!(p.flags & PfBranch))
                return false;
            const OpFn plain[] = {&lowerB, &lowerIbeq, &lowerIbne, &lowerIbltz, &lowerIbgtz, &lowerIblez, &lowerIbgez};
            if (std::find(std::begin(plain), std::end(plain), p.lower) == std::end(plain))
                return false;
            const uint32_t pc = m_pc0 + 8u * (m_n - 2u);
            return ((pc + 8u + static_cast<uint32_t>(p.imm * 8)) & 0x3FFFu) == m_pc0;
        }

        // The branch backup state for the pair after `last` (branchVi()).
        void emitBackupState(uint32_t count)
        {
            if (count == 0u)
                return;
            const Pair &last = *m_p[count - 1u];
            if (backupProducer(last))
            {
                mov(w9, 1u);
                strB(w9, rE(), m_backupValid);
                mov(w9, static_cast<uint32_t>(last.viWriteReg));
                strB(w9, rE(), m_backupReg);
                ldrW(w9, sp, kBackup);
                strW(w9, rE(), m_backupValue);
            }
            else
            {
                strB(wzr, rE(), m_backupValid);
            }
        }

        // Leaves the block before pair k (k < m_n) with the interpreter's state there.
        void emitExitBefore(uint32_t k, uint32_t code)
        {
            movImm(w9, m_pc0 + 8u * k);
            strW(w9, rS(), stOff(offsetof(VU1State, pc)));
            if (k > 0u && (m_p[k - 1u]->flags & PfBranch))
            {
                // Between the branch and its delay slot.
                Label &notTaken = newLabel();
                cmn(wTgt(), 1u);
                b(Xbyak_aarch64::EQ, notTaken);
                mov(w9, 1u);
                strB(w9, rS(), stOff(offsetof(VU1State, branchPending)));
                strW(wTgt(), rS(), stOff(offsetof(VU1State, branchTarget)));
                strW(wzr, rS(), stOff(offsetof(VU1State, branchDelay)));
                L(notTaken);
            }
            emitBackupState(k);
            strW(wzr, rE(), m_sequential);
            strX(rCyc(), rE(), m_cycle);
            mov(w0, code);
            b(m_epilogue);
        }

        void emitBlock()
        {
            stp(x29, x30, pre_ptr(sp, -kFrame));
            stp(x19, x20, ptr(sp, static_cast<int32_t>(16)));
            stp(x21, x22, ptr(sp, static_cast<int32_t>(32)));
            stp(x23, x24, ptr(sp, static_cast<int32_t>(48)));
            stp(x25, x26, ptr(sp, static_cast<int32_t>(64)));
            mov(rE(), x0);
            mov(rBud(), x1);
            m_chainEntryAddr = getCurr();
            ldrX(rS(), rE(), m_st);
            ldrX(rD(), rE(), m_data);
            ldrX(rCyc(), rE(), m_cycle);
            addImmX(rCon(), rE(), static_cast<uint32_t>(m_const));
            mov(wTgt(), 0xFFFFFFFFull);
            emitEntryCheck();
            L(m_loopEntry);

            Label &afterHead = newLabel();
            Label &loopHead = newLabel();
            for (uint32_t i = 0; i < m_n; ++i)
            {
                if (m_loopHead && i == 3u)
                    L(afterHead);
                emitPair(i);
            }

            // End of the block.
            const uint32_t lastPc = m_pc0 + 8u * (m_n - 1u);
            const uint32_t fallThrough = lastPc + 8u >= kCodeBytes ? 0u : lastPc + 8u;
            if (loopsOnItself())
            {
                // A branch back to the block's start that is taken goes round again here,
                // as the run's loop would call the block again: within the budget, no stop
                // asked for, the program not ending; with the state an exit leaves.
                Label &leave = newLabel();
                cmpImm(wTgt(), m_pc0);
                b(Xbyak_aarch64::NE, leave);
                addImmX(x9, rCyc(), m_n);
                cmp(x9, rBud());
                b(Xbyak_aarch64::HI, leave);
                ldrX(x9, rE(), m_stop);
                ldrB(w9, x9, 0);
                cbnz(w9, leave);
                ldrB(w9, rS(), stOff(offsetof(VU1State, ebit)));
                cbnz(w9, leave);
                ldrB(w9, rS(), stOff(offsetof(VU1State, haltAfterDelaySlot)));
                cbnz(w9, leave);
                emitBackupState(m_n);
                strW(wzr, rE(), m_sequential);
                ldrX(x9, rE(), m_loopPairs);
                addImmX(x9, x9, m_n);
                strX(x9, rE(), m_loopPairs);
                mov(wTgt(), 0xFFFFFFFFull);
                if (m_loopHead)
                    b(loopHead);
                else
                    b(m_loopEntry);
                L(leave);
            }
            if (m_n >= 2u && (m_p[m_n - 2u]->flags & PfBranch))
            {
                movImm(w9, fallThrough);
                cmn(wTgt(), 1u);
                csel(w9, wTgt(), w9, Xbyak_aarch64::NE);
                strW(w9, rS(), stOff(offsetof(VU1State, pc)));
            }
            else
            {
                movImm(w9, fallThrough);
                strW(w9, rS(), stOff(offsetof(VU1State, pc)));
            }
            emitBackupState(m_n);
            strW(wzr, rE(), m_sequential);
            strX(rCyc(), rE(), m_cycle);
            ldrX(x9, rE(), m_loopPairs);
            addImmX(x9, x9, m_n);
            strX(x9, rE(), m_loopPairs);
            if (!m_endsProgram && chaining())
                emitChain();
            mov(w0, m_endsProgram ? static_cast<uint32_t>(JitProgramEnded) : static_cast<uint32_t>(JitContinue));
            L(m_epilogue);
            ldp(x25, x26, ptr(sp, static_cast<int32_t>(64)));
            ldp(x23, x24, ptr(sp, static_cast<int32_t>(48)));
            ldp(x21, x22, ptr(sp, static_cast<int32_t>(32)));
            ldp(x19, x20, ptr(sp, static_cast<int32_t>(16)));
            ldp(x29, x30, post_ptr(sp, kFrame));
            ret();

            // The way round's copy of the first three pairs.
            if (m_loopHead)
            {
                L(loopHead);
                m_emittingLoopHead = true;
                for (uint32_t i = 0; i < 3u; ++i)
                    emitPair(i);
                m_emittingLoopHead = false;
                b(afterHead);
            }

            // Out-of-line paths (the cold list can grow while it is emitted).
            for (size_t k = 0; k < m_cold.size(); ++k)
                m_cold[k]();
            for (const auto &[k, label] : m_stallExits)
            {
                L(*label);
                emitExitBefore(k, JitInterpretOne);
            }
            for (const auto &[k, label] : m_stopExits)
            {
                L(*label);
                emitExitBefore(k, JitContinue);
            }
        }
    };

    struct JitWriteScope
    {
        JitWriteScope() { pthread_jit_write_protect_np(0); }
        ~JitWriteScope() { pthread_jit_write_protect_np(1); }
    };

    // Compiles the block that starts at `pc` into the engine's arena (or marks the pair
    // for the interpreter).
    void jitCompile(Engine &e, const uint8_t *code, uint32_t pc)
    {
        JitSlot &slot = e.image->slots[pc >> 3];
        bool endsProgram = false;
        const uint32_t count = jitBlockPairs(e, code, pc, endsProgram);
        // PS2X_VU1_JIT_LIMIT=<n> (debugging aid): only the first n blocks are compiled.
        static const long limit = []()
        {
            const char *env = std::getenv("PS2X_VU1_JIT_LIMIT");
            return env ? std::strtol(env, nullptr, 0) : -1L;
        }();
        // Not atomic: compiles only run on the one VU1 thread (the run loop), so no lock is needed.
        static long compiledBlocks = 0;
        if (limit >= 0 && count != 0u)
        {
            if (compiledBlocks >= limit)
            {
                slot.state = JitInterpret;
                return;
            }
            ++compiledBlocks;
            std::fprintf(stderr, "[vu1:jit] block #%ld pc=0x%04x pairs=%u\n", compiledBlocks, pc, count);
        }
        if (count == 0u)
        {
            slot.state = JitInterpret;
            return;
        }
        if (!e.jit.memory)
        {
            e.jit.memory = std::make_unique<JitMemoryOwner>(kJitArenaBytes);
            e.jit.base = e.jit.memory->base;
            e.jit.size = e.jit.memory->base ? kJitArenaBytes : 0u;
            e.jit.used = 0u;
        }
        if (!e.jit.base)
        {
            slot.state = JitInterpret;
            return;
        }
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            uint8_t *where = e.jit.base + e.jit.used;
            const size_t room = e.jit.size - e.jit.used;
            try
            {
                const JitWriteScope writable;
                JitBlockCompiler compiler(e, code, pc, count, endsProgram, where, room);
                const size_t size = compiler.getSize();
                sys_icache_invalidate(where, size);
                e.jit.used += (size + 15u) & ~size_t(15);
                slot.fn = reinterpret_cast<JitBlockFn>(where);
                slot.chain = compiler.chainEntry();
                slot.pairs = static_cast<uint16_t>(count);
                slot.state = JitCompiled;
                return;
            }
            catch (const Xbyak_aarch64::Error &error)
            {
                if (attempt == 0 && e.jit.used != 0u && static_cast<int>(error) == Xbyak_aarch64::ERR_CODE_IS_TOO_BIG)
                {
                    // Arena full: drop every compiled block and start over.
                    for (const std::unique_ptr<CodeImage> &image : e.images)
                        for (JitSlot &other : image->slots)
                            if (other.state == JitCompiled)
                                other = JitSlot{};
                    e.jit.used = 0u;
                    continue;
                }
                std::fprintf(stderr, "[vu1:jit] block at pc=0x%04x not compiled: error %d\n", pc, static_cast<int>(error));
                slot = JitSlot{};
                slot.state = JitInterpret;
                return;
            }
        }
    }
