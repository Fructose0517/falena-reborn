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
    # Callback stacks (16 KB each, carved down from the main thread's stack) stop at the end of the
    # runtime's private heap range (guest-layout.cmake). The same constant caps that heap.
    suikoden_replace_once(patched "kGuestHeapHardLimit = 0x01F00000u"
                                  "kGuestHeapHardLimit = ${SUIKODEN_RUNTIME_HEAP_END}")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL patched)
        file(WRITE "${output}" "${patched}")
    endif()
endfunction()
