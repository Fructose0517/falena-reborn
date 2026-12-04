# Correct EE MMI word/halfword permutation macros used by translated code.
# Upstream defined PEXEW as a pairwise swap (words 1,0,3,2); the R5900 manual
# exchanges only words 0 and 2. Suikoden V builds VIF packets with
# PEXEW/PPACW (func_0016D140 writes a skinned mesh's morph weight into the w
# word), so the weight was replaced by a stale VIF code and the name-entry
# background and harbour field scene drew garbage geometry
# (private/attempts/name-vu1-snap3-224). PROT3W, PEXEH, PINTH and PINTEH had
# the same class of error. Semantics checked by tests/test_mmi_macros.py.
set(SUIKODEN_MMI_PEXEW "#define PS2_PEXEW(rs) _mm_shuffle_epi32((__m128i)(rs), _MM_SHUFFLE(3, 0, 1, 2))")
set(SUIKODEN_MMI_PROT3W "#define PS2_PROT3W(rs) _mm_shuffle_epi32((__m128i)(rs), _MM_SHUFFLE(3, 0, 2, 1))")
set(SUIKODEN_MMI_PEXEH "#define PS2_PEXEH(rs) _mm_shufflelo_epi16(_mm_shufflehi_epi16((__m128i)(rs), _MM_SHUFFLE(3, 0, 1, 2)), _MM_SHUFFLE(3, 0, 1, 2))")
set(SUIKODEN_MMI_PINTH "#define PS2_PINTH(a, b) _mm_unpacklo_epi16((__m128i)(b), _mm_srli_si128((__m128i)(a), 8))")
set(SUIKODEN_MMI_PINTEH "#define PS2_PINTEH(a, b) _mm_or_si128(_mm_and_si128((__m128i)(b), _mm_set1_epi32(0x0000FFFF)), _mm_slli_epi32((__m128i)(a), 16))")

# CVT.W.S on the R5900 truncates toward zero (the EE FPU only rounds toward
# zero) and saturates out-of-range values; upstream rounded to nearest, so a
# palette component of 255.6 became 256 and stored as byte 0 (the Prince's cyan
# face; private/attempts/palette-watch-240).
set(SUIKODEN_FPU_CVT_W_S "#define FPU_CVT_W_S(a) ps2_cvt_w_s((float)(a))")
set(SUIKODEN_FPU_CVT_W_S_FN [=[static inline int32_t ps2_cvt_w_s(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    if (((bits >> 23) & 0xFFu) >= 158u) // |value| >= 2^31, Inf or NaN bit patterns
        return (bits >> 31) ? INT32_MIN : INT32_MAX;
    return static_cast<int32_t>(value); // C++ conversion truncates toward zero
}
]=])

