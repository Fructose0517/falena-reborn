// suikoden_title_logo IN.dds OUT.png: runs the title subtitle rewrite
// (runtime/suikoden5_title_logo.cpp) on the HD pack's title logo and writes the result as
// PNG, to judge it without starting the game. SUIKODEN_TITLE_SUBTITLE and
// SUIKODEN_TITLE_FONT apply as in the game.
#include "raylib.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <utility>
#include <vector>

bool suikodenTitleLogoImage(const std::filesystem::path &path, std::vector<uint8_t> &bgra, uint32_t &width, uint32_t &height);

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        std::fprintf(stderr, "usage: suikoden_title_logo IN.dds OUT.png\n");
        return 2;
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!suikodenTitleLogoImage(argv[1], px, w, h))
    {
        std::fprintf(stderr, "not rewritten (not the title logo, disabled, or no font)\n");
        return 1;
    }
    for (size_t i = 0; i < px.size(); i += 4)
        std::swap(px[i], px[i + 2]);
    Image image{px.data(), int(w), int(h), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    return ExportImage(image, argv[2]) ? 0 : 1;
}
