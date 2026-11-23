#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_types.h"

#include <cstdint>
#include <iostream>
#include <vector>

namespace
{
    uint64_t packXyz(uint16_t x, uint16_t y)
    {
        return static_cast<uint64_t>(x) | (static_cast<uint64_t>(y) << 16);
    }
}

int main()
{
    constexpr uint64_t frame =
        (1ull << 16) |
        (static_cast<uint64_t>(GS_PSM_CT32) << 24);
    constexpr uint64_t scissor = (2ull << 16) | (2ull << 48);
    constexpr uint64_t alpha = 0x44ull;
    constexpr uint64_t test = 0x30000ull;
    constexpr uint64_t prim = static_cast<uint64_t>(GS_PRIM_TRIANGLE) | (1ull << 6);

    const auto renderSharedEdge = [&](bool reverseWinding)
    {
        std::vector<uint8_t> vram(4u * 1024u * 1024u, 0u);
        GS gs;
        gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

        gs.writeRegister(GS_REG_FRAME_1, frame);
        gs.writeRegister(GS_REG_ZBUF_1, 1ull << 32);
        gs.writeRegister(GS_REG_SCISSOR_1, scissor);
        gs.writeRegister(GS_REG_XYOFFSET_1, 0ull);
        gs.writeRegister(GS_REG_TEST_1, test);
        gs.writeRegister(GS_REG_ALPHA_1, alpha);
        gs.writeRegister(GS_REG_PRIM, prim);
        gs.writeRegister(GS_REG_RGBAQ, 0x40FFFFFFull);

        const auto drawTriangle = [&](uint64_t a, uint64_t b, uint64_t c)
        {
            gs.writeRegister(GS_REG_XYZ2, a);
            gs.writeRegister(GS_REG_XYZ2, b);
            gs.writeRegister(GS_REG_XYZ2, c);
        };

        if (reverseWinding)
        {
            drawTriangle(packXyz(32, 32), packXyz(32, 0), packXyz(0, 0));
            drawTriangle(packXyz(0, 32), packXyz(32, 32), packXyz(0, 0));
        }
        else
        {
            drawTriangle(packXyz(0, 0), packXyz(32, 0), packXyz(32, 32));
            drawTriangle(packXyz(0, 0), packXyz(32, 32), packXyz(0, 32));
        }

        return static_cast<uint8_t>(gs.ReadVram(GS_PSM_CT32, 0, 1, 0, 0) & 0xFFu);
    };

    for (int winding = 0; winding < 2; ++winding)
    {
        const bool reverseWinding = winding != 0;
        const uint8_t red = renderSharedEdge(reverseWinding);
        if (red != 127u)
        {
            std::cerr << "Shared triangle edge was blended more than once (reverse winding="
                      << reverseWinding << "): red=" << static_cast<unsigned>(red) << '\n';
            return 1;
        }
    }

    std::cout << "GS shared-edge coverage regression passed for both windings\n";
    return 0;
}
