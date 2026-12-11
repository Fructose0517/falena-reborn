# Deferred until upstream has defined its targets; no upstream source is modified.

# Development build (DEVLOG "Switch registry, stage C"; tools/build-windows.ps1 -Dev): the hotkeys
# (F1 debug menu, F4/Space fast-forward, F5/F9 save states, F6 upscaler, F7 frame generation), the
# detailed frame-rate line, and every debug-tier switch of runtime/switches.json. Player builds
# (setup.ps1) leave all of it out: debug switches read as unset there. F3 (frame rate) and F11 (full
# screen) are for everyone. FALENA_DEBUG_KEYS is the option's old name (build directories configured
# before 2026-11-29).
option(FALENA_DEV "Development build: hotkeys and debug switches" OFF)
if(FALENA_DEV OR FALENA_DEBUG_KEYS)
    add_compile_definitions(FALENA_DEV=1)
endif()
# GCC and Clang (the Linux build, tools/build-linux.sh) only compile SSE4.1 intrinsics
# (_mm_extract_epi32 and others in the runtime) for a target that has them; MSVC x64 accepts them
# without a flag. x86-64-v2 (SSE4.2, POPCNT) is every x86-64 CPU since about 2009, the Steam Deck
# included.
if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    add_compile_options(-march=x86-64-v2)
elseif(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # clang-cl (build-windows.ps1 -Compiler clang-cl) checks intrinsics like Clang does.
    add_compile_options(/clang:-march=x86-64-v2)
endif()
# The build-copy patches declare functions inside function bodies on purpose
# (`bool suikodenSkipActive();` in PS2Runtime::run), which GCC and Clang report as -Wvexing-parse.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-vexing-parse>)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/callback-stack.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/runtime-disc.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-cd-buffer.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ee-cd-image.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/experimental-cdvd-service.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-memory.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-thread-sample.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-timer-period.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-sif-get-other-data.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/gs-parallel-raster.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ee-gs-image.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/vu1-lean.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/vu1-jit.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ee-mpeg-nodata.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ee-guest-heap.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/vif-unpack-log.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/hot-inline.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/mmi-macros.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ee-write-watch.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/dma-chain-log.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/pad-input.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/gs-packet-record.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/spu2.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-fast.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/savestate.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/parallel-gs.cmake")

function(suikoden_attach_generated_code)
    file(TO_CMAKE_PATH "${SUIKODEN_GENERATED_DIR}" SUIKODEN_GENERATED_DIR)
    file(READ "${SUIKODEN_GENERATED_DIR}/provenance.json" provenance)
    string(JSON errors GET "${provenance}" diagnostics errors)
    string(JSON expected_elf GET "${provenance}" elf_sha256)
    string(JSON revision GET "${provenance}" upstream)
    file(SHA256 "${SUIKODEN_ELF}" actual_elf)
    if(NOT errors EQUAL 0)
        message(FATAL_ERROR "Translation contains errors; see private/logs/recompiler.log")
    endif()
    if(NOT expected_elf STREQUAL actual_elf OR NOT revision STREQUAL SUIKODEN_REVISION)
        message(FATAL_ERROR "Generated code does not match the current ELF/toolchain")
    endif()
    suikoden_generate_runtime_disc_map("${CMAKE_BINARY_DIR}/suikoden5_disc_map.inc" "${actual_elf}")
    foreach(required IN ITEMS register_functions.cpp ps2_recompiled_functions.h ps2_recompiled_stubs.h)
        if(NOT EXISTS "${SUIKODEN_GENERATED_DIR}/${required}")
            message(FATAL_ERROR "Missing generated file: ${required}")
        endif()
    endforeach()

    # Both verified ELFs pass 0x01fc0000 and 0x40000 to SetupThread at 0x001001C8.
    # Keep runtime-owned callback stacks below it and above the runtime heap limit.
    set(runtime_source "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib/ps2_runtime.cpp")
    set(stack_source "${CMAKE_BINARY_DIR}/suikoden_stack_ps2_runtime.cpp")
    set(patched_source "${CMAKE_BINARY_DIR}/suikoden_ps2_runtime.cpp")
    suikoden_patch_callback_stack("${runtime_source}" "${stack_source}")
    suikoden_patch_runtime_disc_image("${stack_source}" "${patched_source}")
    # A nested recursive call can checkpoint at its target entry and unwind the
    # C++ call chain with guest frames still live. Do not mistake that resume PC
    # for an implicit stub return when the guest stack or return address changed.
    file(READ "${patched_source}" runtime)
    # Upstream PS2Recomp ccc1655's run() installs its own CPU GS renderer with its own queue thread
    # (SetAsync), replacing ours: our GS worker (runtime/suikoden5_gs_async.cpp, installed by the
    # frontend patch in tools/cmake/gs-packet-record.cmake) drops every CPU draw in GPU mode, where
    # paraLLEl-GS draws. Without it, upstream's renderer rasterised every frame a second time on the
    # CPU, its band workers taking cores from the game thread: cutscenes ran at 53 instead of 58 flips
    # per second in 60 fps mode (DEVLOG "Upstream move: GS renderer replaced at start"). Ours stays.
    suikoden_replace_once(runtime
        "        const char *asyncSetting = std::getenv(\"PS2X_GS_ASYNC\");\n        if (!asyncSetting || asyncSetting[0] != '0')\n"
        "        const char *asyncSetting = \"0\"; // Falena Reborn: keep our GS worker (tools/cmake/runtime-integration.cmake)\n        if (!asyncSetting || asyncSetting[0] != '0')\n")
    suikoden_replace_once(runtime
        "    RecompiledFunction targetFn = lookupFunction(targetPc);\n    const uint32_t entryPc = ctx->pc;\n    targetFn(rdram, ctx, this);"
        "    RecompiledFunction targetFn = lookupFunction(targetPc);\n    const uint32_t entryPc = ctx->pc;\n    const uint32_t entrySp = getRegU32(ctx, 29);\n    const uint32_t entryRa = getRegU32(ctx, 31);\n    targetFn(rdram, ctx, this);")
    suikoden_replace_once(runtime
        "    if (ctx->pc == entryPc)\n    {\n        ctx->pc = fallthroughPc;\n    }"
        "    if (ctx->pc == entryPc && getRegU32(ctx, 29) == entrySp && getRegU32(ctx, 31) == entryRa)\n    {\n        ctx->pc = fallthroughPc;\n    }")
    # Opt-in VU1 statistics (SUIKODEN_VU1_STATS=1): every two host seconds,
    # print per MSCAL start address the call count, VU1 cycles used, the
    # largest single call, and how many calls used the whole 65536-cycle budget.
    # Presentation frames are latched on the EE thread at VBlankStart (see the
    # scheduler patch); the window thread only copies the latched frame.
    # The window asks for the next latch when it picks up a frame
    # (g_suikodenPresentationRequested); the EE thread latches at the next
    # VBlankStart only if asked, so at --speed N the EE thread does not copy
    # VRAM for vsyncs the window never shows (the conversion itself runs on the
    # window thread; tools/cmake/gs-packet-record.cmake).
    suikoden_replace_once(runtime
        "        rt->gs().latchHostPresentationFrame();\n"
        "        g_suikodenPresentationRequested.store(true, std::memory_order_release);\n")
    suikoden_replace_once(runtime "#include <atomic>\n"
        "#include <atomic>\n\nstd::atomic<bool> g_suikodenPresentationRequested{true};\n")
    # Widescreen backdrop (runtime/suikoden5_widescreen_backdrop.cpp): texture uploads are
    # hashed where packets reach the GS, in the order the GS sees them.
    suikoden_replace_once(runtime "                                    { m_gs.processGIFPacket(data, size); });"
        "                                    { suikodenTrackGsUploads(data, size); m_gs.processGIFPacket(data, size); });")
    suikoden_replace_once(runtime "#include <thread>\n" "#include <thread>\nvoid suikodenTrackGsUploads(const uint8_t *data, uint32_t size);\n")
    # The window swapped without vsync, paced only by a 60 FPS software timer
    # that drifts against both the monitor and emulated vblank: torn and
    # unevenly held movie frames (DEVLOG "Movie flicker"). Swap on the monitor's
    # vblank; the 240 FPS cap only bounds CPU use if a driver ignores the hint
    # (a cap equal to the refresh rate can push a swap past a vblank).
    suikoden_replace_once(runtime
        "        SetConfigFlags(FLAG_WINDOW_RESIZABLE);\n"
        "        {\n            bool suikodenVrrOn(); // runtime/suikoden5_profiler.cpp: variable refresh swaps without vsync\n            SetConfigFlags(FLAG_WINDOW_RESIZABLE | (suikodenVrrOn() ? 0u : static_cast<unsigned int>(FLAG_VSYNC_HINT)));\n        }\n")
    # The 240 FPS cap is ours (suikodenWindowFrameCap, runtime/suikoden5_profiler.cpp): raylib's
    # cap slept part of each frame and spun the rest (SUPPORT_PARTIALBUSY_WAIT_LOOP), ~25% of a core
    # on a 240 Hz monitor (DEVLOG "Window thread: no busy wait"). SUIKODEN_WINDOW_WAIT=raylib keeps
    # raylib's cap.
    suikoden_replace_once(runtime
        "        SetTargetFPS(60);\n"
        "        {\n            const char *suikodenWait = suikodenSwitch(suikoden_switch::WINDOW_WAIT);\n            SetTargetFPS(suikodenWait && std::string(suikodenWait) == \"raylib\" ? 240 : 0);\n        }\n")
    suikoden_replace_once(runtime
        "        EndDrawing();\n\n        if (WindowShouldClose())\n"
        "        EndDrawing();\n        {\n            void suikodenWindowFrameCap();\n            suikodenWindowFrameCap();\n        }\n\n        if (WindowShouldClose())\n")
    # Display aspect (DEVLOG "Display aspect and widescreen"). The game draws a 640x448
    # frame for a 4:3 television, but the window scaled it with square pixels (1.43:1,
    # about 7% too wide). It is now shown at 4:3, or 16:9 with SUIKODEN_WIDESCREEN=1;
    # SUIKODEN_ASPECT=square keeps the old square-pixel scaling.
    suikoden_replace_once(runtime
        "        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title);\n        InitAudioDevice();\n"
        [=[        {
            // Window opened at the display aspect (4:3, or 16:9 with SUIKODEN_WIDESCREEN=1).
            extern int g_suikodenWidescreen;
            const char *aspect = suikodenSwitch(suikoden_switch::ASPECT);
            const int width = (aspect && std::string(aspect) == "square") ? HOST_WINDOW_WIDTH
                              : (g_suikodenWidescreen ? HOST_WINDOW_HEIGHT * 16 / 9 : HOST_WINDOW_HEIGHT * 4 / 3);
            // The project's name, not PS2Recomp's "PS2-Recomp | <ELF>" (DEVLOG "Rename: Falena Reborn").
            (void)title;
            // SUIKODEN_WINDOW_POS=X,Y or "second" (debug: probes open the window on the second
            // screen, without taking the focus): created hidden, moved, then shown.
            const char *pos = suikodenSwitch(suikoden_switch::WINDOW_POS);
            const bool placed = pos && pos[0];
            if (placed)
                SetConfigFlags(FLAG_WINDOW_HIDDEN | FLAG_WINDOW_UNFOCUSED);
            InitWindow(width, HOST_WINDOW_HEIGHT, "Falena Reborn");
            if (placed)
            {
                int x = 0, y = 0;
                if (std::string(pos) == "second")
                {
                    if (GetMonitorCount() > 1) // GLFW lists the main screen first
                    {
                        const Vector2 at = GetMonitorPosition(1);
                        x = int(at.x) + 40;
                        y = int(at.y) + 40;
                    }
                    else
                        x = y = 40;
                }
                else
                    std::sscanf(pos, "%d,%d", &x, &y);
                SetWindowPosition(x, y);
#ifdef _WIN32
                // GLFW's show activates the window even without focus-on-show: ShowWindow with
                // SW_SHOWNOACTIVATE leaves the focus where the user has it (runtime/suikoden5_profiler.cpp).
                void suikodenShowWindowNoActivate(void *hwnd);
                suikodenShowWindowNoActivate(GetWindowHandle());
#else
                ClearWindowState(FLAG_WINDOW_HIDDEN);
#endif
            }
#ifndef _WIN32
            // Controller mappings for pads GLFW has none for (runtime/suikoden5_gamepad.cpp; Linux
            // only until it is tested on Windows).
            void suikodenLoadGamepadMappings();
            suikodenLoadGamepadMappings();
#endif
        }
        InitAudioDevice();
]=])
    suikoden_replace_once(runtime
        "        const float scale = std::min(screenWidth / srcWidth, screenHeight / srcHeight);\n        const float dstWidth = srcWidth * scale;\n        const float dstHeight = srcHeight * scale;\n"
        [=[        static const float displayAspect = [] {
            extern int g_suikodenWidescreen;
            const char *v = suikodenSwitch(suikoden_switch::ASPECT);
            if (v && std::string(v) == "square")
                return 0.0f;
            return g_suikodenWidescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
        }();
        const float boxWidth = displayAspect > 0.0f ? srcHeight * displayAspect : srcWidth;
        const float scale = std::min(screenWidth / boxWidth, screenHeight / srcHeight);
        const float dstWidth = boxWidth * scale;
        const float dstHeight = srcHeight * scale;
]=])
    # On-screen frame-rate overlay, toggled with F3 (SUIKODEN_SHOW_FPS=1: shown
    # from the start). Game = the game's displayed-frame flips per second; Speed =
    # emulated VBlanks per second against the PS2's 59.94; Window = host redraws.
    # Drawn on the window only: probe captures read VRAM and do not include it.
    suikoden_replace_once(runtime
        "        DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);\n"
        [=[        {
            // GPU renderer picture: FSR 1 upscale when the window is larger (runtime/suikoden5_upscale.cpp).
            bool suikodenUpscaleDraw(Texture2D src, Rectangle srcRect, Rectangle dstRect);
            bool suikodenFramegenDraw(Texture2D cur, Rectangle srcRect, Rectangle dstRect);
            void suikodenColourDraw(Texture2D tex, Rectangle src, Rectangle dst); // runtime/suikoden5_colour.cpp
            // The real frame's EASU pass is kept while the picture is unchanged
            // (suikodenPgsTexSerial; runtime/suikoden5_upscale.cpp).
            bool suikodenUpscaleDrawFrame(Texture2D src, Rectangle srcRect, Rectangle dstRect, uint64_t serial);
            void suikodenWindowGpuBegin();
            void suikodenWindowGpuEnd();
            suikodenWindowGpuBegin(); // SUIKODEN_WINDOW_GPU_STATS (runtime/suikoden5_upscale.cpp)
            if (!(suikodenPgsShown && (suikodenFramegenDraw(suikodenPgsTex, srcRect, dstRect) ||
                                       suikodenUpscaleDrawFrame(suikodenPgsTex, srcRect, dstRect, suikodenPgsTexSerial))))
                suikodenColourDraw(suikodenPgsShown ? suikodenPgsTex : frameTex, srcRect, dstRect);
            suikodenWindowGpuEnd();
        }
        {
            extern std::atomic<float> g_suikodenFpsFlips;
            extern std::atomic<float> g_suikodenFpsVblanks;
            bool &suikodenShowFps(); // runtime/suikoden5_menu.cpp (SUIKODEN_SHOW_FPS, F3, the menu)
            bool &showFps = suikodenShowFps();
#ifdef FALENA_DEV // F3: development builds only (user decision 2026-12-03); players use PC Settings
            if (IsKeyPressed(KEY_F3))
                showFps = !showFps;
#else
            (void)showFps;
#endif
            void suikodenTurboPoll(); // runtime/suikoden5_turbo.cpp: Space / F4 fast-forward
            suikodenTurboPoll();
            // Save states (runtime/suikoden5_savestate.cpp): F5 save, F9 load.
            void suikoden5HotkeySaveState();
            void suikoden5HotkeyLoadState();
            // Full screen (DEVLOG "Display aspect and widescreen"): F11 toggles a
            // borderless full-screen window; SUIKODEN_FULLSCREEN=1 starts in it.
            {
                static bool fullscreenChecked = false;
                if (!fullscreenChecked)
                {
                    fullscreenChecked = true;
                    const char *v = suikodenSwitch(suikoden_switch::FULLSCREEN);
                    if (v && v[0] == '1')
                        ToggleBorderlessWindowed();
                }
                if (IsKeyPressed(KEY_F11)) // not Alt+Enter: Enter is the pad's Start
                    ToggleBorderlessWindowed();
            }
#ifdef FALENA_DEV // development builds only (tools/build-windows.ps1 -Dev)
            if (IsKeyPressed(KEY_F5))
                suikoden5HotkeySaveState();
            if (IsKeyPressed(KEY_F9))
                suikoden5HotkeyLoadState();
#endif
            {
                extern std::mutex g_suikodenToastMutex;
                extern std::string g_suikodenToast;
                extern std::atomic<int64_t> g_suikodenToastUntilMs;
                const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (nowMs < g_suikodenToastUntilMs.load(std::memory_order_acquire))
                {
                    std::string toast;
                    {
                        std::lock_guard<std::mutex> lock(g_suikodenToastMutex);
                        toast = g_suikodenToast;
                    }
                    // In the game's window style when the HD pack's art is there (runtime/suikoden5_game_ui.cpp).
                    bool suikodenUiToast(int width, int height, const std::string &text);
                    if (!suikodenUiToast(static_cast<int>(screenWidth), static_cast<int>(screenHeight), toast))
                    {
                        const int toastSize = std::max(14, static_cast<int>(screenHeight / 30.0f));
                        const int toastWidth = MeasureText(toast.c_str(), toastSize);
                        DrawRectangle(6, screenHeight - toastSize - 18, toastWidth + 12, toastSize + 8, Color{0, 0, 0, 170});
                        DrawText(toast.c_str(), 12, screenHeight - toastSize - 14, toastSize, Color{255, 255, 255, 255});
                    }
                }
            }
            {
                // Fast-forward / cutscene skip label (runtime/suikoden5_turbo.cpp).
                bool suikodenSkipActive();
                bool suikodenFastForwarding();
                float suikodenSkipHoldProgress();
                const float hold = suikodenSkipHoldProgress();
                if (hold >= 0.0f)
                {
                    // Holding Start toward a skip: "Skip" and a ring filling over the hold time.
                    const int size = std::max(18, static_cast<int>(screenHeight / 22.0f));
                    const int textWidth = MeasureText("Skip", size);
                    const float radius = size * 0.6f;
                    const int boxWidth = textWidth + static_cast<int>(radius * 2.0f) + 34;
                    const int right = static_cast<int>(screenWidth);
                    const int x = right - boxWidth - 12, y = 12;
                    DrawRectangleRounded(Rectangle{float(x), float(y), float(boxWidth), float(size + 16)}, 0.3f, 6, Color{0, 0, 0, 170});
                    const Vector2 centre{float(x + 12) + radius, float(y) + (size + 16) * 0.5f};
                    DrawRing(centre, radius * 0.62f, radius, 0.0f, 360.0f, 48, Color{255, 255, 255, 60});
                    DrawRing(centre, radius * 0.62f, radius, -90.0f, -90.0f + 360.0f * hold, 48, Color{255, 255, 255, 230});
                    DrawText("Skip", x + 22 + static_cast<int>(radius * 2.0f), y + 8, size, Color{255, 255, 255, 255});
                }
                const char *suikodenBattleSpeedLabel(); // runtime/suikoden5_turbo.cpp
                const char *label = suikodenSkipActive() ? "Skipping >>>" : (suikodenFastForwarding() ? "Fast-forward >>" : suikodenBattleSpeedLabel());
                if (label)
                {
                    const int size = std::max(16, static_cast<int>(screenHeight / 24.0f)); // screenHeight: window height
                    const int width = MeasureText(label, size);
                    const int right = static_cast<int>(screenWidth);
                    DrawRectangle(right - width - 26, 10, width + 16, size + 10, Color{0, 0, 0, 170});
                    DrawText(label, right - width - 18, 15, size, Color{255, 255, 255, 255});
                }
            }
            if (showFps)
            {
                const float vblanks = g_suikodenFpsVblanks.load(std::memory_order_relaxed);
                // Shown = distinct pictures on screen per second: game frames plus in-between
                // pictures from frame generation/interpolation (runtime/suikoden5_framegen.cpp);
                // without those, the game's own frame rate.
                float suikodenFramegenShownRate();
                const float flips = g_suikodenFpsFlips.load(std::memory_order_relaxed);
                const float generated = suikodenFramegenShownRate();
                const float shown = generated > 0.0f ? generated : flips;
                // Players (DEVLOG "Frame-rate counter"): only that number, top right, in the game's
                // font. Development builds keep the detailed line unless
                // SUIKODEN_FPS_DETAIL=0.
#ifdef FALENA_DEV
                static const bool detail = !suikodenSwitchIs(suikoden_switch::FPS_DETAIL, "0");
#else
                static const bool detail = false;
#endif
                if (detail)
                {
                    char text[128];
                    std::snprintf(text, sizeof(text), "Game %.1f fps  Shown %.0f fps  Speed %.0f%%  Window %d fps",
                                  flips, shown, vblanks * 100.0f / 59.94f, GetFPS());
                    const int fontSize = std::max(14, static_cast<int>(screenHeight / 36.0f));
                    const int width = MeasureText(text, fontSize);
                    DrawRectangle(6, 6, width + 12, fontSize + 8, Color{0, 0, 0, 160});
                    DrawText(text, 12, 10, fontSize, Color{255, 255, 120, 255});
                }
                else
                {
                    char text[16];
                    std::snprintf(text, sizeof(text), "%.0f", shown);
                    bool suikodenUiCounter(int width, int height, const char *text); // runtime/suikoden5_game_ui.cpp
                    if (!suikodenUiCounter(static_cast<int>(screenWidth), static_cast<int>(screenHeight), text))
                    {
                        const int size = std::max(10, static_cast<int>(screenHeight / 56.0f));
                        const int x = static_cast<int>(screenWidth) - MeasureText(text, size) - 8;
                        DrawText(text, x, 6, size, Color{255, 255, 255, 204});
                    }
                }
            }
            // Battle speed hint (runtime/suikoden5_turbo.cpp), on the game picture.
            void suikodenBattleHintDraw(float x, float y, float width, float height);
            suikodenBattleHintDraw(dstRect.x, dstRect.y, dstRect.width, dstRect.height);
            // In-game options menu (runtime/suikoden5_menu.cpp): F1 or L3+R3, drawn on top.
            void suikodenMenuFrame(int width, int height);
            suikodenMenuFrame(static_cast<int>(screenWidth), static_cast<int>(screenHeight));
            // Quick resume prompt at boot (runtime/suikoden5_resume.cpp, DEVLOG "Quick resume").
            void suikodenResumeFrame(int width, int height);
            suikodenResumeFrame(static_cast<int>(screenWidth), static_cast<int>(screenHeight));
        }
]=])
    # Quit dialog and quick resume (DEVLOG "Quick resume", "Quit dialog"; runtime/suikoden5_resume.cpp):
    # closing the window asks first, then saves the session for the next start; the window keeps
    # running until the save is written (at most ~5 s). raylib reports a close request for one
    # frame only, so suikodenQuitFrame keeps its own state.
    suikoden_replace_once(runtime
        "        if (WindowShouldClose())\n        {\n            RUNTIME_LOG(\"[run] window close requested, breaking out of loop\");"
        "        bool suikodenQuitFrame(bool closeEvent); // runtime/suikoden5_resume.cpp\n        if (suikodenQuitFrame(WindowShouldClose()))\n        {\n            RUNTIME_LOG(\"[run] window close requested, breaking out of loop\");")
    # paraLLEl-GS in the window (SUIKODEN_PGS=present, runtime/suikoden5_pgs.cpp): its latest
    # scanout replaces the CPU rasteriser's frame, at its own size (supersampled scanouts are
    # larger), in a texture of its own drawn with bilinear filtering.
    suikoden_replace_once(runtime
        "        UploadFrame(frameTex, this, presentWidth, presentHeight);\n"
        [=[        static Texture2D suikodenPgsTex{};
        static uint64_t suikodenPgsTexSerial = 0; // counts the picture's uploads (a new texture too)
        {
            // GPU-only mode: the window shows paraLLEl-GS's picture, so the CPU front end's
            // VRAM-to-RGBA presentation frame is not built once that picture exists (it was
            // ~4% of a core at 60 fps, DEVLOG "60 fps: performance").
            extern bool suikodenPgsGpuOnly();
            if (!(suikodenPgsGpuOnly() && suikodenPgsTex.id != 0))
                UploadFrame(frameTex, this, presentWidth, presentHeight);
        }
        bool suikodenPgsShown = false;
        {
            extern bool suikodenPgsPresenting();
            extern bool suikodenPgsAcquireFrame(const uint8_t *&pixels, const uint8_t *&previous, uint64_t &previousFlip,
                                                uint32_t &width, uint32_t &height, uint64_t &serial);
            extern void suikodenPgsReleaseFrame();
            void suikodenTextureOpaque(unsigned int id); // runtime/suikoden5_game_ui.cpp
            // The picture is uploaded straight from the renderer's mapped readback buffer, pinned
            // for the upload; the texture reads alpha as 1 (the scanout's alpha is not opacity).
            // No 18 MB copy or alpha pass per picture (DEVLOG "Window thread: the picture without
            // copies"). The window takes a picture every VBlank, so in 30 fps scenes every other
            // one repeats the frame before: an unchanged repeat (compared with the picture taken
            // before, still in its buffer) is not uploaded again, and the FSR pass keeps its work
            // (suikodenPgsTexSerial). SUIKODEN_UPSCALE_CACHE=0 uploads every one.
            static uint32_t pgsWidth = 0, pgsHeight = 0;
            static uint64_t pgsSerial = 0;
            if (suikodenPgsPresenting())
            {
                // SUIKODEN_PGS_SHARE=1 (prototype, runtime/suikoden5_pgs_share.cpp): pictures in
                // shared GPU memory are copied into the texture on the GPU; the last one stays
                // pinned until that copy has run, checked here at the next refresh.
                void suikodenPgsShareSettle();
                int suikodenPgsShareUpload(unsigned int texture, uint32_t width, uint32_t height, const uint8_t *pixels);
                suikodenPgsShareSettle();
                uint32_t w = 0, h = 0;
                const uint8_t *pgsPixels = nullptr, *pgsPrevious = nullptr;
                uint64_t pgsPreviousFlip = ~0ull;
                if (suikodenPgsAcquireFrame(pgsPixels, pgsPrevious, pgsPreviousFlip, w, h, pgsSerial))
                {
                    bool pgsNewTexture = false;
                    if (w != pgsWidth || h != pgsHeight || suikodenPgsTex.id == 0)
                    {
                        pgsNewTexture = true;
                        if (suikodenPgsTex.id != 0)
                            UnloadTexture(suikodenPgsTex);
                        Image image = GenImageColor(static_cast<int>(w), static_cast<int>(h), BLACK);
                        suikodenPgsTex = LoadTextureFromImage(image);
                        UnloadImage(image);
                        SetTextureFilter(suikodenPgsTex, TEXTURE_FILTER_BILINEAR);
                        suikodenTextureOpaque(suikodenPgsTex.id);
                        pgsWidth = w;
                        pgsHeight = h;
                    }
                    // Frame generation (runtime/suikoden5_framegen.cpp) keeps the previous
                    // picture and estimates motion when a new game frame arrives.
                    extern uint64_t suikodenPgsTakenFlip();
                    void suikodenFramegenBeforeUpdate(Texture2D cur, uint64_t flip);
                    void suikodenFramegenAfterUpdate(Texture2D cur, uint64_t flip);
                    void suikodenFramegenTest(Texture2D cur, uint64_t flip);
                    const uint64_t pgsFlip = suikodenPgsTakenFlip();
                    suikodenFramegenBeforeUpdate(suikodenPgsTex, pgsFlip);
                    static const bool pgsKeepRepeats = !suikodenSwitchIs(suikoden_switch::UPSCALE_CACHE, "0");
                    // (only a repeat of the same game frame is compared, byte for byte)
                    // (a shared picture is not in host memory: never compared, always copied)
                    const int pgsShared = suikodenPgsShareUpload(suikodenPgsTex.id, w, h, pgsPixels);
                    const bool pgsRepeat = pgsShared == 0 && pgsKeepRepeats && !pgsNewTexture && pgsPrevious &&
                                           pgsFlip == pgsPreviousFlip &&
                                           std::memcmp(pgsPixels, pgsPrevious, size_t(w) * h * 4u) == 0;
                    const bool pgsUploaded = pgsShared == 1 || (pgsShared == 0 && !pgsRepeat);
                    if (pgsShared == 0 && !pgsRepeat)
                        UpdateTexture(suikodenPgsTex, pgsPixels);
                    if (pgsUploaded)
                        ++suikodenPgsTexSerial;
                    if (pgsShared == 0)
                        suikodenPgsReleaseFrame();
                    void suikodenWindowGpuNoteTake(bool uploaded); // SUIKODEN_WINDOW_GPU_STATS
                    suikodenWindowGpuNoteTake(pgsUploaded);
                    suikodenFramegenAfterUpdate(suikodenPgsTex, pgsFlip);
                    suikodenFramegenTest(suikodenPgsTex, pgsFlip);
                }
                if (suikodenPgsTex.id != 0)
                {
                    suikodenPgsShown = true;
                    presentWidth = pgsWidth;
                    presentHeight = pgsHeight;
                }
            }
        }
]=])
    suikoden_replace_once(runtime "#include <chrono>\n" "#include <chrono>\n#include <algorithm>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <map>\n#include <mutex>\n#include <string>\n#include <vector>\n")
    suikoden_replace_once(runtime
        "bool PS2Runtime::syncCoreSubsystems()\n"
        [=[namespace
{
    struct SuikodenVu1Stat
    {
        uint64_t calls = 0;
        uint64_t cycles = 0;
        uint64_t budgetHits = 0;
        uint64_t maxCycles = 0;
    };

    void suikodenRecordVu1(uint32_t startPC, uint64_t cycles, bool budgetHit)
    {
        static const bool enabled = [] { const char *v = suikodenSwitch(suikoden_switch::VU1_STATS); return v && v[0] == '1'; }();
        if (!enabled)
            return;
        static std::map<uint32_t, SuikodenVu1Stat> stats;
        static auto last = std::chrono::steady_clock::now();
        SuikodenVu1Stat &stat = stats[startPC];
        ++stat.calls;
        stat.cycles += cycles;
        stat.budgetHits += budgetHit ? 1u : 0u;
        stat.maxCycles = std::max(stat.maxCycles, cycles);
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(2))
            return;
        last = now;
        for (const auto &[pc, value] : stats)
            std::fprintf(stderr, "[VU1STAT] pc=%04X calls=%llu cycles=%llu budgetHits=%llu maxCycles=%llu\n", pc,
                         static_cast<unsigned long long>(value.calls),
                         static_cast<unsigned long long>(value.cycles),
                         static_cast<unsigned long long>(value.budgetHits),
                         static_cast<unsigned long long>(value.maxCycles));
        stats.clear();
    }
}

uint32_t g_suikodenWatchLo = 0xFFFFFFFFu;
uint32_t g_suikodenWatchEnd = 0u;
uint8_t *g_suikodenWatchRdram = nullptr; // set by suikoden5_diagnostics.cpp

namespace
{
    std::atomic<uint32_t> g_suikodenWatchHits{0};
    const bool g_suikodenWatchInit = [] {
        const char *armAt = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH_AT);
        if (const char *spec = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH); spec && spec[0] && !(armAt && armAt[0]))
        {
            char *end = nullptr;
            const unsigned long lo = std::strtoul(spec, &end, 0);
            const unsigned long size = (end && *end == ',') ? std::strtoul(end + 1, nullptr, 0) : 16ul;
            g_suikodenWatchLo = static_cast<uint32_t>(lo) & 0x1FFFFFFFu;
            g_suikodenWatchEnd = g_suikodenWatchLo + static_cast<uint32_t>(size);
        }
        return true;
    }();
}

uint32_t g_suikodenReadLo = 0xFFFFFFFFu;
uint32_t g_suikodenReadSize = 0u;

// Reports the first load of each distinct (guest PC, address) pair from the armed
// SUIKODEN_EE_READ_WATCH range (up to 2000 PCs), with RA and the address read.
void suikodenReadHit(uint32_t guestAddr, const void *opaqueCtx)
{
    static std::mutex lock;
    static std::map<uint64_t, uint32_t> seen;
    const R5900Context *ctx = static_cast<const R5900Context *>(opaqueCtx);
    const uint32_t pc = ctx ? ctx->pc : 0u;
    std::lock_guard<std::mutex> guard(lock);
    if (seen.size() >= 2000u || !seen.emplace((uint64_t(pc) << 32) | guestAddr, guestAddr).second)
        return;
    std::fprintf(stderr, "[EEREAD] addr=%08X pc=%08X ra=%08X\n", guestAddr, pc,
                 ctx ? static_cast<uint32_t>(_mm_cvtsi128_si32(ctx->r[31])) : 0u);
}

// Reports stores into the SUIKODEN_EE_WRITE_WATCH range (first 4000 hits).
void suikodenWatchHit(uint32_t guestAddr, uint32_t size, uint64_t valueLo, uint64_t valueHi,
                      const char *op, const R5900Context *ctx)
{
    // SUIKODEN_EE_WRITE_WATCH_VALUES="HEX,HEX,...": report only stores containing
    // one of these 32-bit words (for buffers whose address changes between runs).
    static const std::vector<uint32_t> wanted = [] {
        std::vector<uint32_t> words;
        const char *spec = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH_VALUES);
        for (const char *p = spec; p && *p;)
        {
            char *end = nullptr;
            const unsigned long word = std::strtoul(p, &end, 16);
            if (end == p)
                break;
            words.push_back(static_cast<uint32_t>(word));
            p = (*end == ',') ? end + 1 : end;
        }
        return words;
    }();
    if (!wanted.empty())
    {
        const uint32_t lanes[4] = {static_cast<uint32_t>(valueLo), static_cast<uint32_t>(valueLo >> 32),
                                   static_cast<uint32_t>(valueHi), static_cast<uint32_t>(valueHi >> 32)};
        bool match = false;
        for (uint32_t i = 0; i < 4u && i * 4u < size; ++i)
            match = match || std::find(wanted.begin(), wanted.end(), lanes[i]) != wanted.end();
        if (!match)
            return;
    }
    if (g_suikodenWatchHits.fetch_add(1, std::memory_order_relaxed) >= 4000u)
        return;
    char extra[160] = "";
    // SUIKODEN_EE_WRITE_WATCH_SHOW="ADDR,ADDR,...": guest words printed with each hit.
    static const char *show = suikodenSwitch(suikoden_switch::EE_WRITE_WATCH_SHOW);
    if (show && show[0] && g_suikodenWatchRdram)
    {
        size_t used = 0;
        for (const char *p = show; *p && used + 24 < sizeof(extra);)
        {
            char *end = nullptr;
            const unsigned long address = std::strtoul(p, &end, 0);
            if (end == p)
                break;
            uint32_t word = 0;
            std::memcpy(&word, g_suikodenWatchRdram + (address & 0x1FFFFFCul), sizeof(word));
            used += static_cast<size_t>(std::snprintf(extra + used, sizeof(extra) - used, " [%08lX]=%08X", address, word));
            p = (*end == ',') ? end + 1 : end;
        }
    }
    std::fprintf(stderr, "[EEWATCH] %s addr=%08X size=%u value=%016llX%016llX pc=%08X ra=%08X%s\n", op, guestAddr, size,
                 static_cast<unsigned long long>(valueHi), static_cast<unsigned long long>(valueLo),
                 ctx ? ctx->pc : 0u, ctx ? static_cast<uint32_t>(_mm_cvtsi128_si32(ctx->r[31])) : 0u, extra);
}

