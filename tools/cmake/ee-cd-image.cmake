function(suikoden_patch_runtime_disc_image input output)
    file(READ "${input}" source)
    suikoden_replace_once(source
        "#include \"ps2_runtime.h\""
        "#include \"ps2_runtime.h\"\n#include <cstdlib>\n#include \"suikoden5_switch.h\"")
    suikoden_replace_once(source
        "    setIoPaths(paths);\n}\n\nnamespace\n{\n    bool generatedFunctionTableSlot"
        "    if (const char *image = suikodenSwitch(suikoden_switch::DISC_IMAGE); image && *image)\n        paths.cdImage = std::filesystem::path(image);\n    setIoPaths(paths);\n}\n\nnamespace\n{\n    bool generatedFunctionTableSlot")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL source)
        file(WRITE "${output}" "${source}")
    endif()
endfunction()

function(suikoden_patch_ee_cd_image runtime_root)
    set(stubs "${runtime_root}/src/lib/Kernel/Stubs")
    file(READ "${stubs}/CD.cpp" cd)
    suikoden_replace_once(cd
        "#include \"CD.h\""
        "#include \"CD.h\"\n#include \"iop-iso-search.h\"\n#include \"disc-voices.h\"\n#include <atomic>\n#include <cstdlib>\n#include <mutex>\nextern std::atomic<uint64_t> g_suikodenFlipCount;\nvoid suikodenMovieHdCdRead(uint32_t lbn, uint32_t sectors);\nuint32_t suikodenMovieSwapLbn(uint32_t lbn);")
    # Every disc read goes through suikodenReadCdSectors: sceCdRead, sceCdStRead, the streaming
    # read and (upstream ccc1655) sceCdReadIOPm, which reads into IOP memory.
    string(REGEX MATCHALL "readCdSectors\\(" calls "${cd}")
    list(LENGTH calls count)
    if(NOT count EQUAL 4)
        if(SUIKODEN_PATCH_CHECK) # (tools/check-upstream.ps1: report it and check the patches after it)
            message(STATUS "[PATCHCHECK] patching cd: ${count} readCdSectors calls in CD.cpp, expected 4")
            set_property(GLOBAL APPEND PROPERTY SUIKODEN_PATCH_FAILURES "cd: readCdSectors calls")
            return()
        endif()
        message(FATAL_ERROR "Unexpected upstream EE CD read calls")
    endif()
    string(REPLACE "readCdSectors(" "suikodenReadCdSectors(" cd "${cd}")
    suikoden_replace_once(cd "    void sceCdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)"
        [=[    static bool suikodenReadCdSectors(uint32_t lbn, uint32_t sectors, uint8_t *dst, size_t byteCount)
    {
        static const bool logReads = [] { const char *v = suikodenSwitch(suikoden_switch::CD_LOG); return v && v[0] == '1'; }();
        lbn = suikodenMovieSwapLbn(lbn); // SUIKODEN_MOVIE_SWAP (testing): another movie in place of the boat movie
        suikodenMovieHdCdRead(lbn, sectors); // HD movies: which MOVIE/*.PSS is streaming
        if (logReads)
            std::cerr << "[CDLOG] ee lbn=0x" << std::hex << lbn << " sectors=" << std::dec << sectors << " flip=" << g_suikodenFlipCount.load() << std::endl;
        const auto image = getCdImagePath();
        if (image.empty())
        {
            const bool ok = readCdSectors(lbn, sectors, dst, byteCount);
            if (ok)
                suikoden::discVoicesPatchRead(lbn, dst, byteCount); // Japanese voices (disc-voices.h)
            return ok;
        }
        uint64_t total = 0;
        if (!tryGetCdImageTotalSectors(total) || uint64_t(lbn) + sectors > total)
        {
            std::cerr << "[CD] invalid ISO image or sector range" << std::endl;
            g_lastCdError = -1;
            return false;
        }
        // Keep one open image stream: opening the ISO for every read (streamed audio
        // issues many small reads) cost about a third of the EE thread's time.
        static std::mutex imageMutex;
        static std::ifstream input;
        static std::filesystem::path openedImage;
        std::lock_guard<std::mutex> lock(imageMutex);
        if (!input.is_open() || openedImage != image)
        {
            input.close();
            input.clear();
            input.open(image, std::ios::binary);
            openedImage = image;
        }
        input.clear();
        if (!input || !input.seekg(static_cast<std::streamoff>(uint64_t(lbn) * kCdSectorSize)) ||
            !input.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(byteCount)))
        {
            input.close();
            std::cerr << "[CD] ISO sector read failed" << std::endl;
            g_lastCdError = -1;
            return false;
        }
        suikoden::discVoicesPatchRead(lbn, dst, byteCount); // Japanese voices (disc-voices.h)
        g_lastCdError = 0;
        return true;
    }

    void sceCdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)]=])
    suikoden_replace_once(cd
        "        const std::string path = readPs2CStringBounded(rdram, pathAddr, 260);"
        [=[        const std::string path = readPs2CStringBounded(rdram, pathAddr, 260);
        const auto imagePath = getCdImagePath();
        if (!imagePath.empty())
        {
            std::ifstream image(imagePath, std::ios::binary | std::ios::ate);
            const auto imageSize = image ? image.tellg() : std::streampos(-1);
            const uint32_t offset = fileAddr & PS2_RAM_MASK;
            if (imageSize < 0 || fileAddr == 0 || offset > PS2_RAM_SIZE - 32u)
            {
                std::cerr << "[CD] invalid ISO image or search destination" << std::endl;
                g_lastCdError = -1;
                setReturnS32(ctx, 0);
                return;
            }
            auto read = [&](uint64_t position, void *destination, size_t size)
            {
                image.seekg(static_cast<std::streamoff>(position));
                return static_cast<bool>(image.read(static_cast<char *>(destination), static_cast<std::streamsize>(size)));
            };
            const auto result = suikoden::searchIso9660(read, static_cast<uint64_t>(imageSize), path, 0);
            if (result.status != suikoden::IsoSearchStatus::Found)
            {
                if (result.status == suikoden::IsoSearchStatus::UnsupportedLayout)
                    std::cerr << "[CD] unsupported ISO extent layout" << std::endl;
                else if (result.status != suikoden::IsoSearchStatus::NotFound)
                    std::cerr << "[CD] invalid ISO image or search path" << std::endl;
                g_lastCdError = -1;
                setReturnS32(ctx, 0);
                return;
            }
            std::memcpy(rdram + offset, result.data.data(), 32);
            g_lastCdError = 0;
            g_cdStreamingLbn = suikoden::isoLe32(result.data.data());
            g_cdStreamingEndLbn = g_cdStreamingLbn + sectorsForBytes(suikoden::isoLe32(result.data.data() + 4));
            setReturnS32(ctx, 1);
            return;
        }]=])
    # Stall report (boat movie end freeze, DEVLOG "Boat movie end: ..."): the game's movie
    # Nodata callback polls sceCdStRead (non-blocking) until it returns data. Print the stream
    # state once when 200000 polls in a row return nothing (2000 happen in normal play).
    suikoden_replace_once(cd
        [=[        const uint32_t sectors = std::min(remaining, available);
        if (sectors == 0u)
        {]=]
        [=[        const uint32_t sectors = std::min(remaining, available);
        static uint32_t s_emptyPolls = 0u;
        if (sectors != 0u)
            s_emptyPolls = 0u;
        else if (++s_emptyPolls == 200000u)
            std::cerr << "[CDSTALL] 200000 empty sceCdStRead polls: active=" << g_cdStreamTiming.active
                      << " paused=" << g_cdStreamTiming.paused << " lbn=0x" << std::hex << g_cdStreamingLbn
                      << " end=0x" << g_cdStreamingEndLbn << std::dec << " produced=" << g_cdStreamTiming.producedSectors
                      << " consumed=" << g_cdStreamTiming.consumedSectors << " remaining=" << remaining
                      << " vsync=" << currentCdStreamTick(runtime) << " lastTick=" << g_cdStreamTiming.lastVSyncTick
                      << " flip=" << g_suikodenFlipCount.load() << std::endl;
        if (sectors == 0u)
        {]=])
    set(output "${CMAKE_BINARY_DIR}/suikoden_ee_cd.cpp")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL cd)
        file(WRITE "${output}" "${cd}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Stubs/CD\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
    target_include_directories(ps2_runtime PRIVATE
        "${stubs}" "${CMAKE_SOURCE_DIR}/ps2xIOP/src/emulator" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
endfunction()
