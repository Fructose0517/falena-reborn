// Geometric frame interpolation (DEVLOG "Frame interpolation from GS packets"): the CPU part,
// runtime/suikoden5_interp.cpp. The GS worker captures each frame's packets and hands the frame
// over; the interpolation thread (runtime/suikoden5_pgs.cpp) keeps the previous frame, builds
// the in-between stream and keeps a CPU copy of VRAM for the HD texture hook.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

struct SuikodenInterpStats
{
    uint32_t packets = 0, matched = 0, blended = 0, rejected = 0;
    uint32_t partial = 0; // rejected packets blended vertex by vertex
    uint32_t fromB = 0;   // packets of scrolling layers (water) drawn as frame B has them
    uint32_t repaired = 0; // matched packets given another partner of the same signature (by position)
    uint32_t unpaired = 0; // look-alike packets left without a partner: they moved far from the scene
    uint32_t layered = 0;  // packets drawn as B has them because they lie on a scrolling layer's surface
    uint32_t voted = 0;    // vertices of texture-coordinate-paired packets moved to their shared point
    uint32_t followed = 0; // packets drawn as B has them moved with their neighbours
    uint32_t snapped = 0; // unblended packets moved onto their blended neighbours' shared vertices
    double riskArea = 0.0; // % of the screen covered (bounding boxes) by packets not simply blended
    double riskScenery = 0.0; // the same for scenery only (not characters paired by texture coordinate)
    uint64_t staticCells[18] = {}; // 40x28 cells of 16x16 px covered by unchanged flat 2D at Z 65535 (bit cy*40+cx)
    double movingArea = 0.0; // % of the screen covered by packets that changed (blended or paired)
    bool still = false; // skipped for little motion (SUIKODEN_INTERP_MIN_MOTION)
    bool riskSkipped = false; // riskScenery over SUIKODEN_INTERP_RISK_MAX: copied as is, no in-between picture
    uint32_t uvVertices = 0, uvMatched = 0; // vertices of unmatched packets, and those paired by texture coordinate
};

struct SuikodenInterpFrame; // one frame's packets (opaque)

// A CPU copy of GS local memory kept by applying host-to-local image transfers in stream order.
struct SuikodenVramMirror
{
    std::vector<uint8_t> vram; // 4 MiB
    uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0;
    uint32_t x = 0, y = 0;
    bool active = false;
};

// GS worker side.
void suikodenInterpCapture(const void *data, size_t size);
size_t suikodenInterpPending();
bool suikodenInterpHasMovie(); // the frame being captured draws a movie picture
bool suikodenInterpReadsBlocks(uint32_t first, uint32_t count);
SuikodenInterpFrame *suikodenInterpTake(); // the captured frame (null when empty)
void suikodenInterpDiscard();              // drops the frame being captured

// Interpolation thread side.
void suikodenInterpFree(SuikodenInterpFrame *frame);
// Fills out with frame's stream, matched packets blended toward the previous frame at t
// (0 = previous, 1 = frame), as [u32 size][data] records. False when there was no previous
// frame. The frame becomes the previous one unless keepPrev (it is not freed here).
bool suikodenInterpEndFrame(SuikodenInterpFrame *frame, std::vector<uint8_t> &out, float t, SuikodenInterpStats *stats, bool keepPrev);
bool suikodenInterpEndFrameMulti(SuikodenInterpFrame *frame, std::vector<uint8_t> *outs, const float *ts, int n,
                                 SuikodenInterpStats *stats, bool keepPrev);
void suikodenInterpLastFrame(std::vector<uint8_t> &out); // the previous frame as drawn
void suikodenInterpResetPrev();
// Applies the image transfers of one packet to the mirror.
void suikodenInterpMirrorPacket(SuikodenVramMirror &m, const uint8_t *data, uint32_t size);
