function(suikoden_patch_callback_stack input output)
    file(READ "${input}" source)
    string(REGEX MATCHALL "m_asyncCallbackStackTop = PS2_RAM_SIZE" matches "${source}")
    list(LENGTH matches count)
    if(NOT count EQUAL 2)
        message(FATAL_ERROR "Unexpected upstream callback-stack initialization")
    endif()
    string(REPLACE "m_asyncCallbackStackTop = PS2_RAM_SIZE"
                   "m_asyncCallbackStackTop = 0x01fc0000u"
                   patched "${source}")
    # Callback stacks (16 KB each, carved down from 0x1FC0000) stop at the end of the runtime's
    # private range, which now starts at 0x1F70000 (ee-guest-heap.cmake).
    suikoden_replace_once(patched "kGuestHeapHardLimit = 0x01F00000u" "kGuestHeapHardLimit = 0x01F80000u")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL patched)
        file(WRITE "${output}" "${patched}")
    endif()
endfunction()
