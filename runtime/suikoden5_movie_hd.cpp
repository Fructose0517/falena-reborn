// HD movies (DEVLOG "HD movies"): AI-upscaled copies of the disc's movies replace the decoded
// pictures on the GPU renderer.
//
// The game still decodes the original MPEG (timing, sound, game logic unchanged). For each
// picture the MPEG HLE decodes, suikodenMovieHdDecoded() records a fingerprint of 256 sampled
// pixels together with the picture's number in the current movie. The movie is known from the
// EE disc reads (suikodenMovieHdCdRead): an index file next to the HD movies lists each
// MOVIE/*.PSS file's LBN extent. When paraLLEl-GS later caches the 1024x512 texture the game
// uploaded the picture to, runtime/suikoden5_pgs.cpp fingerprints the same pixels from GS VRAM,
// suikodenMovieHdLookup() finds the picture number and returns frame N of the HD file
// (<movie>.mkv), which a background thread decodes ahead with libavcodec.
//
// Files: %LOCALAPPDATA%\Falena-Reborn\movies\index.txt ("NAME LBA SECTORS" per line, written by
// tools/movies/hd_movie_index.py) and NAME.mkv (tools/movies/upscale_movie.py). SUIKODEN_HD_MOVIES=1 turns it
// on (off by default), SUIKODEN_HD_MOVIES_DIR moves the folder.

