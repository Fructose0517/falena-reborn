function(suikoden_patch_experimental_cd_service runtime_root)
    set(stubs "${runtime_root}/src/lib/Kernel/Stubs")
    file(READ "${stubs}/SIF.cpp" sif)
    suikoden_replace_once(sif "#include \"SIF.h\"" "#include \"SIF.h\"\n#include \"suikoden5_switch.h\"")
    suikoden_replace_once(sif
        "    void sceSifRebootIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)\n    {\n        PS2IopTransport::reset(runtime);\n        setReturnS32(ctx, 1);"
        [=[    void sceSifRebootIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        PS2IopTransport::reset(runtime);
        const char *enabled = suikodenSwitch(suikoden_switch::EXPERIMENTAL_CDVD);
        if (enabled && std::string_view(enabled) == "1")
        {
            const std::string image = readPs2CStringBounded(rdram, getRegU32(ctx, 4), 260);
            if (normalizeCdPathNoPrefix(image) != "MODULES/IOPRP300.IMG" ||
                PS2Runtime::getIoPaths().cdImage.empty())
            {
                std::cerr << "[IOP] experimental CD service requires the supported reset image and ISO (reset image \"" << image
                          << "\", disc image \"" << PS2Runtime::getIoPaths().cdImage.string() << "\")" << std::endl;
                setReturnS32(ctx, 0);
                return;
            }
            const auto loaded = runtime->loadIopModule("host0:__suikoden_reset_cdvdfsv.irx");
            if (!loaded.handled || loaded.moduleId <= 0 ||
                (loaded.startResult != 0 && loaded.startResult != 2))
            {
                std::cerr << "[IOP] failed to load experimental CD service from private/iop" << std::endl;
                setReturnS32(ctx, 0);
                return;
            }
            std::cerr << "[IOP] experimental CD service loaded; other reset-image modules were not loaded as IRX" << std::endl;
        }
        setReturnS32(ctx, 1);]=])
    file(READ "${runtime_root}/src/lib/ps2_iop_host.cpp" host)
    suikoden_replace_once(host
        "    const PS2Runtime::IoPaths &paths = PS2Runtime::getIoPaths();\n    const PS2VfsMounts mounts{paths.hostRoot, paths.cdRoot, paths.mcRoot};"
        [=[    const PS2Runtime::IoPaths &paths = PS2Runtime::getIoPaths();
    if (path == "host0:__suikoden_reset_cdvdfsv.irx")
        return (paths.elfDirectory.parent_path() / "iop" / "CDVDFSV.IRX").string();
    const PS2VfsMounts mounts{paths.hostRoot, paths.cdRoot, paths.mcRoot};]=])
    foreach(pair IN ITEMS sif host)
        set(output "${CMAKE_BINARY_DIR}/suikoden_${pair}.cpp")
        if(EXISTS "${output}")
            file(READ "${output}" previous)
        else()
            unset(previous)
        endif()
        if(NOT DEFINED previous OR NOT previous STREQUAL "${${pair}}")
            file(WRITE "${output}" "${${pair}}")
        endif()
    endforeach()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Stubs/SIF\\.cpp$")
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/ps2_iop_host\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${CMAKE_BINARY_DIR}/suikoden_sif.cpp" "${CMAKE_BINARY_DIR}/suikoden_host.cpp")
    target_include_directories(ps2_runtime PRIVATE "${stubs}" "${runtime_root}/src/lib")
endfunction()
