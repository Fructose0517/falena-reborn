# Offline harness for paraLLEl-GS (ROADMAP "GPU renderer plan"): replays a PCSX2-format
# GS dump through external/parallel-gs and writes chosen frames as PPM files.
cmake_minimum_required(VERSION 3.18)
project(suikoden-pgs LANGUAGES CXX C)
set(CMAKE_CXX_STANDARD 17)
set(PARALLEL_GS_STANDALONE ON CACHE BOOL "" FORCE)
# Same C runtime as the game build (/MD); paraLLEl-GS defaults to the static one.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../external/parallel-gs parallel-gs)
add_executable(pgs_replay pgs_replay.cpp)
target_link_libraries(pgs_replay PRIVATE parallel-gs parallel-gs-dump)
