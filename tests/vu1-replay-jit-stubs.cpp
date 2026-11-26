// With the VU1 JIT (SUIKODEN_VU1_JIT=ON, the default; tools/cmake/vu1-jit.cmake) the lean engine
// of tools/cmake/vu1-lean.cmake is not built, so its selection globals that tests/vu1-replay.cpp
// sets do not exist. These definitions let the replay tool link; its --engine switch then
// has no effect, and it replays with the JIT engine.
#include <cstdint>
#include <unordered_map>

bool g_suikodenVu1Lean = false;
bool g_suikodenVu1Translated = false;
std::unordered_map<uint64_t, uint64_t> *g_suikodenVu1Fallbacks = nullptr;
uint64_t *g_suikodenVu1PairCount = nullptr;
