# Optional cleaner voice resampling (SUIKODEN_VOICE_FILTER=1; DEVLOG "Voices checked").
# The game's voices are 24 kHz. CRI's PSM mixer (CRI_ADXI.IRX, .text+0xA3BC, reached
# through a function pointer) doubles their rate by writing (previous + current) >> 1
# and then the sample, i.e. linear interpolation, whose mirror images above 12 kHz are
# the "sizzle" heard on voices. With the variable set, that function is replaced by host
# code with the same bookkeeping (consumed inputs, written outputs, the odd-output flag
# at +0x14 and the last input at +0x18, the counters at +0x2C/+0x30) whose in-between
# sample comes from a 24-tap half-band filter (windowed sinc, Kaiser beta 6: flat to
# 10 kHz, -63 dB at 14 kHz). It looks 11 input samples ahead, so a voice comes out
# 0.46 ms later. This is an enhancement, not the original output. The hook is armed only
# when the code at the address is this function (first three words checked).
function(suikoden_patch_cri_voice_resample)
    suikoden_spu2_patch(ps2_iop "(^|/)suikoden_spu2_iop_emulator\\.cpp$" "suikoden_spu2v_iop_emulator.cpp"
        "#include \"iop_spu2.h\"\n"
        [=[#include "iop_spu2.h"
#include <array>
#include <unordered_map>
]=]
        "        bool step(CpuState &cpu)\n        {\n            if (cpu.stopped)\n                return false;\n"
        [=[        // ---- CRI voice resampler replacement (tools/cmake/cri-voice-resample.cmake) ----
        static constexpr uint32_t kCriResampleOffset = 0xA3BCu;
        static constexpr int kCriTaps = 12;
        struct CriResampleState
        {
            std::array<int16_t, 2 * kCriTaps> history{}; // newest last
            uint64_t inputs = 0;   // inputs seen since the stream started
            uint32_t counter = 0;  // the object's +0x2C after our last call
            int16_t held = 0;      // the even output deferred by an odd output count
        };
        bool criVoiceFilter = [] { const char *v = std::getenv("SUIKODEN_VOICE_FILTER"); return v && v[0] == '1'; }();
        uint32_t criResampleAddress = 0u;
        std::unordered_map<uint32_t, CriResampleState> criResampleStates;

        void refreshCriResampleAddress()
        {
            criResampleAddress = 0u;
            for (const auto &[id, module] : modules)
            {
                if (module.name.rfind("CRI_ADXI", 0) != 0 || module.size <= kCriResampleOffset + 12u)
                    continue;
                const uint32_t at = module.base + kCriResampleOffset;
                if (memory.read32(at) == 0x8FAF0010u && memory.read32(at + 4u) == 0x8C890014u &&
                    memory.read32(at + 8u) == 0x8DE20000u)
                    criResampleAddress = at;
            }
        }

        // Pushes one input and returns the pair for the input kCriTaps - 1 back: the
        // half-band sample between it and the one before, then that input.
        static std::pair<int16_t, int16_t> criFilterPush(CriResampleState &s, int16_t x)
        {
            static constexpr double kC[kCriTaps] = {
                0.633385687779, -0.202531968226, 0.111727593989, -0.070197236726, 0.045806108151, -0.029852249411,
                0.018969883444, -0.011516737576, 0.006524668143, -0.003328973008, 0.001424938593, -0.000411715153};
            for (int i = 0; i + 1 < 2 * kCriTaps; ++i)
                s.history[i] = s.history[i + 1];
            s.history[2 * kCriTaps - 1] = x;
            ++s.inputs;
            // history[2K-1] is x[n]; the output input is m = n - (K - 1) at index K.
            double mid = 0.0;
            for (int k = 1; k <= kCriTaps; ++k)
                mid += kC[k - 1] * (static_cast<double>(s.history[kCriTaps - k]) + s.history[kCriTaps - 1 + k]);
            const double rounded = mid < 0.0 ? mid - 0.5 : mid + 0.5;
            const int32_t clamped = std::clamp(static_cast<int32_t>(rounded), -32768, 32767);
            return {static_cast<int16_t>(clamped), s.history[kCriTaps]};
        }

        // Same contract as CRI_ADXI .text+0xA3BC: a0 object, a1 inputs (s16), a2 -> input
        // count in / consumed out, a3 outputs, [sp+0x10] -> output room in / written out.
        void criResample(CpuState &cpu)
        {
            const uint32_t object = cpu.gpr[4], source = cpu.gpr[5], inCountAt = cpu.gpr[6], dest = cpu.gpr[7];
            const uint32_t outCountAt = memory.read32(cpu.gpr[29] + 0x10u);
            const uint32_t pending = memory.read32(object + 0x14u);
            int16_t last = static_cast<int16_t>(memory.read32(object + 0x18u));
            const int32_t room = static_cast<int32_t>(memory.read32(outCountAt)) - static_cast<int32_t>(pending);
            int32_t count = room >> 1;
            const int32_t available = static_cast<int32_t>(memory.read32(inCountAt)) - 1;
            if (available < count)
                count = available;
            CriResampleState &s = criResampleStates[object];
            const uint32_t counter = memory.read32(object + 0x2Cu);
            if (counter != s.counter || counter == 0u)
                s = CriResampleState{}; // a new stream (or a loaded state)
            const bool odd = (room & 1) != 0;
            const int32_t consumed = std::max(count, 0) + (odd ? 1 : 0);
            std::vector<int16_t> in(static_cast<size_t>(std::max(consumed, 0)));
            if (!in.empty())
                (void)memory.readRam(source, in.data(), in.size() * 2u);
            std::vector<int16_t> out;
            out.reserve(in.size() * 2u + 1u);
            if (pending != 0u)
                out.push_back(s.held);
            for (int32_t i = 0; i < std::max(count, 0); ++i)
            {
                const auto [mid, even] = criFilterPush(s, in[static_cast<size_t>(i)]);
                out.push_back(mid);
                out.push_back(even);
                last = in[static_cast<size_t>(i)];
            }
            uint32_t newPending = 0u;
            if (odd)
            {
                const auto [mid, even] = criFilterPush(s, in.back());
                out.push_back(mid);
                s.held = even;
                last = in.back();
                newPending = 1u;
            }
            if (!out.empty())
                (void)memory.writeRam(dest, out.data(), out.size() * 2u);
            const uint32_t outputs = static_cast<uint32_t>(out.size());
            const uint32_t inputs = static_cast<uint32_t>(std::max(count, 0)) + newPending;
            memory.write32(object + 0x14u, newPending);
            memory.write32(object + 0x18u, static_cast<uint32_t>(static_cast<int32_t>(last)));
            memory.write32(object + 0x2Cu, counter + inputs);
            memory.write32(object + 0x30u, memory.read32(object + 0x30u) + outputs);
            memory.write32(inCountAt, inputs);
            memory.write32(outCountAt, outputs);
            s.counter = counter + inputs;
            // The original's cost: about 11 instructions per input.
            totalInstructions += 20u + 11u * inputs;
            totalCycles += 20u + 11u * inputs;
            cpu.pc = cpu.gpr[31];
            cpu.branchPending = false;
        }

        bool step(CpuState &cpu)
        {
            if (cpu.stopped)
                return false;
            if (criVoiceFilter && cpu.pc == criResampleAddress && criResampleAddress != 0u)
            {
                criResample(cpu);
                return true;
            }
]=]
        "                const uint64_t target = totalCycles + cycles;\n"
        [=[                const uint64_t target = totalCycles + cycles;
                if (criVoiceFilter)
                    refreshCriResampleAddress();
]=])
endfunction()
