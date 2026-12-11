# Fix (not diagnostics): the game's own newlib heap (DEVLOG "Lordlake colour
# wash: use-after-free and the heap allocator"). tools/project.py no longer
# binds malloc/free/_malloc_r/_free_r/_calloc_r/_realloc_r/malloc_extend_top/
# _malloc_trim_r to runtime stubs, so the game's dlmalloc runs and grows its
# break pointer (0x483964, initially _end = 0xAE4080) through sbrk, which asks
# EndOfHeap for the limit. Suikoden V keeps using a sine table inside a freed
# block (gp+0x4354, read by the sphere generator 0x302500); dlmalloc's block
# placement leaves it intact on the PS2, the runtime's first-fit stub reused
# the address at once. The runtime still allocates guest memory for itself
# (SIF RPC packets, MPEG callback data, IOP host buffers, thread stacks), so
# SetupHeap gives that allocator a private range below the game's ELF
# (guest-layout.cmake) and EndOfHeap returns the game's stack, as on the console.
include("${CMAKE_CURRENT_LIST_DIR}/guest-layout.cmake")

function(suikoden_patch_ee_guest_heap runtime_root)
    set(source "${runtime_root}/src/lib/Kernel/Syscalls/System.cpp")
    file(READ "${source}" system)
    # The copy lives in the build directory: include its neighbours by path.
    suikoden_replace_once(system "#include \"Common.h\"\n#include \"System.h\"\n"
        "#include \"${runtime_root}/src/lib/Kernel/Syscalls/Common.h\"\n#include \"${runtime_root}/src/lib/Kernel/Syscalls/System.h\"\n")
    suikoden_replace_once(system
        "            runtime->configureGuestHeap(heapBase, heapLimit);\n"
        "            // Runtime-internal allocations live below the game's ELF, in\n            // [${SUIKODEN_RUNTIME_HEAP_BASE}, ${SUIKODEN_RUNTIME_HEAP_END}) (guest-layout.cmake); the game's own sbrk\n            // heap grows from heapBase up to ${SUIKODEN_GAME_HEAP_END}, the base of its stack.\n            (void)heapLimit;\n            runtime->configureGuestHeap(${SUIKODEN_RUNTIME_HEAP_BASE}, ${SUIKODEN_RUNTIME_HEAP_END});\n            setReturnU32(ctx, heapBase);\n            return;\n")
    suikoden_replace_once(system
        "        const uint32_t ret = runtime\n                                 ? runtime->guestHeapLimit()\n                                 : kDefaultGuestHeapEnd;\n"
        "        (void)runtime;\n        (void)kDefaultGuestHeapEnd;\n        const uint32_t ret = ${SUIKODEN_GAME_HEAP_END}; // the game's stack base (ee-guest-heap.cmake)\n")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ee_system.cpp")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL system)
        file(WRITE "${output}" "${system}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/Kernel/Syscalls/System\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
