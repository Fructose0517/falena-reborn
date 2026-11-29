bool suikodenPgsGpuOnly();
void suikodenPgsFlushBatch(); // runtime/suikoden5_pgs.cpp: queued GIF packets go first
// Asynchronous GS raster backend (DEVLOG "GS rasterisation on a worker thread").
//
// The software GS backend rasterised every primitive on the EE thread (draws
// from EE packets and from VU1 XGKICK), about a quarter of that thread at the
// harbour. This decorator queues the commands that only write GS state (draws,
// CLUT loads, image transfers, texture flushes) and runs them in order on one
// worker thread. Every call that reads VRAM or transfer state (presentation,
// snapshots, local->host transfers, ReadVram, ClearFramebuffer, debug
// snapshots) first waits until the queue is empty, so it observes exactly the
// state the synchronous backend would have produced. Sync(Finish) does not
// wait: the CPU backend's Sync is a no-op and every later read drains.
// Commands are queued one by one: handing them off in batches of 64 to save
// the per-command lock and allocation measured slower in the game
// (private/attempts/vu1-ab-gsbatch-373/-374). SUIKODEN_GS_ASYNC=0 keeps the
// synchronous backend.
#include "suikoden5_switch.h"
#include "savestate/open_access.h" // save states read GSCpuBackend private state
#include "savestate/state_stream.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <algorithm>
#include <atomic>
#include <immintrin.h>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// Row ownership of the current thread (defined in the GS backend build copy,
// tools/cmake/gs-parallel-raster.cmake).
extern thread_local int g_suikodenBandIndex;
extern thread_local int g_suikodenBandCount;

// Band threads' palette copies (tools/cmake/gs-parallel-raster.cmake, the CPU backend's build copy).
extern thread_local std::array<uint16_t, 512> g_suikodenBandClut;
extern thread_local std::array<uint32_t, 2> g_suikodenBandClutCbp;

namespace
{
    class SuikodenAsyncRasterBackend;
    std::atomic<SuikodenAsyncRasterBackend *> g_instance{nullptr};
    thread_local bool t_onGsWorker = false; // set on the worker thread (suikodenGsOnWorker)

    class SuikodenAsyncRasterBackend final : public GSRasterBackend
    {
    public:
        SuikodenAsyncRasterBackend()
            : m_inner(std::make_unique<GSCpuBackend>()), m_worker([this] { run(); })
        {
            for (int i = 0; i < m_bandCount; ++i)
                m_bands.emplace_back([this, i] { runBand(i); });
            g_instance.store(this, std::memory_order_release);
        }

        ~SuikodenAsyncRasterBackend() override
        {
            g_instance.store(nullptr, std::memory_order_release);
            drain();
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stop = true;
            }
            m_wake.notify_all();
            m_worker.join();
            // Bump the counter the bands wait on; they see the stop flag first.
            m_bandStop.store(true, std::memory_order_release);
            m_published.fetch_add(1, std::memory_order_release);
            m_published.notify_all();
            for (std::thread &band : m_bands)
                band.join();
        }

        void Initialize(uint8_t *vram, uint32_t vramSize) override
        {
            drain();
            m_inner->Initialize(vram, vramSize);
        }
        void Reset() override
        {
            drain();
            m_inner->Reset();
        }

