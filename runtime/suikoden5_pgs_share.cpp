// The GPU renderer's picture in shared GPU memory (DEVLOG "Window thread: the picture in shared GPU
// memory"; SUIKODEN_PGS_SHARE=1, prototype).
//
// Without it, each picture goes GPU -> host memory (paraLLEl-GS's readback ring,
// runtime/suikoden5_pgs.cpp) -> GPU again (the window's glTexSubImage2D): 18 MB each way at 4x,
// up to 60 times a second. With it, paraLLEl-GS copies the scanout into device-local buffers it
// exports (Vulkan external memory, Win32 handles), this file imports them into the window's OpenGL
// context (GL_EXT_memory_object, GL_EXT_memory_object_win32) and the picture texture is filled from
// them as a pixel unpack buffer: a copy inside the GPU's own memory.
//
// Only when the OpenGL context runs on the same GPU and driver as the Vulkan device (UUIDs match;
// not when Vulkan is sent to another GPU, DEVLOG "Hardware tiers"). Order: the VBlank side
// publishes a picture only after its copy's fence, so OpenGL reads finished data; the window keeps
// the picture pinned until its OpenGL copy has run (a GL fence checked at the next refresh,
// suikodenPgsShareSettle), so Vulkan never overwrites a buffer OpenGL still reads.
#include "suikoden5_switch.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" void *glfwGetProcAddress(const char *procname); // raylib's GLFW

// runtime/suikoden5_pgs.cpp (stubs in suikoden5_pgs_stub.cpp)
void suikodenPgsShareRequest(bool on);
bool suikodenPgsShareDevice(uint8_t deviceUuid[16], uint8_t driverUuid[16]);
bool suikodenPgsSharedFrame(const uint8_t *pixels, void *&handle, uint64_t &allocSize, uint32_t &slotIndex,
                            uint32_t &generation);
void suikodenPgsReleaseFrame();

namespace
{
#ifdef _WIN32
#define SUIKODEN_GLAPI __stdcall
#else
#define SUIKODEN_GLAPI
#endif
    using GLenum = unsigned int;
    using GLuint = unsigned int;
    using GLint = int;
    using GLsizei = int;
    using GLuint64 = unsigned long long;
    using GLsizeiptr = intptr_t;
    using GLsync = struct __GLsync *;

    constexpr GLenum kTexture2D = 0x0DE1, kRgba = 0x1908, kUnsignedByte = 0x1401;
    constexpr GLenum kPixelUnpackBuffer = 0x88EC;
    constexpr GLenum kUnpackAlignment = 0x0CF5, kUnpackRowLength = 0x0CF2;
    constexpr GLenum kExtensions = 0x1F03, kNumExtensions = 0x821D;
    constexpr GLenum kHandleTypeOpaqueWin32 = 0x9587, kHandleTypeOpaqueFd = 0x9586;
    constexpr GLenum kDedicatedMemoryObject = 0x9581;
    constexpr GLenum kNumDeviceUuids = 0x9596, kDeviceUuid = 0x9597, kDriverUuid = 0x9598;
    constexpr GLenum kSyncGpuCommandsComplete = 0x9117, kTimeoutExpired = 0x911B, kWaitFailed = 0x911D;
    constexpr unsigned kSyncFlushCommandsBit = 0x1;

