// Built when external/parallel-gs is absent (tools/cmake/parallel-gs.cmake): the hooks do nothing.
#include <cstdint>
#include <vector>
#include <cstddef>
#include <cstring>
void suikodenPgsGif(const uint8_t *, uint32_t) {}
void suikodenPgsVblank(void *, const uint64_t *, const uint8_t *, uint64_t, double, bool) {}
void suikodenPgsImage(uint64_t, uint64_t, uint64_t, uint64_t, const uint8_t *, uint32_t) {}
void suikodenPgsRegister(uint8_t, uint64_t) {}
bool suikodenPgsPresenting() { return false; }
void suikodenPgsWaitPublished(int) {}
bool suikodenPgsTakeFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &, uint64_t &) { return false; }
bool suikodenPgsAcquireFrame(const uint8_t *&, const uint8_t *&, uint64_t &, uint32_t &, uint32_t &, uint64_t &) { return false; }
void suikodenPgsReleaseFrame() {}
bool suikodenPgsGpuOnly() { return false; }
void suikodenPgsCopyVram(uint8_t *, size_t) {}

uint64_t suikodenPgsTakenFlip() { return 0; }
int suikodenPgsMidSpan() { return 0; }
uint64_t suikodenPgsTakenTick() { return 0; }
void suikodenPgsSetMidTarget(uint32_t, uint32_t) {}
bool suikodenPgsTakeMid(std::vector<uint8_t> &, uint32_t &, uint32_t &, int, int &) { return false; }
void suikodenPgsSetInterpolationCount(int) {}
void suikodenPgsSetInterpolation(bool) {}
void suikodenGsDispfbWrite(uint64_t) {}
bool suikodenPgsMidReady(int) { return false; }
void suikodenPgsFlushBatch() {}
// No in-between picture: no static 2D cells (18 words, as g_takenMidCells in suikoden5_pgs.cpp).
void suikodenPgsMidStaticCells(uint64_t *out) { std::memset(out, 0, 18 * sizeof(uint64_t)); }
bool suikodenHdReplacedTex(uint64_t) { return false; }
// Pictures in shared GPU memory (runtime/suikoden5_pgs_share.cpp): never without paraLLEl-GS.
void suikodenPgsShareRequest(bool) {}
bool suikodenPgsShareDevice(uint8_t *, uint8_t *) { return false; }
bool suikodenPgsSharedFrame(const uint8_t *, void *&, uint64_t &, uint32_t &, uint32_t &) { return false; }
