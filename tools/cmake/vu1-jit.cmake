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
# The fast engine's native-code JIT: x86-64 (xbyak) on x86, AArch64 (xbyak_aarch64,
# third_party/transformers-armada-recomp/ps2_vu1_jit_a64.inl) on Apple silicon (it uses MAP_JIT,
# pthread_jit_write_protect_np and sys_icache_invalidate). Other ARM systems run the engine's
# pre-decoded pair interpreter (PS2X_VU1_JIT=0), still much faster than the lean engine
# (SUIKODEN_VU1_JIT=OFF). SUIKODEN_VU1_NATIVE_JIT=0 does that on x86-64 and Apple silicon too.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$")
    set(suikoden_vu1_arm TRUE)
else()
    set(suikoden_vu1_arm FALSE)
endif()
if(suikoden_vu1_arm AND NOT APPLE)
    set(suikoden_vu1_native_jit_default 0)
else()
    set(suikoden_vu1_native_jit_default 1)
endif()
set(SUIKODEN_VU1_NATIVE_JIT ${suikoden_vu1_native_jit_default} CACHE STRING "1: JIT in the VU1 fast engine, 0: pair interpreter only")
if(suikoden_vu1_arm AND NOT APPLE AND SUIKODEN_VU1_NATIVE_JIT)
    message(FATAL_ERROR "vu1-jit: the AArch64 JIT is Apple-only; use -DSUIKODEN_VU1_NATIVE_JIT=0 on this system")
endif()
# The AArch64 JIT: the text replacements below and the extra sources only exist when it is on.
if(suikoden_vu1_arm AND APPLE AND SUIKODEN_VU1_NATIVE_JIT)
    set(suikoden_vu1_a64 TRUE)
else()
    set(suikoden_vu1_a64 FALSE)
endif()

