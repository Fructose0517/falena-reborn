# Opt-in GS packet recorder (SUIKODEN_GS_RECORD_AT="START,DURATION", emulated
# seconds; output SUIKODEN_VRAM_DUMP_DIR/gs-packets.bin). Every GIF packet
# handed to GS::processGIFPacket is appended as a PCSX2-style transfer record
# (u8 0, u8 path=0, u32 size, data) after an 8-byte "SKGSPKT1" magic, so
# tools/analysis/gsdump_parse.py can compare our draw stream with a PCSX2 GS dump.
# The diagnostics thread opens/closes the file and toggles g_suikodenGsRecord.
# suikodenGsRecordMarker() adds ordering markers (VIF1/PATH3 events).
function(suikoden_patch_gs_packet_record runtime_root)
    set(source "${runtime_root}/src/lib/gs/gs_frontend.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_gs_frontend.cpp")
    file(READ "${source}" frontend)
    suikoden_replace_once(frontend "#include <atomic>\n"
        [=[#include <atomic>
#include <mutex>

std::atomic<bool> g_suikodenGsRecord{false};
std::FILE *g_suikodenGsRecordFile = nullptr;
void suikodenPgsGif(const uint8_t *data, uint32_t sizeBytes);
void suikodenPgsImage(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir, const uint8_t *data, uint32_t sizeBytes);
void suikodenPgsRegister(uint8_t regAddr, uint64_t value);
bool suikodenPgsGpuOnly();
void suikodenPgsCopyVram(uint8_t *dst, size_t size);
std::mutex g_suikodenGsRecordMutex;

// Ordering marker (record kind 4: u8 4, u8 code, u32 value) written while
// recording: 1 = VIF1 MSKPATH3 (value = mask bit), 2 = VIF1 FLUSH/FLUSHE/FLUSHA
// (value = opcode), 3 = VIF1 MSCAL/MSCNT (value = start PC or ~0), 5 = PATH3
// packet queued while masked (value = bytes), 6 = masked PATH3 queue flushed
// (value = packets), 7 = bytes released by a PATH3 window, 8 = displayed-frame
// flip seen at VBlankStart (value = flip count), 9 = the game's DISPFB1 write (value = low
// word; frame interpolation's frame boundary).
void suikodenGsRecordMarker(uint8_t code, uint32_t value)
{
    if (!g_suikodenGsRecord.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> recordLock(g_suikodenGsRecordMutex);
    if (!g_suikodenGsRecordFile)
        return;
    const uint8_t head[2] = {4u, code};
    std::fwrite(head, 1, 2, g_suikodenGsRecordFile);
    std::fwrite(&value, 4, 1, g_suikodenGsRecordFile);
}
]=])
    suikoden_replace_once(frontend
        "    if (!data || sizeBytes < 16 || !m_backend)\n        return;\n\n    if (tryProcessNativeImageUploadPacket(data, sizeBytes))"
        [=[    if (!data || sizeBytes < 16 || !m_backend)
        return;

    if (g_suikodenGsRecord.load(std::memory_order_relaxed))
    {
        std::lock_guard<std::mutex> recordLock(g_suikodenGsRecordMutex);
        if (g_suikodenGsRecordFile)
        {
            const uint8_t head[2] = {0u, 0u};
            std::fwrite(head, 1, 2, g_suikodenGsRecordFile);
            std::fwrite(&sizeBytes, 4, 1, g_suikodenGsRecordFile);
            std::fwrite(data, 1, sizeBytes, g_suikodenGsRecordFile);
        }
    }
    suikodenPgsGif(data, sizeBytes); // paraLLEl-GS shadow mode (runtime/suikoden5_pgs.cpp)

    if (tryProcessNativeImageUploadPacket(data, sizeBytes))]=])
    # paraLLEl-GS shadow mode (runtime/suikoden5_pgs.cpp): the native fast paths that bypass
    # processGIFPacket (GIF DMA image chains, packed chains, direct register writes).
    suikoden_replace_once(frontend
        "    if (!processed)\n        return false;\n\n    ++m_nativePackedGIFPacketCount;\n"
        "    if (!processed)\n        return false;\n\n    suikodenPgsGif(data, sizeBytes);\n    ++m_nativePackedGIFPacketCount;\n")
    suikoden_replace_once(frontend
        "    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);\n    uploadImageNativeUnlocked(bitbltbuf, trxpos, trxreg, trxdir, data, sizeBytes);\n"
        "    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);\n    suikodenPgsImage(bitbltbuf, trxpos, trxreg, trxdir, data, sizeBytes);\n    uploadImageNativeUnlocked(bitbltbuf, trxpos, trxreg, trxdir, data, sizeBytes);\n")
    suikoden_replace_once(frontend
        "void GS::writeRegister(uint8_t regAddr, uint64_t value)\n{\n    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);\n"
        "void GS::writeRegister(uint8_t regAddr, uint64_t value)\n{\n    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);\n    suikodenPgsRegister(regAddr, value);\n")
    # GPU-only mode (runtime/suikoden5_pgs.cpp, SUIKODEN_PGS=gpu): before a local-to-host
    # transfer (read at TRXDIR time by the CPU backend), the CPU VRAM gets paraLLEl-GS's.
    suikoden_replace_once(frontend
        "        m_trxdir = static_cast<uint32_t>(value & 0x3);\n\n        if (m_backend)\n        {\n"
        "        m_trxdir = static_cast<uint32_t>(value & 0x3);\n\n        if (m_backend && m_trxdir == 1u && suikodenPgsGpuOnly())\n        {\n            m_backend->Flush();\n            m_backend->Sync(GSSyncReason::LocalToHost);\n            suikodenPgsCopyVram(m_localMemoryStorage, m_localMemorySize);\n        }\n        if (m_backend)\n        {\n")
    # GPU-only mode: no draw batches (paraLLEl-GS draws; the CPU VRAM is refreshed from it
    # where read). Registers are still decoded and image uploads still applied: transfers,
    # SIGNAL/FINISH, save states and HD texture hashing (runtime/suikoden5_pgs.cpp) use them.
    # GPU-only mode (DEVLOG "60 fps: batched paraLLEl-GS packets"): the CPU front end draws
    # nothing, so PACKED tags holding only vertex registers (RGBAQ, ST, UV, XYZF2/3,
    # XYZ2/3, FOG) are skipped instead of decoded vertex by vertex. PRIM from PRE is still
    # written; A+D and image transfers are still decoded.
    suikoden_replace_once(frontend
        "        if (flg == GIF_FMT_PACKED)\n        {\n            for (uint32_t loop = 0; loop < nloop; ++loop)\n"
        "        bool suikodenVertexOnly = flg == GIF_FMT_PACKED && suikodenPgsGpuOnly();\n        for (uint32_t i = 0; i < nreg && suikodenVertexOnly; ++i)\n            suikodenVertexOnly = (regs[i] >= 0x1u && regs[i] <= 0x5u) || regs[i] == 0xAu || regs[i] == 0xCu || regs[i] == 0xDu;\n        if (suikodenVertexOnly)\n        {\n            const uint64_t suikodenBytes = static_cast<uint64_t>(nloop) * nreg * 16u;\n            if (offset + suikodenBytes > sizeBytes)\n                return;\n            offset += static_cast<uint32_t>(suikodenBytes);\n        }\n        else if (flg == GIF_FMT_PACKED)\n        {\n            for (uint32_t loop = 0; loop < nloop; ++loop)\n")
    suikoden_replace_once(frontend
        "    if (drawing && m_backend)\n    {\n        GSPrimitiveBatch batch = buildDrawBatch(needed);\n"
        "    if (drawing && m_backend && !suikodenPgsGpuOnly())\n    {\n        GSPrimitiveBatch batch = buildDrawBatch(needed);\n")
    # Asynchronous GS raster backend (runtime/suikoden5_gs_async.cpp): the
    # frontend creates its backend through suikodenMakeRasterBackend() at all
    # three creation sites.
    string(FIND "${frontend}" "std::make_unique<GSCpuBackend>()" first_backend)
    set(backend_sites 0)
    set(scan "${frontend}")
    string(FIND "${scan}" "std::make_unique<GSCpuBackend>()" position)
    while(NOT position EQUAL -1)
        math(EXPR backend_sites "${backend_sites} + 1")
        math(EXPR position "${position} + 1")
        string(SUBSTRING "${scan}" ${position} -1 scan)
        string(FIND "${scan}" "std::make_unique<GSCpuBackend>()" position)
    endwhile()
    if(NOT backend_sites EQUAL 3)
        message(FATAL_ERROR "gs-packet-record: expected 3 GSCpuBackend creation sites, found ${backend_sites}")
    endif()
    string(REPLACE "std::make_unique<GSCpuBackend>()" "suikodenMakeRasterBackend()" frontend "${frontend}")
    suikoden_replace_once(frontend "#include <mutex>\n\nstd::atomic<bool> g_suikodenGsRecord{false};"
        "#include <mutex>\n\nstd::unique_ptr<GSRasterBackend> suikodenMakeRasterBackend();\nstd::atomic<bool> g_suikodenGsRecord{false};")
    target_sources(ps2_runtime PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_gs_async.cpp")
    # Presentation latch split (DEVLOG "Movie flicker: presentation timing"):
    # the EE thread latches at VBlankStart, so the latch only copies GS VRAM and
    # the display request; the window thread converts that snapshot when it
    # copies the latched frame. Converting on the EE thread starved it at
    # --speed 4: scripted key presses fell between pad reads and the timed
    # harbour route stalled at Options (private/attempts/vu1-corpus-harbour-347,
    # -348); with the split it reaches the harbour again (attempt 352). Storage is file-level so the GS
    # class layout seen by other translation units is unchanged.
    suikoden_replace_once(frontend "#include <sstream>\n"
        [=[#include <sstream>
#include <functional>
#include <mutex>
#include <vector>

namespace
{
    struct SuikodenLatchedSnapshot
    {
        std::mutex mutex;
        std::vector<uint8_t> vram;
        GSPresentationRequest request{};
        bool pending = false;
    };
    SuikodenLatchedSnapshot g_suikodenLatchedSnapshot;
}
void suikodenSnapshotVramOrdered(GSRasterBackend *backend, std::function<void(std::vector<uint8_t> &&)> publish);
]=])
    suikoden_replace_once(frontend
        [=[    PresentationFrame frame{};
    {
        std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
        if (m_backend)
        {
            m_backend->Flush();
            m_backend->Sync(GSSyncReason::Presentation);
            frame = m_backend->Present(request);
        }
    }

    const bool hasFrame = static_cast<bool>(frame);]=]
        [=[    {
        std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
        if (m_backend)
        {
            m_backend->Flush();
            // Queued in order behind the frame's draws (runtime/suikoden5_gs_async.cpp);
            // the EE thread no longer waits for the GS worker here.
            suikodenSnapshotVramOrdered(m_backend.get(), [request](std::vector<uint8_t> &&vram) {
                std::lock_guard<std::mutex> snapshotLock(g_suikodenLatchedSnapshot.mutex);
                g_suikodenLatchedSnapshot.vram = std::move(vram);
                g_suikodenLatchedSnapshot.request = request;
                g_suikodenLatchedSnapshot.pending = !g_suikodenLatchedSnapshot.vram.empty();
            });
        }
    }
    // Conversion and storing happen in copyLatchedHostPresentationFrame.
    if (request.vsyncTick != ~0ull)
        return;
    PresentationFrame frame{};
    const bool hasFrame = static_cast<bool>(frame);]=])
    suikoden_replace_once(frontend
        [=[void GS::latchHostPresentationFrame()
{]=]
        [=[// Window-thread half of the latch: converts the pending VRAM snapshot.
static void suikodenConvertLatchedSnapshot(PresentationFrame &frame, bool &converted)
{
    thread_local std::vector<uint8_t> vram;
    GSPresentationRequest request{};
    {
        std::lock_guard<std::mutex> snapshotLock(g_suikodenLatchedSnapshot.mutex);
        converted = g_suikodenLatchedSnapshot.pending;
        if (!converted)
            return;
        g_suikodenLatchedSnapshot.pending = false;
        vram.swap(g_suikodenLatchedSnapshot.vram);
        request = g_suikodenLatchedSnapshot.request;
    }
    thread_local GSCpuBackend converter;
    converter.Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
    frame = converter.Present(request);
}

void GS::latchHostPresentationFrame()
{]=])
    suikoden_replace_once(frontend
        [=[                                          bool *outUsedPreferred) const
{
    std::lock_guard<std::mutex> lock(m_presentationMutex);]=]
        [=[                                          bool *outUsedPreferred) const
{
    {
        PresentationFrame frame{};
        bool converted = false;
        suikodenConvertLatchedSnapshot(frame, converted);
        if (converted)
        {
            GS *self = const_cast<GS *>(this);
            const bool hasFrame = static_cast<bool>(frame);
            {
                std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
                self->m_hostPresentationFrame = std::move(frame.pixels);
                self->m_hostPresentationWidth = frame.width;
                self->m_hostPresentationHeight = frame.height;
                self->m_hostPresentationDisplayFbp = frame.displayFbp;
                self->m_hostPresentationSourceFbp = frame.sourceFbp;
                self->m_hostPresentationUsedPreferred = frame.usedPreferred;
                self->m_hasHostPresentationFrame = hasFrame;
            }
            if (hasFrame)
            {
                std::lock_guard<std::recursive_mutex> stateLock(self->m_stateMutex);
                self->recordPresentDebugEventUnlocked(frame.displayFbp, frame.sourceFbp, frame.width, frame.height,
                                                      frame.usedPreferred);
            }
        }
    }
    std::lock_guard<std::mutex> lock(m_presentationMutex);]=])
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL frontend)
        file(WRITE "${output}" "${frontend}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/gs/gs_frontend\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
