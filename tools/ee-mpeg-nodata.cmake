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