# Replaces `from` by `to` once in the variable named by `var`; fails the configure when `from` is gone.
function(suikoden_vu1_a64_replace var from to)
    string(FIND "${${var}}" "${from}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "vu1-jit: AArch64 hook no longer matches the patched fast engine:\n${from}")
    endif()
    string(REPLACE "${from}" "${to}" text "${${var}}")
    set(${var} "${text}" PARENT_SCOPE)
endfunction()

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
    if(suikoden_vu1_a64)
        string(APPEND inputs_hash ":a64-5")
    endif()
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
        if(suikoden_vu1_a64)
        # AArch64 hooks in the patched fast engine.
        set(fast "${work}/ps2xRuntime/src/lib/vu/ps2_vu1_fast.cpp")
        file(READ "${fast}" fast_text)
        suikoden_vu1_a64_replace(fast_text
            "#include <xbyak/xbyak.h>\n#include <xbyak/xbyak_util.h>\n#endif\n"
            "#if PS2X_VU1_A64\n#include <xbyak_aarch64/xbyak_aarch64.h>\n#include <libkern/OSCacheControl.h>\n#include <pthread.h>\n#include <sys/mman.h>\n#else\n#include <xbyak/xbyak.h>\n#include <xbyak/xbyak_util.h>\n#endif\n#endif\n")
        suikoden_vu1_a64_replace(fast_text
            "    constexpr size_t kJitArenaHeader = 64u;\n    struct JitArena\n"
            "    constexpr size_t kJitArenaHeader = 64u;\n#if PS2X_VU1_A64\n    struct JitMemoryOwner\n    {\n        uint8_t *base = nullptr;\n        size_t size = 0;\n        explicit JitMemoryOwner(size_t bytes)\n        {\n            void *mapped = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);\n            if (mapped != MAP_FAILED)\n            {\n                base = static_cast<uint8_t *>(mapped);\n                size = bytes;\n            }\n        }\n        JitMemoryOwner(const JitMemoryOwner &) = delete;\n        JitMemoryOwner &operator=(const JitMemoryOwner &) = delete;\n        ~JitMemoryOwner()\n        {\n            if (base)\n                munmap(base, size);\n        }\n    };\n#else\n    using JitMemoryOwner = Xbyak::CodeGenerator;\n#endif\n    struct JitArena\n")
        # Compiled blocks commit flags lazily: a full flag pipeline commits what is due before it reports.
        suikoden_vu1_a64_replace(fast_text
            "    VU1_INLINE FlagEntry *pushFlag(Engine &e)\n    {\n"
            "    VU1_INLINE FlagEntry *pushFlag(Engine &e)\n    {\n#if PS2X_VU1_A64\n        if (e.flagCount >= 16u)\n            commitEvents(e, e.cycle);\n#endif\n")
        # NEON flag classification instead of sse2neon's emulated movemask.
        suikoden_vu1_a64_replace(fast_text
            "    inline LaneClasses classifyLanes(__m128d xy, __m128d zw)\n    {\n"
            "    inline LaneClasses classifyLanes(__m128d xy, __m128d zw)\n    {\n        {\n            static const uint64_t kW0[2] = {1u, 2u}, kW1[2] = {4u, 8u};\n            const uint64x2_t w0 = vld1q_u64(kW0), w1 = vld1q_u64(kW1);\n            const auto mask = [&](uint64x2_t a, uint64x2_t b)\n            { return static_cast<uint32_t>(vaddvq_u64(vandq_u64(a, w0)) + vaddvq_u64(vandq_u64(b, w1))); };\n            const float64x2_t fmax = vdupq_n_f64(static_cast<double>(kFloatMax));\n            const float64x2_t fmin = vdupq_n_f64(static_cast<double>(std::numeric_limits<float>::min()));\n            const float64x2_t mxy = vabsq_f64(xy), mzw = vabsq_f64(zw);\n            LaneClasses out;\n            const uint32_t zero = mask(vceqzq_f64(mxy), vceqzq_f64(mzw));\n            const uint32_t tiny = mask(vcltq_f64(mxy, fmin), vcltq_f64(mzw, fmin));\n            out.sign = mask(vcltzq_s64(vreinterpretq_s64_f64(xy)), vcltzq_s64(vreinterpretq_s64_f64(zw)));\n            out.over = mask(vcgtq_f64(mxy, fmax), vcgtq_f64(mzw, fmax));\n            out.under = tiny & ~zero;\n            out.zero = zero | out.under;\n            return out;\n        }\n")
        suikoden_vu1_a64_replace(fast_text
            "std::unique_ptr<Xbyak::CodeGenerator> memory; // owns the buffer"
            "std::unique_ptr<JitMemoryOwner> memory; // owns the buffer")
        suikoden_vu1_a64_replace(fast_text
            "#include \"ps2_vu1_jit.inl\"\n"
            "#if PS2X_VU1_A64\n#include \"ps2_vu1_jit_a64.inl\"\n#else\n#include \"ps2_vu1_jit.inl\"\n#endif\n")
        file(WRITE "${fast}" "${fast_text}")
        endif()
        file(WRITE "${stamp}" "${inputs_hash}")
    endif()
    if(suikoden_vu1_a64)
        file(COPY_FILE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../third_party/transformers-armada-recomp/ps2_vu1_jit_a64.inl"
            "${work}/ps2xRuntime/src/lib/vu/ps2_vu1_jit_a64.inl" ONLY_IF_DIFFERENT)
    endif()

    include(FetchContent)
    if(suikoden_vu1_a64)
        # xbyak_aarch64 (AArch64 assembler, Apache-2.0), pinned.
        FetchContent_Declare(suikoden_xbyak_aarch64
            GIT_REPOSITORY https://github.com/fujitsu/xbyak_aarch64.git
            GIT_TAG 879e26ec0b836c943e8d490a95f7ba0ccdb26d21)
        FetchContent_GetProperties(suikoden_xbyak_aarch64)
        if(NOT suikoden_xbyak_aarch64_POPULATED)
            FetchContent_Populate(suikoden_xbyak_aarch64)
        endif()
        set(suikoden_jit_include "${suikoden_xbyak_aarch64_SOURCE_DIR};${suikoden_xbyak_aarch64_SOURCE_DIR}/xbyak_aarch64")
        set(suikoden_jit_defs "PS2X_VU1_JIT=1;PS2X_VU1_A64=1")
        target_sources(ps2_runtime PRIVATE
            "${suikoden_xbyak_aarch64_SOURCE_DIR}/src/xbyak_aarch64_impl.cpp"
            "${suikoden_xbyak_aarch64_SOURCE_DIR}/src/util_impl.cpp")
    else()
        # xbyak (header-only x86-64 assembler, BSD-3-Clause), as in their CMakeLists.
        FetchContent_Declare(suikoden_xbyak
            GIT_REPOSITORY https://github.com/herumi/xbyak.git
            GIT_TAG v7.42
            GIT_SHALLOW TRUE)
        FetchContent_GetProperties(suikoden_xbyak)
        if(NOT suikoden_xbyak_POPULATED)
            FetchContent_Populate(suikoden_xbyak)
        endif()
        set(suikoden_jit_include "${suikoden_xbyak_SOURCE_DIR}")
        set(suikoden_jit_defs "PS2X_VU1_JIT=${SUIKODEN_VU1_NATIVE_JIT}")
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
    target_include_directories(ps2_runtime PRIVATE "${suikoden_jit_include}" "${vu}")
    set_source_files_properties("${vu}/ps2_vu1_core.cpp" "${vu}/ps2_vu1_upper.cpp" "${vu}/ps2_vu1_lower.cpp"
        "${vu}/ps2_vu1_fast.cpp" TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_DEFINITIONS "${suikoden_jit_defs}")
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
