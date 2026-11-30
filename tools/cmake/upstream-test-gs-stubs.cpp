// UPSTREAM TEST ONLY (SUIKODEN_SKIP_GS_RASTER, tools/cmake/runtime-integration.cmake): the band
// globals that tools/cmake/gs-parallel-raster.cmake adds to the CPU GS renderer, while that patch is
// not re-anchored on upstream (GS area). Run with SUIKODEN_GS_BANDS=1: upstream's renderer ignores bands.
#include <array>
#include <cstdint>
thread_local int g_suikodenBandIndex = 0;
thread_local int g_suikodenBandCount = 1;
thread_local std::array<uint16_t, 512> g_suikodenBandClut{};
thread_local std::array<uint32_t, 2> g_suikodenBandClutCbp{};
