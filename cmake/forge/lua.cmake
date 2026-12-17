# Lua plugins: forge_add_lua_definitions(), forge_add_lua_plugin() (see Forge.cmake).

include_guard(GLOBAL)

function(forge_add_lua_definitions target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "OUTPUT_NAME" "COMMAND;DEPENDS")
    if(NOT arg_COMMAND)
        message(FATAL_ERROR "forge_add_lua_definitions(${target}): no COMMAND")
    endif()
    if(NOT arg_OUTPUT_NAME)
        set(arg_OUTPUT_NAME ${target})
    endif()
    _forge_generated(${target} "${FORGE_BINDINGS_DIR}/${arg_OUTPUT_NAME}.lua"
                     "Lua definitions ${arg_OUTPUT_NAME}" "${arg_COMMAND}" "${arg_DEPENDS}")
endfunction()

function(forge_add_lua_plugin target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SOURCE;OUTPUT_NAME;OUTPUT_DIRECTORY" "")
    if(NOT arg_SOURCE)
        message(FATAL_ERROR "forge_add_lua_plugin(${target}): no SOURCE (.lua)")
    endif()
    cmake_path(ABSOLUTE_PATH arg_SOURCE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    if(NOT EXISTS "${arg_SOURCE}")
        message(FATAL_ERROR "forge_add_lua_plugin(${target}): ${arg_SOURCE} does not exist")
    endif()
    if(NOT arg_OUTPUT_NAME)
        cmake_path(GET arg_SOURCE STEM arg_OUTPUT_NAME)
    endif()
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY "${FORGE_PLUGIN_DIR}")
    endif()
    set(output "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}.lua")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${arg_OUTPUT_DIRECTORY}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_SOURCE}" "${output}"
        DEPENDS "${arg_SOURCE}"
        COMMENT "Copying Lua plugin ${arg_OUTPUT_NAME}"
        VERBATIM
    )
    add_custom_target(${target} ALL DEPENDS "${output}")
    set_target_properties(${target} PROPERTIES FORGE_PLUGIN_FILE "${output}")
endfunction()