bool suikodenSkipActive(); // runtime/suikoden5_turbo.cpp: cutscene skip (hold Start)

namespace
{
    // Opt-in VU1 snapshots (SUIKODEN_VU1_SNAPSHOT_AT="SECONDS[,COUNT]", emulated
    // seconds; files go to SUIKODEN_VRAM_DUMP_DIR): VU1 data memory, micro memory
    // and registers before and after each of the first COUNT (default 4) MSCALs
    // or MSCNTs at or after that time.
    int suikodenVu1SnapshotIndex(uint64_t vsyncTick)
    {
        static const char *spec = suikodenSwitch(suikoden_switch::VU1_SNAPSHOT_AT);
        static const double at = spec[0] ? std::strtod(spec, nullptr) : -1.0;
        static const int limit = [] {
            const char *comma = spec ? std::strchr(spec, ',') : nullptr;
            return comma ? std::atoi(comma + 1) : 4;
        }();
        static int taken = 0;
        if (!spec[0] || at < 0.0 || taken >= limit || vsyncTick < static_cast<uint64_t>(at * 60.0))
            return -1;
        return taken++;
    }

    void suikodenWriteVu1Snapshot(int index, const char *phase, const uint8_t *code, const uint8_t *data,
                                  const void *state, size_t stateSize)
    {
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!dir || !dir[0])
            return;
        const std::string base = std::string(dir) + "/vu1snap" + std::to_string(index) + "-" + phase;
        auto write = [](const std::string &path, const void *bytes, size_t size) {
            if (FILE *out = std::fopen(path.c_str(), "wb"))
            {
                std::fwrite(bytes, 1, size, out);
                std::fclose(out);
            }
        };
        write(base + "-code.bin", code, PS2_VU1_CODE_SIZE);
        write(base + "-data.bin", data, PS2_VU1_DATA_SIZE);
        write(base + "-state.bin", state, stateSize);
    }

    // Fast-forward (SUIKODEN_FAST_UNTIL=SECONDS, emulated): until then, VU1
    // programs started or continued by VIF1 (MSCAL/MSCNT) are skipped, so VU1
    // geometry and its XGKICK draws disappear while EE logic, VIF unpacks, the
    // IOP and PATH2/PATH3 uploads keep running. Shortens probe routes through
    // the slow 3D scenes (DEVLOG "Fast-forward"); timing before SECONDS differs
    // from a normal run.
    bool suikodenFastForward(uint64_t vsyncTick)
    {
        static const double until = [] {
            const char *v = suikodenSwitch(suikoden_switch::FAST_UNTIL);
            return v ? std::strtod(v, nullptr) : 0.0;
        }();
        static bool announced = false;
        // Cutscene skip (hold Start, runtime/suikoden5_turbo.cpp) skips VU1 programs too:
        // the scene is not drawn while it races ahead (the window shows "Skipping").
        if (suikodenSkipActive())
            return true;
        const bool active = vsyncTick < static_cast<uint64_t>(until * 60.0);
        if (!active && until > 0.0 && !announced)
        {
            announced = true;
            std::fprintf(stderr, "[FASTFWD] VU1 resumes at vsync %llu\n", static_cast<unsigned long long>(vsyncTick));
        }
        return active;
    }

    // Opt-in VU1 replay corpus (SUIKODEN_VU1_CORPUS_AT="SECONDS,COUNT", emulated
    // seconds; file SUIKODEN_VRAM_DUMP_DIR/vu1-corpus.bin): one record per MSCAL
    // or MSCNT, holding micro memory, data memory and VU1State before the call
    // and data memory and VU1State after it. tests/vu1-replay.cpp re-runs each
    // call to check a VU1 execution engine against the live interpreter.
    // Record: "VREC", kind (0 MSCAL, 1 MSCNT), startPC, top, itop, stateSize,
    // codeSize, dataSize, code, pre data, pre state, post data, post state.
    struct SuikodenVu1Corpus
    {
        FILE *file = nullptr;
        FILE *index = nullptr;
        uint64_t vsync = 0;
        int remaining = 0;
        bool active = false;
        std::vector<uint8_t> preData;
        std::vector<uint8_t> preState;
    };

    SuikodenVu1Corpus &suikodenVu1Corpus()
    {
        static SuikodenVu1Corpus corpus;
        return corpus;
    }

    // Returns true when this call is recorded; call suikodenVu1CorpusEnd after it.
    bool suikodenVu1CorpusBegin(uint64_t vsyncTick, const uint8_t *data, const void *state, size_t stateSize)
    {
        static const char *spec = suikodenSwitch(suikoden_switch::VU1_CORPUS_AT);
        // "+SECONDS" counts from the first VU1 call seen (useful after a state load).
        static const bool relative = spec && spec[0] == '+';
        // Unset is "" (never null): before, "" read as second 0 and every probe recorded 1000
        // calls (50 MB written on the EE thread; DEVLOG "Lowest tier: probe overhead").
        static const double at = spec && spec[0] ? std::strtod(spec + (relative ? 1 : 0), nullptr) : -1.0;
        static const uint64_t base = vsyncTick;
        SuikodenVu1Corpus &corpus = suikodenVu1Corpus();
        static bool opened = false;
        if (!spec || at < 0.0 || vsyncTick < static_cast<uint64_t>(at * 60.0) + (relative ? base : 0u))
            return false;
        if (!opened)
        {
            opened = true;
            const char *comma = std::strchr(spec, ',');
            corpus.remaining = comma ? std::atoi(comma + 1) : 1000;
            const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
            if (dir && dir[0])
            {
                corpus.file = std::fopen((std::string(dir) + "/vu1-corpus.bin").c_str(), "wb");
                // Side index: the vsync tick of each record (frame grouping for analysis).
                corpus.index = std::fopen((std::string(dir) + "/vu1-corpus.idx").c_str(), "wb");
            }
            if (corpus.file)
                std::fwrite("SKVU1C01", 1, 8, corpus.file);
        }
        if (!corpus.file || corpus.remaining <= 0)
            return false;
        corpus.preData.assign(data, data + PS2_VU1_DATA_SIZE);
        corpus.preState.assign(static_cast<const uint8_t *>(state), static_cast<const uint8_t *>(state) + stateSize);
        corpus.active = true;
        corpus.vsync = vsyncTick;
        return true;
    }

    void suikodenVu1CorpusEnd(uint32_t kind, uint32_t startPC, uint32_t top, uint32_t itop, const uint8_t *code,
                              const uint8_t *data, const void *state, size_t stateSize)
    {
        SuikodenVu1Corpus &corpus = suikodenVu1Corpus();
        if (!corpus.active || !corpus.file)
            return;
        corpus.active = false;
        const uint32_t header[8] = {0x43455256u, kind, startPC, top, itop, static_cast<uint32_t>(stateSize),
                                    PS2_VU1_CODE_SIZE, PS2_VU1_DATA_SIZE};
        std::fwrite(header, sizeof(header), 1, corpus.file);
        std::fwrite(code, 1, PS2_VU1_CODE_SIZE, corpus.file);
        std::fwrite(corpus.preData.data(), 1, corpus.preData.size(), corpus.file);
        std::fwrite(corpus.preState.data(), 1, corpus.preState.size(), corpus.file);
        std::fwrite(data, 1, PS2_VU1_DATA_SIZE, corpus.file);
        std::fwrite(state, 1, stateSize, corpus.file);
        if (corpus.index)
            std::fwrite(&corpus.vsync, sizeof(corpus.vsync), 1, corpus.index);
        if (--corpus.remaining == 0)
        {
            if (corpus.index)
                std::fclose(corpus.index);
            corpus.index = nullptr;
            std::fclose(corpus.file);
            corpus.file = nullptr;
            std::fprintf(stderr, "[VU1CORPUS] complete\n");
        }
    }
}

