# Pad input (DEVLOG "Controller and keyboard"): the runtime read either a connected
# controller or the keyboard, never both, so with a controller plugged in the keyboard
# (and the documented key bindings) did nothing. Both are now read and combined.
function(suikoden_patch_pad_input runtime_root)
    set(source "${runtime_root}/src/lib/ps2_pad.cpp")
    set(output "${CMAKE_BINARY_DIR}/suikoden_ps2_pad.cpp")
    file(READ "${source}" pad)
    suikoden_replace_once(pad
        "        data[5] = static_cast<uint8_t>(128 + ry * 127);\n    }\n    else\n    {\n        if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W))"
        "        data[5] = static_cast<uint8_t>(128 + ry * 127);\n    }\n    {\n        if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W))")
    if(EXISTS "${output}")
        file(READ "${output}" previous)
    endif()
    if(NOT DEFINED previous OR NOT previous STREQUAL pad)
        file(WRITE "${output}" "${pad}")
    endif()
    get_target_property(sources ps2_runtime SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)src/lib/ps2_pad\\.cpp$")
    set_property(TARGET ps2_runtime PROPERTY SOURCES "${sources}")
    target_sources(ps2_runtime PRIVATE "${output}")
endfunction()