extern "C"
{
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}
#include "suikoden5_disc.h" // s5disc::kMoviesShift

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    struct MovieExtent
    {
        std::string name;
        uint32_t lba = 0, sectors = 0;
    };

    struct PictureRecord
    {
        uint64_t fingerprint = 0;
        std::string movie;
        uint32_t index = 0;
        int width = 0, height = 0;
    };

    // Sequential decoder of one HD file; keeps a window of decoded frames ahead of the game.
    class HdStream
    {
    public:
        HdStream(std::string name, fs::path path) : m_name(std::move(name)), m_path(std::move(path))
        {
            m_thread = std::thread([this] { run(); });
        }
        ~HdStream()
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stop = true;
            }
            m_cv.notify_all();
            if (m_thread.joinable())
                m_thread.join();
        }
        const std::string &name() const { return m_name; }

        using Frame = std::shared_ptr<const std::vector<uint8_t>>;

        // The game has decoded picture `index` (ahead of what is shown): only a restart matters.
        void want(uint32_t index)
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (index + 2u < m_low) // movie restarted or skipped back: reopen
                {
                    m_restart = true;
                    m_consumed = index;
                }
            }
            m_cv.notify_all();
        }

        // Frame `index` (BGRA, alpha 0x80), waiting up to `timeout` for the decoder. Decoding is
        // driven by what is shown: kAhead frames past the newest request, the rest dropped.
        bool frame(uint32_t index, Frame &out, int &w, int &h, std::chrono::milliseconds timeout)
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (index + 2u < m_low)
                m_restart = true;
            m_consumed = index;
            m_cv.notify_all();
            const bool ok = m_cv.wait_for(lock, timeout, [&] { return m_frames.count(index) != 0 || m_failed || m_ended || m_restart == false && m_low > index + 2u; });
            auto it = m_frames.find(index);
            if (!ok || it == m_frames.end())
                return false;
            out = it->second;
            w = m_width;
            h = m_height;
            return true;
        }

    private:
        static constexpr uint32_t kAhead = 8;  // frames decoded past the newest one shown
        static constexpr uint32_t kBehind = 2; // frames kept before it

        void run()
        {
            while (true)
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_stop)
                        break;
                    m_restart = false;
                    m_ended = false;
                    m_frames.clear();
                    m_low = 0;
                }
                if (!decodeFile())
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_failed = true;
                    m_cv.notify_all();
                    break;
                }
                std::unique_lock<std::mutex> lock(m_mutex);
                m_ended = true;
                m_cv.notify_all();
                m_cv.wait(lock, [&] { return m_stop || m_restart; });
                if (m_stop)
                    break;
            }
        }

        bool decodeFile()
        {
            AVFormatContext *format = nullptr;
            if (avformat_open_input(&format, m_path.string().c_str(), nullptr, nullptr) < 0)
            {
                std::fprintf(stderr, "[HDMOVIE] cannot open %s\n", m_path.string().c_str());
                return false;
            }
            std::unique_ptr<AVFormatContext, void (*)(AVFormatContext *)> formatGuard(format, [](AVFormatContext *f) { avformat_close_input(&f); });
            if (avformat_find_stream_info(format, nullptr) < 0)
                return false;
            const AVCodec *codec = nullptr;
            const int stream = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
            if (stream < 0 || !codec)
                return false;
            AVCodecContext *ctx = avcodec_alloc_context3(codec);
            std::unique_ptr<AVCodecContext, void (*)(AVCodecContext *)> ctxGuard(ctx, [](AVCodecContext *c) { avcodec_free_context(&c); });
            avcodec_parameters_to_context(ctx, format->streams[stream]->codecpar);
            ctx->thread_count = 4;
            if (avcodec_open2(ctx, codec, nullptr) < 0)
                return false;
            AVPacket *packet = av_packet_alloc();
            AVFrame *frame = av_frame_alloc();
            SwsContext *sws = nullptr;
            uint32_t next = 0;
            bool ok = true, eof = false;
            while (ok)
            {
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    m_cv.wait(lock, [&] { return m_stop || m_restart || next <= m_consumed + kAhead; });
                    if (m_stop || m_restart)
                        break;
                }
                int ret = avcodec_receive_frame(ctx, frame);
                if (ret == AVERROR(EAGAIN))
                {
                    if (eof)
                        break;
                    ret = av_read_frame(format, packet);
                    if (ret < 0)
                    {
                        eof = true;
                        avcodec_send_packet(ctx, nullptr);
                        continue;
                    }
                    if (packet->stream_index == stream)
                        avcodec_send_packet(ctx, packet);
                    av_packet_unref(packet);
                    continue;
                }
                if (ret < 0)
                    break; // end of stream
                const int w = frame->width, h = frame->height;
                bool skip;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    skip = next + kBehind < m_consumed; // catching up (state loaded mid-movie)
                }
                if (skip)
                {
                    av_frame_unref(frame);
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_low = ++next;
                    continue;
                }
                sws = sws_getCachedContext(sws, w, h, static_cast<AVPixelFormat>(frame->format), w, h, AV_PIX_FMT_BGRA,
                                           SWS_BILINEAR, nullptr, nullptr, nullptr);
                std::vector<uint8_t> bgra(size_t(w) * h * 4u);
                uint8_t *dst[4] = {bgra.data(), nullptr, nullptr, nullptr};
                int dstStride[4] = {w * 4, 0, 0, 0};
                if (!sws || sws_scale(sws, frame->data, frame->linesize, 0, h, dst, dstStride) <= 0)
                    ok = false;
                av_frame_unref(frame);
                for (size_t i = 3; i < bgra.size(); i += 4)
                    bgra[i] = 0x80; // the game's pictures have alpha 0x80 (1.0 on the GS)
                std::lock_guard<std::mutex> lock(m_mutex);
                m_width = w;
                m_height = h;
                m_frames.emplace(next, std::make_shared<const std::vector<uint8_t>>(std::move(bgra)));
                while (!m_frames.empty() && m_frames.begin()->first + kBehind < m_consumed)
                    m_frames.erase(m_frames.begin());
                m_low = m_frames.empty() ? next : m_frames.begin()->first;
                ++next;
                m_cv.notify_all();
            }
            sws_freeContext(sws);
            av_frame_free(&frame);
            av_packet_free(&packet);
            return ok;
        }

        std::string m_name;
        fs::path m_path;
        std::thread m_thread;
        std::mutex m_mutex;
        std::condition_variable m_cv;
        std::map<uint32_t, Frame> m_frames;
        uint32_t m_consumed = 0, m_low = 0;
        int m_width = 0, m_height = 0;
        bool m_stop = false, m_restart = false, m_failed = false, m_ended = false;
    };

    struct MovieHdState
    {
        bool initialised = false;
        bool enabled = false;
        fs::path dir;
        std::vector<MovieExtent> extents;
        std::string current;     // movie being streamed from disc
        const void *decoder = nullptr;
        std::string counterMovie;
        uint32_t counter = 0;
        std::deque<PictureRecord> records;
        std::shared_ptr<HdStream> stream;
        uint64_t lookups = 0, hits = 0, misses = 0;
    };

    std::mutex g_mutex;
    MovieHdState g_state;
    uint32_t g_movieSwapBoat = 0, g_movieSwapBoatSectors = 0;

    fs::path defaultDir()
    {
        if (const char *v = suikodenSwitch(suikoden_switch::HD_MOVIES_DIR); v && *v)
            return fs::path(v);
        if (const auto dir = suikodenDataDir(); !dir.empty())
            return dir / "movies";
        return {};
    }

    void initialise()
    {
        if (g_state.initialised)
            return;
        g_state.initialised = true;
        // Opt-in since 2026-11-24 (user decision: original movies by default; upscaling and
        // outpainting are a later, low-priority item, ROADMAP).
        const char *v = suikodenSwitch(suikoden_switch::HD_MOVIES);
        if (!(v && v[0] == '1'))
            return;
        g_state.dir = defaultDir();
        std::ifstream index(g_state.dir / "index.txt");
        std::string line;
        size_t available = 0;
        while (std::getline(index, line))
        {
            std::istringstream in(line);
            MovieExtent extent;
            if (!(in >> extent.name >> extent.lba >> extent.sectors))
                continue;
            extent.lba += s5disc::kMoviesShift; // the index holds US sectors (tools/movies/hd_movie_index.py)
            if (fs::exists(g_state.dir / (extent.name + ".mkv")))
            {
                ++available;
                g_state.extents.push_back(extent);
            }
        }
        g_state.enabled = available != 0;
        if (g_state.enabled)
            std::fprintf(stderr, "[HDMOVIE] %zu HD movie(s) in %s (opt-in, SUIKODEN_HD_MOVIES=1)\n", available, g_state.dir.string().c_str());
    }

    // 256 pixels on a 16x16 grid inside a w x h picture; RGB only (the upload sets alpha).
    template <typename Pixel>
    uint64_t fingerprint(int w, int h, Pixel &&pixel)
    {
        uint64_t hash = 1469598103934665603ull;
        for (int j = 0; j < 16; ++j)
            for (int i = 0; i < 16; ++i)
            {
                const int x = (w * (2 * i + 1)) / 32, y = (h * (2 * j + 1)) / 32;
                const uint32_t rgb = pixel(x, y) & 0xFFFFFFu;
                for (int b = 0; b < 3; ++b)
                {
                    hash ^= (rgb >> (8 * b)) & 0xFFu;
                    hash *= 1099511628211ull;
                }
            }
        return hash;
    }
}