        // Primitives are staged under an uncontended lock and handed to the worker 64
        // at a time: one contended queue lock per primitive was ~14% of the EE thread
        // (private/attempts/harbour-schedfast-447). Every other command, frame marker
        // and drain flushes the staging first, so the order is unchanged.
        void Submit(const GSPrimitiveBatch &batch) override
        {
            if (suikodenPgsGpuOnly()) // GPU-only mode: paraLLEl-GS draws (runtime/suikoden5_pgs.cpp)
                return;
            std::lock_guard<std::mutex> staging(m_stagingMutex);
            m_staging.emplace_back(batch); // built in place: one copy of the batch, no zeroing first
            if (m_staging.size() >= 64u)
                flushStagingLocked();
        }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
        {
            Command command;
            command.kind = kClut;
            command.tex0 = tex0;
            command.texclut = texclut;
            command.fn = [this, tex0, texclut] { m_inner->LoadClut(tex0, texclut); };
            push(std::move(command));
        }
        void BeginTransfer(const GSTransferCommand &command) override
        {
            Command queued;
            queued.kind = command.direction == 0u ? kTransferSetup : kTransfer;
            queued.fn = [this, command] { m_inner->BeginTransfer(command); };
            if (command.direction == 0u)
            {
                const PageRange dest = transferPages(command);
                queued.destBegin = dest.begin;
                queued.destEnd = dest.end;
            }
            push(std::move(queued));
        }
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
        {
            std::vector<uint8_t> copy(data, data + sizeBytes);
            enqueue([this, copy = std::move(copy)] { m_inner->UploadImage(copy.data(), static_cast<uint32_t>(copy.size())); }, kUpload);
        }
        void Flush() override {}
        void TextureFlush() override
        {
            enqueue([this] { m_inner->TextureFlush(); }, kTexFlush);
        }
        void Sync(GSSyncReason reason) override
        {
            if (reason != GSSyncReason::Finish)
                drain();
            m_inner->Sync(reason);
        }
        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            drain();
            return m_inner->Present(request);
        }
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
        {
            drain();
            return m_inner->ClearFramebuffer(context, rgba);
        }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            drain();
            return m_inner->ConsumeLocalToHostBytes(dst, maxBytes);
        }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            drain();
            return m_inner->ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            drain();
            m_inner->WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override
        {
            drain();
            m_inner->SnapshotVram(out);
        }
        GSTransferSnapshot GetTransferSnapshot() const override
        {
            drain();
            return m_inner->GetTransferSnapshot();
        }

        // Runs fn on the worker in order with the CPU backend's own commands (GPU renderer
        // front end, runtime/suikoden5_pgs.cpp).
        void EnqueueOrdered(std::function<void()> fn)
        {
            enqueue(std::move(fn));
        }
        void DrainOrdered() const
        {
            drain();
        }

        void EnqueueOnInner(std::function<void(GSCpuBackend &)> command)
        {
            enqueue([this, command = std::move(command)] { command(*m_inner); });
        }

    private:
    public:
        // Backpressure: called by the EE thread at every VBlankStart. Without it the
        // EE ran minutes ahead of the worker in cheap scenes and the next drain
        // stalled for the whole backlog (private/attempts/harbour-async-rep-433:
        // one 2-second window with 1.2 vblanks/s). At most kMaxFramesAhead VBlanks
        // of GS work are outstanding, like a swap chain.
        // Save states (runtime/suikoden5_savestate.cpp): the queue is drained first, so
        // the inner backend's state is that of every command issued so far.
        void SaveState(ps2x::StateWriter &out)
        {
            drain();
            saveInner(*m_inner, out);
        }

        void LoadState(ps2x::StateReader &in)
        {
            drain();
            loadInner(*m_inner, in);
            if (m_bandCount > 1)
            {
                // Band threads keep their own copy of the palette; give them the loaded one.
                m_clutSync = m_inner->m_clut;
                m_clutSyncCbp = m_inner->m_clutCbp;
                RingEntry &entry = reserveSlot();
                entry.isClut = false;
                entry.isClutSync = true;
                commitSlot();
                drain();
            }
        }

        static void saveInner(GSCpuBackend &inner, ps2x::StateWriter &out)
        {
            std::lock_guard<std::mutex> lock(inner.m_mutex);
            out.pod(inner.m_clut);
            out.pod(inner.m_clutCbp);
            out.pod(inner.m_transfer);
            out.pod(inner.m_transferState);
            out.podVector(inner.m_localToHostBuffer);
            out.u64(inner.m_localToHostReadPos);
        }

        static void loadInner(GSCpuBackend &inner, ps2x::StateReader &in)
        {
            std::lock_guard<std::mutex> lock(inner.m_mutex);
            in.pod(inner.m_clut);
            in.pod(inner.m_clutCbp);
            in.pod(inner.m_transfer);
            in.pod(inner.m_transferState);
            in.podVector(inner.m_localToHostBuffer);
            inner.m_localToHostReadPos = static_cast<size_t>(in.u64());
            inner.m_texturePageCache.Invalidate();
        }

        void FrameBoundary(bool flipped)
        {
            suikodenPgsFlushBatch();
            std::lock_guard<std::mutex> staging(m_stagingMutex);
            flushStagingLocked();
            // Limit by game frames (DISPFB flips), with a VBlank cap for scenes that do
            // not flip. A 3-VBlank limit stopped the EE in the middle of each harbour
            // frame (~11 VBlanks per frame there) while the GS had spare capacity
            // (private/attempts/harbour-bands-profile-442: every band ~33% busy).
            constexpr uint64_t kMaxFlipsAhead = 2;
            constexpr uint64_t kMaxVblanksAhead = 30;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                Command marker;
                marker.fn = [this, flipped] {
                    std::lock_guard<std::mutex> markerLock(m_mutex);
                    ++m_framesDone;
                    if (flipped)
                        ++m_flipsDone;
                };
                m_queue.push_back(std::move(marker));
                ++m_queued;
                ++m_framesQueued;
                if (flipped)
                    ++m_flipsQueued;
                m_wake.notify_one();
                auto behind = [this] {
                    return m_framesQueued - m_framesDone > kMaxVblanksAhead || m_flipsQueued - m_flipsDone > kMaxFlipsAhead;
                };
                if (behind())
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    ++m_waiters;
                    m_idle.wait(lock, [&behind] { return !behind(); });
                    --m_waiters;
                    m_waitNs[0] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
                }
            }
        }

    private:
    public:
        enum Kind : uint8_t { kOther, kClut, kTransfer, kUpload, kTexFlush, kTransferSetup, kKinds };

    private:
        struct Command
        {
            std::function<void()> fn;
            GSPrimitiveBatch batch{};
            bool isBatch = false;
            Kind kind = kOther;
            GSTex0Reg tex0{};       // kClut
            GSTexClutReg texclut{}; // kClut
            uint32_t destBegin = 0; // kTransferSetup host->local: destination pages (bytes)
            uint32_t destEnd = 0;

            Command() = default;
            explicit Command(const GSPrimitiveBatch &primitive) : batch(primitive), isBatch(true) {}
        };

        // A ring entry: a primitive, or a CLUT load every band applies to its own
        // palette copy in queue order.
        struct RingEntry
        {
            GSPrimitiveBatch batch{};
            GSTex0Reg tex0{};
            GSTexClutReg texclut{};
            bool isClut = false;
            bool isClutSync = false; // after a save-state load: copy m_clutSync
        };

        void enqueue(std::function<void()> fn, Kind kind = kOther)
        {
            Command command;
            command.kind = kind;
            command.fn = std::move(fn);
            push(std::move(command));
        }

        void flushStagingLocked() const
        {
            if (m_staging.empty())
                return;
            bool wake = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_queued += m_staging.size();
                if (m_queue.empty())
                    m_queue.swap(m_staging); // the worker took everything: hand the batch over whole
                else
                    for (Command &staged : m_staging)
                        m_queue.push_back(std::move(staged));
                wake = m_workerWaiting;
            }
            m_staging.clear();
            if (wake)
                m_wake.notify_one();
        }

        void push(Command &&command)
        {
            suikodenPgsFlushBatch();
            std::lock_guard<std::mutex> staging(m_stagingMutex);
            flushStagingLocked();
            // Bounded mainly by FrameBoundary (two game frames); this cap only stops a
            // runaway in scenes without flips.
            constexpr size_t kMaxQueued = 1u << 18;
            bool wake = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                if (m_queue.size() >= kMaxQueued)
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    ++m_waiters;
                    m_idle.wait(lock, [this] { return m_queue.size() < kMaxQueued / 2; });
                    --m_waiters;
                    m_waitNs[2] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
                }
                m_queue.push_back(std::move(command));
                ++m_queued;
                wake = m_workerWaiting; // the worker takes the whole queue at once; wake it only when idle
            }
            if (wake)
                m_wake.notify_one();
        }

        // Waits for the commands queued before this call (a queued barrier: with
        // band threads a batch is finished only when every band has drawn it). Not
        // for an empty queue: another thread (a capture) could otherwise wait while
        // the EE thread keeps queueing (private/attempts/harbour-async-rep-432 lost
        // its route at name entry that way).
        void drain() const
        {
            suikodenPgsFlushBatch();
            std::lock_guard<std::mutex> staging(m_stagingMutex);
            flushStagingLocked();
            std::unique_lock<std::mutex> lock(m_mutex);
            // GPU-only mode (no bands, no draws): when every queued command has completed
            // there is nothing to wait for. HD texture hashing drains at each texture-cache
            // miss (runtime/suikoden5_pgs.cpp); the empty round trips were ~4% of the game
            // thread at 60 fps (DEVLOG "60 fps: performance").
            if (suikodenPgsGpuOnly() && m_queue.empty() && m_done >= m_queued)
                return;
            Command barrier;
            barrier.fn = [] {};
            m_queue.push_back(std::move(barrier));
            const uint64_t ticket = ++m_queued;
            m_wake.notify_one();
            const auto t0 = std::chrono::steady_clock::now();
            ++m_waiters;
            m_idle.wait(lock, [this, ticket] { return m_done >= ticket; });
            --m_waiters;
            m_waitNs[1] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
            ++m_drains;
        }

        // ---- band-parallel rasterisation -------------------------------------
        // Sprites and triangles go to a ring that every band thread walks in order;
        // each draws only its own 8-row bands (tools/cmake/gs-parallel-raster.cmake), so a
        // pixel is always drawn by the same thread in submission order. Everything
        // else (CLUT loads, transfers, flushes, snapshots, frame markers, lines and
        // points) runs on the worker behind a barrier: all bands finished first. A
        // textured primitive whose texture pages overlap pages drawn since the last
        // barrier (render to texture) also waits for one. SUIKODEN_GS_BANDS=N sets
        // the band count (1: draw on the worker as before).
        static int bandCountSetting()
        {
            if (const char *v = suikodenSwitch(suikoden_switch::GS_BANDS); v[0])
                return std::max(1, std::min(16, std::atoi(v)));
            // GPU-only mode (SUIKODEN_PGS unset or "gpu", runtime/suikoden5_pgs.cpp): nothing is
            // drawn here, only uploads and palettes are applied, so no band threads. With 12
            // bands each spun ~35% of a core waiting for draws that never came, beside the game
            // thread (DEVLOG "60 fps: performance", fps60-prof-918).
            {
                const char *pgs = suikodenSwitch(suikoden_switch::PGS);
                if (!pgs || !pgs[0] || std::strcmp(pgs, "gpu") == 0)
                    return 1;
            }
            // Leave four logical CPUs for the EE, IOP, GS worker and window threads. At
            // the Lordlake street 12 bands held 30 frames per second with the worker
            // idle 16% of the time; 8 bands gave 29-30 (DEVLOG "Lordlake speed").
            const int hw = static_cast<int>(std::thread::hardware_concurrency());
            return std::max(1, std::min(12, hw - 4));
        }

        static constexpr uint64_t kRing = 1u << 14;

        struct PageRange
        {
            uint32_t begin;
            uint32_t end;
        };
        struct Tracked
        {
            PageRange range;
            uint64_t until; // ring position just after the last entry using the range
        };
        // SUIKODEN_GS_PARTIAL_BARRIER=0: every conflict waits for all queued entries.
        static bool partialBarriers()
        {
            static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::GS_PARTIAL_BARRIER); return !(v && v[0] == '0'); }();
            return enabled;
        }

        // GS memory is organised in 8 KiB pages whose pixel size depends on the format:
        // 32-bit (and the 8H/4H palette formats) 64x32, 16-bit 64x64, PSMT8 128x64,
        // PSMT4 128x128. Buffer widths are in units of 64 pixels.
        static void pageSize(uint8_t psm, uint32_t &w, uint32_t &h)
        {
            switch (psm)
            {
            case 0x02: case 0x0A: case 0x32: case 0x3A: w = 64; h = 64; break;   // 16-bit
            case 0x13: w = 128; h = 64; break;                                      // PSMT8
            case 0x14: w = 128; h = 128; break;                                     // PSMT4
            default: w = 64; h = 32; break;                                         // 32-bit, 8H, 4HL/HH
            }
        }

        static PageRange pagesOf(uint32_t baseBytes, uint8_t psm, uint32_t bufferWidth64, uint32_t width, uint32_t height)
        {
            uint32_t pw = 64, ph = 32;
            pageSize(psm, pw, ph);
            const uint32_t pixelsWide = std::max<uint32_t>(std::max<uint32_t>(1u, bufferWidth64) * 64u, width);
            const uint32_t pagesWide = (pixelsWide + pw - 1u) / pw;
            const uint32_t pagesTall = (std::max<uint32_t>(1u, height) + ph - 1u) / ph;
            return PageRange{baseBytes, baseBytes + pagesWide * pagesTall * 8192u};
        }

        // Pages a host->local transfer writes: whole buffer-width page rows from the
        // destination's first to its last row.
        static PageRange transferPages(const GSTransferCommand &command)
        {
            uint32_t pw = 64, ph = 32;
            pageSize(command.bitbltbuf.dpsm, pw, ph);
            const uint32_t widthPixels = std::max<uint32_t>(std::max<uint32_t>(1u, command.bitbltbuf.dbw) * 64u,
                                                            static_cast<uint32_t>(command.trxpos.dsax) + command.trxreg.rrw);
            const uint32_t pagesWide = (widthPixels + pw - 1u) / pw;
            const uint32_t firstRow = command.trxpos.dsay / ph;
            const uint32_t lastRow = (static_cast<uint32_t>(command.trxpos.dsay) + std::max<uint32_t>(1u, command.trxreg.rrh) - 1u) / ph;
            const uint32_t base = command.bitbltbuf.dbp * 256u;
            return PageRange{base + firstRow * pagesWide * 8192u, base + (lastRow + 1u) * pagesWide * 8192u};
        }

        // Hazard tracking (DEVLOG "Palace speed: partial band barriers"). Each tracked
        // page range keeps the ring position just after the last queued entry that
        // draws there (m_dirty) or reads there (m_read). A conflict waits only until
        // every band has passed that position, not for everything queued: the bands
        // keep drawing the later, unrelated primitives meanwhile.
        static bool overlaps(const PageRange &a, const PageRange &b) { return a.begin < b.end && b.begin < a.end; }

        static uint64_t lastUse(const std::vector<Tracked> &list, const PageRange &range)
        {
            uint64_t last = 0;
            for (const Tracked &t : list)
                if (overlaps(t.range, range))
                    last = std::max(last, t.until);
            return last;
        }

        static void track(std::vector<Tracked> &list, const PageRange &range, uint64_t until)
        {
            for (Tracked &t : list)
                if (t.range.begin == range.begin && t.range.end == range.end)
                {
                    t.until = until;
                    return;
                }
            list.push_back(Tracked{range, until});
        }

        // An upload needs the bands to reach the last queued primitive that reads
        // (textures, palette sources of queued CLUT loads) or draws the pages it
        // writes. ~0 (a full barrier) for an unknown destination.
        uint64_t uploadWaitTarget() const
        {
            const PageRange w{m_uploadBegin, m_uploadEnd};
            if (w.begin >= w.end)
                return ~0ull; // unknown destination: be safe
            return std::max(lastUse(m_read, w), lastUse(m_dirty, w));
        }

        static PageRange texturePages(const GSPrimitiveBatch &batch)
        {
            const GSTex0Reg &tex = batch.state.context.tex0;
            const uint32_t width = 1u << std::min<uint32_t>(tex.tw, 10u);
            const uint32_t height = 1u << std::min<uint32_t>(tex.th, 10u);
            return pagesOf(tex.tbp0 * 256u, tex.psm, tex.tbw, width, height);
        }

        static int drawPages(const GSPrimitiveBatch &batch, PageRange (&writes)[2])
        {
            const GSContext &ctx = batch.state.context;
            const uint32_t rows = static_cast<uint32_t>(ctx.scissor.y1) + 1u;
            const uint32_t cols = static_cast<uint32_t>(ctx.scissor.x1) + 1u;
            writes[0] = pagesOf(ctx.frame.fbp * 8192u, ctx.frame.psm, ctx.frame.fbw, cols, rows);
            writes[1] = pagesOf(ctx.zbuf.zbp * 8192u, ctx.zbuf.psm, ctx.frame.fbw, cols, rows);
            return ctx.zbuf.zmask ? 1 : 2;
        }

        // Read after write: a texture from pages queued primitives draw. Write after
        // read: a draw into pages that queued textured primitives sample. Each band
        // samples texels from any row, so a band that is ahead must not overwrite rows
        // a slower band still reads. The battle transition draws the last frame
        // enlarged into the other buffer, then clears the source buffer with 32-pixel
        // sprites; without this wait fast bands cleared rows the enlarged copy still
        // needed (blocks at 32-row offsets, battle-trans-558).
        uint64_t primitiveWaitTarget(const GSPrimitiveBatch &batch) const
        {
            uint64_t target = 0;
            if (batch.state.prim.tme && !m_dirty.empty())
                target = lastUse(m_dirty, texturePages(batch));
            if (!m_read.empty())
            {
                PageRange writes[2];
                const int count = drawPages(batch, writes);
                for (int i = 0; i < count; ++i)
                    target = std::max(target, lastUse(m_read, writes[i]));
            }
            return target;
        }

        // Called after the entry was published (m_published is just past it).
        void markPrimitive(const GSPrimitiveBatch &batch)
        {
            const uint64_t until = m_published.load(std::memory_order_relaxed);
            PageRange writes[2];
            const int count = drawPages(batch, writes);
            for (int i = 0; i < count; ++i)
                track(m_dirty, writes[i], until);
            if (batch.state.prim.tme)
                track(m_read, texturePages(batch), until);
            if (m_dirty.size() + m_read.size() > 64u)
                pruneTracked(slowestBand());
        }

        uint64_t slowestBand() const
        {
            uint64_t slowest = m_published.load(std::memory_order_relaxed);
            for (int i = 0; i < m_bandCount; ++i)
                slowest = std::min(slowest, m_progress[i].value.load(std::memory_order_acquire));
            return slowest;
        }

        void pruneTracked(uint64_t reached)
        {
            auto done = [reached](const Tracked &t) { return t.until <= reached; };
            m_dirty.erase(std::remove_if(m_dirty.begin(), m_dirty.end(), done), m_dirty.end());
            m_read.erase(std::remove_if(m_read.begin(), m_read.end(), done), m_read.end());
        }

        // Waits until every band has passed ring position target (0: nothing to do).
        void waitBands(uint64_t target)
        {
            if (target == 0)
                return;
            notifyBands(); // bands may sleep with entries not yet signalled
            if (target >= m_published.load(std::memory_order_relaxed))
            {
                bandBarrier();
                return;
            }
            ++m_partialBarriers;
            const auto start = statsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            for (int spins = 0;; ++spins)
            {
                bool done = true;
                for (int i = 0; i < m_bandCount; ++i)
                    if (m_progress[i].value.load(std::memory_order_acquire) < target)
                    {
                        done = false;
                        break;
                    }
                if (done)
                    break;
                if (spins > 64)
                    std::this_thread::yield();
            }
            if (start != std::chrono::steady_clock::time_point{})
                m_barrierNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            pruneTracked(target);
        }

        // SUIKODEN_GS_STATS=1: barriers by reason and published primitives every 2 s.
        enum BarrierReason { kHazard, kCommand, kOtherPrim, kReasons };
        uint64_t m_barriers[kReasons] = {};
        uint64_t m_kindBarriers[kKinds] = {};
        mutable uint64_t m_waitNs[3] = {}; // frame backpressure, drains, full queue (EE side)
        mutable uint64_t m_drains = 0;
        uint64_t m_publishedSinceStats = 0;
        // SUIKODEN_GS_STATS timings (ns since the last report): worker in band
        // barriers, worker running commands, worker idle; each band drawing.
        static bool statsEnabled()
        {
            static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::GS_STATS); return v && v[0] == '1'; }();
            return enabled;
        }
        uint64_t m_barrierNs = 0, m_commandNs = 0, m_idleNs = 0;
        uint32_t m_uploadBegin = 0, m_uploadEnd = 0; // current host->local transfer's pages
        struct alignas(64) BandBusy
        {
            std::atomic<uint64_t> ns{0};
        };
        BandBusy m_bandBusy[16];
        std::chrono::steady_clock::time_point m_statsSince = std::chrono::steady_clock::now();
        void stats()
        {
            static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::GS_STATS); return v && v[0] == '1'; }();
            if (!enabled)
                return;
            const auto now = std::chrono::steady_clock::now();
            if (now - m_statsSince < std::chrono::seconds(2))
                return;
            std::fprintf(stderr, "[GSSTAT] kinds other=%llu clut=%llu transfer=%llu upload=%llu texflush=%llu\n",
                         static_cast<unsigned long long>(m_kindBarriers[kOther]), static_cast<unsigned long long>(m_kindBarriers[kClut]),
                         static_cast<unsigned long long>(m_kindBarriers[kTransfer]), static_cast<unsigned long long>(m_kindBarriers[kUpload]),
                         static_cast<unsigned long long>(m_kindBarriers[kTexFlush]));
            for (uint64_t &k : m_kindBarriers)
                k = 0;
            std::fprintf(stderr, "[GSSTAT] producer waits ms: frames=%.0f drains=%.0f (%llu) full=%.0f\n",
                         m_waitNs[0] / 1e6, m_waitNs[1] / 1e6, static_cast<unsigned long long>(m_drains), m_waitNs[2] / 1e6);
            m_waitNs[0] = m_waitNs[1] = m_waitNs[2] = 0;
            m_drains = 0;
            std::fprintf(stderr, "[GSSTAT] prims=%llu barriers hazard=%llu command=%llu lines/points=%llu (partial %llu)\n",
                         static_cast<unsigned long long>(m_publishedSinceStats), static_cast<unsigned long long>(m_barriers[kHazard]),
                         static_cast<unsigned long long>(m_barriers[kCommand]), static_cast<unsigned long long>(m_barriers[kOtherPrim]),
                         static_cast<unsigned long long>(m_partialBarriers));
            m_partialBarriers = 0;
            m_publishedSinceStats = 0;
            m_barriers[kHazard] = m_barriers[kCommand] = m_barriers[kOtherPrim] = 0;
            const double window = std::chrono::duration<double>(now - m_statsSince).count() * 1e9;
            std::fprintf(stderr, "[GSSTAT] worker %%: barriers=%.0f commands=%.0f idle=%.0f; bands busy %%:",
                         100.0 * m_barrierNs / window, 100.0 * m_commandNs / window, 100.0 * m_idleNs / window);
            for (int i = 0; i < m_bandCount && i < 16; ++i)
                std::fprintf(stderr, " %.0f", 100.0 * m_bandBusy[i].ns.exchange(0, std::memory_order_relaxed) / window);
            std::fprintf(stderr, "\n");
            m_barrierNs = m_commandNs = m_idleNs = 0;
            m_statsSince = now;
        }

        void bandBarrier()
        {
            const auto barrierStart = statsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            struct Timed
            {
                SuikodenAsyncRasterBackend *self;
                std::chrono::steady_clock::time_point start;
                ~Timed()
                {
                    if (start != std::chrono::steady_clock::time_point{})
                        self->m_barrierNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                }
            } timed{this, barrierStart};
            const uint64_t target = m_published.load(std::memory_order_relaxed);
            for (int spins = 0;; ++spins)
            {
                bool done = true;
                for (int i = 0; i < m_bandCount; ++i)
                    if (m_progress[i].value.load(std::memory_order_acquire) < target)
                    {
                        done = false;
                        break;
                    }
                if (done)
                    break;
                if (spins > 64)
                    std::this_thread::yield();
            }
            m_dirty.clear();
            m_read.clear();
        }

        void publish(const GSPrimitiveBatch &batch)
        {
            RingEntry &entry = reserveSlot();
            entry.batch = batch;
            entry.isClut = false;
            entry.isClutSync = false;
            commitSlot();
        }

        void publishClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
        {
            RingEntry &entry = reserveSlot();
            entry.tex0 = tex0;
            entry.texclut = texclut;
            entry.isClut = true;
            entry.isClutSync = false;
            commitSlot();
        }

        RingEntry &reserveSlot()
        {
            const uint64_t slot = m_published.load(std::memory_order_relaxed);
            // Ring full: wait for the slowest band.
            for (;;)
            {
                uint64_t slowest = slot;
                for (int i = 0; i < m_bandCount; ++i)
                    slowest = std::min(slowest, m_progress[i].value.load(std::memory_order_acquire));
                if (slot - slowest < kRing)
                    break;
                notifyBands();
                std::this_thread::yield();
            }
            return m_ring[slot % kRing];
        }

        void commitSlot()
        {
            m_published.store(m_published.load(std::memory_order_relaxed) + 1u, std::memory_order_release);
            ++m_unnotified;
        }

        void notifyBands()
        {
            if (m_unnotified != 0)
            {
                m_unnotified = 0;
                m_published.notify_all();
            }
        }

        void runBand(int index)
        {
            g_suikodenBandIndex = index;
            g_suikodenBandCount = m_bandCount;
            uint64_t next = 0;
            for (;;)
            {
                if (m_bandStop.load(std::memory_order_acquire))
                    return;
                uint64_t available = m_published.load(std::memory_order_acquire);
                // Spin up to ~100 us before sleeping: barriers (CLUT loads, uploads,
                // thousands a second) otherwise pay a thread wake-up each time
                // (private/attempts/harbour-bands-waits-440: EE blocked ~30% on frames
                // while each band was ~35% busy).
                if (available <= next)
                {
                    const auto spinUntil = std::chrono::steady_clock::now() + std::chrono::microseconds(m_spinMicros);
                    for (uint32_t spins = 0; available <= next; ++spins)
                    {
                        _mm_pause();
                        available = m_published.load(std::memory_order_acquire);
                        if ((spins & 255u) == 255u && std::chrono::steady_clock::now() >= spinUntil)
                            break;
                    }
                }
                if (available <= next)
                {
                    m_published.wait(available, std::memory_order_acquire);
                    continue;
                }
                const auto busyStart = statsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                while (next < available)
                {
                    const RingEntry &entry = m_ring[next % kRing];
                    if (entry.isClutSync)
                    {
                        g_suikodenBandClut = m_clutSync;
                        g_suikodenBandClutCbp = m_clutSyncCbp;
                    }
                    else if (entry.isClut)
                        m_inner->LoadClut(entry.tex0, entry.texclut);
                    else
                        m_inner->Submit(entry.batch);
                    ++next;
                    m_progress[index].value.store(next, std::memory_order_release);
                }
                if (busyStart != std::chrono::steady_clock::time_point{} && index < 16)
                    m_bandBusy[index].ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - busyStart).count(), std::memory_order_relaxed);
            }
        }

        static bool bandDrawable(const GSPrimitiveBatch &batch)
        {
            switch (batch.state.prim.type)
            {
            case GS_PRIM_SPRITE:
            case GS_PRIM_TRIANGLE:
            case GS_PRIM_TRISTRIP:
            case GS_PRIM_TRIFAN:
                return true;
            default:
                return false;
            }
        }

        void execute(Command &command)
        {
            if (command.isBatch)
            {
                if (m_bandCount > 1 && bandDrawable(command.batch))
                {
                    if (const uint64_t target = partialBarriers() ? primitiveWaitTarget(command.batch)
                                                                  : (primitiveWaitTarget(command.batch) ? ~0ull : 0ull))
                    {
                        ++m_barriers[kHazard];
                        waitBands(target);
                    }
                    publish(command.batch);
                    ++m_publishedSinceStats;
                    markPrimitive(command.batch);
                    return;
                }
                if (m_bandCount > 1)
                {
                    ++m_barriers[kOtherPrim];
                    notifyBands();
                    bandBarrier();
                }
                m_inner->Submit(command.batch);
                return;
            }
            if (command.kind == kClut && m_bandCount > 1)
            {
                // The palette's source pages: a barrier only if queued primitives drew
                // there (render to CLUT). One page from CBP covers every CLUT layout.
                const PageRange source{command.tex0.cbp * 256u, command.tex0.cbp * 256u + 8192u};
                if (const uint64_t last = lastUse(m_dirty, source))
                {
                    ++m_barriers[kHazard];
                    waitBands(partialBarriers() ? last : ~0ull);
                }
                publishClut(command.tex0, command.texclut);
                // bands read the palette when they reach the entry
                track(m_read, source, m_published.load(std::memory_order_relaxed));
                command.fn(); // the worker's own m_clut, for the lines and points it draws
                return;
            }
            // A texture flush only invalidates caches (the band threads' per-thread
            // texture caches follow a global generation), and a host->local transfer
            // setup only records the transfer: neither touches what queued
            // primitives draw or sample, so they need no barrier.
            if (command.kind == kTransferSetup)
            {
                m_uploadBegin = command.destBegin;
                m_uploadEnd = command.destEnd;
            }
            // Uploads (about 3,300 a second at the Lordlake street, one per streamed
            // texture) wait only when they overwrite pages queued work still reads or
            // draws (DEVLOG "Lordlake speed: rasteriser"). SUIKODEN_GS_UPLOAD_BARRIER=1
            // restores a barrier at every upload.
            static const bool alwaysUploadBarrier = [] { const char *v = suikodenSwitch(suikoden_switch::GS_UPLOAD_BARRIER); return v && v[0] == '1'; }();
            uint64_t target = 0;
            if (command.kind == kUpload)
            {
                target = alwaysUploadBarrier ? ~0ull : uploadWaitTarget();
                if (!partialBarriers() && target != 0)
                    target = ~0ull;
            }
            else if (command.kind != kTexFlush && command.kind != kTransferSetup)
                target = ~0ull;
            if (m_bandCount > 1 && target != 0)
            {
                ++m_barriers[kCommand];
                ++m_kindBarriers[command.kind];
                notifyBands();
                waitBands(target);
            }
            const auto commandStart = statsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            command.fn();
            if (commandStart != std::chrono::steady_clock::time_point{})
                m_commandNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - commandStart).count();
            stats();
        }

        void run()
        {
            t_onGsWorker = true;
            std::vector<Command> work;
            std::unique_lock<std::mutex> lock(m_mutex);
            for (;;)
            {
                if (m_queue.empty())
                {
                    lock.unlock();
                    notifyBands(); // nothing more for now: let the bands start
                    lock.lock();
                    m_workerWaiting = true;
                    const auto idleStart = statsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    m_wake.wait(lock, [this] { return m_stop || !m_queue.empty(); });
                    if (idleStart != std::chrono::steady_clock::time_point{})
                        m_idleNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - idleStart).count();
                    m_workerWaiting = false;
                }
                if (m_queue.empty())
                    return; // stop requested and nothing left
                work.swap(m_queue); // take everything queued so far under one lock
                if (m_waiters != 0)
                    m_idle.notify_all(); // a producer may wait for room in the queue
                lock.unlock();
                uint64_t executed = 0;
                // MSVC's std::set_terminate handler is per thread: an exception escaping
                // here would abort silently (0xc0000409). Name it first.
                try
                {
                    for (Command &command : work)
                    {
                        execute(command);
                        ++executed;
                        if ((m_unnotified & 63u) == 63u)
                            notifyBands();
                        if (!command.isBatch)
                        {
                            // Barrier commands (snapshots, frame markers, drains) complete
                            // here: publish progress so their waiters can go on.
                            std::lock_guard<std::mutex> doneLock(m_mutex);
                            m_done += executed;
                            executed = 0;
                            if (m_waiters != 0)
                                m_idle.notify_all();
                        }
                    }
                }
                catch (const std::exception &e)
                {
                    std::fprintf(stderr, "[gs-async] command threw: %s\n", e.what());
                    std::fflush(stderr);
                    std::abort();
                }
                catch (...)
                {
                    std::fprintf(stderr, "[gs-async] command threw a non-std exception\n");
                    std::fflush(stderr);
                    std::abort();
                }
                work.clear();
                lock.lock();
                m_done += executed;
                if (m_waiters != 0)
                    m_idle.notify_all();
            }
        }

        std::unique_ptr<GSCpuBackend> m_inner;
        mutable std::mutex m_mutex;
        mutable std::condition_variable m_idle;
        mutable std::condition_variable m_wake;
        mutable std::mutex m_stagingMutex;
        mutable std::vector<Command> m_staging;
        mutable std::vector<Command> m_queue; // a vector: MSVC's deque allocates one block per large element
        mutable uint64_t m_queued = 0;
        uint64_t m_done = 0;
        mutable int m_waiters = 0;
        uint64_t m_framesQueued = 0;
        uint64_t m_framesDone = 0;
        uint64_t m_flipsQueued = 0;
        uint64_t m_flipsDone = 0;
        bool m_stop = false;
        bool m_workerWaiting = false;
        struct alignas(64) Progress
        {
            std::atomic<uint64_t> value{0};
        };
        const int m_bandCount = bandCountSetting();
        // SUIKODEN_GS_SPIN_US: how long an idle band thread spins before sleeping.
        const int m_spinMicros = [] { const char *v = suikodenSwitch(suikoden_switch::GS_SPIN_US); return v[0] ? std::max(0, std::atoi(v)) : 100; }();
        std::vector<RingEntry> m_ring = std::vector<RingEntry>(kRing);
        std::atomic<uint64_t> m_published{0};
        Progress m_progress[16];
        std::atomic<bool> m_bandStop{false};
        uint64_t m_unnotified = 0;
        std::vector<Tracked> m_dirty; // pages queued entries draw, with the last one's ring position
        std::vector<Tracked> m_read;  // pages queued entries sample (textures, CLUT sources)
        uint64_t m_partialBarriers = 0;
        std::vector<std::thread> m_bands;
        std::array<uint16_t, 512> m_clutSync{};
        std::array<uint32_t, 2> m_clutSyncCbp{};
        std::thread m_worker; // last: starts after the members above exist
    };
}

