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
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SOURCE;PACKAGE;OUTPUT_NAME;OUTPUT_DIRECTORY" "")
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
    set(outputs "${output}")
    set(package_commands "")
    set(package_depends "")
    if(arg_PACKAGE)
        # A package: the manifest, and the source as its entrypoint.
        _forge_package("${arg_PACKAGE}" "${arg_OUTPUT_DIRECTORY}" package output manifest_copy)
        cmake_path(ABSOLUTE_PATH arg_PACKAGE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        set(outputs "${output}" "${manifest_copy}")
        set(package_commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_PACKAGE}" "${manifest_copy}")
        set(package_depends "${arg_PACKAGE}")
    endif()
    cmake_path(GET output PARENT_PATH output_dir)
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_SOURCE}" "${output}"
        ${package_commands}
        DEPENDS "${arg_SOURCE}" ${package_depends}
        COMMENT "Copying Lua plugin ${arg_OUTPUT_NAME}"
        VERBATIM
    )
    add_custom_target(${target} ALL DEPENDS ${outputs})
    set_target_properties(${target} PROPERTIES FORGE_PLUGIN_FILE "${output}")
    if(arg_PACKAGE)
        set_target_properties(${target} PROPERTIES FORGE_PLUGIN_PACKAGE "${package}")
    endif()
endfunction()
