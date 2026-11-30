// Force-included into ps2_runtime under MSVC (tools/cmake/runtime-integration.cmake): upstream
// PS2Recomp ccc1655's gs_cpu_backend.cpp and ps2_gs_memory.cpp mark helpers
// __attribute__((always_inline)) with no MSVC fallback. An inlining hint only, so it is dropped.
#pragma once
#if defined(_MSC_VER) && !defined(__clang__)
#define __attribute__(x)
#endif
