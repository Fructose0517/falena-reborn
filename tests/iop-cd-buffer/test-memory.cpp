#include "emulator/core/iop_memory.h"

#include <cstdio>

using ps2x::iop::detail::IopMemory;

int main()
{
    IopMemory memory;
    memory.reset();
    const uint32_t first = memory.allocate(0x41040u, 64u);
    const uint32_t second = memory.allocate(0x8D0u, 64u);
    if (first == 0u || second == 0u || !memory.freeAllocation(first))
    {
        std::fprintf(stderr, "IOP memory setup failed\n");
        return 1;
    }
    // A freed block below later allocations must be reused (first fit).
    const uint32_t again = memory.allocate(0x41040u, 64u);
    if (again != first)
    {
        std::fprintf(stderr, "IOP memory did not reuse freed block: 0x%X != 0x%X\n", again, first);
        return 1;
    }
    // Repeated free/allocate cycles must not exhaust the heap.
    for (int i = 0; i < 64; ++i)
    {
        if (!memory.freeAllocation(again) || memory.allocate(0x41040u, 64u) != again)
        {
            std::fprintf(stderr, "IOP memory exhausted after %d reuse cycles\n", i);
            return 1;
        }
    }
    // Live blocks are never overlapped.
    const uint32_t third = memory.allocate(0x100u, 64u);
    if (third == 0u || (third < second + 0x8D0u && second < third + 0x100u) ||
        (third < again + 0x41040u && again < third + 0x100u))
    {
        std::fprintf(stderr, "IOP memory overlapped a live block\n");
        return 1;
    }
    std::puts("IOP memory first-fit reuse test passed");

    // SPU2 DMA completion: ordinary transfers stay short, AutoDMA is paced at
    // playback rate (192 IOP cycles per byte).
    memory.reset();
    memory.write32(0x1F8010C4u, 0x00200010u); // 32 blocks x 16 words = 2048 bytes
    memory.write32(0x1F8010C8u, 0x01000201u);
    const auto normal = memory.takeDmaStart();
    memory.write32(0x1F9001B0u, 1u);           // core 0 AutoDMA
    memory.write32(0x1F8010C8u, 0x01000201u);
    const auto paced = memory.takeDmaStart();
    if (!normal || normal->delayCycles != 1024u || !paced || paced->delayCycles != 2048u * 192u)
    {
        std::fprintf(stderr, "SPU2 DMA completion delay mismatch\n");
        return 1;
    }
    std::puts("SPU2 AutoDMA pacing test passed");
    return 0;
}
