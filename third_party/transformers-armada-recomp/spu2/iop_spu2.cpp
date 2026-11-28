#include "iop_spu2.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2x::iop::detail
{
    namespace
    {
        // Registers of a core, as offsets from its base (0 or 0x400).
        constexpr uint32_t kVoiceParameters = 0x000u; // 24 voices of 16 bytes
        constexpr uint32_t kVolumeLeft = 0x0u;
        constexpr uint32_t kVolumeRight = 0x2u;
        constexpr uint32_t kPitch = 0x4u;
        constexpr uint32_t kAdsr1 = 0x6u;
        constexpr uint32_t kAdsr2 = 0x8u;
        constexpr uint32_t kEnvelope = 0xAu;
        constexpr uint32_t kCurrentLeft = 0xCu;
        constexpr uint32_t kCurrentRight = 0xEu;
        constexpr uint32_t kPitchModulation = 0x180u; // PMON
        constexpr uint32_t kNoise = 0x184u;           // NON
        constexpr uint32_t kMixLeft = 0x188u;         // VMIXL
        constexpr uint32_t kWetLeft = 0x18Cu;         // VMIXEL: to the reverb
        constexpr uint32_t kMixRight = 0x190u;        // VMIXR
        constexpr uint32_t kWetRight = 0x194u;        // VMIXER
        constexpr uint32_t kMixer = 0x198u;           // MMIX
        constexpr uint32_t kAttributes = 0x19Au;      // ATTR
        constexpr uint32_t kInterruptAddress = 0x19Cu; // IRQA
        constexpr uint32_t kKeyOn = 0x1A0u;
        constexpr uint32_t kKeyOff = 0x1A4u;
        constexpr uint32_t kTransferAddress = 0x1A8u; // TSA
        constexpr uint32_t kData = 0x1ACu;
        constexpr uint32_t kStreamControl = 0x1B0u; // ADMAS
        constexpr uint32_t kVoiceAddresses = 0x1C0u; // 24 voices of 12 bytes: SSA, LSAX, NAX
        // The reverb's area in sample memory: its start (ESA, high word first), 22 addresses in
        // pairs - in 16-bit words, relative to the area's moving position, in the order of the
        // PS1's dAPF1 .. mRAPF2 - and its end's high bits (EEA: the end is xFFFF).
        constexpr uint32_t kEffectStart = 0x2E0u;
        constexpr uint32_t kEffectAddresses = 0x2E4u;
        constexpr uint32_t kEffectEnd = 0x33Cu;
        constexpr uint32_t kEndPoints = 0x340u;      // ENDX
        constexpr uint32_t kStatus = 0x344u;         // STATX

        // Registers of both cores, from 0x760 (core 1 follows 0x28 later).
        constexpr uint32_t kCoreVolumes = 0x760u;
        constexpr uint32_t kCoreVolumesStep = 0x28u;
        constexpr uint32_t kMasterLeft = 0x0u;
        constexpr uint32_t kMasterRight = 0x2u;
        constexpr uint32_t kExternalLeft = 0x8u; // AVOL: the other core's output
        constexpr uint32_t kExternalRight = 0xAu;
        constexpr uint32_t kStreamLeft = 0xCu; // BVOL: the samples streamed from DMA
        constexpr uint32_t kStreamRight = 0xEu;
        constexpr uint32_t kEffectVolumeLeft = 0x4u; // EVOL: the reverb's output
        constexpr uint32_t kEffectVolumeRight = 0x6u;
        constexpr uint32_t kInterruptInfo = 0x7C2u;

        // The reverb's addresses (kEffectAddresses + 4 x this) and coefficients (among the
        // cores' volumes, kCoreVolumes + this), by the PS1's names (psx-spx, "SPU Reverb").
        enum EffectAddress : uint32_t
        {
            dAPF1, dAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF,
            mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2,
        };
        enum EffectCoefficient : uint32_t
        {
            vIIR = 0x14u, vCOMB1 = 0x16u, vCOMB2 = 0x18u, vCOMB3 = 0x1Au, vCOMB4 = 0x1Cu, vWALL = 0x1Eu,
            vAPF1 = 0x20u, vAPF2 = 0x22u, vLIN = 0x24u, vRIN = 0x26u,
        };

        // MMIX: where a core's voices, its DMA stream and its external input go, dry (to the
        // output) and wet (to the reverb).
        constexpr uint16_t kVoicesDryLeft = 0x800u, kVoicesDryRight = 0x400u;
        constexpr uint16_t kVoicesWetLeft = 0x200u, kVoicesWetRight = 0x100u;
        constexpr uint16_t kStreamDryLeft = 0x80u, kStreamDryRight = 0x40u;
        constexpr uint16_t kStreamWetLeft = 0x20u, kStreamWetRight = 0x10u;
        constexpr uint16_t kExternalDryLeft = 0x8u, kExternalDryRight = 0x4u;
        constexpr uint16_t kExternalWetLeft = 0x2u, kExternalWetRight = 0x1u;

        // What the cores write to sample memory each sample (0x200 words each, at the streams'
        // position): voices 1 and 3 after their envelopes, the voices' mixes (dry left, dry right,
        // wet left, wet right), and core 0's output (left, right) before its master volume.
        constexpr uint32_t kCaptureVoice1[2] = {0x400u, 0xC00u};
        constexpr uint32_t kCaptureVoice3[2] = {0x600u, 0xE00u};
        constexpr uint32_t kCaptureMix[2] = {0x1000u, 0x1800u};
        constexpr uint32_t kCaptureOutput = 0x800u;

        constexpr uint16_t kAttrEffects = 0x80u; // the reverb writes its area (it reads it either way)
        constexpr uint16_t kAttrInterrupt = 0x40u;
        constexpr uint16_t kStatusReady = 0x80u;
        constexpr uint16_t kStatusBusy = 0x400u;

        constexpr uint8_t kBlockEnd = 1u;
        constexpr uint8_t kBlockRepeat = 2u;
        constexpr uint8_t kBlockLoopStart = 4u;

        constexpr uint32_t kAddressMask = 0xFFFFFu;
        constexpr uint32_t kBlockMask = 0xFFFF8u;
        // Where a core reads the samples streamed to it: 512 for the left channel, then
        // 512 for the right one.
        constexpr uint32_t kStreamArea = 0x2000u;
        constexpr uint32_t kStreamAreaStep = 0x400u;
        constexpr uint32_t kStreamHalf = 0x100u;
        // A DMA transfer moves a 16-bit word about every four cycles.
        constexpr uint64_t kCyclesPerDmaWord = 4u;

        int32_t clamp16(int32_t value)
        {
            return std::clamp<int32_t>(value, -0x8000, 0x7FFF);
        }

        // The rate machine shared by the envelope and the volume sweeps: every so many
        // samples the level moves by a step, both given by a 5-bit shift.
        void stepLevel(int32_t &level, uint32_t &counter, int shift, int step, bool exponential, bool decreasing)
        {
            uint32_t counterStep = 0x8000u >> std::max(0, shift - 11);
            int32_t levelStep = step * (1 << std::max(0, 11 - shift));
            if (exponential)
            {
                if (decreasing)
                    levelStep = static_cast<int16_t>((levelStep * level) >> 15);
                else if (level > 0x6000)
                    counterStep >>= 2;
            }
            counter += std::max<uint32_t>(1u, counterStep);
            if (counter >= 0x8000u)
            {
                counter = 0u;
                level = std::clamp<int32_t>(level + levelStep, 0, 0x7FFF);
            }
        }

        // The voices' interpolation table (psx-spx, "4-Point Gaussian Interpolation": the PS1's,
        // which the SPU2 keeps): a four-term cosine window, every four taps a quarter period apart
        // summing to 7F80h (+-1).
        constexpr int16_t kGauss[512] = {
            -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
            0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 3,
            3, 4, 4, 5, 5, 6, 7, 7, 8, 9, 9, 10, 11, 12, 13, 14,
            15, 16, 17, 18, 19, 21, 22, 24, 25, 27, 28, 30, 32, 33, 35, 37,
            39, 41, 44, 46, 48, 51, 53, 56, 58, 61, 64, 67, 70, 73, 77, 80,
            84, 87, 91, 95, 99, 103, 107, 111, 116, 120, 125, 130, 135, 140, 145, 150,
            156, 161, 167, 173, 179, 186, 192, 199, 205, 212, 219, 227, 234, 242, 250, 257,
            266, 274, 283, 291, 300, 309, 319, 328, 338, 348, 358, 369, 379, 390, 401, 412,
            424, 436, 448, 460, 473, 485, 498, 512, 525, 539, 553, 567, 582, 597, 612, 627,
            643, 659, 675, 692, 708, 726, 743, 761, 779, 797, 816, 835, 854, 874, 894, 914,
            935, 956, 977, 999, 1020, 1043, 1066, 1089, 1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
            1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508, 1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
            1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031, 2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
            2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668, 2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
            3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427, 3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
            3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315, 4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
            4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332, 5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
            5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475, 6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
            7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735, 7817, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
            8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097, 9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
            9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
            11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
            12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577, 13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
            14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
            15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
            17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001, 18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
            18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
            19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
            21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399, 21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
            21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
            22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
            22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927, 22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
        };

        // The hardware's interpolation of the four newest samples (oldest first), by bits 4-11 of
        // the pitch counter: between the second and the third.
        int32_t interpolate(const int16_t *history, uint32_t fraction)
        {
            const uint32_t i = (fraction >> 4u) & 0xFFu;
            int32_t out = (kGauss[0x0FFu - i] * history[0]) >> 15;
            out += (kGauss[0x1FFu - i] * history[1]) >> 15;
            out += (kGauss[0x100u + i] * history[2]) >> 15;
            out += (kGauss[0x000u + i] * history[3]) >> 15;
            return out;
        }

        // The cubic curve the model used before (PS2X_SPU2_INTERPOLATION=cubic, for comparison).
        int32_t interpolateCubic(const int16_t *history, uint32_t fraction)
        {
            const int64_t y0 = history[0], y1 = history[1], y2 = history[2], y3 = history[3];
            const int64_t mu = fraction & 0xFFFu;
            const int64_t a3 = -y0 + 3 * y1 - 3 * y2 + y3;
            const int64_t a2 = 2 * y0 - 5 * y1 + 4 * y2 - y3;
            const int64_t a1 = -y0 + y2;
            int64_t value = ((a3 * mu) >> 12) + a2;
            value = ((value * mu) >> 12) + a1;
            value = ((value * mu) >> 12) + 2 * y1;
            return clamp16(static_cast<int32_t>(value >> 1));
        }

        // The reverb's resampling filter, in and out (psx-spx, "Reverb Buffer Resampling"): 39 taps,
        // half-band (every other one zero but the middle), centred - 19 samples each way.
        constexpr int32_t kReverbTaps[39] = {
            -1, 0, 2, 0, -10, 0, 35, 0, -103, 0, 266, 0, -616, 0, 1332, 0, -2960, 0, 10246, 16384,
            10246, 0, -2960, 0, 1332, 0, -616, 0, 266, 0, -103, 0, 35, 0, -10, 0, 2, 0, -1,
        };
        // The 21 that are not zero: every other one, and the middle.
        constexpr uint32_t kReverbTapAt[21] = {0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 19, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38};

        int32_t reverbFilter(const int16_t *history)
        {
            int32_t sum = 0;
            for (const uint32_t tap : kReverbTapAt)
                sum += kReverbTaps[tap] * history[tap];
            return sum;
        }

        bool envOff(const char *name)
        {
            const char *value = std::getenv(name);
            return value != nullptr && value[0] == '0';
        }
    }

    IopSpu2::IopSpu2()
        : m_ram(kRamWords)
    {
        reset();
    }

    void IopSpu2::reset()
    {
        m_registers.fill(0u);
        std::fill(m_ram.begin(), m_ram.end(), uint16_t{0});
        for (Core &core : m_cores)
            core = Core{};
        for (ReverbHistory &history : m_reverb)
            history = ReverbHistory{};
        m_cycle = 0u;
        m_outPosition = 0u;
        m_finishedStreams = 0u;
        m_interruptRaised[0] = m_interruptRaised[1] = false;
        m_interruptPending = false;
        m_output.clear();
    }

    uint32_t IopSpu2::pair(uint32_t offset) const noexcept
    {
        return static_cast<uint32_t>(reg(offset)) | (static_cast<uint32_t>(reg(offset + 2u)) << 16u);
    }

    uint32_t IopSpu2::addressPair(uint32_t offset) const noexcept
    {
        return ((static_cast<uint32_t>(reg(offset)) << 16u) | reg(offset + 2u)) & kAddressMask;
    }

    void IopSpu2::checkInterruptAddress(uint32_t address)
    {
        if (((reg(kAttributes) | reg(0x400u + kAttributes)) & kAttrInterrupt) == 0u)
            return; // (neither core's interrupt on: the common case, several dozen times a sample)
        // Either core reports an access to its address, whichever core made it.
        for (int core = 0; core < 2; ++core)
        {
            const uint32_t base = static_cast<uint32_t>(core) * 0x400u;
            if (m_interruptRaised[core] || (reg(base + kAttributes) & kAttrInterrupt) == 0u ||
                addressPair(base + kInterruptAddress) != address)
                continue;
            m_interruptRaised[core] = true;
            reg(kInterruptInfo) = static_cast<uint16_t>(reg(kInterruptInfo) | (4u << core));
            m_interruptPending = true;
        }
    }

    void IopSpu2::writeRam(uint32_t address, uint16_t value)
    {
        address &= kAddressMask;
        checkInterruptAddress(address);
        m_ram[address] = value;
    }

    void IopSpu2::writeCapture(uint32_t address, int32_t value)
    {
        address &= kAddressMask;
        checkInterruptAddress(address);
        m_ram[address] = static_cast<uint16_t>(clamp16(value));
    }

    void IopSpu2::setSlide(Slide &slide, uint16_t value)
    {
        slide.reg = value;
        if ((value & 0x8000u) == 0u)
            slide.value = static_cast<int16_t>(value << 1u); // 15 bits, signed
        else
            slide.counter = 0u;
    }

    void IopSpu2::stepSlide(Slide &slide)
    {
        if ((slide.reg & 0x8000u) == 0u)
            return;
        const bool decreasing = (slide.reg & 0x2000u) != 0u;
        int step = 7 - static_cast<int>(slide.reg & 3u);
        if (decreasing)
            step = ~step;
        stepLevel(slide.value, slide.counter, (slide.reg >> 2u) & 0x1Fu, step, (slide.reg & 0x4000u) != 0u, decreasing);
    }

    void IopSpu2::stepEnvelope(Voice &voice)
    {
        int shift = 0;
        int step = 0;
        bool exponential = false;
        bool decreasing = false;
        int32_t target = 0;
        switch (voice.phase)
        {
        case Attack:
        {
            const int rate = (voice.adsr1 >> 8u) & 0x7Fu;
            shift = rate >> 2;
            step = 7 - (rate & 3);
            exponential = (voice.adsr1 & 0x8000u) != 0u;
            target = 0x7FFF;
            break;
        }
        case Decay:
            shift = (voice.adsr1 >> 4u) & 0xFu;
            step = -8;
            exponential = true;
            decreasing = true;
            target = static_cast<int32_t>((voice.adsr1 & 0xFu) + 1u) << 11;
            break;
        case Sustain:
        {
            const int rate = (voice.adsr2 >> 6u) & 0x7Fu;
            shift = rate >> 2;
            step = 7 - (rate & 3);
            exponential = (voice.adsr2 & 0x8000u) != 0u;
            decreasing = (voice.adsr2 & 0x4000u) != 0u;
            if (decreasing)
                step = ~step;
            break;
        }
        case Release:
            shift = voice.adsr2 & 0x1Fu;
            step = -8;
            exponential = (voice.adsr2 & 0x20u) != 0u;
            decreasing = true;
            break;
        default:
            return;
        }

        stepLevel(voice.envelope, voice.envelopeCounter, shift, step, exponential, decreasing);

        if (voice.phase == Sustain)
        {
            // Sustain lasts until the key is released, or until it has faded out.
            if (voice.envelope == 0 && decreasing)
                voice.phase = Stopped;
            return;
        }
        if (decreasing ? voice.envelope <= target : voice.envelope >= target)
        {
            if (voice.phase == Release)
            {
                voice.phase = Stopped;
                voice.envelope = 0;
            }
            else
            {
                ++voice.phase;
            }
        }
    }

    void IopSpu2::keyOn(int coreIndex, int voiceIndex)
    {
        ++keyOnCount; // Suikoden5-PC addition
        Core &core = m_cores[coreIndex];
        Voice &voice = core.voices[voiceIndex];
        voice.phase = Attack;
        voice.envelope = 0;
        voice.envelopeCounter = 0u;
        voice.flags = 0u;
        voice.loopWritten = 0u;
        voice.loop = voice.start & kBlockMask;
        // The first block is the one after "the block before the start".
        voice.block = ((voice.start & kBlockMask) - 8u) & kBlockMask;
        voice.next = voice.start & kBlockMask;
        voice.position = 28u;
        voice.counter = 0u;
        voice.previous1 = voice.previous2 = 0;
        std::fill(std::begin(voice.history), std::end(voice.history), int16_t{0});
        voice.out = 0;
        core.endx &= ~(1u << voiceIndex);
    }

    void IopSpu2::keyOff(int coreIndex, int voiceIndex)
    {
        Voice &voice = m_cores[coreIndex].voices[voiceIndex];
        if (voice.phase != Stopped)
            voice.phase = Release;
    }

    void IopSpu2::decodeBlock(Voice &voice)
    {
        static constexpr int32_t kFilters[16][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
        const uint16_t header = m_ram[voice.block & kAddressMask];
        const int shift = (header & 0xFu) + 16;
        const int32_t filter1 = kFilters[(header >> 4u) & 0xFu][0];
        const int32_t filter2 = kFilters[(header >> 4u) & 0xFu][1];
        int32_t previous1 = voice.previous1;
        int32_t previous2 = voice.previous2;
        for (uint32_t i = 0; i < 28u; ++i)
        {
            const uint16_t word = m_ram[(voice.block + 1u + (i >> 2u)) & kAddressMask];
            const uint32_t nibble = (word >> ((i & 3u) * 4u)) & 0xFu;
            const int32_t delta = static_cast<int32_t>(nibble << 28u) >> shift;
            const int32_t sample = clamp16(delta + ((filter1 * previous1 + filter2 * previous2 + 32) >> 6));
            voice.decoded[i] = static_cast<int16_t>(sample);
            previous2 = previous1;
            previous1 = sample;
        }
        voice.previous1 = static_cast<int16_t>(previous1);
        voice.previous2 = static_cast<int16_t>(previous2);
    }

    void IopSpu2::nextSample(int coreIndex, int voiceIndex)
    {
        Core &core = m_cores[coreIndex];
        Voice &voice = core.voices[voiceIndex];
        if (voice.position >= 28u)
        {
            uint32_t block = (voice.block + 8u) & kBlockMask;
            if ((voice.flags & kBlockEnd) != 0u)
            {
                core.endx |= 1u << voiceIndex;
                block = voice.loop & kBlockMask;
                if ((voice.flags & kBlockRepeat) == 0u)
                {
                    voice.phase = Stopped;
                    voice.envelope = 0;
                    voice.next = block;
                    voice.flags = 0u;
                    voice.block = (block - 8u) & kBlockMask;
                    return;
                }
            }
            voice.block = block;
            checkInterruptAddress(block);
            voice.flags = static_cast<uint8_t>(m_ram[block] >> 8u);
            if ((voice.flags & kBlockLoopStart) != 0u && voice.loopWritten == 0u)
                voice.loop = block;
            decodeBlock(voice);
            voice.position = 0u;
        }
        if ((voice.position & 3u) == 0u)
        {
            voice.next = (voice.block + 1u + (voice.position >> 2u)) & kAddressMask;
            checkInterruptAddress(voice.next);
        }
        voice.history[0] = voice.history[1];
        voice.history[1] = voice.history[2];
        voice.history[2] = voice.history[3];
        voice.history[3] = voice.decoded[voice.position++];
    }

    void IopSpu2::mixVoices(int coreIndex, int32_t &dryLeft, int32_t &dryRight, int32_t &wetLeft, int32_t &wetRight)
    {
        static const bool cubic = []()
        {
            const char *value = std::getenv("PS2X_SPU2_INTERPOLATION");
            return value != nullptr && std::strcmp(value, "cubic") == 0;
        }();
        Core &core = m_cores[coreIndex];
        const uint32_t base = static_cast<uint32_t>(coreIndex) * 0x400u;
        const uint32_t modulated = pair(base + kPitchModulation);
        const uint32_t noisy = pair(base + kNoise);
        const uint32_t toLeft = pair(base + kMixLeft);
        const uint32_t toRight = pair(base + kMixRight);
        const uint32_t toWetLeft = pair(base + kWetLeft);
        const uint32_t toWetRight = pair(base + kWetRight);

        if (noisy != 0u)
        {
            const uint32_t clock = (reg(base + kAttributes) >> 8u) & 0x3Fu;
            core.noiseTimer -= static_cast<int32_t>(4u + (clock & 3u));
            if (core.noiseTimer < 0)
            {
                const uint32_t level = core.noiseLevel;
                const uint32_t parity = ((level >> 15u) ^ (level >> 12u) ^ (level >> 11u) ^ (level >> 10u) ^ 1u) & 1u;
                core.noiseLevel = ((level << 1u) | parity) & 0xFFFFu;
                const int32_t reload = static_cast<int32_t>(0x20000u >> (clock >> 2u));
                core.noiseTimer += reload;
                if (core.noiseTimer < 0)
                    core.noiseTimer += reload;
            }
        }

        int32_t previousOut = 0;
        for (int index = 0; index < 24; ++index)
        {
            Voice &voice = core.voices[index];
            if (voice.phase == Stopped)
            {
                previousOut = voice.out = 0;
                continue;
            }

            uint32_t step = voice.pitch;
            if (index > 0 && ((modulated >> index) & 1u) != 0u)
                step = static_cast<uint32_t>((static_cast<int64_t>(step) * (0x8000 + previousOut)) >> 15);
            voice.counter += std::min<uint32_t>(step, 0x3FFFu);
            while (voice.counter >= 0x1000u && voice.phase != Stopped)
            {
                voice.counter -= 0x1000u;
                nextSample(coreIndex, index);
            }
            if (voice.phase == Stopped)
            {
                previousOut = voice.out = 0;
                continue;
            }

            int32_t sample = ((noisy >> index) & 1u) != 0u ? static_cast<int16_t>(core.noiseLevel)
                             : cubic                       ? interpolateCubic(voice.history, voice.counter)
                                                           : interpolate(voice.history, voice.counter);
            stepEnvelope(voice);
            sample = (sample * voice.envelope) >> 15;
            previousOut = voice.out = sample;

            stepSlide(voice.volumeLeft);
            stepSlide(voice.volumeRight);
            const int32_t left = (sample * voice.volumeLeft.value) >> 15;
            const int32_t right = (sample * voice.volumeRight.value) >> 15;
            if (((toLeft >> index) & 1u) != 0u)
                dryLeft += left;
            if (((toRight >> index) & 1u) != 0u)
                dryRight += right;
            if (((toWetLeft >> index) & 1u) != 0u)
                wetLeft += left;
            if (((toWetRight >> index) & 1u) != 0u)
                wetRight += right;
        }
        writeCapture(kCaptureVoice1[coreIndex] + m_outPosition, core.voices[1].out);
        writeCapture(kCaptureVoice3[coreIndex] + m_outPosition, core.voices[3].out);
    }

    void IopSpu2::reverb(int coreIndex, int32_t inLeft, int32_t inRight, int32_t &outLeft, int32_t &outRight)
    {
        ReverbHistory &history = m_reverb[coreIndex];
        const uint32_t base = static_cast<uint32_t>(coreIndex) * 0x400u;
        const uint32_t volumes = kCoreVolumes + static_cast<uint32_t>(coreIndex) * kCoreVolumesStep;

        // Both channels' input every sample; the effect takes one channel a sample, left then
        // right, and gives back that channel's sample (zeros between, for the output filter).
        history.position = (history.position + 1u) & 63u;
        const uint32_t at = history.position;
        history.input[0][at] = history.input[0][at + 64u] = static_cast<int16_t>(inLeft);
        history.input[1][at] = history.input[1][at + 64u] = static_cast<int16_t>(inRight);
        const uint64_t sample = m_cycle / kCyclesPerSample;
        const uint32_t right = static_cast<uint32_t>(sample & 1u);
        const uint32_t first = (at - 38u) & 63u; // (the filters read 39 in a row from here)

        const uint32_t start = addressPair(base + kEffectStart);
        const uint32_t end = ((static_cast<uint32_t>(reg(base + kEffectEnd)) & 0xFu) << 16u) | 0xFFFFu;
        int32_t value = 0;
        if (start != 0u && end > start)
        {
            const auto coefficient = [&](uint32_t which) { return static_cast<int32_t>(static_cast<int16_t>(reg(volumes + which))); };
            const auto offset = [&](uint32_t which) { return static_cast<int64_t>(addressPair(base + kEffectAddresses + which * 4u)); };
            // An address relative to the area's position (a word further every second sample),
            // wrapped within the area.
            const int64_t size = static_cast<int64_t>(end - start) + 1;
            const int64_t position = static_cast<int64_t>((sample >> 1u) % static_cast<uint64_t>(size));
            const auto address = [&](int64_t relative)
            {
                int64_t within = position + relative;
                if (within >= size || within < 0)
                {
                    within %= size;
                    if (within < 0)
                        within += size;
                }
                return (start + static_cast<uint32_t>(within)) & kAddressMask;
            };
            const auto read = [&](int64_t relative)
            {
                const uint32_t where = address(relative);
                checkInterruptAddress(where);
                return static_cast<int32_t>(static_cast<int16_t>(m_ram[where]));
            };
            // With ATTR bit 7 clear the writes become reads: nothing is stored.
            const bool writes = (reg(base + kAttributes) & kAttrEffects) != 0u;
            const auto write = [&](int64_t relative, int32_t written)
            {
                const uint32_t where = address(relative);
                checkInterruptAddress(where);
                if (writes)
                    m_ram[where] = static_cast<uint16_t>(written);
            };
            const auto mul = [](int32_t a, int32_t b) { return (a * b) >> 15; };

            const int32_t in = clamp16(mul(clamp16(reverbFilter(&history.input[right][first]) >> 15),
                                           coefficient(right != 0u ? vRIN : vLIN)));

            // In the hardware's order of accesses (psx-spx, "Reverb Computation Order"), every
            // step saturated to 16 bits. vIIR at -8000h negates what the reflections store.
            const int32_t iir = coefficient(vIIR), wall = coefficient(vWALL);
            const auto reflect = [&](int32_t input, int32_t reflected, int32_t previous)
            {
                const int32_t mixed = clamp16(input + mul(reflected, wall));
                const int32_t stored = clamp16(mul(clamp16(mixed - previous), iir) + previous);
                return iir == -0x8000 ? clamp16(-stored) : stored;
            };
            const int64_t sameDst = offset(right != 0u ? mRSAME : mLSAME);
            const int64_t diffDst = offset(right != 0u ? mRDIFF : mLDIFF);
            const int32_t sameSrc = read(offset(right != 0u ? dRSAME : dLSAME));
            const int32_t samePrev = read(sameDst - 1);
            const int32_t diffSrc = read(offset(right != 0u ? dLDIFF : dRDIFF)); // (the other side's)
            write(sameDst, reflect(in, sameSrc, samePrev));
            const int32_t diffPrev = read(diffDst - 1);
            const int32_t comb1 = read(offset(right != 0u ? mRCOMB1 : mLCOMB1));
            write(diffDst, reflect(in, diffSrc, diffPrev));
            const int32_t comb2 = read(offset(right != 0u ? mRCOMB2 : mLCOMB2));
            const int32_t comb3 = read(offset(right != 0u ? mRCOMB3 : mLCOMB3));
            const int32_t comb4 = read(offset(right != 0u ? mRCOMB4 : mLCOMB4));
            const int64_t apf1Dst = offset(right != 0u ? mRAPF1 : mLAPF1);
            const int64_t apf2Dst = offset(right != 0u ? mRAPF2 : mLAPF2);
            const int32_t apf1Old = read(apf1Dst - offset(dAPF1));
            const int32_t apf2Old = read(apf2Dst - offset(dAPF2));

            int32_t out = clamp16(mul(comb1, coefficient(vCOMB1)) + mul(comb2, coefficient(vCOMB2)) +
                                  mul(comb3, coefficient(vCOMB3)) + mul(comb4, coefficient(vCOMB4)));
            const int32_t apf1Volume = coefficient(vAPF1), apf2Volume = coefficient(vAPF2);
            const int32_t apf1 = clamp16(out - mul(apf1Volume, apf1Old));
            out = clamp16(mul(apf1, apf1Volume) + apf1Old);
            const int32_t apf2 = clamp16(out - mul(apf2Volume, apf2Old));
            out = clamp16(mul(apf2, apf2Volume) + apf2Old);
            write(apf1Dst, apf1);
            write(apf2Dst, apf2);
            value = out;
        }

        history.output[right][at] = history.output[right][at + 64u] = static_cast<int16_t>(value);
        history.output[right ^ 1u][at] = history.output[right ^ 1u][at + 64u] = 0;
        // (twice the filter's gain: every other sample of each channel is a zero)
        outLeft = clamp16(reverbFilter(&history.output[0][first]) >> 14);
        outRight = clamp16(reverbFilter(&history.output[1][first]) >> 14);
    }

    void IopSpu2::refillStream(int coreIndex, uint32_t half)
    {
        Core &core = m_cores[coreIndex];
        const uint32_t control = reg(static_cast<uint32_t>(coreIndex) * 0x400u + kStreamControl);
        if ((control & (1u << coreIndex)) == 0u && core.stream.active == 0u)
            return;

        // The stream alternates 256 samples for the left and 256 for the right channel.
        constexpr uint32_t kChunkBytes = kStreamHalf * 2u;
        const uint32_t left = kStreamArea + static_cast<uint32_t>(coreIndex) * kStreamAreaStep + half * kStreamHalf;
        const uint32_t right = left + 0x200u;
        Stream &stream = core.stream;
        if (stream.active != 0u && stream.remaining >= 2u * kChunkBytes && m_iopRam != nullptr &&
            static_cast<size_t>(stream.address) + 2u * kChunkBytes <= m_iopRamSize)
        {
            std::memcpy(&m_ram[left], m_iopRam + stream.address, kChunkBytes);
            std::memcpy(&m_ram[right], m_iopRam + stream.address + kChunkBytes, kChunkBytes);
            stream.address += 2u * kChunkBytes;
            stream.remaining -= 2u * kChunkBytes;
            if (stream.remaining < 2u * kChunkBytes)
            {
                stream.active = 0u;
                m_finishedStreams |= 1u << coreIndex;
            }
            return;
        }
        if (stream.active != 0u)
        {
            // Too little left for a block: the transfer is over.
            stream.active = 0u;
            m_finishedStreams |= 1u << coreIndex;
        }
        std::memset(&m_ram[left], 0, kChunkBytes);
        std::memset(&m_ram[right], 0, kChunkBytes);
    }

    void IopSpu2::mixSample()
    {
        // PS2X_SPU2_REVERB=0: without the reverb (as the model was before), for comparison.
        static const bool reverbOn = !envOff("PS2X_SPU2_REVERB");
        int32_t external[2] = {0, 0};
        int32_t result[2] = {0, 0};
        for (int coreIndex = 0; coreIndex < 2; ++coreIndex)
        {
            Core &core = m_cores[coreIndex];
            const uint32_t base = static_cast<uint32_t>(coreIndex) * 0x400u;
            const uint32_t volumes = kCoreVolumes + static_cast<uint32_t>(coreIndex) * kCoreVolumesStep;
            const uint16_t mixer = reg(base + kMixer);

            int32_t dryLeft = 0, dryRight = 0, wetLeft = 0, wetRight = 0;
            mixVoices(coreIndex, dryLeft, dryRight, wetLeft, wetRight);
            dryLeft = clamp16(dryLeft);
            dryRight = clamp16(dryRight);
            wetLeft = clamp16(wetLeft);
            wetRight = clamp16(wetRight);
            const uint32_t mixes = kCaptureMix[coreIndex] + m_outPosition;
            writeCapture(mixes, dryLeft);
            writeCapture(mixes + 0x200u, dryRight);
            writeCapture(mixes + 0x400u, wetLeft);
            writeCapture(mixes + 0x600u, wetRight);

            // The samples streamed from DMA (BVOL), and core 0's output for core 1 (AVOL).
            int32_t streamLeft = 0, streamRight = 0, externalLeft = 0, externalRight = 0;
            if ((mixer & 0xF0u) != 0u)
            {
                const uint32_t area = kStreamArea + static_cast<uint32_t>(coreIndex) * kStreamAreaStep + m_outPosition;
                streamLeft = (static_cast<int16_t>(m_ram[area]) * static_cast<int16_t>(reg(volumes + kStreamLeft))) >> 15;
                streamRight = (static_cast<int16_t>(m_ram[area + 0x200u]) * static_cast<int16_t>(reg(volumes + kStreamRight))) >> 15;
            }
            if (coreIndex == 1)
            {
                externalLeft = (external[0] * static_cast<int16_t>(reg(volumes + kExternalLeft))) >> 15;
                externalRight = (external[1] * static_cast<int16_t>(reg(volumes + kExternalRight))) >> 15;
            }

            int32_t left = 0, right = 0;
            left += (mixer & kVoicesDryLeft) != 0u ? dryLeft : 0;
            right += (mixer & kVoicesDryRight) != 0u ? dryRight : 0;
            left += (mixer & kStreamDryLeft) != 0u ? streamLeft : 0;
            right += (mixer & kStreamDryRight) != 0u ? streamRight : 0;
            left += (mixer & kExternalDryLeft) != 0u ? externalLeft : 0;
            right += (mixer & kExternalDryRight) != 0u ? externalRight : 0;

            int32_t sendLeft = 0, sendRight = 0;
            sendLeft += (mixer & kVoicesWetLeft) != 0u ? wetLeft : 0;
            sendRight += (mixer & kVoicesWetRight) != 0u ? wetRight : 0;
            sendLeft += (mixer & kStreamWetLeft) != 0u ? streamLeft : 0;
            sendRight += (mixer & kStreamWetRight) != 0u ? streamRight : 0;
            sendLeft += (mixer & kExternalWetLeft) != 0u ? externalLeft : 0;
            sendRight += (mixer & kExternalWetRight) != 0u ? externalRight : 0;
            if (reverbOn)
            {
                int32_t effectLeft = 0, effectRight = 0;
                reverb(coreIndex, clamp16(sendLeft), clamp16(sendRight), effectLeft, effectRight);
                left += (effectLeft * static_cast<int16_t>(reg(volumes + kEffectVolumeLeft))) >> 15;
                right += (effectRight * static_cast<int16_t>(reg(volumes + kEffectVolumeRight))) >> 15;
            }
            left = clamp16(left);
            right = clamp16(right);
            if (coreIndex == 0)
            {
                writeCapture(kCaptureOutput + m_outPosition, left);
                writeCapture(kCaptureOutput + 0x200u + m_outPosition, right);
            }

            stepSlide(core.masterLeft);
            stepSlide(core.masterRight);
            left = clamp16((left * core.masterLeft.value) >> 15);
            right = clamp16((right * core.masterRight.value) >> 15);
            if (coreIndex == 0)
            {
                external[0] = left;
                external[1] = right;
            }
            else
            {
                result[0] = left;
                result[1] = right;
            }
        }
        m_output.push_back(static_cast<int16_t>(result[0]));
        m_output.push_back(static_cast<int16_t>(result[1]));

        // The half of the stream areas that has just been played takes the next samples.
        m_outPosition = (m_outPosition + 1u) & 0x1FFu;
        if ((m_outPosition & 0xFFu) == 0u)
        {
            const uint32_t played = m_outPosition == 0u ? 1u : 0u;
            refillStream(0, played);
            refillStream(1, played);
        }
    }

    void IopSpu2::advance(uint64_t cycle)
    {
        while (cycle >= m_cycle + kCyclesPerSample)
        {
            m_cycle += kCyclesPerSample;
            mixSample();
        }
    }

    uint32_t IopSpu2::takeFinishedStreams() noexcept
    {
        const uint32_t finished = m_finishedStreams;
        m_finishedStreams = 0u;
        return finished;
    }

    bool IopSpu2::takeInterrupt() noexcept
    {
        const bool pending = m_interruptPending;
        m_interruptPending = false;
        return pending;
    }

    uint16_t IopSpu2::read(uint32_t offset, uint64_t cycle)
    {
        advance(cycle);
        offset &= 0x7FEu;
        if (offset >= kCoreVolumes)
            return reg(offset);

        const int coreIndex = offset >= 0x400u ? 1 : 0;
        const Core &core = m_cores[coreIndex];
        const uint32_t local = offset & 0x3FFu;
        if (local < kPitchModulation)
        {
            const Voice &voice = core.voices[local >> 4u];
            switch (local & 0xEu)
            {
            case kEnvelope:
                return static_cast<uint16_t>(voice.envelope);
            case kCurrentLeft:
                return static_cast<uint16_t>(voice.volumeLeft.value >> 1);
            case kCurrentRight:
                return static_cast<uint16_t>(voice.volumeRight.value >> 1);
            default:
                return reg(offset);
            }
        }
        if (local >= kVoiceAddresses && local < kVoiceAddresses + 24u * 12u)
        {
            const Voice &voice = core.voices[(local - kVoiceAddresses) / 12u];
            switch ((local - kVoiceAddresses) % 12u)
            {
            case 4u:
                return static_cast<uint16_t>(voice.loop >> 16u);
            case 6u:
                return static_cast<uint16_t>(voice.loop);
            case 8u:
                return static_cast<uint16_t>(voice.next >> 16u);
            case 10u:
                return static_cast<uint16_t>(voice.next);
            default:
                return reg(offset);
            }
        }
        switch (local)
        {
        case kTransferAddress:
            return static_cast<uint16_t>(core.transferAddress >> 16u);
        case kTransferAddress + 2u:
            return static_cast<uint16_t>(core.transferAddress);
        case kEndPoints:
            return static_cast<uint16_t>(core.endx);
        case kEndPoints + 2u:
            return static_cast<uint16_t>(core.endx >> 16u);
        case kStatus:
            return cycle < core.dmaBusyUntil ? kStatusBusy : kStatusReady;
        default:
            return reg(offset);
        }
    }

    void IopSpu2::write(uint32_t offset, uint16_t value, uint64_t cycle)
    {
        advance(cycle);
        offset &= 0x7FEu;
        // PS2X_SPU2_LOG=1: the reverb's set-up as the game writes it (its area, addresses,
        // coefficients, output volume and the mixer).
        static const bool logged = []()
        {
            const char *env = std::getenv("PS2X_SPU2_LOG");
            return env != nullptr && env[0] == '1';
        }();
        if (logged)
        {
            const uint32_t local = offset & 0x3FFu;
            const bool volume = offset >= kCoreVolumes && offset < kCoreVolumes + 2u * kCoreVolumesStep &&
                                ((offset - kCoreVolumes) % kCoreVolumesStep >= vIIR ||
                                 (offset - kCoreVolumes) % kCoreVolumesStep == kEffectVolumeLeft ||
                                 (offset - kCoreVolumes) % kCoreVolumesStep == kEffectVolumeRight);
            if (volume || (offset < kCoreVolumes && ((local >= kEffectStart && local <= kEffectEnd) || local == kMixer ||
                                                     local == kAttributes || local == kWetLeft || local == kWetLeft + 2u ||
                                                     local == kWetRight || local == kWetRight + 2u)))
                std::fprintf(stderr, "[spu2] %03x = %04x (core %d)\n", offset, value,
                             offset >= kCoreVolumes ? static_cast<int>((offset - kCoreVolumes) / kCoreVolumesStep)
                                                    : (offset >= 0x400u ? 1 : 0));
        }
        // SUIKODEN_SPU2_VOLLOG=1: every write to the cores' master, AVOL and BVOL volumes (which
        // game setting reaches which input; DEVLOG "Movie sound and the BGM volume").
        static const bool volLogged = []()
        {
            const char *env = std::getenv("SUIKODEN_SPU2_VOLLOG");
            return env != nullptr && env[0] == '1';
        }();
        if (volLogged && offset >= kCoreVolumes && offset < kCoreVolumes + 2u * kCoreVolumesStep &&
            (offset - kCoreVolumes) % kCoreVolumesStep <= kStreamRight && reg(offset) != value)
            std::fprintf(stderr, "[SPU2VOL] cycle %llu core %d +%02x = %04x\n", static_cast<unsigned long long>(cycle),
                         static_cast<int>((offset - kCoreVolumes) / kCoreVolumesStep), (offset - kCoreVolumes) % kCoreVolumesStep, value);
        if (offset >= kCoreVolumes)
        {
            reg(offset) = value;
            for (int coreIndex = 0; coreIndex < 2; ++coreIndex)
            {
                const uint32_t volumes = kCoreVolumes + static_cast<uint32_t>(coreIndex) * kCoreVolumesStep;
                if (offset == volumes + kMasterLeft)
                    setSlide(m_cores[coreIndex].masterLeft, value);
                else if (offset == volumes + kMasterRight)
                    setSlide(m_cores[coreIndex].masterRight, value);
            }
            return;
        }

        const int coreIndex = offset >= 0x400u ? 1 : 0;
        Core &core = m_cores[coreIndex];
        const uint32_t base = static_cast<uint32_t>(coreIndex) * 0x400u;
        const uint32_t local = offset & 0x3FFu;
        if (local < kPitchModulation)
        {
            Voice &voice = core.voices[local >> 4u];
            reg(offset) = value;
            switch (local & 0xEu)
            {
            case kVolumeLeft:
                setSlide(voice.volumeLeft, value);
                break;
            case kVolumeRight:
                setSlide(voice.volumeRight, value);
                break;
            case kPitch:
                voice.pitch = value;
                break;
            case kAdsr1:
                voice.adsr1 = value;
                break;
            case kAdsr2:
                voice.adsr2 = value;
                break;
            default:
                break;
            }
            return;
        }
        if (local >= kVoiceAddresses && local < kVoiceAddresses + 24u * 12u)
        {
            const uint32_t voiceBase = base + kVoiceAddresses + ((local - kVoiceAddresses) / 12u) * 12u;
            Voice &voice = core.voices[(local - kVoiceAddresses) / 12u];
            reg(offset) = value;
            switch ((local - kVoiceAddresses) % 12u)
            {
            case 0u:
            case 2u:
                voice.start = addressPair(voiceBase);
                break;
            case 4u:
            case 6u:
                voice.loop = addressPair(voiceBase + 4u);
                voice.loopWritten = 1u;
                break;
            default: // NAX is the voice's own
                break;
            }
            return;
        }

        switch (local)
        {
        case kAttributes:
            reg(offset) = value;
            if ((value & kAttrInterrupt) == 0u)
            {
                // Taking the enable away acknowledges the interrupt.
                m_interruptRaised[coreIndex] = false;
                reg(kInterruptInfo) = static_cast<uint16_t>(reg(kInterruptInfo) & ~(4u << coreIndex));
            }
            return;
        case kKeyOn:
        case kKeyOn + 2u:
        {
            reg(offset) = value;
            const int first = local == kKeyOn ? 0 : 16;
            for (int bit = 0; bit < 16 && first + bit < 24; ++bit)
                if (((value >> bit) & 1u) != 0u)
                    keyOn(coreIndex, first + bit);
            return;
        }
        case kKeyOff:
        case kKeyOff + 2u:
        {
            reg(offset) = value;
            const int first = local == kKeyOff ? 0 : 16;
            for (int bit = 0; bit < 16 && first + bit < 24; ++bit)
                if (((value >> bit) & 1u) != 0u)
                    keyOff(coreIndex, first + bit);
            return;
        }
        case kTransferAddress:
        case kTransferAddress + 2u:
            reg(offset) = value;
            core.transferAddress = addressPair(base + kTransferAddress);
            return;
        case kData:
            reg(offset) = value;
            writeRam(core.transferAddress, value);
            core.transferAddress = (core.transferAddress + 1u) & kAddressMask;
            return;
        case kStreamControl:
            reg(offset) = value;
            if ((value & (1u << coreIndex)) == 0u)
                stopDma(coreIndex);
            return;
        case kEndPoints: // any write clears them
            core.endx &= 0xFF0000u;
            return;
        case kEndPoints + 2u:
            core.endx &= 0x00FFFFu;
            return;
        case kStatus:
            return;
        default:
            reg(offset) = value;
            return;
        }
    }

    uint64_t IopSpu2::startDma(int coreIndex, bool toSpu, uint8_t *data, uint32_t address, uint32_t bytes, uint64_t cycle)
    {
        advance(cycle);
        coreIndex &= 1;
        Core &core = m_cores[coreIndex];
        const uint32_t base = static_cast<uint32_t>(coreIndex) * 0x400u;
        if (toSpu && (reg(base + kStreamControl) & (1u << coreIndex)) != 0u)
        {
            // Samples to play: taken from IOP memory as they are played.
            core.stream.active = 1u;
            core.stream.address = address;
            core.stream.remaining = bytes;
            return kDmaStreams;
        }

        const uint32_t words = bytes / 2u;
        if (data != nullptr)
        {
            for (uint32_t i = 0; i < words; ++i)
            {
                if (toSpu)
                {
                    writeRam(core.transferAddress, static_cast<uint16_t>(data[2u * i] | (data[2u * i + 1u] << 8u)));
                }
                else
                {
                    const uint16_t value = m_ram[core.transferAddress];
                    checkInterruptAddress(core.transferAddress);
                    data[2u * i] = static_cast<uint8_t>(value);
                    data[2u * i + 1u] = static_cast<uint8_t>(value >> 8u);
                }
                core.transferAddress = (core.transferAddress + 1u) & kAddressMask;
            }
        }
        const uint64_t cycles = std::max<uint64_t>(static_cast<uint64_t>(words) * kCyclesPerDmaWord, 64u);
        core.dmaBusyUntil = cycle + cycles;
        return cycles;
    }

    void IopSpu2::stopDma(int coreIndex)
    {
        Core &core = m_cores[coreIndex & 1];
        core.stream.active = 0u;
        core.stream.remaining = 0u;
    }

    void IopSpu2::saveState(StateWriter &out) const
    {
        out.pod(m_registers);
        out.blob(m_ram.data(), m_ram.size() * sizeof(uint16_t));
        out.pod(m_cores);
        out.u64(m_cycle);
        out.u32(m_outPosition);
        out.u32(m_finishedStreams);
        out.boolean(m_interruptRaised[0]);
        out.boolean(m_interruptRaised[1]);
        out.boolean(m_interruptPending);
    }

    void IopSpu2::loadState(StateReader &in)
    {
        in.pod(m_registers);
        in.blob(m_ram.data(), m_ram.size() * sizeof(uint16_t));
        in.pod(m_cores);
        m_cycle = in.u64();
        m_outPosition = in.u32();
        m_finishedStreams = in.u32();
        m_interruptRaised[0] = in.boolean();
        m_interruptRaised[1] = in.boolean();
        m_interruptPending = in.boolean();
        m_output.clear();
        for (ReverbHistory &history : m_reverb)
            history = ReverbHistory{}; // (loadReverbState next, when the state has it)
    }

    void IopSpu2::saveReverbState(StateWriter &out) const
    {
        out.pod(m_reverb);
    }

    void IopSpu2::loadReverbState(StateReader &in)
    {
        in.pod(m_reverb);
        for (ReverbHistory &history : m_reverb)
            history.position &= 63u;
    }
}
