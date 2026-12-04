# Force-inline the small helpers every translated load, store, GPR write and FPU operation uses
# (DEVLOG "60 fps: inlining the memory helpers"). MSVC /O2 /Ob2 stops inlining inside the very
# large translated functions, so READ32 became two calls (PS2Runtime::isSpecialAddress, then
# Ps2FastRead32) and SET_GPR_* a call to Ps2SetGprLow64: in a Lordlake profile at an 82% CPU cap
# these out-of-line copies were about 6% of the game thread. The helpers are applied to the
# suikoden_include copies of the headers (mmi-macros.cmake, ee-write-watch.cmake) and to a copy of
# runtime/ps2_address.h, which the copied ps2_runtime.h includes by relative path.

set(SUIKODEN_HOT_INLINE_DEFINE [=[
#ifndef PS2X_HOT_INLINE
#if defined(_MSC_VER)
#define PS2X_HOT_INLINE __forceinline
#else
#define PS2X_HOT_INLINE inline __attribute__((always_inline))
#endif
#endif
]=])

# Insert the PS2X_HOT_INLINE definition right after an include guard's #define line.
function(suikoden_hot_inline_define variable guard)
    suikoden_replace_once(${variable} "#define ${guard}\n" "#define ${guard}\n${SUIKODEN_HOT_INLINE_DEFINE}")
    set(${variable} "${${variable}}" PARENT_SCOPE)
endfunction()

# Replace "[static ]inline <type> NAME(" with "[static ]PS2X_HOT_INLINE <type> NAME(" for each name;
# every name must be defined exactly once.
function(suikoden_hot_inline_functions variable)
    set(text "${${variable}}")
    foreach(name IN LISTS ARGN)
        string(REGEX MATCHALL "(^|\n)(static )?inline [^\n(]*[ *]${name}\\(" found "${text}")
        list(LENGTH found count)
        if(NOT count EQUAL 1)
            if(SUIKODEN_PATCH_CHECK)
                message(STATUS "[PATCHCHECK] hot-inline: ${name} defined ${count} times in ${variable}")
                set_property(GLOBAL APPEND PROPERTY SUIKODEN_PATCH_FAILURES "${variable}: hot-inline ${name}")
                continue()
            endif()
            message(FATAL_ERROR "hot-inline: expected one inline definition of ${name} in ${variable}, found ${count}")
        endif()
        # ("((static )?)": an optional group that did not match is an error in CMake's replace)
        string(REGEX REPLACE "(^|\n)((static )?)inline ([^\n(]*[ *])${name}\\(" "\\1\\2PS2X_HOT_INLINE \\4${name}(" text "${text}")
    endforeach()
    set(${variable} "${text}" PARENT_SCOPE)
endfunction()

# ps2_runtime_macros.h (after the MMI/FPU and read-watch patches).
function(suikoden_hot_inline_macros variable)
    set(text "${${variable}}")
    suikoden_hot_inline_define(text PS2_RUNTIME_MACROS_H)
    suikoden_hot_inline_functions(text
        Ps2ExtractEpi32 Ps2ExtractEpi64 Ps2HiLoToU64 Ps2SignExt32ToU64 Ps2SetGprLow64
        ps2_fspecial ps2_fall_normal ps2_fnormal
        ps2_fadd ps2_fsub ps2_fmul ps2_fdiv ps2_fsqrt ps2_frsqrt ps2_cvt_w_s
        ps2_vfinish ps2_vadd ps2_vsub ps2_vmul
        Ps2FastRangeIsContiguous
        Ps2FastRead8 Ps2FastRead16 Ps2FastRead32 Ps2FastRead64 Ps2FastRead128
        Ps2FastWrite8 Ps2FastWrite16 Ps2FastWrite32 Ps2FastWrite64 Ps2FastWrite128)
    set(${variable} "${text}" PARENT_SCOPE)
endfunction()

# ps2_runtime.h (after the write-watch patch): the address test and the store hook.
function(suikoden_hot_inline_runtime_header variable)
    set(text "${${variable}}")
    suikoden_hot_inline_define(text PS2_RUNTIME_H)
    suikoden_replace_once(text "    static inline bool isSpecialAddress(uint32_t addr)"
        "    static PS2X_HOT_INLINE bool isSpecialAddress(uint32_t addr)")
    suikoden_hot_inline_functions(text ps2TraceGuestWrite ps2TraceGuestRangeWrite)
    set(${variable} "${text}" PARENT_SCOPE)
endfunction()

# Copy of runtime/ps2_address.h with every address helper forced inline.
function(suikoden_patch_address_header runtime_root)
    set(source "${runtime_root}/include/runtime/ps2_address.h")
    set(output "${CMAKE_BINARY_DIR}/suikoden_include/runtime/ps2_address.h")
    file(READ "${source}" text)
    suikoden_hot_inline_define(text PS2_ADDRESS_H)
    string(REGEX MATCHALL "static inline constexpr [a-z0-9_]+ Ps2[A-Za-z0-9]+\\(" found "${text}")
    list(LENGTH found count)
    if(count LESS 7)
        message(FATAL_ERROR "hot-inline: expected the Ps2*Address helpers in ${source}, found ${count}")
    endif()
    string(REGEX REPLACE "static inline constexpr ([a-z0-9_]+) (Ps2[A-Za-z0-9]+)\\("
        "static PS2X_HOT_INLINE constexpr \\1 \\2(" text "${text}")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/suikoden_include/runtime")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL text)
        file(WRITE "${output}" "${text}")
    endif()
endfunction()

# The forced inlining multiplies MSVC's time on the few giant translated functions (13,000-line
# code_00267FB0: its unit 53 s -> 269 s alone) while the hot functions are all smaller (the largest
# in the Lordlake profile is 281 KB of source). Sources above this size build on their own, without
# the shared precompiled header, with PS2X_HOT_INLINE as plain inline (the headers only define it
# when it is not defined yet).
set(SUIKODEN_HOT_INLINE_MAX_BYTES 320000 CACHE STRING
    "Translated sources larger than this (bytes) are built without forced inlining")
function(suikoden_hot_inline_skip_giants)
    set(count 0)
    foreach(source IN LISTS ARGN)
        file(SIZE "${source}" size)
        if(size GREATER SUIKODEN_HOT_INLINE_MAX_BYTES)
            set_source_files_properties("${source}" TARGET_DIRECTORY ps2EntryRunner PROPERTIES
                SKIP_UNITY_BUILD_INCLUSION ON SKIP_PRECOMPILE_HEADERS ON
                COMPILE_DEFINITIONS "PS2X_HOT_INLINE=inline")
            math(EXPR count "${count} + 1")
        endif()
    endforeach()
    get_property(total GLOBAL PROPERTY SUIKODEN_HOT_INLINE_GIANTS)
    if(NOT total)
        set(total 0)
    endif()
    math(EXPR total "${total} + ${count}")
    set_property(GLOBAL PROPERTY SUIKODEN_HOT_INLINE_GIANTS ${total})
endfunction()
