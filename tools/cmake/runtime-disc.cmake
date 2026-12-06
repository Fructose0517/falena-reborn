set(SUIKODEN_DISC "SLUS-21291" CACHE STRING "Suikoden V disc serial")
set_property(CACHE SUIKODEN_DISC PROPERTY STRINGS SLUS-21291 SLES-54087)

function(suikoden_generate_runtime_disc_map output elf_sha256)
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../..")
    set(generator "${root}/tools/generate_runtime_disc_map.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${generator}" "${root}/tools/discs.py")
    if(NOT SUIKODEN_DISC STREQUAL "SLUS-21291")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${root}/address-lists/${SUIKODEN_DISC}/address-map.csv")
    endif()
    if(NOT SUIKODEN_PYTHON)
        if(WIN32 AND EXISTS "${root}/.tools/python/python.exe")
            set(SUIKODEN_PYTHON "${root}/.tools/python/python.exe")
        else()
            find_package(Python3 REQUIRED COMPONENTS Interpreter)
            set(SUIKODEN_PYTHON "${Python3_EXECUTABLE}")
        endif()
    endif()
    execute_process(COMMAND "${SUIKODEN_PYTHON}" -B "${generator}" --disc "${SUIKODEN_DISC}"
        --elf-sha256 "${elf_sha256}" --output "${output}" COMMAND_ERROR_IS_FATAL ANY)
endfunction()
