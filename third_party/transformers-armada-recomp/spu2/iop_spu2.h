#pragma once

#include "ps2x/state_stream.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps2x::iop::detail
{
    // The SPU2 sound processor: two cores of 24 ADPCM voices each over 2 MiB of sample
    // memory. Core 0's output is core 1's external input and core 1's output is what the
    // console plays, at 48 kHz (one sample every 768 cycles of the IOP clock).
    //
    // Modelled: the voices (ADPCM decoding with loops, the 4-point "gaussian" interpolation of
    // the hardware's table, pitch and pitch modulation, noise, ADSR envelopes, volume sweeps),
    // the mixer's dry and wet paths with their gates and volumes, each core's reverb (the
    // effect area in sample memory, its two resampling filters, left and right on alternate
    // samples), the capture areas (voices 1 and 3, the cores' mixes and core 0's output written
    // to sample memory each sample), sample memory through the data port and through DMA in both
    // directions, the address interrupt (data, voices, reverb and capture accesses), and the
    // stream of 16-bit samples a core takes straight from DMA ("AutoDMA", which movies and
    // streamed PCM use).
    //
    // Not modelled: the optical output modes.
    class IopSpu2
    {
    public:
        static constexpr uint32_t kBase = 0x1F900000u;
        static constexpr uint32_t kRegisterBytes = 0x800u;
        static constexpr uint32_t kRamWords = 0x100000u;
        static constexpr uint64_t kCyclesPerSample = 768u;
        // What startDma returns for a stream that ends when its samples have been played.
        static constexpr uint64_t kDmaStreams = ~0ull;

        IopSpu2();

        void reset();

        // Registers, by offset from kBase (16 bits each). The sound is brought up to
        // `cycle` first, so that a program reads and changes the state of that moment.
        [[nodiscard]] uint16_t read(uint32_t offset, uint64_t cycle);
        void write(uint32_t offset, uint16_t value, uint64_t cycle);

        // A DMA transfer of a core (DMA channel 4 is core 0, channel 7 core 1) between
        // `bytes` of IOP memory at `data` and sample memory. Returns how many IOP cycles it
        // takes, or kDmaStreams for a stream of samples: its end is then reported by
        // takeFinishedStreams, and streamAddress follows it through IOP memory.
        [[nodiscard]] uint64_t startDma(int core, bool toSpu, uint8_t *data, uint32_t address, uint32_t bytes,
                                        uint64_t cycle);
        void stopDma(int core);
        [[nodiscard]] bool streaming(int core) const noexcept { return m_cores[core & 1].stream.active; }
        [[nodiscard]] uint32_t streamAddress(int core) const noexcept { return m_cores[core & 1].stream.address; }

        // Generates the samples up to `cycle`.
        void advance(uint64_t cycle);

        // Bit n: core n's stream has ended since the last call (its DMA interrupt is due).
        [[nodiscard]] uint32_t takeFinishedStreams() noexcept;
        // True once after a core has raised the address interrupt.
        [[nodiscard]] bool takeInterrupt() noexcept;

        // The samples generated since the last clearOutput(), left and right interleaved.
        [[nodiscard]] const std::vector<int16_t> &output() const noexcept { return m_output; }
        void clearOutput() noexcept { m_output.clear(); }

        // The IOP memory the streams read from (they are consumed while they play).
        void setIopRam(const uint8_t *ram, size_t size) noexcept
        {
            m_iopRam = ram;
            m_iopRamSize = size;
        }

        // Sets the clock without generating anything (a loaded state continues from here).
        void setCycle(uint64_t cycle) noexcept { m_cycle = cycle; }
        uint64_t keyOnCount = 0; // Suikoden5-PC addition: key-ons so far (SUIKODEN_SPU2_STATS)

        void saveState(StateWriter &out) const;
        void loadState(StateReader &in);
        // The reverb's resampling history, kept apart (a section of its own in a save state:
        // states made before it load with the history empty, 0.8 ms of the effect).
        void saveReverbState(StateWriter &out) const;
        void loadReverbState(StateReader &in);

    private:
        // A volume register: a fixed level, or a level that sweeps towards an end.
        struct Slide
        {
            int32_t value = 0; // -0x8000..0x7FFF
            uint32_t counter = 0;
            uint16_t reg = 0;
        };

        enum Phase : uint8_t
        {
            Stopped,
            Attack,
            Decay,
            Sustain,
            Release,
        };

        struct Voice
        {
            Slide volumeLeft;
            Slide volumeRight;
            uint16_t pitch = 0;
            uint16_t adsr1 = 0;
            uint16_t adsr2 = 0;
            uint32_t start = 0; // SSA
            uint32_t loop = 0;  // LSAX
            uint32_t next = 0;  // NAX: the word being played
            int32_t envelope = 0;
            uint32_t envelopeCounter = 0;
            uint8_t phase = Stopped;
            uint8_t flags = 0;      // of the block being played
            uint8_t loopWritten = 0; // LSAX was written since the key on: the blocks' loop marks do not move it
            uint8_t position = 28;  // sample within the block; 28: the next block is due
            uint32_t block = 0;     // word address of the block being played
            uint32_t counter = 0;   // position between two samples, in 1/4096
            int16_t decoded[28]{};
            int16_t previous1 = 0;
            int16_t previous2 = 0;
            int16_t history[4]{};
            int32_t out = 0; // the last sample after the envelope: modulates the next voice
        };

        // The 16-bit samples a core plays straight from a DMA transfer.
        struct Stream
        {
            uint8_t active = 0;
            uint32_t address = 0;   // in IOP memory
            uint32_t remaining = 0; // bytes
        };

        struct Core
        {
            Voice voices[24];
            Slide masterLeft;
            Slide masterRight;
            uint32_t endx = 0;
            uint32_t transferAddress = 0; // where the data port and DMA write next
            uint64_t dmaBusyUntil = 0;
            uint32_t noiseLevel = 1;
            int32_t noiseTimer = 0;
            Stream stream;
        };

        // A core's reverb resamplers: the 48 kHz input the effect reads at half the rate, and
        // what it gives back, a sample on alternate cycles for each channel (zeros between),
        // through the same 39-tap filter. Each history a ring of 64, mirrored above it so that
        // the filter reads 39 in a row.
        struct ReverbHistory
        {
            int16_t input[2][128]{};
            int16_t output[2][128]{};
            uint32_t position = 0; // 0..63: where the newest sample went
        };

        [[nodiscard]] uint16_t &reg(uint32_t offset) noexcept { return m_registers[(offset & 0x7FEu) >> 1u]; }
        [[nodiscard]] uint16_t reg(uint32_t offset) const noexcept { return m_registers[(offset & 0x7FEu) >> 1u]; }
        [[nodiscard]] uint32_t pair(uint32_t offset) const noexcept; // two registers: low word first
        [[nodiscard]] uint32_t addressPair(uint32_t offset) const noexcept; // an address: high word first

        void keyOn(int core, int voice);
        void keyOff(int core, int voice);
        void setSlide(Slide &slide, uint16_t value);
        static void stepSlide(Slide &slide);
        void stepEnvelope(Voice &voice);
        void nextSample(int core, int voiceIndex);
        void decodeBlock(Voice &voice);
        void checkInterruptAddress(uint32_t address);
        void writeRam(uint32_t address, uint16_t value);
        void refillStream(int core, uint32_t half);
        void mixSample();
        void mixVoices(int core, int32_t &dryLeft, int32_t &dryRight, int32_t &wetLeft, int32_t &wetRight);
        void reverb(int core, int32_t inLeft, int32_t inRight, int32_t &outLeft, int32_t &outRight);
        void writeCapture(uint32_t address, int32_t value);

        std::array<uint16_t, kRegisterBytes / 2u> m_registers{};
        std::vector<uint16_t> m_ram;
        Core m_cores[2];
        ReverbHistory m_reverb[2];
        uint64_t m_cycle = 0;
        uint32_t m_outPosition = 0; // where the cores read their streams, 0..0x1FF
        uint32_t m_finishedStreams = 0;
        bool m_interruptRaised[2]{};
        bool m_interruptPending = false;
        std::vector<int16_t> m_output;
        const uint8_t *m_iopRam = nullptr;
        size_t m_iopRamSize = 0;
    };
}
