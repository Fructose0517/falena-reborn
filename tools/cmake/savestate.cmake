# Save states (runtime/suikoden5_savestate.cpp, DEVLOG "Save states").
#
# The serializer needs the private state of runtime and IOP classes. Instead of
# patching headers every source sees (the runner's precompiled header would make
# that a full rebuild), the translation units that serialize start with
# runtime/savestate/open_access.h, which makes private members readable there
# without changing any layout. State held inside a .cpp (pimpl Impl classes,
# anonymous-namespace globals of the HLE libraries) is serialized by an appendix
# #included at the end of that source's build copy.


include("${CMAKE_CURRENT_LIST_DIR}/guest-layout.cmake")

# Replace the source of TARGET matching REGEX by a build copy with
# `#include "APPENDIX"` at its end (on top of any earlier build copy). With OPEN,
# the copy starts with runtime/savestate/open_access.h (private members readable).
function(suikoden_ss_append target regex appendix)
    set(open FALSE)
    if(ARGN STREQUAL "OPEN")
        set(open TRUE)
    endif()
    get_target_property(sources ${target} SOURCES)
    set(match "")
    foreach(source IN LISTS sources)
        if(source MATCHES "${regex}")
            if(match)
                message(FATAL_ERROR "savestate: ${regex} matches more than one source of ${target}")
            endif()
            set(match "${source}")
        endif()
    endforeach()
    if(NOT match)
        message(FATAL_ERROR "savestate: no source of ${target} matches ${regex}")
    endif()
    if(NOT IS_ABSOLUTE "${match}")
        get_target_property(dir ${target} SOURCE_DIR)
        set(match "${dir}/${match}")
    endif()
    get_filename_component(name "${match}" NAME)
    set(output "${CMAKE_BINARY_DIR}/suikoden_ss_${name}")
    file(READ "${match}" text)
    if(name STREQUAL "MemoryCard.cpp")
        # sceMcGetDir on a path without a wildcard (DEVLOG "Memory card saves"): the
        # runtime listed the contents of a directory it named ('.', '..', files), so
        # with one entry the game got '.', built paths like '/./icon.sys' and showed
        # its save as corrupt. mcman returns the named entry itself (a directory or
        # a file); only a wildcard lists. Only the root keeps the listing.
        suikoden_replace_once(text
            "                        if (std::filesystem::exists(queryHostPath, queryEc) && !queryEc &&\n                            std::filesystem::is_directory(queryHostPath, queryEc))\n"
            "                        if (queryRel.empty() && std::filesystem::exists(queryHostPath, queryEc) && !queryEc &&\n                            std::filesystem::is_directory(queryHostPath, queryEc))\n")
        # Entry dates: mcman stamps files with the console's real-time clock, which keeps
        # Japan time (UTC+9); the game converts it with the console's time zone. The
        # runtime wrote host local time, so saves showed local time minus 8 hours
        # (UTC+1 host, DEVLOG "Memory card saves").
        suikoden_replace_once(text
            "            if (!localtimeSafeMc(&value, &tm))\n"
            "            const std::time_t japanTime = value + 9 * 3600;\n#ifdef _WIN32\n            if (gmtime_s(&tm, &japanTime) != 0)\n#else\n            if (!gmtime_r(&japanTime, &tm))\n#endif\n")
    endif()
    if(open)
        set(text "#include \"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/savestate/open_access.h\"\n#line 1\n${text}")
    endif()
    string(APPEND text "\n// Save-state appendix (tools/cmake/savestate.cmake)\n#include \"${appendix}\"\n")
    set(previous "")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT previous STREQUAL text)
        file(WRITE "${output}" "${text}")
    endif()
    list(REMOVE_ITEM sources "${match}")
    list(FILTER sources EXCLUDE REGEX "${regex}")
    list(APPEND sources "${output}")
    set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
    # A copy of an original source still finds the headers next to the original.
    get_filename_component(source_dir "${match}" DIRECTORY)
    set_property(SOURCE "${output}" TARGET_DIRECTORY ${target} APPEND PROPERTY INCLUDE_DIRECTORIES "${source_dir}")
endfunction()

