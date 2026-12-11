include("${CMAKE_CURRENT_LIST_DIR}/guest-layout.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/iop-cd-buffer.cmake") # suikoden_replace_once

function(suikoden_patch_callback_stack input output)
    file(READ "${input}" source)
    string(REGEX MATCHALL "m_asyncCallbackStackTop = PS2_RAM_SIZE" matches "${source}")
    list(LENGTH matches count)
    if(NOT count EQUAL 2)
        message(FATAL_ERROR "Unexpected upstream callback-stack initialization")
    endif()
    string(REPLACE "m_asyncCallbackStackTop = PS2_RAM_SIZE"
                   "m_asyncCallbackStackTop = ${SUIKODEN_CALLBACK_STACK_TOP}"
                   patched "${source}")
    # The runtime's own memory is below the game's ELF (guest-layout.cmake): its private heap
    # [SUIKODEN_RUNTIME_HEAP_BASE, kGuestHeapHardLimit) and, above it, the callback stacks (16 KB each,
    # carved down from SUIKODEN_CALLBACK_STACK_TOP) with kGuestHeapHardLimit as their floor. Upstream
    # derives both from the end of the ELF (the heap starts there and the stacks' floor is the higher of
    # that and the limit), which with this layout leaves no heap and no stacks.
    suikoden_replace_once(patched "kGuestHeapHardLimit = 0x01F00000u"
                                  "kGuestHeapHardLimit = ${SUIKODEN_RUNTIME_HEAP_END}")
    suikoden_replace_once(patched "kGuestHeapDefaultBase = 0x00100000u"
                                  "kGuestHeapDefaultBase = ${SUIKODEN_RUNTIME_HEAP_BASE}")
    suikoden_replace_once(patched "m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);"
                                  "m_guestHeapSuggestedBase = ${SUIKODEN_RUNTIME_HEAP_BASE};")
    suikoden_replace_once(patched "m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE);"
                                  "m_asyncCallbackStackFloor = hardLimit;")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL patched)
        file(WRITE "${output}" "${patched}")
    endif()
endfunction()
