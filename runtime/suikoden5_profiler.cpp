// Opt-in host sampling profiler (Windows). SUIKODEN_HOST_PROFILE="40,20" waits 40
// seconds, then for 20 seconds samples every other thread's instruction pointer
// about once per millisecond (suspend, read context, resume). It then resolves the
// samples to functions through the PDB and prints the hottest functions of the
// busiest threads to stderr. Sampling briefly suspends threads; use it for
// diagnosis only.

#include "suikoden5_disc.h"
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include "game_overrides.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")

namespace
{
    std::vector<DWORD> otherThreads()
    {
        std::vector<DWORD> ids;
        const DWORD self = GetCurrentThreadId();
        const DWORD process = GetCurrentProcessId();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
            return ids;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry))
            if (entry.th32OwnerProcessID == process && entry.th32ThreadID != self)
                ids.push_back(entry.th32ThreadID);
        CloseHandle(snapshot);
        return ids;
    }

    std::string symbolFor(HANDLE process, DWORD64 address)
    {
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512] = {};
        auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 displacement = 0;
        if (SymFromAddr(process, address, &displacement, symbol))
            return symbol->Name;
        char unknown[32];
        std::snprintf(unknown, sizeof(unknown), "?%llx", static_cast<unsigned long long>(address));
        return unknown;
    }

    void profileLoop(int startSeconds, int durationSeconds)
    {
        std::this_thread::sleep_for(std::chrono::seconds(startSeconds));
        std::unordered_map<DWORD, std::unordered_map<DWORD64, uint32_t>> samples;
        std::unordered_map<DWORD, uint32_t> perThread;
        // SUIKODEN_HOST_PROFILE_CALLERS="FuncA,FuncB": also walk a few frames of every
        // sample and report, for samples whose innermost function is listed, the
        // calling chain (e.g. who calls RtlQueryPerformanceCounter on the EE thread).
        std::vector<std::string> callerTargets;
        if (const char *list = suikodenSwitch(suikoden_switch::HOST_PROFILE_CALLERS); list[0])
        {
            std::string all = list;
            size_t start = 0;
            while (start <= all.size())
            {
                const size_t comma = all.find(',', start);
                const std::string item = all.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                if (!item.empty())
                    callerTargets.push_back(item);
                if (comma == std::string::npos)
                    break;
                start = comma + 1;
            }
        }
        std::vector<std::vector<DWORD64>> stacks;
        HANDLE walkProcess = GetCurrentProcess();
        if (!callerTargets.empty())
        {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(walkProcess, nullptr, TRUE);
        }
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(durationSeconds);
        uint64_t rounds = 0;
        // The thread list comes from a system-wide snapshot, which costs far more than a
        // sample (about 100 ms a round at 50% CPU clock, lt-prof-base-battle-2561: ~9
        // rounds/s): refresh it twice a second, and ask for a 1 ms timer so the 1 ms sleep
        // between rounds is not the default 15.6 ms tick.
        timeBeginPeriod(1);
        std::vector<DWORD> threadIds = otherThreads();
        auto threadsRefreshed = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() < end)
        {
            if (std::chrono::steady_clock::now() - threadsRefreshed > std::chrono::milliseconds(500))
            {
                threadIds = otherThreads();
                threadsRefreshed = std::chrono::steady_clock::now();
            }
            for (const DWORD id : threadIds)
            {
                HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
                if (!thread)
                    continue;
                if (SuspendThread(thread) != static_cast<DWORD>(-1))
                {
                    CONTEXT context{};
                    context.ContextFlags = callerTargets.empty() ? CONTEXT_CONTROL : CONTEXT_FULL;
                    if (GetThreadContext(thread, &context))
                    {
                        ++samples[id][context.Rip];
                        ++perThread[id];
                        if (!callerTargets.empty())
                        {
                            std::vector<DWORD64> frames;
                            STACKFRAME64 frame{};
                            frame.AddrPC.Offset = context.Rip;
                            frame.AddrPC.Mode = AddrModeFlat;
                            frame.AddrFrame.Offset = context.Rbp;
                            frame.AddrFrame.Mode = AddrModeFlat;
                            frame.AddrStack.Offset = context.Rsp;
                            frame.AddrStack.Mode = AddrModeFlat;
                            CONTEXT walk = context;
                            for (int depth = 0; depth < 6; ++depth)
                            {
                                if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, walkProcess, thread, &frame, &walk, nullptr,
                                                 SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
                                    frame.AddrPC.Offset == 0)
                                    break;
                                frames.push_back(frame.AddrPC.Offset);
                            }
                            stacks.push_back(std::move(frames));
                        }
                    }
                    ResumeThread(thread);
                }
                CloseHandle(thread);
            }
            ++rounds;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        timeEndPeriod(1);

        HANDLE process = GetCurrentProcess();
        if (callerTargets.empty())
        {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(process, nullptr, TRUE);
        }
        if (!callerTargets.empty())
        {
            std::map<std::string, uint32_t> chains;
            for (const std::vector<DWORD64> &frames : stacks)
            {
                if (frames.empty())
                    continue;
                const std::string leaf = symbolFor(process, frames[0]);
                bool wanted = false;
                for (const std::string &target : callerTargets)
                    wanted = wanted || leaf.find(target) != std::string::npos;
                if (!wanted)
                    continue;
                std::string chain = leaf;
                for (size_t i = 1; i < frames.size(); ++i)
                    chain += " <- " + symbolFor(process, frames[i]);
                ++chains[chain];
            }
            std::vector<std::pair<uint32_t, std::string>> ranked;
            for (const auto &[chain, count] : chains)
                ranked.emplace_back(count, chain);
            std::sort(ranked.rbegin(), ranked.rend());
            for (size_t i = 0; i < std::min<size_t>(ranked.size(), 30u); ++i)
                std::fprintf(stderr, "[PROFILE] caller %5u %s\n", ranked[i].first, ranked[i].second.c_str());
        }
        std::vector<std::pair<uint32_t, DWORD>> threads;
        for (const auto &[id, count] : perThread)
            threads.emplace_back(count, id);
        std::sort(threads.rbegin(), threads.rend());
        std::fprintf(stderr, "[PROFILE] rounds=%llu threads=%zu\n", static_cast<unsigned long long>(rounds), threads.size());
        for (size_t t = 0; t < threads.size(); ++t)
        {
            const DWORD id = threads[t].second;
            // Every thread yields samples, including blocked ones; report only
            // threads that spend less than 95% of their samples in wait functions.
            std::map<std::string, uint32_t> byFunction;
            for (const auto &[rip, count] : samples[id])
                byFunction[symbolFor(process, rip)] += count;
            std::vector<std::pair<uint32_t, std::string>> ranked;
            uint32_t waiting = 0;
            for (const auto &[name, count] : byFunction)
            {
                ranked.emplace_back(count, name);
                if (name.find("Wait") != std::string::npos)
                    waiting += count;
            }
            if (waiting * 100u >= threads[t].first * 95u)
                continue;
            std::sort(ranked.rbegin(), ranked.rend());
            std::fprintf(stderr, "[PROFILE] thread=%lu samples=%u\n", static_cast<unsigned long>(id), threads[t].first);
            for (size_t i = 0; i < std::min<size_t>(ranked.size(), 400u); ++i)
                std::fprintf(stderr, "[PROFILE]   %5.1f%% %6u %s\n",
                             100.0 * ranked[i].first / threads[t].first, ranked[i].first, ranked[i].second.c_str());
        }
        SymCleanup(process);
        std::fflush(stderr);
    }

    // Always-on crash logger: abort() (it raises SIGABRT before its fail-fast,
    // 0xc0000409) and unhandled SEH exceptions print the crashing thread's stack
    // with symbols to stderr. MSVC's std::set_terminate handler is per thread, so
    // an exception escaping a worker thread used to end the process silently.
    void printCrashStack(const char *what, DWORD code)
    {
        std::fprintf(stderr, "[crash] %s code=0x%08lX thread=%lu\n", what, static_cast<unsigned long>(code),
                     static_cast<unsigned long>(GetCurrentThreadId()));
        void *frames[48] = {};
        const USHORT count = CaptureStackBackTrace(0, 48, frames, nullptr);
        HANDLE process = GetCurrentProcess();
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(process, nullptr, TRUE);
        for (USHORT i = 0; i < count; ++i)
        {
            const DWORD64 address = reinterpret_cast<DWORD64>(frames[i]);
            std::fprintf(stderr, "[crash]   #%02u %016llX %s\n", i, static_cast<unsigned long long>(address),
                         symbolFor(process, address).c_str());
        }
        std::fflush(stderr);
    }

    // Crash dumps (DEVLOG "Crash dumps", ROADMAP section 5 item 6): a minidump (thread stacks,
    // registers, loaded modules; no game RAM) in <data folder>\crashes, where the setup's "Report a
    // problem" collects the newest. The folder is prepared at start: the handler only formats a name.
    std::wstring g_crashFolder;
    void writeMinidump(EXCEPTION_POINTERS *info)
    {
        static std::atomic<bool> written{false};
        if (g_crashFolder.empty() || written.exchange(true))
            return;
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[96];
        swprintf(name, 96, L"\\FalenaReborn-%04u%02u%02u-%02u%02u%02u.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const std::wstring path = g_crashFolder + name;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return;
        MINIDUMP_EXCEPTION_INFORMATION exception{GetCurrentThreadId(), info, FALSE};
        const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                                          static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo),
                                          info ? &exception : nullptr, nullptr, nullptr);
        CloseHandle(file);
        std::fprintf(stderr, "[crash] minidump %s: %ls\n", ok ? "written" : "failed", path.c_str());
        std::fflush(stderr);
    }
    // At start: the folder, keeping the 5 newest dumps of earlier crashes.
    void prepareCrashFolder()
    {
        const auto dir = suikodenDataDir();
        if (dir.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(dir / "crashes", ec);
        std::vector<std::filesystem::path> dumps;
        for (const auto &entry : std::filesystem::directory_iterator(dir / "crashes", ec))
            if (entry.path().extension() == ".dmp")
                dumps.push_back(entry.path());
        std::sort(dumps.rbegin(), dumps.rend()); // names sort by date
        for (size_t i = 5; i < dumps.size(); ++i)
            std::filesystem::remove(dumps[i], ec);
        g_crashFolder = (dir / "crashes").wstring();
    }

    void onAbort(int)
    {
        printCrashStack("abort()", 0);
        writeMinidump(nullptr);
    }

    LONG WINAPI onUnhandled(EXCEPTION_POINTERS *info)
    {
        printCrashStack("unhandled exception", info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0);
        writeMinidump(info);
        return EXCEPTION_CONTINUE_SEARCH;
    }

#ifndef SUIKODEN_PROFILER_STANDALONE // tests/gs-replay.cpp includes this file and starts profileLoop itself
    void applyProfiler(PS2Runtime &)
    {
        prepareCrashFolder();
        std::signal(SIGABRT, onAbort);
        SetUnhandledExceptionFilter(onUnhandled);
        // SUIKODEN_CRASH_TEST=1 (debug): a deliberate crash on a worker thread 5 s after start, to
        // check the dump and "Report a problem".
        if (suikodenSwitchIs(suikoden_switch::CRASH_TEST, "1"))
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                volatile int *nothing = nullptr;
                *nothing = 1;
            }).detach();
        const char *setting = suikodenSwitch(suikoden_switch::HOST_PROFILE);
        if (!setting || !setting[0])
            return;
        char *end = nullptr;
        const long start = std::strtol(setting, &end, 10);
        const long duration = (end && *end == ',') ? std::strtol(end + 1, nullptr, 10) : 10;
        std::thread(profileLoop, static_cast<int>(start), static_cast<int>(std::max(1L, duration))).detach();
    }