    struct Gl
    {
        const unsigned char *(SUIKODEN_GLAPI *getStringi)(GLenum, GLuint) = nullptr;
        void(SUIKODEN_GLAPI *getIntegerv)(GLenum, GLint *) = nullptr;
        void(SUIKODEN_GLAPI *getUnsignedBytevEXT)(GLenum, unsigned char *) = nullptr;
        void(SUIKODEN_GLAPI *getUnsignedBytei_vEXT)(GLenum, GLuint, unsigned char *) = nullptr;
        void(SUIKODEN_GLAPI *createMemoryObjectsEXT)(GLsizei, GLuint *) = nullptr;
        void(SUIKODEN_GLAPI *deleteMemoryObjectsEXT)(GLsizei, const GLuint *) = nullptr;
        void(SUIKODEN_GLAPI *memoryObjectParameterivEXT)(GLuint, GLenum, const GLint *) = nullptr;
        void(SUIKODEN_GLAPI *importMemoryWin32HandleEXT)(GLuint, GLuint64, GLenum, void *) = nullptr;
        void(SUIKODEN_GLAPI *importMemoryFdEXT)(GLuint, GLuint64, GLenum, GLint) = nullptr;
        void(SUIKODEN_GLAPI *bufferStorageMemEXT)(GLenum, GLsizeiptr, GLuint, GLuint64) = nullptr;
        void(SUIKODEN_GLAPI *genBuffers)(GLsizei, GLuint *) = nullptr;
        void(SUIKODEN_GLAPI *deleteBuffers)(GLsizei, const GLuint *) = nullptr;
        void(SUIKODEN_GLAPI *bindBuffer)(GLenum, GLuint) = nullptr;
        void(SUIKODEN_GLAPI *bindTexture)(GLenum, GLuint) = nullptr;
        void(SUIKODEN_GLAPI *pixelStorei)(GLenum, GLint) = nullptr;
        void(SUIKODEN_GLAPI *texSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *) = nullptr;
        GLsync(SUIKODEN_GLAPI *fenceSync)(GLenum, unsigned) = nullptr;
        GLenum(SUIKODEN_GLAPI *clientWaitSync)(GLsync, unsigned, GLuint64) = nullptr;
        void(SUIKODEN_GLAPI *deleteSync)(GLsync) = nullptr;
        GLenum(SUIKODEN_GLAPI *getError)() = nullptr;
    };

    template <typename T>
    void load(T &fn, const char *name)
    {
        fn = reinterpret_cast<T>(glfwGetProcAddress(name));
    }

    struct Import
    {
        GLuint memory = 0, buffer = 0;
        uint32_t generation = 0;
    };

    struct Share
    {
        bool decided = false, on = false;
        Gl gl;
        Import slots[4];
        GLsync pending = nullptr; // the last shared copy; its picture stays pinned until it ran
        // SUIKODEN_WINDOW_GPU_STATS: time the window waited for that copy at the next refresh.
        bool stats = false;
        double waitMs = 0.0, waitMax = 0.0;
        uint32_t copies = 0, waits = 0;
        std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    } g_share;

    bool hasExtension(const char *name)
    {
        GLint count = 0;
        g_share.gl.getIntegerv(kNumExtensions, &count);
        for (GLint i = 0; i < count; ++i)
        {
            const auto *ext = reinterpret_cast<const char *>(g_share.gl.getStringi(kExtensions, GLuint(i)));
            if (ext && std::strcmp(ext, name) == 0)
                return true;
        }
        return false;
    }

