cmake_minimum_required(VERSION 3.21)
project(suikoden_iop_cd_buffer_test LANGUAGES CXX)

get_filename_component(iop_root "${CMAKE_CURRENT_LIST_DIR}/../../external/PS2Recomp/ps2xIOP" ABSOLUTE)
add_subdirectory("${iop_root}" "${CMAKE_BINARY_DIR}/ps2xIOP")
include("${CMAKE_CURRENT_LIST_DIR}/../../tools/cmake/iop-cd-buffer.cmake")
suikoden_patch_iop_cd_buffer("${iop_root}")
include("${CMAKE_CURRENT_LIST_DIR}/../../tools/cmake/iop-memory.cmake")
suikoden_patch_iop_memory("${iop_root}")

add_executable(iop_cd_buffer_test test.cpp)
target_include_directories(iop_cd_buffer_test PRIVATE "${iop_root}/src")
target_link_libraries(iop_cd_buffer_test PRIVATE ps2_iop)
enable_testing()
add_test(NAME iop_cd_buffer_test COMMAND iop_cd_buffer_test)

add_executable(iop_iso_search_test test-iso.cpp)
target_include_directories(iop_iso_search_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../tools/cmake" "${iop_root}/src" "${iop_root}/src/emulator")
target_link_libraries(iop_iso_search_test PRIVATE ps2_iop)
add_test(NAME iop_iso_search_test COMMAND iop_iso_search_test)

add_executable(iop_memory_test test-memory.cpp)
target_include_directories(iop_memory_test PRIVATE "${iop_root}/src")
target_link_libraries(iop_memory_test PRIVATE ps2_iop)
add_test(NAME iop_memory_test COMMAND iop_memory_test)

add_executable(iop_spu2_dma_test test-spu2-dma.cpp)
target_include_directories(iop_spu2_dma_test PRIVATE "${iop_root}/src")
target_link_libraries(iop_spu2_dma_test PRIVATE ps2_iop)
add_test(NAME iop_spu2_dma_test COMMAND iop_spu2_dma_test)