// Presentation latch without a drain (tools/cmake/gs-packet-record.cmake): with the async
// backend, the VRAM snapshot is a queued command, so it sees exactly the draws queued
// before the latch (the state a drain would have shown) while the EE thread runs on.
// The EE thread used to wait for the whole queue at every latched VBlank: with the
// VU1 JIT the GS worker was ~70% busy and the EE ~34%, serialised
// (private/attempts/harbour-profile-jit-426).
void suikodenSnapshotVramOrdered(GSRasterBackend *backend, std::function<void(std::vector<uint8_t> &&)> publish)
{
    // SUIKODEN_LATCH_SYNC=1: the previous behaviour (wait for the queue, then copy), for A/B runs.
    static const bool syncLatch = [] { const char *v = suikodenSwitch(suikoden_switch::LATCH_SYNC); return v && v[0] == '1'; }();
    auto *async = syncLatch ? nullptr : dynamic_cast<SuikodenAsyncRasterBackend *>(backend);
    if (async)
    {
        async->EnqueueOnInner([publish = std::move(publish)](GSCpuBackend &inner) {
            std::vector<uint8_t> vram;
            inner.SnapshotVram(vram);
            publish(std::move(vram));
        });
        return;
    }
    std::vector<uint8_t> vram;
    backend->SnapshotVram(vram);
    publish(std::move(vram));
}