    // Once, on the window thread with its context current.
    void decide()
    {
        g_share.decided = true;
        g_share.stats = suikodenSwitchIs(suikoden_switch::WINDOW_GPU_STATS, "1");
        if (!suikodenSwitchIs(suikoden_switch::PGS_SHARE, "1"))
            return;
        // (while it is on, the VRAM dump has no "-gpu" picture: suikodenPgsTakeFrame reads host memory;
        // SUIKODEN_WINDOW_SHOT captures the window instead)
        Gl &gl = g_share.gl;
        load(gl.getStringi, "glGetStringi");
        load(gl.getIntegerv, "glGetIntegerv");
        if (!gl.getStringi || !gl.getIntegerv)
            return;
#ifdef _WIN32
        const char *handleExt = "GL_EXT_memory_object_win32";
#else
        const char *handleExt = "GL_EXT_memory_object_fd";
#endif
        if (!hasExtension("GL_EXT_memory_object") || !hasExtension(handleExt))
        {
            std::fprintf(stderr, "[PGSSHARE] off: OpenGL lacks GL_EXT_memory_object / %s\n", handleExt);
            return;
        }
        load(gl.getUnsignedBytevEXT, "glGetUnsignedBytevEXT");
        load(gl.getUnsignedBytei_vEXT, "glGetUnsignedBytei_vEXT");
        load(gl.createMemoryObjectsEXT, "glCreateMemoryObjectsEXT");
        load(gl.deleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT");
        load(gl.memoryObjectParameterivEXT, "glMemoryObjectParameterivEXT");
        load(gl.importMemoryWin32HandleEXT, "glImportMemoryWin32HandleEXT");
        load(gl.importMemoryFdEXT, "glImportMemoryFdEXT");
        load(gl.bufferStorageMemEXT, "glBufferStorageMemEXT");
        load(gl.genBuffers, "glGenBuffers");
        load(gl.deleteBuffers, "glDeleteBuffers");
        load(gl.bindBuffer, "glBindBuffer");
        load(gl.bindTexture, "glBindTexture");
        load(gl.pixelStorei, "glPixelStorei");
        load(gl.texSubImage2D, "glTexSubImage2D");
        load(gl.fenceSync, "glFenceSync");
        load(gl.clientWaitSync, "glClientWaitSync");
        load(gl.deleteSync, "glDeleteSync");
        load(gl.getError, "glGetError");
#ifdef _WIN32
        const bool importFn = gl.importMemoryWin32HandleEXT != nullptr;
#else
        const bool importFn = gl.importMemoryFdEXT != nullptr;
#endif
        if (!gl.getUnsignedBytevEXT || !gl.getUnsignedBytei_vEXT || !gl.createMemoryObjectsEXT || !gl.deleteMemoryObjectsEXT ||
            !gl.memoryObjectParameterivEXT || !importFn || !gl.bufferStorageMemEXT || !gl.genBuffers || !gl.deleteBuffers ||
            !gl.bindBuffer || !gl.bindTexture || !gl.pixelStorei || !gl.texSubImage2D || !gl.fenceSync ||
            !gl.clientWaitSync || !gl.deleteSync || !gl.getError)
        {
            std::fprintf(stderr, "[PGSSHARE] off: OpenGL entry points missing\n");
            return;
        }
        uint8_t vkDevice[16] = {}, vkDriver[16] = {};
        if (!suikodenPgsShareDevice(vkDevice, vkDriver))
        {
            std::fprintf(stderr, "[PGSSHARE] off: the Vulkan device has no external memory\n");
            return;
        }
        uint8_t glDriver[16] = {};
        gl.getUnsignedBytevEXT(kDriverUuid, glDriver);
        GLint devices = 0;
        gl.getIntegerv(kNumDeviceUuids, &devices);
        bool sameDevice = false;
        for (GLint i = 0; i < devices && !sameDevice; ++i)
        {
            uint8_t glDevice[16] = {};
            gl.getUnsignedBytei_vEXT(kDeviceUuid, GLuint(i), glDevice);
            sameDevice = std::memcmp(glDevice, vkDevice, 16) == 0;
        }
        if (!sameDevice || std::memcmp(glDriver, vkDriver, 16) != 0)
        {
            std::fprintf(stderr, "[PGSSHARE] off: OpenGL and Vulkan run on different GPUs or drivers (%d OpenGL device(s))\n",
                         int(devices));
            return;
        }
        while (gl.getError() != 0)
        {
        }
        g_share.on = true;
        suikodenPgsShareRequest(true);
        std::fprintf(stderr, "[PGSSHARE] on: pictures go to the window in GPU memory\n");
    }

    void turnOff(const char *why)
    {
        std::fprintf(stderr, "[PGSSHARE] off: %s; back to the host readback\n", why);
        g_share.on = false;
        suikodenPgsShareRequest(false);
    }

    void dropImport(Import &im)
    {
        if (im.buffer)
            g_share.gl.deleteBuffers(1, &im.buffer);
        if (im.memory)
            g_share.gl.deleteMemoryObjectsEXT(1, &im.memory);
        im = {};
    }

    bool importSlot(Import &im, void *handle, uint64_t allocSize, uint32_t generation)
    {
        Gl &gl = g_share.gl;
        dropImport(im);
        gl.createMemoryObjectsEXT(1, &im.memory);
        const GLint dedicated = 1; // Granite exports dedicated allocations
        gl.memoryObjectParameterivEXT(im.memory, kDedicatedMemoryObject, &dedicated);
#ifdef _WIN32
        gl.importMemoryWin32HandleEXT(im.memory, allocSize, kHandleTypeOpaqueWin32, handle);
#else
        // (an fd import takes the fd; ours stays with the renderer, so pass a duplicate)
        (void)handle;
        (void)kHandleTypeOpaqueFd;
        return false;
#endif
        gl.genBuffers(1, &im.buffer);
        gl.bindBuffer(kPixelUnpackBuffer, im.buffer);
        gl.bufferStorageMemEXT(kPixelUnpackBuffer, GLsizeiptr(allocSize), im.memory, 0);
        gl.bindBuffer(kPixelUnpackBuffer, 0);
        const GLenum error = gl.getError();
        if (error != 0)
        {
            std::fprintf(stderr, "[PGSSHARE] import failed: GL error 0x%X\n", error);
            dropImport(im);
            return false;
        }
        im.generation = generation;
        return true;
    }
}

// Window thread, each refresh while the GPU renderer presents, before suikodenPgsAcquireFrame:
// once the last shared copy has run, its picture is released to the renderer.
void suikodenPgsShareSettle()
{
    if (!g_share.decided)
        decide();
    if (!g_share.pending)
        return;
    const auto start = std::chrono::steady_clock::now();
    const GLenum status = g_share.gl.clientWaitSync(g_share.pending, kSyncFlushCommandsBit, 1000000000ull);
    g_share.gl.deleteSync(g_share.pending);
    g_share.pending = nullptr;
    suikodenPgsReleaseFrame();
    if (status == kTimeoutExpired || status == kWaitFailed)
        std::fprintf(stderr, "[PGSSHARE] waiting for the picture copy failed (0x%X)\n", status);
    if (g_share.stats)
    {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        g_share.waitMs += ms;
        g_share.waitMax = ms > g_share.waitMax ? ms : g_share.waitMax;
        ++g_share.waits;
        const auto now = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(now - g_share.last).count();
        if (seconds >= 2.0)
        {
            std::fprintf(stderr, "[PGSSHARE] GPU copies/s %.1f, wait for the copy %.3f ms average, %.3f max\n",
                         g_share.copies / seconds, g_share.waits ? g_share.waitMs / g_share.waits : 0.0, g_share.waitMax);
            g_share.copies = g_share.waits = 0;
            g_share.waitMs = g_share.waitMax = 0.0;
            g_share.last = now;
        }
    }
}

// For a picture from suikodenPgsAcquireFrame: 0 = in host memory (the caller uploads it and
// releases it), 1 = shared and copied into the texture on the GPU (it stays pinned until
// suikodenPgsShareSettle), -1 = shared but the import failed (released; the texture keeps the picture
// before; sharing is turned off for the next ones).
int suikodenPgsShareUpload(unsigned int texture, uint32_t width, uint32_t height, const uint8_t *pixels)
{
    if (!g_share.on && !g_share.decided)
        decide();
    void *handle = nullptr;
    uint64_t allocSize = 0;
    uint32_t slot = 0, generation = 0;
    if (!suikodenPgsSharedFrame(pixels, handle, allocSize, slot, generation))
        return 0;
    Import &im = g_share.slots[slot & 3u];
    if (!g_share.on || ((im.buffer == 0 || im.generation != generation) && !importSlot(im, handle, allocSize, generation)))
    {
        if (g_share.on)
            turnOff("the picture buffer could not be imported");
        suikodenPgsReleaseFrame();
        return -1;
    }
    Gl &gl = g_share.gl;
    gl.bindBuffer(kPixelUnpackBuffer, im.buffer);
    gl.bindTexture(kTexture2D, texture);
    gl.pixelStorei(kUnpackAlignment, 4);
    gl.pixelStorei(kUnpackRowLength, 0);
    gl.texSubImage2D(kTexture2D, 0, 0, 0, GLsizei(width), GLsizei(height), kRgba, kUnsignedByte, nullptr);
    gl.bindTexture(kTexture2D, 0);
    gl.bindBuffer(kPixelUnpackBuffer, 0); // raylib's own uploads pass pointers, not offsets
    g_share.pending = gl.fenceSync(kSyncGpuCommandsComplete, 0);
    ++g_share.copies;
    return 1;
}