// SUIKODEN_MOVIE_SWAP=NAME (testing, DEVLOG "Gameplay coverage: movie endings"): while the boat
// movie MOV1_01 is read from disc, read MOVIE/NAME.PSS at the same offset instead, so any movie can
// be played to its end from the boat scene (pre-boat.state). Extents from the HD movie index.
uint32_t suikodenMovieSwapLbn(uint32_t lbn)
{
    static const std::pair<uint32_t, uint32_t> swap = []() -> std::pair<uint32_t, uint32_t> {
        const char *name = suikodenSwitch(suikoden_switch::MOVIE_SWAP);
        if (!name || !name[0])
            return {0u, 0u};
        std::ifstream index(defaultDir() / "index.txt");
        std::string line;
        MovieExtent boat, target;
        while (std::getline(index, line))
        {
            std::istringstream in(line);
            MovieExtent e;
            if (!(in >> e.name >> e.lba >> e.sectors))
                continue;
            // US sectors in the index: on the European disc the movies lie 244 further on. Without
            // the shift the swap took the end of the title movie G5TITLE2 for the boat movie and
            // its stream stalled at the title (DEVLOG "Movie index on the European disc").
            e.lba += s5disc::kMoviesShift;
            if (e.name == "MOV1_01")
                boat = e;
            if (e.name == name)
                target = e;
        }
        if (boat.sectors == 0u || target.sectors == 0u)
        {
            std::fprintf(stderr, "[MOVIESWAP] %s or MOV1_01 not in the movie index\n", name);
            return {0u, 0u};
        }
        std::fprintf(stderr, "[MOVIESWAP] MOV1_01 (LBN %u, %u sectors) plays %s (LBN %u, %u sectors)\n", boat.lba,
                     boat.sectors, name, target.lba, target.sectors);
        g_movieSwapBoat = boat.lba;
        g_movieSwapBoatSectors = std::max(boat.sectors, target.sectors); // longer movies keep reading on
        return {boat.lba, target.lba};
    }();
    if (swap.first != 0u && lbn >= g_movieSwapBoat && lbn < g_movieSwapBoat + g_movieSwapBoatSectors)
        return swap.second + (lbn - swap.first);
    return lbn;
}

void suikodenMovieHdCdRead(uint32_t lbn, uint32_t sectors)
{
    (void)sectors;
    std::lock_guard<std::mutex> lock(g_mutex);
    initialise();
    if (!g_state.enabled)
        return;
    for (const auto &extent : g_state.extents)
        if (lbn >= extent.lba && lbn < extent.lba + extent.sectors)
        {
            if (g_state.current != extent.name)
            {
                g_state.current = extent.name;
                std::fprintf(stderr, "[HDMOVIE] streaming %s\n", extent.name.c_str());
            }
            return;
        }
}

void suikodenMovieHdReset(const void *decoder)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_state.decoder == decoder)
        g_state.counter = 0;
}

