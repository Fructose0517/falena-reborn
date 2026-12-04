# Opt-in EE data watchpoint (SUIKODEN_EE_WRITE_WATCH="ADDR,SIZE"). Every
# translated store already calls the empty inline ps2TraceGuestWrite(); this
# patched copy of ps2_runtime.h checks the store against one physical range and
# reports hits (guest PC, RA, size, value) through suikodenWatchHit(), defined in
# the patched ps2_runtime.cpp. With the variable unset the check is one compare.
function(suikoden_patch_ee_write_watch runtime_root)
    set(source "${runtime_root}/include/ps2_runtime.h")
    set(output_dir "${CMAKE_BINARY_DIR}/suikoden_include")
    set(output "${output_dir}/ps2_runtime.h")
    file(READ "${source}" header)
    suikoden_replace_once(header
        [=[inline void ps2TraceGuestWrite(uint8_t *rdram,
                               uint32_t guestAddr,
                               uint32_t size,
                               uint64_t valueLo,
                               uint64_t valueHi,
                               const char *op,
                               const R5900Context *ctx)
{
    (void)rdram;
    (void)guestAddr;
    (void)size;
    (void)valueLo;
    (void)valueHi;
    (void)op;
    (void)ctx;
}

inline void ps2TraceGuestRangeWrite(uint8_t *rdram,
                                    uint32_t guestAddr,
                                    uint32_t size,
                                    const char *op,
                                    const R5900Context *ctx)
{
    (void)rdram;
    (void)guestAddr;
    (void)size;
    (void)op;
    (void)ctx;
}]=]
        [=[extern uint32_t g_suikodenWatchLo;
extern uint32_t g_suikodenWatchEnd;
void suikodenWatchHit(uint32_t guestAddr, uint32_t size, uint64_t valueLo, uint64_t valueHi,
                      const char *op, const R5900Context *ctx);

inline void ps2TraceGuestWrite(uint8_t *rdram,
                               uint32_t guestAddr,
                               uint32_t size,
                               uint64_t valueLo,
                               uint64_t valueHi,
                               const char *op,
                               const R5900Context *ctx)
{
    (void)rdram;
    const uint32_t phys = guestAddr & 0x1FFFFFFFu;
    if (phys < g_suikodenWatchEnd && phys + size > g_suikodenWatchLo)
        suikodenWatchHit(guestAddr, size, valueLo, valueHi, op, ctx);
}

inline void ps2TraceGuestRangeWrite(uint8_t *rdram,
                                    uint32_t guestAddr,
                                    uint32_t size,
                                    const char *op,
                                    const R5900Context *ctx)
{
    (void)rdram;
    const uint32_t phys = guestAddr & 0x1FFFFFFFu;
    if (phys < g_suikodenWatchEnd && phys + size > g_suikodenWatchLo)
        suikodenWatchHit(guestAddr, size, 0u, 0u, op, ctx);
}]=])
    suikoden_hot_inline_runtime_header(header) # (hot-inline.cmake)
    file(MAKE_DIRECTORY "${output_dir}")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL header)
        file(WRITE "${output}" "${header}")
    endif()
    target_include_directories(ps2_runtime BEFORE PUBLIC "${output_dir}")
    get_target_property(pch ps2EntryRunner PRECOMPILE_HEADERS)
    if(pch)
        list(TRANSFORM pch REPLACE ".*/include/ps2_runtime\\.h$" "${output}")
        if(NOT "${output}" IN_LIST pch)
            message(FATAL_ERROR "ps2EntryRunner precompiled headers no longer list ps2_runtime.h")
        endif()
        set_property(TARGET ps2EntryRunner PROPERTY PRECOMPILE_HEADERS "${pch}")
    endif()
endfunction()
