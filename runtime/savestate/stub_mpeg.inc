// Save-state appendix of the MPEG stubs (tools/savestate.cmake): flags, counters and
// the game's registered callbacks. Decoder state (playbackByMpeg) is host-side and
// not saved: entries are created on demand, so a loaded state starts each movie
// handle afresh. A state taken while a movie decodes (input seen, stream not ended)
// is refused (suikodenSsMpegBusy).
#include "state_stream.h"
// A movie counts as decoding while one of its entries served a picture within the
// last 120 VBlanks: entries of movies the game stopped without their stream ending
// stay behind (the harbour after the boat movie, harbour-state-524).
bool suikodenSsMpegBusy(uint64_t vsyncTick)
{
    using namespace ps2_stubs;
    static std::unordered_map<uint32_t, std::pair<uint32_t, uint64_t>> lastServed; // handle -> (pictures, tick)
    std::lock_guard<std::mutex> lock(g_mpeg_stub_mutex);
    bool busy = false;
    for (const auto &[handle, playback] : g_mpeg_stub_state.playbackByMpeg)
    {
        if (!playback.sawInput || playback.streamEnded || playback.decoderFailed)
            continue;
        auto &seen = lastServed[handle];
        if (seen.first != playback.picturesServed || seen.second == 0u)
            seen = {playback.picturesServed, vsyncTick};
        if (vsyncTick < seen.second + 120u)
            busy = true;
    }
    return busy;
}
void suikodenSsMpeg(ps2x::StateWriter *out, ps2x::StateReader *in)
{
    using namespace ps2_stubs;
    std::lock_guard<std::mutex> lock(g_mpeg_stub_mutex);
    auto &s = g_mpeg_stub_state;
    if (out)
    {
        out->boolean(s.initialized);
        out->u32(s.nextCallbackHandle);
        out->u64(s.cdStreamGeneration);
        out->u64(s.cdStreamBytesProduced);
        out->u64(s.cdStreamBytesDemuxed);
        out->boolean(s.cdStreamEofPending);
        out->boolean(s.currentCdStreamEofSeen);
        const std::map<uint32_t, const std::vector<MpegRegisteredCallback> *> ordered = [&] {
            std::map<uint32_t, const std::vector<MpegRegisteredCallback> *> m;
            for (const auto &[k, v] : s.callbacksByMpeg)
                m.emplace(k, &v);
            return m;
        }();
        out->u64(ordered.size());
        for (const auto &[k, v] : ordered)
        {
            out->u32(k);
            out->podVector(*v);
        }
    }
    else
    {
        s.initialized = in->boolean();
        s.nextCallbackHandle = in->u32();
        s.cdStreamGeneration = in->u64();
        s.cdStreamBytesProduced = in->u64();
        s.cdStreamBytesDemuxed = in->u64();
        s.cdStreamEofPending = in->boolean();
        s.currentCdStreamEofSeen = in->boolean();
        s.callbacksByMpeg.clear();
        const size_t count = in->count(12u);
        for (size_t i = 0; i < count && in->ok(); ++i)
        {
            const uint32_t key = in->u32();
            in->podVector(s.callbacksByMpeg[key]);
        }
        s.playbackByMpeg.clear();
    }
}