void suikodenMovieHdDecoded(const void *decoder, const uint8_t *rgba, int w, int h)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    initialise();
    if (!g_state.enabled || g_state.current.empty() || w <= 0 || h <= 0)
        return;
    if (decoder != g_state.decoder || g_state.current != g_state.counterMovie)
    {
        g_state.decoder = decoder;
        g_state.counterMovie = g_state.current;
        g_state.counter = 0;
    }
    PictureRecord record;
    record.fingerprint = fingerprint(w, h, [&](int x, int y) {
        const uint8_t *p = rgba + (size_t(y) * w + x) * 4u;
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16;
    });
    record.movie = g_state.current;
    record.index = g_state.counter++;
    record.width = w;
    record.height = h;
    g_state.records.push_back(record);
    while (g_state.records.size() > 256)
        g_state.records.pop_front();
    if (!g_state.stream || g_state.stream->name() != record.movie)
        g_state.stream = std::make_shared<HdStream>(record.movie, g_state.dir / (record.movie + ".mkv"));
    g_state.stream->want(record.index);
}

// The MPEG HLE gave the game a movie picture (sceMpegGetPicture, tools/cmake/ee-mpeg-nodata.cmake).
// Frame interpolation leaves movie frames alone; its texture test alone (a 1024x512 PSMCT32
// texture) also matched full-screen effects outside movies (the harbour, boat-ff-seqend-1330).
namespace
{
    std::atomic<int64_t> g_mpegPictureNs{0};
    int64_t steadyNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
}

void suikodenMpegPictureServed()
{
    g_mpegPictureNs.store(steadyNs(), std::memory_order_relaxed);
}

// A movie picture was served within the last half second (host time).
bool suikodenMpegPlaying()
{
    const int64_t at = g_mpegPictureNs.load(std::memory_order_relaxed);
    return at != 0 && steadyNs() - at < 500000000;
}

bool suikodenMovieHdActive()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    initialise();
    return g_state.enabled && !g_state.records.empty();
}

// Called by the GPU renderer for a 1024x512 PSMCT32 texture: pixel(x, y) reads it from VRAM.
// Returns the HD frame (BGRA, w x h) and the original picture size.
bool suikodenMovieHdLookup(const std::function<uint32_t(int, int)> &pixel, std::shared_ptr<const std::vector<uint8_t>> &frame, int &w, int &h,
                           int &pictureW, int &pictureH)
{
    std::unique_lock<std::mutex> lock(g_mutex);
    if (!g_state.enabled || g_state.records.empty())
        return false;
    ++g_state.lookups;
    std::map<std::pair<int, int>, uint64_t> computed;
    const PictureRecord *found = nullptr;
    for (auto it = g_state.records.rbegin(); it != g_state.records.rend(); ++it)
    {
        const auto dims = std::make_pair(it->width, it->height);
        auto c = computed.find(dims);
        if (c == computed.end())
            c = computed.emplace(dims, fingerprint(it->width, it->height, pixel)).first;
        if (c->second == it->fingerprint)
        {
            found = &*it;
            break;
        }
    }
    if (!found)
    {
        if (++g_state.misses <= 5)
            std::fprintf(stderr, "[HDMOVIE] no decoded picture matches the texture (miss %llu)\n", (unsigned long long)g_state.misses);
        return false;
    }
    const PictureRecord record = *found;
    std::shared_ptr<HdStream> stream = g_state.stream && g_state.stream->name() == record.movie ? g_state.stream : nullptr;
    if (!stream)
        return false;
    lock.unlock(); // the stream has its own lock; the decoder thread never takes g_mutex
    if (!stream->frame(record.index, frame, w, h, std::chrono::milliseconds(100)))
    {
        std::fprintf(stderr, "[HDMOVIE] %s frame %u not ready\n", record.movie.c_str(), record.index);
        return false;
    }
    pictureW = record.width;
    pictureH = record.height;
    lock.lock();
    if (++g_state.hits == 1 || g_state.hits % 900 == 0)
    {
        // Alignment check: the HD frame scaled down (box filter) against the original picture
        // in VRAM at the 256 fingerprint points, mean absolute error per channel (0-255). A
        // frame off by one shows up as a large error in motion.
        double error = 0.0;
        int count = 0;
        const int scale = record.width > 0 ? w / record.width : 0;
        if (scale > 0)
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i)
                {
                    const int x = (record.width * (2 * i + 1)) / 32, y = (record.height * (2 * j + 1)) / 32;
                    const uint32_t original = pixel(x, y);
                    for (int c = 0; c < 3; ++c)
                    {
                        int sum = 0;
                        for (int dy = 0; dy < scale; ++dy)
                            for (int dx = 0; dx < scale; ++dx)
                                sum += (*frame)[(size_t(y * scale + dy) * w + size_t(x * scale + dx)) * 4u + size_t(2 - c)];
                        error += std::abs(sum / double(scale * scale) - double((original >> (8 * c)) & 0xFFu));
                        ++count;
                    }
                }
        std::fprintf(stderr, "[HDMOVIE] %s frame %u shown in HD (%llu hits, %llu misses), HD vs original %.1f/255\n",
                     record.movie.c_str(), record.index, (unsigned long long)g_state.hits, (unsigned long long)g_state.misses,
                     count ? error / count : -1.0);
    }
    return true;
}
