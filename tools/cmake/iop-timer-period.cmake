# IOP hardware timers keep their period across interrupt latency (DEVLOG "Sound:
# the SSM tick and the stop poll"). On the PS2 a root counter in compare-reset mode
# restarts at the compare match, in hardware; the interrupt handler runs some time
# later but the next period still counts from the match. The emulator restarted the
# counter when it serviced the interrupt, so every period grew by the service
# latency. SSM's 120 Hz tick (timrman, period 8333 us) then ran at exactly the pace of
# the thread that polls it with DelayThread(16666), which has the same latency, and
# the two locked: every SSM tick found a fresh "stop" request and the old song's
# voices were never freed (spu2-stall-605, ssm-long-611).
function(suikoden_patch_iop_timer_period iop_root)
    set(source "${iop_root}/src/emulator/imports/iop_timrman.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_iop_timrman.cpp")
    file(READ "${source}" timrman)
    suikoden_replace_once(timrman
        "#include \"../core/iop_cpu.h\"\n#include \"../services/iop_rpc.h\""
        "#include \"core/iop_cpu.h\"\n#include \"services/iop_rpc.h\"")
    suikoden_replace_once(timrman
        "            const Callback callback = compareDue ? timer.compareCallback : timer.overflowCallback;\n            timer.compareCycle = UINT64_MAX;"
        "            const Callback callback = compareDue ? timer.compareCallback : timer.overflowCallback;\n            const uint64_t dueCycle = compareDue ? timer.compareCycle : timer.overflowCycle;\n            timer.compareCycle = UINT64_MAX;")
    suikoden_replace_once(timrman
        "            if (compareDue)\n                timer.compare = timer.width == 16u ? (result & 0xFFFFu) : result;\n            timer.counterBase = 0u;\n            timer.counterBaseCycle = currentCycle;\n            schedule(timer, currentCycle);"
        "            if (compareDue)\n                timer.compare = timer.width == 16u ? (result & 0xFFFFu) : result;\n            timer.counterBase = 0u;\n            // The counter restarted at the match (dueCycle), not now; if the service\n            // came later than a whole new period, restart now as before.\n            const uint64_t period = ticksToCycles(timer, timer.width == 16u ? (timer.compare & 0xFFFFu) : timer.compare);\n            timer.counterBaseCycle = (dueCycle <= currentCycle && currentCycle - dueCycle < period) ? dueCycle : currentCycle;\n            schedule(timer, currentCycle);")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL timrman)
        file(WRITE "${output}" "${timrman}")
    endif()
    get_target_property(sources ps2_iop SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/emulator/imports/iop_timrman\\.cpp$")
    set_property(TARGET ps2_iop PROPERTY SOURCES "${sources}")
    target_sources(ps2_iop PRIVATE "${output}")
    target_include_directories(ps2_iop PRIVATE "${iop_root}/src/emulator/imports" "${iop_root}/src/emulator")
endfunction()