bool PS2Runtime::syncCoreSubsystems()
]=])
    suikoden_replace_once(runtime
        [=[                                     m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                   m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                   m_gs, &m_memory, startPC, top, itop, 65536);]=]
        [=[                                     const uint64_t vu1Before = m_vu1.state().cycles;
                                     const int snapshot = suikodenVu1SnapshotIndex(m_memory.gs().vsyncTick.load(std::memory_order_relaxed));
                                     if (snapshot >= 0)
                                     {
                                         m_vu1.state().top = top;
                                         m_vu1.state().itop = itop;
                                         suikodenWriteVu1Snapshot(snapshot, "pre", m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                         std::fprintf(stderr, "[VU1SNAP] %d startPC=%04X top=%03X itop=%03X\n", snapshot, startPC, top, itop);
                                     }
                                     const bool corpus = suikodenVu1CorpusBegin(m_memory.gs().vsyncTick.load(std::memory_order_relaxed),
                                                                                m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     if (!suikodenFastForward(m_memory.gs().vsyncTick.load(std::memory_order_relaxed)))
                                         m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                       m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                       m_gs, &m_memory, startPC, top, itop, 65536);
                                     if (corpus)
                                         suikodenVu1CorpusEnd(0u, startPC, top, itop, m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     if (snapshot >= 0)
                                         suikodenWriteVu1Snapshot(snapshot, "post", m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     suikodenRecordVu1(startPC, m_vu1.state().cycles - vu1Before, m_vu1.state().cycles - vu1Before >= 65536u);]=])
    suikoden_replace_once(runtime
        [=[                                     m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                  m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                  m_gs, &m_memory, top, itop, 65536);]=]
        [=[                                     const uint64_t vu1Before = m_vu1.state().cycles;
                                     const int snapshot = suikodenVu1SnapshotIndex(m_memory.gs().vsyncTick.load(std::memory_order_relaxed));
                                     if (snapshot >= 0)
                                     {
                                         m_vu1.state().top = top;
                                         m_vu1.state().itop = itop;
                                         suikodenWriteVu1Snapshot(snapshot, "pre", m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                         std::fprintf(stderr, "[VU1SNAP] %d MSCNT pc=%04X top=%03X itop=%03X\n", snapshot, m_vu1.state().pc, top, itop);
                                     }
                                     const uint32_t corpusPc = m_vu1.state().pc;
                                     const bool corpus = suikodenVu1CorpusBegin(m_memory.gs().vsyncTick.load(std::memory_order_relaxed),
                                                                                m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     if (!suikodenFastForward(m_memory.gs().vsyncTick.load(std::memory_order_relaxed)))
                                         m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                      m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                      m_gs, &m_memory, top, itop, 65536);
                                     if (corpus)
                                         suikodenVu1CorpusEnd(1u, corpusPc, top, itop, m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     if (snapshot >= 0)
                                         suikodenWriteVu1Snapshot(snapshot, "post", m_memory.getVU1Code(), m_memory.getVU1Data(), &m_vu1.state(), sizeof(m_vu1.state()));
                                     suikodenRecordVu1(0xFFFFu, m_vu1.state().cycles - vu1Before, m_vu1.state().cycles - vu1Before >= 65536u);]=])
    # Code overlays (OVL/*.ROM) share 0x00A51600..0x00AE4080 and are not in the
    # main function table; runtime/suikoden5_overlays.cpp picks the translated
    # table of the overlay currently in guest RAM (DEVLOG "Overlays").
    suikoden_replace_once(runtime
        "bool PS2Runtime::hasFunction(uint32_t address) const\n{\n    uint32_t slot = 0u;\n    return generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr;\n}"
        "PS2Runtime::RecompiledFunction suikodenOverlayFunction(const uint8_t *rdram, uint32_t address);\n\nbool PS2Runtime::hasFunction(uint32_t address) const\n{\n    uint32_t slot = 0u;\n    if (generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr)\n        return true;\n    return suikodenOverlayFunction(const_cast<PS2Memory &>(m_memory).getRDRAM(), address) != nullptr;\n}")
    suikoden_replace_once(runtime
        "    std::cerr << \"Error: No exact recompiled function for guest PC 0x\""
        "    if (RecompiledFunction overlayFn = suikodenOverlayFunction(m_memory.getRDRAM(), address))\n    {\n        return overlayFn;\n    }\n\n    std::cerr << \"Error: No exact recompiled function for guest PC 0x\"")
    file(WRITE "${patched_source}" "${runtime}")
    suikoden_patch_iop_cd_buffer("${CMAKE_SOURCE_DIR}/ps2xIOP")
    suikoden_patch_iop_memory("${CMAKE_SOURCE_DIR}/ps2xIOP")
    suikoden_patch_iop_thread_sample("${CMAKE_SOURCE_DIR}/ps2xIOP")
    suikoden_patch_iop_timer_period("${CMAKE_SOURCE_DIR}/ps2xIOP")
    suikoden_patch_iop_sif_get_other_data("${CMAKE_SOURCE_DIR}/ps2xIOP")
    suikoden_patch_gs_parallel_raster("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    if(SUIKODEN_VU1_JIT)
        suikoden_apply_vu1_jit("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    else()
        suikoden_patch_vu1_lean("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    endif()
    suikoden_patch_ee_cd_image("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_ee_mpeg_nodata("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_ee_gs_image("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_ee_guest_heap("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_vif_unpack_log("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_mmi_macros("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_ee_write_watch("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_address_header("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_dma_chain_log("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_gif_arbiter("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_pad_input("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_gs_packet_record("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    suikoden_patch_experimental_cd_service("${CMAKE_SOURCE_DIR}/ps2xRuntime")
    set(thread_source "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib/Kernel/Syscalls/Thread.cpp")
    set(patched_thread "${CMAKE_BINARY_DIR}/suikoden_ee_thread.cpp")
    file(READ "${thread_source}" thread)
    suikoden_replace_once(thread "#include \"Common.h\"" "#include \"Syscalls/Common.h\"")
    suikoden_replace_once(thread "#include \"Thread.h\"" "#include \"Syscalls/Thread.h\"")
    # (ChangeThreadPriority returning the old priority and ResumeThread returning the thread ID,
    # which CRI ADX relies on, are upstream's own since ccc1655; DEVLOG "Upstream move: EE runtime".)
    if(EXISTS "${patched_thread}")
        file(READ "${patched_thread}" previous_thread)
    endif()
    if(NOT DEFINED previous_thread OR NOT previous_thread STREQUAL thread)
        file(WRITE "${patched_thread}" "${thread}")
    endif()
    # EnableIntc/DisableIntc return 1 when they change the cause's state, else 0.
    # The game disables VBLANK_S, adds its handler (0x002CB220), then re-enables
    # it only when DisableIntc returned 1; a constant KE_OK leaves it masked.
    set(scheduler_source "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib/Kernel/EeScheduler.cpp")
    set(patched_scheduler "${CMAKE_BINARY_DIR}/suikoden_ee_scheduler.cpp")
    file(READ "${scheduler_source}" scheduler)
    suikoden_replace_once(scheduler
        "        uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;\n        if (enabled)\n        {\n            mask |= 1u << cause;\n        }\n        else\n        {\n            mask &= ~(1u << cause);\n        }\n    }\n    return KE_OK;"
        "        uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;\n        const uint32_t previous = mask;\n        if (enabled)\n        {\n            mask |= 1u << cause;\n        }\n        else\n        {\n            mask &= ~(1u << cause);\n        }\n        return previous != mask ? 1 : 0;\n    }\n    return KE_OK;")
    # Keep guest IRQ callbacks pending while either COP0 global enable is clear.
    suikoden_replace_once(scheduler
        "    assertExecutor();\n    m_running.store(true, std::memory_order_release);\n\n    while (!m_stopRequested.load(std::memory_order_acquire))"
        "    assertExecutor();\n    m_running.store(true, std::memory_order_release);\n    const auto canStartInvocation = [](const GuestInvocation &invocation, uint32_t cop0Status)\n    {\n        constexpr uint32_t globalInterruptEnableMask = 0x00010001u;\n        return invocation.kind != GuestInvocationKind::Interrupt ||\n               (cop0Status & globalInterruptEnableMask) == globalInterruptEnableMask;\n    };\n\n    while (!m_stopRequested.load(std::memory_order_acquire))")
    suikoden_replace_once(scheduler
        "            GuestThread *next = selectReady();\n            if (!next && m_pendingInvocations.empty())"
        "            GuestThread *next = selectReady();\n            auto pendingInvocation = m_pendingInvocations.end();\n            if (!next && !m_pendingInvocations.empty())\n            {\n                // No thread is ready: the EE kernel's idle loop runs with\n                // interrupts enabled, whatever Status a blocked thread saved.\n                // Gating on the main thread's saved Status deadlocked the\n                // palace scene when it blocked with EIE clear (DEVLOG \"Palace\n                // freeze: interrupts while every thread waits\").\n                constexpr uint32_t status = 0x00010001u;\n                pendingInvocation = std::find_if(m_pendingInvocations.begin(), m_pendingInvocations.end(),\n                    [&](const GuestInvocation &invocation)\n                    {\n                        return canStartInvocation(invocation, status);\n                    });\n            }\n            if (!next && pendingInvocation == m_pendingInvocations.end())")
    suikoden_replace_once(scheduler
        "                GuestThread *owner = &acquireInvocationThread();\n                GuestInvocation invocation = std::move(m_pendingInvocations.front());\n                m_pendingInvocations.pop_front();"
        "                GuestThread *owner = &acquireInvocationThread();\n                GuestInvocation invocation = std::move(*pendingInvocation);\n                m_pendingInvocations.erase(pendingInvocation);")
    suikoden_replace_once(scheduler
        "        if (!m_pendingInvocations.empty() && running->invocations.empty())\n        {\n            GuestInvocation invocation = std::move(m_pendingInvocations.front());\n            m_pendingInvocations.pop_front();"
        "        if (running->invocations.empty())\n        {\n            const uint32_t status = running->activeContext().cop0_status;\n            const auto pendingInvocation = std::find_if(m_pendingInvocations.begin(), m_pendingInvocations.end(),\n                [&](const GuestInvocation &invocation)\n                {\n                    return canStartInvocation(invocation, status);\n                });\n            if (pendingInvocation != m_pendingInvocations.end())\n            {\n                GuestInvocation invocation = std::move(*pendingInvocation);\n                m_pendingInvocations.erase(pendingInvocation);")
    suikoden_replace_once(scheduler
        "            running->invocations.push_back(std::move(invocation));\n            continue;\n        }\n\n        if (!m_runtime.hasFunction(context.pc))"
        "                running->invocations.push_back(std::move(invocation));\n                continue;\n            }\n        }\n\n        if (!m_runtime.hasFunction(context.pc))")
    # Latch the host presentation frame on the EE thread at the start of
    # vblank. The window thread used to latch whenever it noticed a new vsync
    # tick: it read DISPFB under the GS state lock and VRAM later under the
    # backend lock, so a flip plus the game's black left-to-right strip clear
    # of the old buffer could land in between (black on the left of movies).
    # With this latch, every frame handed to the window over 4 s of the boat
    # movie is the correct decoded picture, held exactly two vsyncs
    # (private/attempts/present-dump-342; DEVLOG "Movie flicker").
    suikoden_replace_once(scheduler
        "    case EeEventType::VBlankStart:\n        ++m_vsyncTick;\n"
        "    case EeEventType::VBlankStart:\n    {\n        extern std::atomic<bool> g_suikodenPresentationRequested;\n        const bool suikodenPresented = g_suikodenPresentationRequested.exchange(false, std::memory_order_acq_rel);\n        if (suikodenPresented)\n            m_runtime.gs().latchHostPresentationFrame();\n        {\n            // paraLLEl-GS shadow mode (runtime/suikoden5_pgs.cpp; SUIKODEN_PGS=shadow).\n            extern void suikodenPgsVblank(void *gs, const uint64_t *privRegs, const uint8_t *vram, uint64_t tick, double seconds, bool presented);\n            { const uint64_t pgsTick = m_runtime.memory().gs().vsyncTick.load(std::memory_order_acquire); suikodenPgsVblank(&m_runtime.gs(), reinterpret_cast<const uint64_t *>(&m_runtime.memory().gs()), m_runtime.memory().getGSVRAM(), pgsTick, static_cast<double>(pgsTick) / 60.0, suikodenPresented); }\n        }\n        suikodenCountFrames(m_runtime.memory().gs().dispfb1);\n        { void suikodenClockCheck(uint64_t eeCycle); suikodenClockCheck(m_eeCycle); }\n        suikodenGsFrameBoundary(m_runtime.memory().gs().dispfb1);\n    }\n    {\n        // Save-state feasibility (SUIKODEN_SAVE_PROBE=1): once a second, threads holding\n        // host closures (wait completion, resume completion, nested invocations) and\n        // pending invocations; a state can only be written when all are zero.\n        static const bool saveProbe = [] { const char *v = suikodenSwitch(suikoden_switch::SAVE_PROBE); return v && v[0] == '1'; }();\n        if (saveProbe && (m_vsyncTick % 60u) == 0u)\n        {\n            unsigned waitClosures = 0, resumeClosures = 0, nested = 0, waiting[8] = {};\n            for (const auto &[id, thread] : m_threads)\n            {\n                waitClosures += thread.wait.completion ? 1u : 0u;\n                resumeClosures += thread.resumeCompletion ? 1u : 0u;\n                nested += static_cast<unsigned>(thread.invocations.size());\n                ++waiting[static_cast<unsigned>(thread.wait.reason) & 7u];\n            }\n            std::fprintf(stderr, \"[SAVEPROBE] tick=%llu threads=%zu waitClosures=%u resumeClosures=%u nested=%u pending=%zu reasons=%u,%u,%u,%u,%u,%u,%u\\n\",\n                         static_cast<unsigned long long>(m_vsyncTick), m_threads.size(), waitClosures, resumeClosures, nested,\n                         m_pendingInvocations.size(), waiting[0], waiting[1], waiting[2], waiting[3], waiting[4], waiting[5], waiting[6]);\n        }\n    }\n        ++m_vsyncTick;\n")
    # Opt-in frame-rate report (SUIKODEN_FPS=1): every two host seconds, the
    # emulated VBlanks and the game's displayed-frame flips (DISPFB1 changes seen
    # at VBlankStart) per host second. The direct speed measure for A/B runs.
    string(PREPEND scheduler [=[
#include <atomic>
void suikodenGsFrameBoundary(uint64_t dispfb1); // runtime/suikoden5_gs_async.cpp: GS queue backpressure
std::atomic<uint64_t> g_suikodenFlipCount{0};  // displayed-frame flips since boot (script clock)
// DISPFB1 at the last VBlank; a save-state load sets it to the loaded value so the
// first VBlank after a load does not count a flip (runtime/suikoden5_savestate.cpp).
std::atomic<uint64_t> g_suikodenLastDispfb{~0ull};
std::atomic<float> g_suikodenFpsFlips{0.0f};   // displayed-frame flips per host second
std::atomic<float> g_suikodenFpsVblanks{0.0f}; // emulated VBlanks per host second
static void suikodenCountFrames(uint64_t dispfb1)
{
    // Always counted (cheap): the window's F3 overlay reads the published rates.
    // SUIKODEN_FPS=1 also prints them to stderr every two host seconds.
    static const bool logEnabled = [] { const char *v = suikodenSwitch(suikoden_switch::FPS); return v && v[0] == '1'; }();
    static uint64_t vblanks = 0, flips = 0, logVblanks = 0, logFlips = 0;
    static auto since = std::chrono::steady_clock::now();
    static auto logSince = since;
    ++vblanks;
    ++logVblanks;
    if (dispfb1 != g_suikodenLastDispfb.load(std::memory_order_relaxed))
    {
        g_suikodenFlipCount.fetch_add(1u, std::memory_order_release);
        {
            // GS recorder frame boundary (tools/cmake/gs-packet-record.cmake, marker 8 = flip count).
            void suikodenGsRecordMarker(uint8_t code, uint32_t value);
            suikodenGsRecordMarker(8u, static_cast<uint32_t>(g_suikodenFlipCount.load(std::memory_order_relaxed)));
        }
        {
            // Exact-frame captures (script step capf:N:NAME, runtime/suikoden5_diagnostics.cpp).
            void suikoden5FrameCapture(uint64_t frame, uint64_t dispfb1);
            suikoden5FrameCapture(g_suikodenFlipCount.load(std::memory_order_relaxed), dispfb1);
        }
        ++flips;
        ++logFlips;
    }
    g_suikodenLastDispfb.store(dispfb1, std::memory_order_relaxed);
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - since).count();
    if (seconds >= 0.5)
    {
        g_suikodenFpsFlips.store(static_cast<float>(flips / seconds), std::memory_order_relaxed);
        g_suikodenFpsVblanks.store(static_cast<float>(vblanks / seconds), std::memory_order_relaxed);
        vblanks = flips = 0;
        since = now;
    }
    const double logSeconds = std::chrono::duration<double>(now - logSince).count();
    if (!logEnabled || logSeconds < 2.0)
        return;
    std::fprintf(stderr, "[FPS] vblanks/s=%.1f flips/s=%.2f\n", logVblanks / logSeconds, logFlips / logSeconds);
    logVblanks = logFlips = 0;
    logSince = now;
}
]=])
    string(PREPEND scheduler "#include <chrono>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n")
    # Hot-path trims (private/attempts/harbour-callers-446: on the EE thread,
    # processPendingEvents allocated and freed a deque, locked the event mutex and read
    # the host clock on every pass). processDueDeadlines returns at once when no
    # deadline is due by cycle count (m_nextDeadlineCycle is kept equal to the earliest
    # deadline by every change to m_deadlines), and the event queue is swapped only
    # when it holds something.
    suikoden_replace_once(scheduler
        "void EeScheduler::processDueDeadlines()\n{\n    for (;;)\n"
        "void EeScheduler::processDueDeadlines()\n{\n    {\n        // Lockstep pad replay (runtime/suikoden5_diagnostics.cpp): VBlanks follow the recording.\n        bool suikoden5ReplayVsyncLimit(uint64_t vsyncTick, uint64_t eeCycle, uint64_t &limit);\n        uint64_t replayLimit = 0u;\n        if (suikoden5ReplayVsyncLimit(m_vsyncTick, m_eeCycle, replayLimit))\n        {\n            std::unique_lock replayLock(m_eventMutex);\n            const auto replayNow = std::chrono::steady_clock::now();\n            for (ScheduledEvent &item : m_deadlines)\n            {\n                if (item.event.type != EeEventType::VBlankStart)\n                    continue;\n                if (m_vsyncTick < replayLimit)\n                {\n                    item.deadlineCycle = std::min(item.deadlineCycle, m_eeCycle);\n                    item.hostDeadline = std::min(item.hostDeadline, replayNow);\n                }\n                else if (item.deadlineCycle <= m_eeCycle + 4096u)\n                {\n                    item.deadlineCycle = m_eeCycle + 4096u;\n                }\n            }\n            updateNextDeadline();\n        }\n    }\n    {\n        const uint64_t next = m_nextDeadlineCycle.load(std::memory_order_acquire);\n        if (next == 0u || m_eeCycle < next)\n            return;\n    }\n    for (;;)\n")
    # The queue is touched only when postEvent flagged it (g_eeEventsQueued): even
    # an empty MSVC deque allocated, and the two lock rounds cost about 15% of the
    # EE thread in the Withered Forest (DEVLOG "Forest speed: split functions").
    # postEvent sets the flag after pushing, so an event posted while this pass
    # runs is seen by the next pass; the re-check after clearing m_checkpointPending
    # keeps a concurrent post from losing its checkpoint request.
    suikoden_replace_once(scheduler
        "    std::deque<EeEvent> pending;\n    {\n        std::lock_guard lock(m_eventMutex);\n        pending.swap(m_events);\n    }\n    for (const EeEvent &event : pending)\n    {\n        processEvent(event);\n    }\n\n    {\n        std::lock_guard lock(m_eventMutex);\n        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);\n        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;\n        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);\n        m_checkpointPending.store(pendingWork, std::memory_order_release);\n    }\n"
        "    if (g_eeEventsQueued.exchange(false, std::memory_order_seq_cst))\n    {\n        std::deque<EeEvent> pending;\n        {\n            std::lock_guard lock(m_eventMutex);\n            pending.swap(m_events);\n        }\n        for (const EeEvent &event : pending)\n        {\n            processEvent(event);\n        }\n    }\n\n    {\n        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);\n        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;\n        const bool pendingWork = g_eeEventsQueued.load(std::memory_order_seq_cst) || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);\n        m_checkpointPending.store(pendingWork, std::memory_order_seq_cst);\n        if (!pendingWork && g_eeEventsQueued.load(std::memory_order_seq_cst))\n            m_checkpointPending.store(true, std::memory_order_seq_cst);\n    }\n")
    suikoden_replace_once(scheduler
        "        m_events.push_back(event);\n        m_checkpointPending.store(true, std::memory_order_release);\n"
        "        m_events.push_back(event);\n        g_eeEventsQueued.store(true, std::memory_order_seq_cst);\n        m_checkpointPending.store(true, std::memory_order_seq_cst);\n")
    # Opt-in IRQ report (SUIKODEN_IRQ_REPORT=1): every two host seconds, the
    # queued guest invocations (interrupt callbacks deferred while COP0 Status
    # masks them) and every thread's state, COP0 Status and invocation depth.
    suikoden_replace_once(scheduler
        "    while (!m_stopRequested.load(std::memory_order_acquire))\n    {\n        processPendingEvents();\n"
        "    while (!m_stopRequested.load(std::memory_order_acquire))\n    {\n        processPendingEvents();\n        {\n            static const bool irqReport = [] { const char *v = suikodenSwitch(suikoden_switch::IRQ_REPORT); return v && v[0] == '1'; }();\n            static auto irqReportLast = std::chrono::steady_clock::now();\n            if (irqReport && std::chrono::steady_clock::now() - irqReportLast >= std::chrono::seconds(2))\n            {\n                irqReportLast = std::chrono::steady_clock::now();\n                size_t interrupts = 0;\n                for (const GuestInvocation &pending : m_pendingInvocations)\n                    interrupts += pending.kind == GuestInvocationKind::Interrupt ? 1u : 0u;\n                std::fprintf(stderr, \"[IRQREPORT] pending=%zu interrupts=%zu current=%d vsync=%llu\\n\", m_pendingInvocations.size(), interrupts, m_currentThreadId, static_cast<unsigned long long>(m_vsyncTick));\n                for (const auto &[id, thread] : m_threads)\n                    std::fprintf(stderr, \"[IRQREPORT]   th=%d st=%d status=%08X depth=%zu pc=%08X\\n\", id, static_cast<int>(thread.status), thread.activeContext().cop0_status, thread.invocations.size(), thread.activeContext().pc);\n            }\n        }\n")
    # While DI/IE masks delivery, coalesce repeated occurrences of a registered IRQ.
    suikoden_replace_once(scheduler
        "    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)\n              { return left.order < right.order; });\n    for (const EeIrqHandler &handler : matching)\n    {\n        GuestInvocation invocation{};"
        "    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)\n              { return left.order < right.order; });\n    const GuestThread *owner = currentThread();\n    const GuestThread *main = thread(kMainThreadId);\n    const R5900Context *activeContext = owner ? &owner->activeContext() : (main ? &main->activeContext() : nullptr);\n    constexpr uint32_t globalInterruptEnableMask = 0x00010001u;\n    const bool interruptsEnabled = activeContext &&\n                                   (activeContext->cop0_status & globalInterruptEnableMask) == globalInterruptEnableMask;\n    for (const EeIrqHandler &handler : matching)\n    {\n        const uint64_t invocationTag = (static_cast<uint64_t>(dmac) << 32u) |\n                                       static_cast<uint32_t>(handler.id);\n        if (!interruptsEnabled && std::any_of(m_pendingInvocations.begin(), m_pendingInvocations.end(),\n                                              [invocationTag](const GuestInvocation &pending)\n                                              {\n                                                  return pending.kind == GuestInvocationKind::Interrupt &&\n                                                         pending.tag == invocationTag;\n                                              }))\n        {\n            continue;\n        }\n        GuestInvocation invocation{};\n        invocation.tag = invocationTag;")
    # Host-paced VBlank. A deadline is due only once EE cycles reach it, and EE
    # cycles advance by executed guest code. When the game busy-polls for the next
    # frame, each host poll charges few cycles, so vsync fell to ~14/s even with
    # host time to spare. Like the idle path in waitForEvent, charge the missing
    # cycles once the next VBlank's host deadline has passed. SUIKODEN_HOST_PACE=0
    # (or 0@S: from emulated second S) turns this off (pure cycle timing): when the host is slower than the PS2,
    # the jump hands the game VBlanks faster than it can draw frames, so its
    # frame time grows (DEVLOG "Lordlake colour wash").
    suikoden_replace_once(scheduler "#include \"runtime/ee_scheduler.h\"\n"
        "#include \"runtime/ee_scheduler.h\"\n#include <atomic>\n#include <chrono>\n\nnamespace\n{\n    std::atomic<uint64_t> g_nextVBlankCycle{0};\n    std::atomic<int64_t> g_nextVBlankHostNs{0};\n    uint32_t g_hostPaceCounter = 0;\n\n    void recordNextVBlank(uint64_t cycle, std::chrono::steady_clock::time_point host)\n    {\n        g_nextVBlankCycle.store(cycle, std::memory_order_relaxed);\n        g_nextVBlankHostNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(host.time_since_epoch()).count(), std::memory_order_relaxed);\n    }\n}\n")
    # NTSC field rate (DEVLOG "Movie sound behind the picture": VBlank rate). The scheduler
    # used 16,667 us (59.9988 Hz); a PS2 NTSC field lasts 1001/60000 s (59.94 Hz). The game
    # counts VBlanks as time, so its clock ran 0.1% fast against the 48 kHz sound: boat-scene
    # text drifted 0.1 s per 100 s ahead of the voices in the movie track (boat-compare-914).
    suikoden_replace_once(scheduler
        "    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);\n"
        "    constexpr auto kVBlankPeriod = std::chrono::nanoseconds(16683333); // 1001/60000 s\n")
    suikoden_replace_once(scheduler
        "    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);\n"
        "    constexpr uint64_t kVBlankPeriodCycles = EeScheduler::kEeClockHz * 1001ull / 60000ull; // 4,920,115 EE cycles\n")
    # Set by postEvent (see the processPendingEvents patch above).
    suikoden_replace_once(scheduler "    uint32_t g_hostPaceCounter = 0;\n"
        "    uint32_t g_hostPaceCounter = 0;\n    std::atomic<bool> g_eeEventsQueued{false};\n")
    suikoden_replace_once(scheduler
        "    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,\n                  std::chrono::steady_clock::now() + kVBlankPeriod,\n                  EeEvent{EeEventType::VBlankStart, 0, 0});"
        "    recordNextVBlank(m_eeCycle + kVBlankPeriodCycles, std::chrono::steady_clock::now() + kVBlankPeriod);\n    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,\n                  std::chrono::steady_clock::now() + kVBlankPeriod,\n                  EeEvent{EeEventType::VBlankStart, 0, 0});")
    suikoden_replace_once(scheduler
        "                scheduleEvent(scheduled.deadlineCycle + kVBlankPeriodCycles,\n                              hostBase + kVBlankPeriod,\n                              EeEvent{EeEventType::VBlankStart, 0, 0});"
        "                recordNextVBlank(scheduled.deadlineCycle + kVBlankPeriodCycles, hostBase + kVBlankPeriod);\n                scheduleEvent(scheduled.deadlineCycle + kVBlankPeriodCycles,\n                              hostBase + kVBlankPeriod,\n                              EeEvent{EeEventType::VBlankStart, 0, 0});")
    suikoden_replace_once(scheduler
        "bool EeScheduler::checkpointDue(uint32_t cycles) noexcept\n{\n    advanceGuestCycles(cycles);\n"
        "bool EeScheduler::checkpointDue(uint32_t cycles) noexcept\n{\n    advanceGuestCycles(cycles);\n    if ((++g_hostPaceCounter & 1023u) == 0u)\n    {\n        const uint64_t vblankCycle = g_nextVBlankCycle.load(std::memory_order_relaxed);\n        const int64_t hostNow = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();\n        static const double hostPaceOffAt = [] { const char *v = suikodenSwitch(suikoden_switch::HOST_PACE); if (!v || v[0] != '0') return -1.0; const char *at = std::strchr(v, '@'); return at ? std::strtod(at + 1, nullptr) : 0.0; }();\n        const bool hostPace = hostPaceOffAt < 0.0 || static_cast<double>(m_vsyncTick) < hostPaceOffAt * 60.0;\n        if (hostPace && vblankCycle > m_eeCycle && hostNow >= g_nextVBlankHostNs.load(std::memory_order_relaxed))\n        {\n            uint64_t remaining = vblankCycle - m_eeCycle;\n            while (remaining > 0u)\n            {\n                const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));\n                accountCycles(step);\n                remaining -= step;\n            }\n            m_checkpointPending.store(true, std::memory_order_release);\n        }\n    }\n")
    # EE time from executed instructions (DEVLOG "Forest speed: EE cycle charge"):
    # generated code adds each basic block's instruction count to
    # g_suikodenEeInstructions (tools/project.py fix_count_instructions), and a
    # checkpoint charges that count instead of the flat 32 (loop) or 8 (call)
    # cycles. Code without counters (none counted since the last checkpoint) keeps
    # the flat charge. SUIKODEN_EE_COUNT=0 restores the flat charges.
    suikoden_replace_once(scheduler
        "bool EeScheduler::checkpointDue(uint32_t cycles) noexcept\n{\n    advanceGuestCycles(cycles);\n    if ((++g_hostPaceCounter"
        "uint32_t g_suikodenEeInstructions = 0;\n\nbool EeScheduler::checkpointDue(uint32_t cycles) noexcept\n{\n    {\n        static const bool counted = [] { const char *v = suikodenSwitch(suikoden_switch::EE_COUNT); return !v || v[0] != '0'; }();\n        if (counted && g_suikodenEeInstructions != 0u)\n            cycles = g_suikodenEeInstructions;\n        g_suikodenEeInstructions = 0u;\n        static const uint32_t pct = [] { const char *v = suikodenSwitch(suikoden_switch::EE_CYCLE_PCT); const long p = v ? std::strtol(v, nullptr, 10) : 100; return p > 0 && p < 100 ? static_cast<uint32_t>(p) : 100u; }();\n        if (pct != 100u)\n        {\n            static uint32_t carry = 0u;\n            const uint64_t scaled = static_cast<uint64_t>(cycles) * pct + carry;\n            cycles = static_cast<uint32_t>(scaled / 100u);\n            carry = static_cast<uint32_t>(scaled % 100u);\n            if (cycles == 0u)\n                cycles = 1u;\n        }\n    }\n    advanceGuestCycles(cycles);\n    if ((++g_hostPaceCounter")
    # Opt-in speed multiplier (SUIKODEN_SPEED=N, 1-16): host-time deadlines
    # (VBlank, alarms, timers) are compressed N times, so emulated time runs up
    # to N times faster when the host keeps up. Cycle deadlines are unchanged.
    # Used for faster diagnosis rounds; audio is not pitch-corrected.
    suikoden_replace_once(scheduler "    uint32_t g_hostPaceCounter = 0;\n"
        [=[    uint32_t g_hostPaceCounter = 0;

    int64_t suikodenSpeed()
    {
        // Live (runtime/suikoden5_turbo.cpp): SUIKODEN_SPEED, raised while fast-forwarding.
        return suikodenCurrentSpeed();
    }

    std::chrono::steady_clock::time_point suikodenScaleHostDeadline(std::chrono::steady_clock::time_point deadline)
    {
        const int64_t speed = suikodenSpeed();
        if (speed == 1)
            return deadline;
        const auto now = std::chrono::steady_clock::now();
        if (deadline <= now)
            return deadline;
        return now + (deadline - now) / speed;
    }
]=])
    suikoden_replace_once(scheduler
        "        g_nextVBlankHostNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(host.time_since_epoch()).count(), std::memory_order_relaxed);"
        "        g_nextVBlankHostNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(suikodenScaleHostDeadline(host).time_since_epoch()).count(), std::memory_order_relaxed);")
    suikoden_replace_once(scheduler
        "        m_deadlines.push_back(ScheduledEvent{deadlineCycle, hostDeadline, event, ++m_eventSequence});"
        "        m_deadlines.push_back(ScheduledEvent{deadlineCycle, suikodenScaleHostDeadline(hostDeadline), event, ++m_eventSequence});")
    suikoden_replace_once(scheduler
        "        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);"
        "        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles) / suikodenSpeed();")
    suikoden_replace_once(scheduler "#include <atomic>\n#include <chrono>\n\nnamespace\n" "#include <atomic>\n#include <chrono>\n#include <cstdlib>\n\nint64_t suikodenCurrentSpeed(); // runtime/suikoden5_turbo.cpp\n\nnamespace\n")
    # Save states (runtime/suikoden5_savestate.cpp): at the top of the dispatcher
    # loop every guest thread is a register context.
    suikoden_replace_once(scheduler
        "        if (m_stopRequested.load(std::memory_order_acquire))\n        {\n            break;\n        }\n\n        if (m_currentThreadId == 0)\n        {\n            GuestThread *next = selectReady();"
        "        if (m_stopRequested.load(std::memory_order_acquire))\n        {\n            break;\n        }\n        {\n            void suikodenSaveStateHook(EeScheduler &);\n            suikodenSaveStateHook(*this);\n        }\n\n        if (m_currentThreadId == 0)\n        {\n            GuestThread *next = selectReady();")
    if(EXISTS "${patched_scheduler}")
        file(READ "${patched_scheduler}" previous_scheduler)
    endif()
    if(NOT DEFINED previous_scheduler OR NOT previous_scheduler STREQUAL scheduler)
        file(WRITE "${patched_scheduler}" "${scheduler}")
    endif()
    # SifBindRpc caches the placeholder descriptor it creates for an IOP-hosted SID
    # and keeps returning it after the IOP module that registered the SID is stopped
    # (stopModule removes its servers). After the game stops and reloads CRI_ADXI.IRX,
    # the stale bind let SifCallRpc reach SID 0x90000200 before the new instance had
    # registered it. Re-check IOP placeholders on a cache hit; when the server is gone,
    # drop the entry and report server == 0, the SDK's retry signal.
    set(rpc_source "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib/Kernel/Syscalls/RPC.cpp")
    set(patched_rpc "${CMAKE_BINARY_DIR}/suikoden_ee_rpc.cpp")
    file(READ "${rpc_source}" rpc)
    suikoden_replace_once(rpc "#include \"Common.h\"\n#include \"RPC.h\"\n#include \"../../ps2_iop_transport.h\""
        "#include \"Syscalls/Common.h\"\n#include \"Syscalls/RPC.h\"\n#include \"ps2_iop_transport.h\"\n\nnamespace\n{\n    // SIDs whose g_rpc_servers entry is a bind-time placeholder for an IOP server.\n    std::unordered_set<uint32_t> g_iopPlaceholderSids;\n}")
    # After a save-state load the placeholder set (not part of the state) was empty, so
    # restored binds to IOP servers were never re-checked: starting from pre-boat.state, the
    # CRI_ADXI reload at the end of MOV1_01 again let SifCallRpc reach 0x90000200 before
    # the new instance registered it (black screen, rpc-state-939). The state loader calls
    # suikodenRpcMarkIopPlaceholders to mark every restored SID the IOP hosts.
    suikoden_replace_once(rpc "namespace ps2_syscalls\n{\n"
        "void suikodenRpcMarkIopPlaceholders(PS2Runtime *runtime)\n{\n    std::lock_guard<std::mutex> lock(g_rpc_mutex);\n    g_iopPlaceholderSids.clear();\n    for (const auto &[sid, server] : g_rpc_servers)\n        if (PS2IopTransport::canBindRpc(runtime, sid))\n            g_iopPlaceholderSids.insert(sid);\n}\n\nnamespace ps2_syscalls\n{\n")
    suikoden_replace_once(rpc "            g_rpc_servers.clear();\n"
        "            g_rpc_servers.clear();\n            g_iopPlaceholderSids.clear();\n")
    suikoden_replace_once(rpc
        "            if (it != g_rpc_servers.end())\n            {\n                serverPtr = it->second.sd_ptr;\n            }"
        "            if (it != g_rpc_servers.end())\n            {\n                serverPtr = it->second.sd_ptr;\n                if (g_iopPlaceholderSids.contains(rpcId) && !PS2IopTransport::canBindRpc(runtime, rpcId))\n                {\n                    g_rpc_servers.erase(it);\n                    g_iopPlaceholderSids.erase(rpcId);\n                    serverPtr = 0;\n                }\n            }")
    suikoden_replace_once(rpc
        "                std::lock_guard<std::mutex> lock(g_rpc_mutex);\n                g_rpc_servers[rpcId] = {rpcId, serverPtr};"
        "                std::lock_guard<std::mutex> lock(g_rpc_mutex);\n                g_rpc_servers[rpcId] = {rpcId, serverPtr};\n                g_iopPlaceholderSids.insert(rpcId);")
    suikoden_replace_once(rpc "            g_rpc_servers[sid] = {sid, sdPtr};\n"
        "            g_rpc_servers[sid] = {sid, sdPtr};\n            g_iopPlaceholderSids.erase(sid);\n")
    if(EXISTS "${patched_rpc}")
        file(READ "${patched_rpc}" previous_rpc)
    endif()
    if(NOT DEFINED previous_rpc OR NOT previous_rpc STREQUAL rpc)
        file(WRITE "${patched_rpc}" "${rpc}")
    endif()
    # PS2Recomp's "Runtime Debugger" panel (ps2EntryRunner; development builds only, PS2X_ENABLE_DEBUG_UI; DEVLOG
    # "Runtime Debugger window in player builds") opened over the game at start and toggled on F1,
    # the key of our own debug menu, so F1 opened both. It now starts hidden and toggles on F10.
    set(panel_source "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib/ps2_debug_panel.cpp")
    set(patched_panel "${CMAKE_BINARY_DIR}/suikoden_debug_panel.cpp")
    get_target_property(panel_sources ps2EntryRunner SOURCES)
    list(FILTER panel_sources INCLUDE REGEX "(^|/)src/lib/ps2_debug_panel\\.cpp$")
    if(panel_sources)
        file(READ "${panel_source}" panel)
        suikoden_replace_once(panel "    if (IsKeyPressed(KEY_F1))\n    {\n        toggleVisible();\n    }\n"
            "    static const bool suikodenStartHidden = (setVisible(false), true); // Falena Reborn: hidden at start\n    (void)suikodenStartHidden;\n    if (IsKeyPressed(KEY_F10)) // Falena Reborn: F1 is the debug menu's key\n    {\n        toggleVisible();\n    }\n")
        if(EXISTS "${patched_panel}")
            file(READ "${patched_panel}" previous_panel)
        endif()
        if(NOT DEFINED previous_panel OR NOT previous_panel STREQUAL panel)
            file(WRITE "${patched_panel}" "${panel}")
        endif()
        get_target_property(runner_sources ps2EntryRunner SOURCES)
        list(FILTER runner_sources EXCLUDE REGEX "(^|/)src/lib/ps2_debug_panel\\.cpp$")
        set_property(TARGET ps2EntryRunner PROPERTY SOURCES "${runner_sources}" "${patched_panel}")
        target_include_directories(ps2EntryRunner PRIVATE "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib") # its relative includes
    endif()
    get_target_property(runtime_sources ps2_runtime SOURCES)
    list(FILTER runtime_sources EXCLUDE REGEX "(^|/)src/lib/ps2_runtime\\.cpp$")
    list(FILTER runtime_sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Syscalls/Thread\\.cpp$")
    list(FILTER runtime_sources EXCLUDE REGEX "(^|/)src/lib/Kernel/EeScheduler\\.cpp$")
    list(FILTER runtime_sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Syscalls/RPC\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${runtime_sources}")
    target_sources(ps2_runtime PRIVATE "${patched_source}" "${patched_thread}" "${patched_scheduler}"
        "${patched_rpc}")
    target_include_directories(ps2_runtime PRIVATE "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/lib")
    # runtime/suikoden5_switch.h (the switch reader) for the patched runtime sources; ps2_iop gets it
    # in tools/cmake/iop-cd-buffer.cmake.
    target_include_directories(ps2_runtime PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime"
        "${CMAKE_BINARY_DIR}")
    target_compile_features(ps2_runtime PRIVATE cxx_std_20)
    # The switch reader (runtime/suikoden5_switch.h, DEVLOG "Switch registry") in every C++ file of
    # ps2_runtime: the build-copy patches insert code that reads switches into many upstream files.
    get_filename_component(switch_header "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_switch.h" ABSOLUTE)
    if(MSVC)
        file(TO_NATIVE_PATH "${switch_header}" switch_header_native) # (cl misreads /FI//server/...)
        target_compile_options(ps2_runtime PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${switch_header_native}>")
        # Upstream ccc1655's gs_cpu_backend.cpp and ps2_gs_memory.cpp mark helpers
        # __attribute__((always_inline)) with no MSVC fallback (its headers use __forceinline under
        # _MSC_VER): an inlining hint only, defined away by a force-included header (DEVLOG "Upstream move:
        # EE runtime"; neither COMPILE_DEFINITIONS nor cl's /D take a function-style macro).
        get_filename_component(gcc_attributes "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/msvc-gcc-attributes.h" ABSOLUTE)
        file(TO_NATIVE_PATH "${gcc_attributes}" gcc_attributes_native)
        target_compile_options(ps2_runtime PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${gcc_attributes_native}>")
    else()
        target_compile_options(ps2_runtime PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${switch_header}>")
    endif()

    # Test and tool executables: the game-side hooks of ps2_runtime as no-ops
    # (tests/runtime-hook-stubs.cpp; the game links runtime/suikoden5_*.cpp).
    set(suikoden_hook_stubs "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/runtime-hook-stubs.cpp")
    add_executable(suikoden_priority_test EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/ee-priority.cpp"
        "${CMAKE_SOURCE_DIR}/ps2xRuntime/src/runner/register_functions.cpp" "${suikoden_hook_stubs}")
    target_link_libraries(suikoden_priority_test PRIVATE ps2_runtime)
    set_target_properties(suikoden_priority_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ps2xRuntime")

    add_executable(suikoden_vu1_replay EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/vu1-replay.cpp" "${suikoden_hook_stubs}")
    if(SUIKODEN_VU1_JIT)
        target_sources(suikoden_vu1_replay PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/vu1-replay-jit-stubs.cpp")
        target_compile_definitions(suikoden_vu1_replay PRIVATE SUIKODEN_VU1_REPLAY_JIT=1)
    endif()
    target_link_libraries(suikoden_vu1_replay PRIVATE ps2_runtime)
    target_include_directories(suikoden_vu1_replay PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime")
    set_target_properties(suikoden_vu1_replay PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ps2xRuntime")

    add_executable(suikoden_gs_replay EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/gs-replay.cpp" "${suikoden_hook_stubs}")
    target_link_libraries(suikoden_gs_replay PRIVATE ps2_runtime)
    target_compile_definitions(suikoden_gs_replay PRIVATE SUIKODEN_STUBS_WITH_PROFILER=1)
    set_target_properties(suikoden_gs_replay PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ps2xRuntime")

    # Title subtitle rewrite on its own (runtime/suikoden5_title_logo.cpp, DEVLOG "Title subtitle").
    add_executable(suikoden_title_logo EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/title-logo-tool.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_title_logo.cpp")
    target_link_libraries(suikoden_title_logo PRIVATE ps2_runtime)
    set_target_properties(suikoden_title_logo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ps2xRuntime")

    add_executable(suikoden_gs_rasterization_test EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../tests/gs-rasterization.cpp" "${suikoden_hook_stubs}")
    target_link_libraries(suikoden_gs_rasterization_test PRIVATE ps2_runtime)
    set_target_properties(suikoden_gs_rasterization_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ps2xRuntime")

    get_target_property(sources ps2EntryRunner SOURCES)
    list(FILTER sources EXCLUDE REGEX "/src/runner/register_functions\\.cpp$")
    set_property(TARGET ps2EntryRunner PROPERTY SOURCES "${sources}")
    file(GLOB generated CONFIGURE_DEPENDS "${SUIKODEN_GENERATED_DIR}/*.cpp")
    # GCC 13's tree-sink pass crashes (internal compiler error, segmentation fault) on some
    # register-locals functions (code_00363100; DEVLOG "Register locals on Linux"). The pass only
    # moves computations nearer their uses; off for the game target with GCC.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(ps2EntryRunner PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-tree-sink>)
    endif()
    target_sources(ps2EntryRunner PRIVATE ${generated}
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_overrides.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_diagnostics.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_profiler.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_overlays.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_options_page.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_battle_hint.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_i18n.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_title_logo.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_text.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_dialogue_log.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_speech.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_gamepad.cpp")
    # Headers outside runtime/ that include runtime headers by bare name (tools/cmake/disc-voices.h,
    # from runtime/suikoden5_savestate.cpp): MSVC also searches the directories of the files that
    # included them, GCC and Clang only the header's own directory and the include path.
    target_include_directories(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime"
        "${CMAKE_BINARY_DIR}")
    target_compile_features(ps2EntryRunner PRIVATE cxx_std_20)
    suikoden_add_parallel_gs(ps2EntryRunner)
    # Link-time optimisation of the runtime libraries only (DEVLOG "60 fps: compiler
    # optimisation"): /GL on ps2_runtime and ps2_iop, /LTCG at the game's link. The translated
    # game code stays out: whole-program LTCG did not finish in 90 minutes.
    option(SUIKODEN_RUNTIME_LTO "LTO of the runtime libraries" OFF)
    if(MSVC AND SUIKODEN_RUNTIME_LTO)
        foreach(lib ps2_runtime ps2_iop)
            target_compile_options(${lib} PRIVATE /GL)
            set_property(TARGET ${lib} APPEND PROPERTY STATIC_LIBRARY_OPTIONS /LTCG)
        endforeach()
        target_link_options(ps2EntryRunner PRIVATE /LTCG)
    endif()
    # Profile-guided optimisation (DEVLOG "60 fps: compiler optimisation"; needs LTO, /GL):
    # SUIKODEN_PGO=instrument links an instrumented game that writes .pgc counts on exit;
    # SUIKODEN_PGO=optimize relinks with them (SUIKODEN_PGO_PGD, default beside the exe).
    set(SUIKODEN_PGO "off" CACHE STRING "off, instrument or optimize")
    if(MSVC AND SUIKODEN_PGO STREQUAL "instrument")
        target_link_options(ps2EntryRunner PRIVATE /GENPROFILE)
    elseif(MSVC AND SUIKODEN_PGO STREQUAL "optimize")
        set(SUIKODEN_PGO_PGD "" CACHE FILEPATH "PGD file for SUIKODEN_PGO=optimize")
        if(SUIKODEN_PGO_PGD)
            target_link_options(ps2EntryRunner PRIVATE "/USEPROFILE:PGD=${SUIKODEN_PGO_PGD}")
        else()
            target_link_options(ps2EntryRunner PRIVATE /USEPROFILE)
        endif()
    elseif(NOT MSVC AND NOT (APPLE AND SUIKODEN_VU1_JIT) AND NOT SUIKODEN_PGO STREQUAL "off")
        message(WARNING "SUIKODEN_PGO=${SUIKODEN_PGO} has no effect here: it is only wired for MSVC and the Apple Clang VU1 engine build (tools/cmake/vu1-jit.cmake)")
    endif()
    # Translated overlays (tools/project.py recompile-overlay), one directory each;
    # overlay_tables.inc lists them for runtime/suikoden5_overlays.cpp.
    set(suikoden_ovl_dir "${SUIKODEN_GENERATED_DIR}/../generated-ovl")
    if(NOT EXISTS "${suikoden_ovl_dir}/overlay_tables.inc")
        file(WRITE "${suikoden_ovl_dir}/overlay_tables.inc"
            "static const SuikodenOverlayTable g_suikodenOverlayTables[] = {{0u, nullptr, nullptr, nullptr, \"\"}};\n")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${suikoden_ovl_dir}/overlay_tables.inc")
    # Per-source include directories would take sources out of the unity build;
    # overlay header names are unique (ovl_<stem>_functions.h), so add them to the target.
    target_include_directories(ps2EntryRunner PRIVATE "${suikoden_ovl_dir}")
    file(GLOB suikoden_ovl_subdirs LIST_DIRECTORIES true "${suikoden_ovl_dir}/*")
    foreach(ovl_subdir IN LISTS suikoden_ovl_subdirs)
        if(NOT IS_DIRECTORY "${ovl_subdir}" OR ovl_subdir MATCHES "\\.staging$")
            continue()
        endif()
        get_filename_component(ovl_stem "${ovl_subdir}" NAME)
        file(GLOB ovl_sources CONFIGURE_DEPENDS "${ovl_subdir}/*.cpp")
        target_sources(ps2EntryRunner PRIVATE ${ovl_sources})
        target_include_directories(ps2EntryRunner PRIVATE "${ovl_subdir}")
        suikoden_hot_inline_skip_giants(${ovl_sources}) # (hot-inline.cmake)
        foreach(source IN LISTS ovl_sources)
            get_filename_component(name "${source}" NAME)
            if(name MATCHES "_code_([0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F])[0-9A-F][0-9A-F][0-9A-F]_")
                set_property(SOURCE "${source}" TARGET_DIRECTORY ps2EntryRunner
                    PROPERTY UNITY_GROUP "ovl_${ovl_stem}_${CMAKE_MATCH_1}")
            endif()
        endforeach()
    endforeach()
    # Group unity sources by 4 KiB guest-address bucket instead of list position, so a
    # newly recovered function only rebuilds its own bucket rather than shifting every
    # later batch. Sources outside a group (runner/support files) build individually.
    set_property(TARGET ps2EntryRunner PROPERTY UNITY_BUILD_MODE GROUP)
    foreach(source IN LISTS generated)
        get_filename_component(name "${source}" NAME)
        if(name MATCHES "^code_([0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F])[0-9A-F][0-9A-F][0-9A-F]_")
            set_property(SOURCE "${source}" TARGET_DIRECTORY ps2EntryRunner
                PROPERTY UNITY_GROUP "guest_${CMAKE_MATCH_1}")
        endif()
    endforeach()
    suikoden_hot_inline_skip_giants(${generated}) # (hot-inline.cmake)
    get_property(hot_inline_giants GLOBAL PROPERTY SUIKODEN_HOT_INLINE_GIANTS)
    message(STATUS "Translated sources built without forced inlining (over ${SUIKODEN_HOT_INLINE_MAX_BYTES} bytes): ${hot_inline_giants}")
    target_include_directories(ps2EntryRunner PRIVATE "${SUIKODEN_GENERATED_DIR}")
    set_target_properties(ps2EntryRunner PROPERTIES OUTPUT_NAME "FalenaReborn")
    # Last: build on every other build copy (SPU2 before the save-state appendices).
    suikoden_setup_spu2()
    suikoden_setup_iop_fast() # (iop-fast.cmake)
    suikoden_setup_savestate("${CMAKE_SOURCE_DIR}/ps2xRuntime" "${CMAKE_SOURCE_DIR}/ps2xIOP")
endfunction()

# tools/check-upstream.ps1 (SUIKODEN_PATCH_CHECK=ON): after every patch ran, fail once with the
# count of texts that no longer match (each one was reported as a [PATCHCHECK] warning).
function(suikoden_patch_check_summary)
    get_property(failures GLOBAL PROPERTY SUIKODEN_PATCH_FAILURES)
    list(LENGTH failures count)
    if(count GREATER 0)
        message(FATAL_ERROR "[PATCHCHECK] ${count} build-copy patch(es) no longer apply to this PS2Recomp")
    elseif(SUIKODEN_PATCH_CHECK)
        message(STATUS "[PATCHCHECK] every build-copy patch applies")
    endif()
endfunction()

cmake_language(DEFER CALL suikoden_attach_generated_code)
cmake_language(DEFER CALL suikoden_patch_check_summary)
