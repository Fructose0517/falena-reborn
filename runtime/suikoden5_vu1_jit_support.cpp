// Definitions the transformers-armada-recomp VU1 engine expects from other parts of
// their runtime (tools/cmake/vu1-jit.cmake). Both are diagnostics there: a VIF trace
// switch (their patch 0005) and a dump of the last VU1 microcode uploads on a
// reserved instruction (their patch 0081, a ring kept by their VIF1 interpreter).
#include <cstdint>
#include <cstdio>

bool g_ps2VifTraceActive = false;

void ps2Vu1RingDump(const char *reason, uint32_t pc, const uint8_t *)
{
    std::fprintf(stderr, "[vu1] %s at pc=%04X (no upload ring in this runtime)\n", reason ? reason : "?", pc);
}

#ifdef SUIKODEN_PGO_INSTRUMENT
// SUIKODEN_PGO=instrument builds (tools/cmake/vu1-jit.cmake): the game ends without running atexit
// handlers, so the profile counts are written from a thread every 20 s instead (play.sh with
// FALENA_PGO=1 sets LLVM_PROFILE_FILE). Only compiled into instrumented builds.
#include <chrono>
#include <cstdlib>
#include <thread>

extern "C" int __llvm_profile_write_file(void);

namespace
{
    struct ProfileWriter
    {
        ProfileWriter()
        {
            if (!std::getenv("LLVM_PROFILE_FILE"))
                return;
            std::thread([] {
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(20));
                    __llvm_profile_write_file();
                }
            }).detach();
        }
    } g_profileWriter;
}
#endif
