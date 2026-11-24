# libmpeg's sceMpegGetPicture pulls more bitstream through the game's
# sceMpegCbNodata callback (type 1) when the decoder runs dry. The runtime HLE
# instead parks the caller until another sceMpegDemuxPss* call decodes a frame.
# Suikoden V demuxes and fetches pictures on the same thread, and its Nodata
# callback (0x2EF350) is what reads/demuxes more stream data, so once the
# decoded-frame queue ran empty the thread waited forever in GetPicture
# (private/attempts/dock-black-cd-log-200, dock-mpeg-trace-201). Invoke the
# registered Nodata callback on the current thread, then retry GetPicture.
function(suikoden_patch_ee_mpeg_nodata runtime_root)
    set(stubs "${runtime_root}/src/lib/Kernel/Stubs")
    file(READ "${stubs}/MPEG.cpp" mpeg)
    suikoden_replace_once(mpeg
        [=[                    ++g_mpeg_stub_state.getPictureWaitTraceCount;
                }
                lock.unlock();
                runtime->eeScheduler().waitExternal(]=]
        [=[                    ++g_mpeg_stub_state.getPictureWaitTraceCount;
                }
                uint32_t nodataFunc = 0u;
                uint32_t nodataData = 0u;
                if (auto callbacks = g_mpeg_stub_state.callbacksByMpeg.find(mpegAddr);
                    callbacks != g_mpeg_stub_state.callbacksByMpeg.end())
                {
                    for (const MpegRegisteredCallback &callback : callbacks->second)
                    {
                        if (!callback.stream && callback.type == 1u)
                        {
                            nodataFunc = callback.func;
                            nodataData = callback.data;
                            break;
                        }
                    }
                }
                lock.unlock();
                if (nodataFunc != 0u && runtime->hasFunction(nodataFunc))
                {
                    const uint32_t cbData = runtime->guestMalloc(kMpegCallbackDataSize, 16u);
                    if (uint8_t *data = cbData != 0u ? getMemPtr(rdram, cbData) : nullptr)
                    {
                        std::memset(data, 0, kMpegCallbackDataSize);
                        data[0] = 1u; // sceMpegCbData.type = sceMpegCbNodata
                    }
                    GuestInvocation invocation{};
                    invocation.kind = GuestInvocationKind::HleCall;
                    invocation.context = *ctx;
                    invocation.context.pc = nodataFunc;
                    SET_GPR_U32(&invocation.context, 4, mpegAddr);
                    SET_GPR_U32(&invocation.context, 5, cbData);
                    SET_GPR_U32(&invocation.context, 6, nodataData);
                    SET_GPR_U32(&invocation.context, 7, 0u);
                    SET_GPR_U32(&invocation.context, 29, 0u);
                    SET_GPR_U32(&invocation.context, 31, 0u);
                    invocation.onComplete = [rdram, runtime, cbData](const R5900Context &, R5900Context &parent)
                    {
                        if (cbData != 0u)
                            runtime->guestFree(cbData);
                        sceMpegGetPicture(rdram, &parent, runtime);
                    };
                    runtime->eeScheduler().invokeCurrent(std::move(invocation));
                }
                runtime->eeScheduler().waitExternal(]=])
    # libmpeg's sceMpegIsEnd reports the decoder reaching the sequence end, not
    # the CD stream's EOF. Suikoden V streams each movie with sceCdStStart and no
    # end sector, so the HLE never saw producer EOF and the boat-scene movie loop
    # (IsEnd at 0x2EFEB0) never ended (private/attempts/mpeg-nodata-202).
    suikoden_replace_once(mpeg
        "        const bool ended = producerEnded &&\n                           (playback.streamEnded || (playback.decoderFailed && playback.sawInput));"
        "        const bool ended = (producerEnded &&\n                            (playback.streamEnded || (playback.decoderFailed && playback.sawInput))) ||\n                           playback.sawSequenceEnd || playback.streamEnded;")
    # Movie sound behind the picture (README "Movie sound behind the picture"): the HLE
    # stops demultiplexing (0 bytes consumed) once kMaxDecodedPicturesAhead pictures wait,
    # its stand-in for libmpeg's IPU input buffer. That buffer decides how far the sound
    # packets run ahead of the pictures, and the game starts movie sound only once its
    # prefill has reached the SPU2 (0x2ED630) while it paces pictures by its own clock
    # (0x2EFB10). With 8 pictures the boat movie's sound trailed its picture by 0.44 s
    # (voices late against the text); 1/30 s per picture of cap. 22 put picture and sound
    # within a frame (av-cap22-900), but the text still came 0.35 s early against the voices
    # compared with PCSX2; 33 brings it within ~0.06 s (text-cap33-907). The cap is
    # SUIKODEN_MPEG_LEAD_FRAMES (8 = old behaviour).
    suikoden_replace_once(mpeg
        "        constexpr size_t kMaxDecodedPicturesAhead = 8u;\n"
        "        const size_t kMaxDecodedPicturesAhead = [] {\n            const char *v = std::getenv(\"SUIKODEN_MPEG_LEAD_FRAMES\");\n            const unsigned long n = v && v[0] ? std::strtoul(v, nullptr, 10) : SUIKODEN_MPEG_LEAD_DEFAULT;\n            return size_t(n < 1ul ? 1ul : n);\n        }();\n")
    # Opt-in A/V timing log (SUIKODEN_AV_LOG=1, README "Movie sound behind the picture"):
    # the first audio packet and the first picture of each whole movie second, with the
    # game frame (flip) and VBlank at which the HLE hands them to the game.
    suikoden_replace_once(mpeg
        "#include \"runtime/ee_scheduler.h\"\n"
        "#include \"runtime/ee_scheduler.h\"\n#include <atomic>\n#include <cstdlib>\n#define SUIKODEN_MPEG_LEAD_DEFAULT 33\nextern std::atomic<uint64_t> g_suikodenFlipCount;\nnamespace { bool suikodenAvLog() { static const bool on = [] { const char *v = std::getenv(\"SUIKODEN_AV_LOG\"); return v && v[0] == '1'; }(); return on; } int64_t g_suikodenAvAudioSecond = -1, g_suikodenAvPictureSecond = -1; }\n")
    suikoden_replace_once(mpeg
        "            MpegStreamCallbackEvent event{};\n            event.mpegAddr = mpegAddr;\n"
        "            if (suikodenAvLog() && streamType == kMpegStrPCM && pts90k >= 0 && pts90k / 90000 != g_suikodenAvAudioSecond)\n            {\n                g_suikodenAvAudioSecond = pts90k / 90000;\n                std::fprintf(stderr, \"[AVLOG] audio pts %.3f flip %llu\\n\", pts90k / 90000.0, (unsigned long long)g_suikodenFlipCount.load());\n            }\n            MpegStreamCallbackEvent event{};\n            event.mpegAddr = mpegAddr;\n")
    suikoden_replace_once(mpeg
        "                frame = std::move(playback.decodedFrames.front());\n"
        "                if (suikodenAvLog() && playback.decodedFrames.front().pts90k >= 0 && playback.decodedFrames.front().pts90k / 90000 != g_suikodenAvPictureSecond)\n                {\n                    g_suikodenAvPictureSecond = playback.decodedFrames.front().pts90k / 90000;\n                    std::fprintf(stderr, \"[AVLOG] picture pts %.3f flip %llu vsync %llu queued %zu\\n\", playback.decodedFrames.front().pts90k / 90000.0, (unsigned long long)g_suikodenFlipCount.load(), (unsigned long long)currentTick, playback.decodedFrames.size());\n                }\n                frame = std::move(playback.decodedFrames.front());\n")
    # HD movies (runtime/suikoden5_movie_hd.cpp): every decoded picture is fingerprinted and
    # numbered; a decoder reset restarts the count.
    suikoden_replace_once(mpeg "#include \"MPEG.h\"\n"
        "#include \"MPEG.h\"\n#include <cstdint>\nvoid suikodenMovieHdDecoded(const void *decoder, const uint8_t *rgba, int w, int h);\nvoid suikodenMovieHdReset(const void *decoder);\n")
    suikoden_replace_once(mpeg
        "            void reset()\n            {\n                if (m_swsCtx)\n"
        "            void reset()\n            {\n                suikodenMovieHdReset(this);\n                if (m_swsCtx)\n")
    suikoden_replace_once(mpeg
        "                frames.push_back(std::move(decoded));\n"
        "                suikodenMovieHdDecoded(this, decoded.rgba.data(), width, height);\n                frames.push_back(std::move(decoded));\n")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ee_mpeg.cpp")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL mpeg)
        file(WRITE "${output}" "${mpeg}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Stubs/MPEG\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
