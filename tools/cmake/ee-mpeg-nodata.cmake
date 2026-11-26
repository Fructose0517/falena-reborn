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
                {
                    static uint32_t s_nodataCalls = 0u;
                    if (suikodenAvLog() && (++s_nodataCalls <= 4u || s_nodataCalls % 256u == 0u))
                        std::cerr << "[MPEGNODATA] call " << s_nodataCalls << " seqEnd=" << playback.sawSequenceEnd
                                  << " ended=" << playback.streamEnded << " eof=" << g_mpeg_stub_state.currentCdStreamEofSeen
                                  << " sawInput=" << playback.sawInput << std::endl;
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
    # Freeze at the end of the boat movie (DEVLOG "Boat movie end: no Nodata after the sequence
    # end", play-1324): once the sequence end code has been demultiplexed and the last picture
    # taken, GetPicture still called the Nodata callback. The game's callback (0x2EF350) polls its
    # stream reader (0x2EDD80, loop at 0x2EF3F0) until data arrives, and past the movie's end
    # none does: the game thread stayed in the callback for good (VBlanks running, nothing drawn,
    # save states refused). It only happened when the decoded-picture queue ran dry before
    # sceMpegIsEnd (which already counts the sequence end) was asked, a race the user hit with
    # fast-forward on. libmpeg does not ask for data past the end code; neither does this now:
    # GetPicture returns without a new picture and the game's IsEnd check ends the movie.
    suikoden_replace_once(mpeg
        "                !playback.streamEnded &&\n                !playback.decoderFailed)\n"
        "                !playback.streamEnded &&\n                !playback.sawSequenceEnd &&\n                !playback.decoderFailed)\n")
    # Second form of the same freeze (DEVLOG "Boat movie end: demux past the program end",
    # boatend-mash-1354/-1355): the Nodata call can start before the end codes are
    # demultiplexed. The game's callback then loops until its own video ring holds 0x1000
    # bytes, and that ring is filled only by the M2V stream callbacks. After the program end
    # code the HLE dropped every further byte, reported it consumed and raised no callback, so
    # the callback read the disc past the movie forever. Its only other exit is a demux call
    # that consumes nothing ("End of stream presumed", 0x2EF418). Once the program end of the
    # current CD stream has been demultiplexed, sceMpegDemuxPss/Ring now consume 0 bytes.
    suikoden_replace_once(mpeg
        "            return !g_mpeg_stub_state.currentCdStreamEofSeen &&\n                   playback.decodedFrames.size() >= kMaxDecodedPicturesAhead;\n"
        "            if (playback.streamEnded && playback.sawInput &&\n                playback.cdStreamGeneration == g_mpeg_stub_state.cdStreamGeneration)\n            {\n                static size_t s_lastQueue = ~size_t(0);\n                if (suikodenAvLog() && playback.decodedFrames.size() != s_lastQueue)\n                    std::fprintf(stderr, \"[AVLOG] demux after the program end: 0 bytes consumed, decoded queue %zu\\n\", playback.decodedFrames.size());\n                s_lastQueue = playback.decodedFrames.size();\n                return true;\n            }\n            return !g_mpeg_stub_state.currentCdStreamEofSeen &&\n                   playback.decodedFrames.size() >= kMaxDecodedPicturesAhead;\n")
    # Movie sound noise after fast-forward (DEVLOG "Movie sound: callbacks read a reused
    # buffer"): stream callbacks are queued invocations that run later, but their data pointer
    # pointed into the guest buffer the game passed to sceMpegDemuxPss. The game's Nodata
    # callback reads the next 16 KB of disc into that same buffer as soon as the demux returns,
    # so a PCM callback that ran after it copied unrelated disc bytes into the sound ring:
    # bursts of white noise. Each audio event now carries its own bytes, copied into a guest
    # buffer that lives until its callback has run.
    suikoden_replace_once(mpeg
        "            std::vector<MpegRegisteredCallback> callbacks;\n        };\n"
        "            std::vector<MpegRegisteredCallback> callbacks;\n            std::vector<uint8_t> bytes; // payload copy (audio), see dispatchGuestStreamCallback\n        };\n")
    suikoden_replace_once(mpeg
        [=[                        queueStreamCallbackEvent(
                            mpegAddr,
                            kMpegStrADPCM,
                            playback.pssGuestAddrs[payloadStart],
                            static_cast<uint32_t>(packetEnd - payloadStart),
                            callbackEvents,
                            pes.pts90k,
                            pes.dts90k);
]=]
        [=[                        queueStreamCallbackEvent(
                            mpegAddr,
                            kMpegStrADPCM,
                            playback.pssGuestAddrs[payloadStart],
                            static_cast<uint32_t>(packetEnd - payloadStart),
                            callbackEvents,
                            pes.pts90k,
                            pes.dts90k);
                        for (MpegStreamCallbackEvent &queued : callbackEvents)
                        {
                            if (queued.bytes.empty() && queued.dataAddr == playback.pssGuestAddrs[payloadStart] &&
                                queued.len == static_cast<uint32_t>(packetEnd - payloadStart))
                                queued.bytes.assign(buffer.data() + payloadStart, buffer.data() + packetEnd);
                        }
]=])
    suikoden_replace_once(mpeg
        [=[            if (!writeMpegCallbackData(rdram, cbDataAddr, event))
            {
                runtime->guestFree(cbDataAddr);
                return;
            }
]=]
        [=[            uint32_t payloadAddr = 0u;
            MpegStreamCallbackEvent stable = event;
            if (!event.bytes.empty())
            {
                payloadAddr = runtime->guestMalloc(static_cast<uint32_t>(event.bytes.size()), 16u);
                if (uint8_t *dst = payloadAddr != 0u ? getMemPtr(rdram, payloadAddr) : nullptr)
                {
                    std::memcpy(dst, event.bytes.data(), event.bytes.size());
                    stable.dataAddr = payloadAddr;
                }
                else if (payloadAddr != 0u)
                {
                    runtime->guestFree(payloadAddr);
                    payloadAddr = 0u;
                }
            }
            if (!writeMpegCallbackData(rdram, cbDataAddr, stable))
            {
                runtime->guestFree(cbDataAddr);
                if (payloadAddr != 0u)
                    runtime->guestFree(payloadAddr);
                return;
            }
]=])
    suikoden_replace_once(mpeg
        [=[            invocation.onComplete = [runtime, cbDataAddr](const R5900Context &, R5900Context &)
            {
                runtime->guestFree(cbDataAddr);
            };]=]
        [=[            const bool pcm = event.streamType == kMpegStrPCM;
            invocation.onComplete = [runtime, cbDataAddr, payloadAddr, pcm](const R5900Context &done, R5900Context &)
            {
                if (pcm && suikodenAvLog())
                {
                    static uint64_t s_calls = 0u, s_refused = 0u;
                    ++s_calls;
                    if (getRegU32(&done, 2) == 0u && (++s_refused <= 5u || s_refused % 100u == 0u))
                        std::fprintf(stderr, "[AVLOG] PCM callback refused a packet (ring full): %llu of %llu\n",
                                     (unsigned long long)s_refused, (unsigned long long)s_calls);
                }
                runtime->guestFree(cbDataAddr);
                if (payloadAddr != 0u)
                    runtime->guestFree(payloadAddr);
            };]=])
    # libmpeg's sceMpegIsEnd reports the decoder reaching the sequence end, not
    # the CD stream's EOF. Suikoden V streams each movie with sceCdStStart and no
    # end sector, so the HLE never saw producer EOF and the boat-scene movie loop
    # (IsEnd at 0x2EFEB0) never ended (private/attempts/mpeg-nodata-202).
    suikoden_replace_once(mpeg
        "        const bool ended = producerEnded &&\n                           (playback.streamEnded || (playback.decoderFailed && playback.sawInput));"
        "        const bool ended = (producerEnded &&\n                            (playback.streamEnded || (playback.decoderFailed && playback.sawInput))) ||\n                           playback.sawSequenceEnd || playback.streamEnded;")
    # Movie sound behind the picture (DEVLOG "Movie sound behind the picture"): the HLE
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
    # Opt-in A/V timing log (SUIKODEN_AV_LOG=1, DEVLOG "Movie sound behind the picture"):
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
    # SUIKODEN_AV_LOG=1 also reports the end codes and the demultiplexed byte count (boat movie
    # end freeze, DEVLOG "Boat movie end: ...").
    suikoden_replace_once(mpeg
        "            if (containsMpegSequenceEnd(data, size))\n            {\n                playback.sawSequenceEnd = true;\n"
        "            if (containsMpegSequenceEnd(data, size))\n            {\n                if (suikodenAvLog())\n                    std::fprintf(stderr, \"[AVLOG] sequence end code, flip %llu\\n\", (unsigned long long)g_suikodenFlipCount.load());\n                playback.sawSequenceEnd = true;\n")
    suikoden_replace_once(mpeg
        "                if (streamId == kMpegProgramEnd)\n                {\n                    playback.streamEnded = true;\n"
        "                if (streamId == kMpegProgramEnd)\n                {\n                    if (suikodenAvLog())\n                        std::fprintf(stderr, \"[AVLOG] program end code, flip %llu\\n\", (unsigned long long)g_suikodenFlipCount.load());\n                    playback.streamEnded = true;\n")
    suikoden_replace_once(mpeg
        "                appendPssBytes(\n                    mpegAddr,\n                    playback,\n                    src,\n                    chunk,\n"
        "                if (suikodenAvLog())\n                {\n                    static uint64_t s_total = 0u;\n                    const uint64_t before = s_total;\n                    s_total += chunk;\n                    if (before / (8u << 20) != s_total / (8u << 20))\n                        std::fprintf(stderr, \"[AVLOG] demuxed %llu MiB, mpeg 0x%x, decoded queue %zu, seqEnd %d, ended %d, flip %llu\\n\", (unsigned long long)(s_total >> 20), mpegAddr, playback.decodedFrames.size(), int(playback.sawSequenceEnd), int(playback.streamEnded), (unsigned long long)g_suikodenFlipCount.load());\n                }\n                appendPssBytes(\n                    mpegAddr,\n                    playback,\n                    src,\n                    chunk,\n")
    # Frame interpolation skips movie frames only while movie pictures are served
    # (suikodenMpegPlaying, runtime/suikoden5_movie_hd.cpp).
    suikoden_replace_once(mpeg "                haveFrame = true;\n"
        "                haveFrame = true;\n                suikodenMpegPictureServed();\n")
    # HD movies (runtime/suikoden5_movie_hd.cpp): every decoded picture is fingerprinted and
    # numbered; a decoder reset restarts the count.
    suikoden_replace_once(mpeg "#include \"MPEG.h\"\n"
        "#include \"MPEG.h\"\n#include <cstdint>\nvoid suikodenMovieHdDecoded(const void *decoder, const uint8_t *rgba, int w, int h);\nvoid suikodenMovieHdReset(const void *decoder);\nvoid suikodenMpegPictureServed();\n")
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
