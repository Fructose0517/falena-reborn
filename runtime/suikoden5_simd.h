// The SSE intrinsics the runtime uses itself (VU1 lean engine, GS worker spin wait, save states).
// On ARM (Apple silicon) PS2Recomp's build defines USE_SSE2NEON and puts sse2neon.h on the include
// path; its intrinsics then map to NEON, as in ps2_runtime.h. Elsewhere the x86 headers are used.
#pragma once
#if defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#include <smmintrin.h>
#endif
