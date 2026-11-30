#include "emulator/core/iop_memory.h"

#include <cstdio>

using ps2x::iop::detail::IopMemory;

// SPU2 DMA completion timing (tools/cmake/iop-memory.cmake). Open in the upstream move: upstream's
// own SPU2 paces AutoDMA at its block boundaries, ours after words * 4 * 192 cycles; which one
// stays is decided with the SPU2 area (ROADMAP section 5, "PS2Recomp upstream move").
int main()
{
    IopMemory memory;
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
