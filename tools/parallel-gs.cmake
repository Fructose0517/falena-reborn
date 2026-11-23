# paraLLEl-GS (external/parallel-gs, LGPL-3.0+, ROADMAP "GPU renderer plan") linked into the
# game: runtime/suikoden5_pgs.cpp drives it, opt-in at run time (SUIKODEN_PGS=shadow).
# Skipped with a notice when the checkout is missing (clone it with --recursive).
# The library is added when this file is included (subdirectories cannot be added during
# the deferred call that assembles the game target); suikoden_add_parallel_gs() links it.
set(SUIKODEN_PGS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../external/parallel-gs")
if(EXISTS "${SUIKODEN_PGS_ROOT}/gs/gs_interface.hpp" AND EXISTS "${SUIKODEN_PGS_ROOT}/Granite/vulkan/device.hpp")
    set(SUIKODEN_PGS_FOUND ON)
    function(suikoden_add_parallel_gs_library)
        set(PARALLEL_GS_STANDALONE ON CACHE BOOL "" FORCE)
        # Same C runtime as the rest of the build (/MD); paraLLEl-GS defaults to the static one.
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        add_subdirectory("${SUIKODEN_PGS_ROOT}" "${CMAKE_BINARY_DIR}/parallel-gs" EXCLUDE_FROM_ALL)
    endfunction()
    suikoden_add_parallel_gs_library()
else()
    set(SUIKODEN_PGS_FOUND OFF)
    message(STATUS "paraLLEl-GS not found in external/parallel-gs: GPU renderer left out")
endif()

function(suikoden_add_parallel_gs target)
    if(SUIKODEN_PGS_FOUND)
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../runtime/suikoden5_pgs.cpp")
        target_link_libraries(${target} PRIVATE parallel-gs parallel-gs-dump)
    else()
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../runtime/suikoden5_pgs_stub.cpp")
    endif()
endfunction()