#endif
}

#ifndef SUIKODEN_PROFILER_STANDALONE
PS2_REGISTER_GAME_OVERRIDE("Suikoden V (SLUS-21291) opt-in host profiler",
                           s5disc::kBootElf, s5disc::A(0x00100008u), 0u, &applyProfiler)
#endif
#endif

#ifdef _WIN32
// Shows the window without activating it (SUIKODEN_WINDOW_POS, tools/cmake/runtime-integration.cmake):
// GLFW's show takes the focus even without focus-on-show.
void suikodenShowWindowNoActivate(void *hwnd)
{
    ShowWindow(static_cast<HWND>(hwnd), SW_SHOWNOACTIVATE);
}
#endif

// Variable refresh (SUIKODEN_VRR=1, PC Settings > Display, read once: it applies at the next start).
// Windows only so far: the Linux window loop keeps vsync.
bool suikodenVrrOn()
{
#ifdef _WIN32
    static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::VRR); return v && v[0] == '1'; }();
    return on;
#else
    return false;
#endif
}

#ifdef _WIN32
// The window's 240 FPS cap (tools/cmake/runtime-integration.cmake; DEVLOG "Window thread: no busy
// wait"): after each redraw, sleep until 1/240 s after the previous frame's start on a
// high-resolution waitable timer (Windows 10 1803+; plain Sleep with 1 ms timer resolution
// before that). vsync paces the window first; the cap only bounds CPU use if a driver ignores the
// vsync hint. raylib's cap spun the end of every wait.
uint64_t suikodenPgsTakenTick();                     // runtime/suikoden5_pgs.cpp
bool suikodenPgsPresenting();                        // (the same)
void suikodenPgsWaitPublished(int timeoutMs);        // (the same)
void suikodenLatencyNote(char kind, uint64_t tick); // runtime/suikoden5_diagnostics.cpp