// Called by the EE scheduler at every VBlankStart (tools/cmake/runtime-integration.cmake).
void suikodenGsFrameBoundary(uint64_t dispfb1)
{
    static uint64_t last = ~0ull;
    const bool flipped = dispfb1 != last;
    last = dispfb1;
    if (SuikodenAsyncRasterBackend *backend = g_instance.load(std::memory_order_acquire))
        backend->FrameBoundary(flipped);
}

// Save states: the GS section starts with the backend's own state.
bool suikodenGsBackendSave(GSRasterBackend *backend, ps2x::StateWriter &out)
{
    if (auto *async = dynamic_cast<SuikodenAsyncRasterBackend *>(backend))
        async->SaveState(out);
    else if (auto *cpu = dynamic_cast<GSCpuBackend *>(backend))
        SuikodenAsyncRasterBackend::saveInner(*cpu, out);
    else
        return false;
    return true;
}

bool suikodenGsBackendLoad(GSRasterBackend *backend, ps2x::StateReader &in)
{
    if (auto *async = dynamic_cast<SuikodenAsyncRasterBackend *>(backend))
        async->LoadState(in);
    else if (auto *cpu = dynamic_cast<GSCpuBackend *>(backend))
        SuikodenAsyncRasterBackend::loadInner(*cpu, in);
    else
        return false;
    return in.ok();
}