function(suikoden_patch_mmi_macros runtime_root)
    set(source "${runtime_root}/include/ps2_runtime_macros.h")
    set(output_dir "${CMAKE_BINARY_DIR}/suikoden_include")
    set(output "${output_dir}/ps2_runtime_macros.h")
    file(READ "${source}" macros)
    suikoden_replace_once(macros
        "#define PS2_PEXEW(rs) _mm_shuffle_epi32(rs, _MM_SHUFFLE(2, 3, 0, 1))" "${SUIKODEN_MMI_PEXEW}")
    suikoden_replace_once(macros
        "#define PS2_PROT3W(rs) _mm_shuffle_epi32(rs, _MM_SHUFFLE(0, 3, 2, 1))" "${SUIKODEN_MMI_PROT3W}")
    suikoden_replace_once(macros
        "#define PS2_PEXEH(rs) _mm_shufflelo_epi16(_mm_shufflehi_epi16(rs, _MM_SHUFFLE(2, 3, 0, 1)), _MM_SHUFFLE(2, 3, 0, 1))"
        "${SUIKODEN_MMI_PEXEH}")
    suikoden_replace_once(macros
        "#define PS2_PINTH(a, b) _mm_unpacklo_epi16(_mm_shuffle_epi32((__m128i)(b), _MM_SHUFFLE(3, 2, 1, 0)), _mm_shuffle_epi32((__m128i)(a), _MM_SHUFFLE(3, 2, 1, 0)))"
        "${SUIKODEN_MMI_PINTH}")
    suikoden_replace_once(macros
        "#define PS2_PINTEH(a, b) _mm_unpackhi_epi16(_mm_shuffle_epi32((__m128i)(b), _MM_SHUFFLE(3, 2, 1, 0)), _mm_shuffle_epi32((__m128i)(a), _MM_SHUFFLE(3, 2, 1, 0)))"
        "${SUIKODEN_MMI_PINTEH}")
    suikoden_replace_once(macros
        "#define FPU_CVT_W_S(a) ((int32_t)nearbyintf((float)(a)))"
        "${SUIKODEN_FPU_CVT_W_S_FN}${SUIKODEN_FPU_CVT_W_S}")
    # Opt-in EE read watchpoint (SUIKODEN_EE_READ_WATCH="ADDR,SIZE"; diagnostics):
    # every translated load (READ8..READ128) compares its physical address with
    # one range and reports each distinct guest PC that reads it through
    # suikodenReadHit() (patched ps2_runtime.cpp). Unarmed, the range is empty.
    suikoden_replace_once(macros "#define FAST_READ8(addr)"
        [=[extern uint32_t g_suikodenReadLo;
extern uint32_t g_suikodenReadSize;
void suikodenReadHit(uint32_t guestAddr, const void *ctx);

#define FAST_READ8(addr)]=])
    set(load_anchor [=[    uint32_t _addr = (uint32_t)(addr);                        \
]=])
    set(load_hooked [=[    uint32_t _addr = (uint32_t)(addr);                        \
    if ((_addr & 0x1FFFFFFFu) - g_suikodenReadLo < g_suikodenReadSize) \
        suikodenReadHit(_addr, ctx);                          \
]=])
    string(FIND "${macros}" "${load_anchor}" anchor_pos)
    set(load_count 0)
    set(rest "${macros}")
    while(NOT anchor_pos EQUAL -1)
        math(EXPR load_count "${load_count} + 1")
        string(LENGTH "${load_anchor}" anchor_len)
        math(EXPR skip "${anchor_pos} + ${anchor_len}")
        string(SUBSTRING "${rest}" ${skip} -1 rest)
        string(FIND "${rest}" "${load_anchor}" anchor_pos)
    endwhile()
    if(NOT load_count EQUAL 5)
        message(FATAL_ERROR "mmi-macros: expected 5 READ macro anchors, found ${load_count}")
    endif()
    string(REPLACE "${load_anchor}" "${load_hooked}" macros "${macros}")
    suikoden_hot_inline_macros(macros) # (hot-inline.cmake)
    file(MAKE_DIRECTORY "${output_dir}")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL macros)
        file(WRITE "${output}" "${macros}")
    endif()
    # Generated code and runtime sources include the header by name; this copy
    # must win over ps2xRuntime/include for every consumer of ps2_runtime.
    target_include_directories(ps2_runtime BEFORE PUBLIC "${output_dir}")
    # ps2EntryRunner's precompiled header includes the upstream header by
    # absolute path; its include guard would then hide this copy from the
    # translated code, so point the PCH at the corrected header as well.
    get_target_property(pch ps2EntryRunner PRECOMPILE_HEADERS)
    if(pch)
        list(TRANSFORM pch REPLACE ".*/include/ps2_runtime_macros\\.h$" "${output}")
        if(NOT "${output}" IN_LIST pch)
            message(FATAL_ERROR "ps2EntryRunner precompiled headers no longer list ps2_runtime_macros.h")
        endif()
        set_property(TARGET ps2EntryRunner PROPERTY PRECOMPILE_HEADERS "${pch}")
    endif()
endfunction()