// Called by the window loop right after EndDrawing(), i.e. after the swap.
void suikodenWindowFrameCap()
{
    // SUIKODEN_LATENCY_LOG: the swap that first shows the game frame first scanned out at this tick.
    suikodenLatencyNote('s', suikodenPgsTakenTick());
    static const bool raylibCap = [] {
        const char *v = suikodenSwitch(suikoden_switch::WINDOW_WAIT);
        return v && std::string(v) == "raylib";
    }();
    if (raylibCap)
        return;
    // Variable refresh (SUIKODEN_VRR=1, DEVLOG "Variable refresh"): the window swaps without vsync
    // (tools/cmake/runtime-integration.cmake) and redraws when the GPU renderer publishes the next
    // picture, once per emulated VBlank, so a G-SYNC / FreeSync screen refreshes with the game.
    // (50 ms at most: the window's own dialogs keep moving while the game is stopped.)
    if (suikodenVrrOn() && suikodenPgsPresenting())
    {
        suikodenPgsWaitPublished(50);
        return;
    }
    static LARGE_INTEGER frequency{};
    static LONGLONG next = 0;
    static HANDLE timer = [] {
        HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!h)
            timeBeginPeriod(1);
        return h;
    }();
    if (frequency.QuadPart == 0)
        QueryPerformanceFrequency(&frequency);
    const LONGLONG period = frequency.QuadPart / 240;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (next == 0 || now.QuadPart - next > period) // first frame, or a long frame: no catching up
        next = now.QuadPart;
    next += period;
    const LONGLONG remaining = next - now.QuadPart;
    if (remaining <= 0)
        return;
    const LONGLONG hundredNs = remaining * 10000000 / frequency.QuadPart;
    if (timer)
    {
        LARGE_INTEGER due;
        due.QuadPart = -hundredNs; // relative
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
        {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    Sleep(DWORD(hundredNs / 10000));
}
#else
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

uint64_t suikodenPgsTakenTick();                     // runtime/suikoden5_pgs.cpp
void suikodenLatencyNote(char kind, uint64_t tick); // runtime/suikoden5_diagnostics.cpp

// The same 240 FPS cap elsewhere (DEVLOG "Register locals on Linux": the window loop calls it on
// every platform, and the Linux build stopped linking when it became Windows-only): sleep until
// 1/240 s after the previous frame's start.
void suikodenWindowFrameCap()
{
    suikodenLatencyNote('s', suikodenPgsTakenTick());
    static const bool raylibCap = [] {
        const char *v = suikodenSwitch(suikoden_switch::WINDOW_WAIT);
        return v && std::string(v) == "raylib";
    }();
    if (raylibCap)
        return;
    using clock = std::chrono::steady_clock;
    constexpr auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / 240.0));
    static clock::time_point next{};
    const auto now = clock::now();
    if (next == clock::time_point{} || now - next > period) // first frame, or a long frame: no catching up
        next = now;
    next += period;
    if (next > now)
        std::this_thread::sleep_until(next);
}
#endif
