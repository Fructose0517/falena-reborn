# VU1 fast engine + x86-64 JIT from transformers-armada-recomp
# (third_party/transformers-armada-recomp/README.md). Their runtime doc reports
# ~1.7 ns per VU1 instruction pair, bit- and cycle-exact against the reference
# interpreter (PS2X_VU1_VERIFY=1); our lean engine (tools/cmake/vu1-lean.cmake)
# measured ~45 ns per pair. SUIKODEN_VU1_JIT=OFF at configure time restores
# the lean engine.
#
# The patch is applied with `git apply` to copies of the pristine upstream VU1
# files in the build directory, so upstream changes to those files fail the
# configure instead of being silently overwritten (the same rule as
# suikoden_replace_once).
option(SUIKODEN_VU1_JIT "Use the transformers-armada-recomp VU1 fast engine" ON)
# The fast engine's native-code JIT emits x86-64 machine code (xbyak), so it is off on ARM (Apple
# silicon, aarch64): there the engine runs its pre-decoded pair interpreter (PS2X_VU1_JIT=0), which
# is still much faster than the lean engine (SUIKODEN_VU1_JIT=OFF).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$")
    set(suikoden_vu1_native_jit_default 0)
else()
    set(suikoden_vu1_native_jit_default 1)
endif()
set(SUIKODEN_VU1_NATIVE_JIT ${suikoden_vu1_native_jit_default} CACHE STRING "1: x86-64 JIT in the VU1 fast engine, 0: pair interpreter only")

function(suikoden_apply_vu1_jit runtime_root)
    set(patch "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../third_party/transformers-armada-recomp/vu1-jit.patch")
    set(work "${CMAKE_BINARY_DIR}/suikoden_vu1_jit")
    set(files
        include/runtime/ps2_vu1.h
        src/lib/vu/ps2_vu1_core.cpp
        src/lib/vu/ps2_vu1_detail.h
        src/lib/vu/ps2_vu1_lower.cpp
        src/lib/vu/ps2_vu1_upper.cpp)
    file(SHA256 "${patch}" patch_hash)
    set(stamp "${work}/applied.sha256")
    set(inputs_hash "${patch_hash}")
    foreach(f IN LISTS files)
        file(SHA256 "${runtime_root}/${f}" h)
        string(APPEND inputs_hash ":${h}")
    endforeach()
    set(previous "")
    if(EXISTS "${stamp}")
        file(READ "${stamp}" previous)
    endif()
    if(NOT previous STREQUAL inputs_hash)
        file(REMOVE_RECURSE "${work}/ps2xRuntime")
        foreach(f IN LISTS files)
            get_filename_component(dir "${work}/ps2xRuntime/${f}" DIRECTORY)
            file(MAKE_DIRECTORY "${dir}")
            file(COPY_FILE "${runtime_root}/${f}" "${work}/ps2xRuntime/${f}")
        endforeach()
        find_program(SUIKODEN_GIT git REQUIRED)
        execute_process(COMMAND "${SUIKODEN_GIT}" apply --whitespace=nowarn "${patch}"
            WORKING_DIRECTORY "${work}" RESULT_VARIABLE rc ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "vu1-jit: patch no longer applies to upstream VU1 sources:\n${err}")
        endif()
        file(WRITE "${stamp}" "${inputs_hash}")
    endif()

    # xbyak (header-only x86-64 assembler, BSD-3-Clause), as in their CMakeLists.
    include(FetchContent)
    FetchContent_Declare(suikoden_xbyak
        GIT_REPOSITORY https://github.com/herumi/xbyak.git
        GIT_TAG v7.42
        GIT_SHALLOW TRUE)
    FetchContent_GetProperties(suikoden_xbyak)
    if(NOT suikoden_xbyak_POPULATED)
        FetchContent_Populate(suikoden_xbyak)
    endif()

    set(vu "${work}/ps2xRuntime/src/lib/vu")
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/vu/ps2_vu1_(core|upper|lower)\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE
        "${vu}/ps2_vu1_core.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp" "${vu}/ps2_vu1_fast.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_vu1_jit_support.cpp")
    # The patched ps2_vu1.h (and the new ps2_vu1_native.h) must win over
    # ps2xRuntime/include for every consumer, the runner's PCH included.
    target_include_directories(ps2_runtime BEFORE PUBLIC "${work}/ps2xRuntime/include")
    target_include_directories(ps2_runtime PRIVATE "${suikoden_xbyak_SOURCE_DIR}" "${vu}")
    set_source_files_properties("${vu}/ps2_vu1_core.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp"
        "${vu}/ps2_vu1_fast.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_DEFINITIONS "PS2X_VU1_JIT=${SUIKODEN_VU1_NATIVE_JIT}")
    if(APPLE)
        # The pair interpreter is the game thread's hot loop on Apple silicon (no JIT): -O3 and the
        # M1 baseline (all Apple silicon Macs) over the build's -O2.
        set_source_files_properties("${vu}/ps2_vu1_fast.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp"
            "${vu}/ps2_vu1_core.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_OPTIONS "-O3;-mcpu=apple-m1;-ffp-contract=off")
        # Profile-guided optimisation of those files (Clang): SUIKODEN_PGO=instrument builds a game that
        # writes LLVM_PROFILE_FILE counts on exit (play.sh with FALENA_PGO=1); merge them with
        # `xcrun llvm-profdata merge -o build/pgo/vu1.profdata build/pgo/*.profraw`, then
        # SUIKODEN_PGO=optimize with SUIKODEN_PGO_PGD=<that file> rebuilds the files with the profile.
        set(SUIKODEN_PGO "off" CACHE STRING "off, instrument or optimize")
        set(SUIKODEN_PGO_PGD "" CACHE FILEPATH "Merged LLVM profile for SUIKODEN_PGO=optimize")
        if(SUIKODEN_PGO STREQUAL "instrument")
            set_source_files_properties("${vu}/ps2_vu1_fast.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp"
                "${vu}/ps2_vu1_core.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES
                COMPILE_OPTIONS "-O3;-mcpu=apple-m1;-ffp-contract=off;-fprofile-instr-generate")
            target_link_options(ps2_runtime PUBLIC -fprofile-instr-generate)
            set_source_files_properties("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../runtime/suikoden5_vu1_jit_support.cpp"
                TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_DEFINITIONS SUIKODEN_PGO_INSTRUMENT=1)
        elseif(SUIKODEN_PGO STREQUAL "optimize" AND SUIKODEN_PGO_PGD)
            set_source_files_properties("${vu}/ps2_vu1_fast.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp"
                "${vu}/ps2_vu1_core.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES
                COMPILE_OPTIONS "-O3;-mcpu=apple-m1;-ffp-contract=off;-fprofile-instr-use=${SUIKODEN_PGO_PGD};-Wno-profile-instr-unprofiled;-Wno-profile-instr-out-of-date")
        endif()
    endif()
    if(MSVC)
        set_source_files_properties("${vu}/ps2_vu1_fast.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_OPTIONS "/bigobj")
    endif()
endfunction()