function(suikoden_setup_savestate runtime_root iop_root)
    target_sources(ps2EntryRunner PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_savestate.cpp")
    set_source_files_properties("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_savestate.cpp"
        TARGET_DIRECTORY ps2EntryRunner PROPERTIES
        INCLUDE_DIRECTORIES "${runtime_root}/src/lib;${iop_root}/src;${iop_root}/src/emulator;${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/savestate"
        SKIP_PRECOMPILE_HEADERS ON)

    # The code fingerprint states carry (runtime/suikoden5_savestate.cpp, DEVLOG "Save-state
    # fingerprint on function starts"): the start address of every translated function, read from
    # the generated declarations, hashed at configure time. Resume points inside functions are left
    # out, so a translator that registers more of them keeps old states valid. A recompile that
    # changes the declarations reconfigures (CMAKE_CONFIGURE_DEPENDS) and rebuilds only this file.
    set(declarations "${SUIKODEN_GENERATED_DIR}/ps2_recompiled_functions.h")
    file(STRINGS "${declarations}" starts REGEX "^void [A-Za-z0-9_]+_0x[0-9a-f]+\\(")
    list(TRANSFORM starts REPLACE "^void [A-Za-z0-9_]+_0x([0-9a-f]+)\\(.*$" "\\1")
    list(LENGTH starts count)
    if(count LESS 1000)
        message(FATAL_ERROR "savestate: only ${count} function starts in ${declarations}")
    endif()
    list(SORT starts)
    list(JOIN starts "," joined)
    string(SHA256 digest "${joined}")
    string(SUBSTRING "${digest}" 0 16 digest)
    set_property(SOURCE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_savestate.cpp"
        TARGET_DIRECTORY ps2EntryRunner APPEND PROPERTY COMPILE_DEFINITIONS "SUIKODEN_CODE_STARTS_HASH=0x${digest}ull")
    # The guest memory layout the runtime heap and callback-stack bounds in a state depend on
    # (guest-layout.cmake): the layout fingerprint covers it.
    set_property(SOURCE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_savestate.cpp"
        TARGET_DIRECTORY ps2EntryRunner APPEND PROPERTY COMPILE_DEFINITIONS
        "SUIKODEN_GAME_HEAP_END=${SUIKODEN_GAME_HEAP_END}"
        "SUIKODEN_RUNTIME_HEAP_BASE=${SUIKODEN_RUNTIME_HEAP_BASE}"
        "SUIKODEN_RUNTIME_HEAP_END=${SUIKODEN_RUNTIME_HEAP_END}"
        "SUIKODEN_CALLBACK_STACK_TOP=${SUIKODEN_CALLBACK_STACK_TOP}"
        "SUIKODEN_FIXED_POOLS_BASE=${SUIKODEN_FIXED_POOLS_BASE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${declarations}")
    message(STATUS "Save-state code fingerprint: ${count} function starts, 0x${digest}")

    # Private members readable in every file of the IOP library, not only in the files that carry
    # an appendix (DEVLOG "Upstream move: IOP save states"): MSVC puts the access level into a member
    # function's symbol name, and upstream's inline fast paths (IopMemory::read8 calling the private
    # read8Slow, ...) are compiled in every file, so a file opened alone asked for "public"
    # symbols the others define as "private" and failed to link. With all of them opened, every file
    # of the library agrees; code outside it only calls the IOP's public interface.
    get_filename_component(open_access "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/savestate/open_access.h" ABSOLUTE)
    if(MSVC)
        file(TO_NATIVE_PATH "${open_access}" open_access_native)
        target_compile_options(ps2_iop PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${open_access_native}>")
    else()
        target_compile_options(ps2_iop PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${open_access}>")
    endif()

    # State that lives inside .cpp files: serialized by appendices in the same TU.
    set(appendix "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/savestate")
    suikoden_ss_append(ps2_iop "(^|/)(suikoden_[a-z0-9_]*)?iop_emulator\\.cpp$" "${appendix}/iop_emulator.inc" OPEN)
    suikoden_ss_append(ps2_iop "(^|/)(suikoden_[a-z0-9_]*)?iop_cdvd\\.cpp$" "${appendix}/iop_cdvd.inc" OPEN)
    suikoden_ss_append(ps2_iop "(^|/)(suikoden_[a-z0-9_]*)?iop_subsystem\\.cpp$" "${appendix}/iop_subsystem.inc" OPEN)
    suikoden_ss_append(ps2_runtime "(^|/)(suikoden_sif|Stubs/SIF)\\.cpp$" "${appendix}/stub_sif.inc")
    suikoden_ss_append(ps2_runtime "(^|/)(suikoden_ee_cd|Stubs/CD)\\.cpp$" "${appendix}/stub_cd.inc")
    suikoden_ss_append(ps2_runtime "(^|/)(suikoden_ee_mpeg|Stubs/MPEG)\\.cpp$" "${appendix}/stub_mpeg.inc")
    suikoden_ss_append(ps2_runtime "(^|/)Stubs/DMA\\.cpp$" "${appendix}/stub_dma.inc")
    suikoden_ss_append(ps2_runtime "(^|/)Stubs/Pad\\.cpp$" "${appendix}/stub_pad.inc")
    suikoden_ss_append(ps2_runtime "(^|/)Stubs/MemoryCard\\.cpp$" "${appendix}/stub_mc.inc")
    suikoden_ss_append(ps2_runtime "(^|/)Stubs/Audio\\.cpp$" "${appendix}/stub_audio.inc")
endfunction()