std::unique_ptr<GSRasterBackend> suikodenMakeRasterBackend()
{
    const char *setting = suikodenSwitch(suikoden_switch::GS_ASYNC);
    if (setting && std::strcmp(setting, "0") == 0)
        return std::make_unique<GSCpuBackend>();
    return std::make_unique<SuikodenAsyncRasterBackend>();
}

// GPU renderer front end on the GS worker (DEVLOG "60 fps: paraLLEl-GS front end on the GS
// worker"): runtime/suikoden5_pgs.cpp queues its paraLLEl-GS work here, in order with the
// CPU backend's texture uploads, so the HD texture and movie lookups it makes see exactly the
// VRAM of that point of the stream without draining. False without the async backend.
bool suikodenGsEnqueueOrdered(std::function<void()> fn)
{
    SuikodenAsyncRasterBackend *backend = g_instance.load(std::memory_order_acquire);
    if (!backend)
        return false;
    backend->EnqueueOrdered(std::move(fn));
    return true;
}

// Waits until everything queued so far (ordered GPU renderer work included) has run.
void suikodenGsDrainOrdered()
{
    if (SuikodenAsyncRasterBackend *backend = g_instance.load(std::memory_order_acquire))
        backend->DrainOrdered();
}

bool suikodenGsOnWorker()
{
    return t_onGsWorker;
}
