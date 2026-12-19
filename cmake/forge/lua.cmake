# Lua plugins: forge_add_plugin(TYPE lua), and forge_add_lua_plugin(), its
# old name (see Forge.cmake).

include_guard(GLOBAL)

# Deprecated: forge_add_plugin(<target> TYPE lua SOURCES <file.lua> MANIFEST <forge.toml> ...).
function(forge_add_lua_plugin target)
    message(DEPRECATION "forge_add_lua_plugin(${target}) is deprecated: use forge_add_plugin(${target} TYPE lua "
                        "SOURCES <file.lua> MANIFEST <forge.toml> ...)")
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SOURCE" "")
    _forge_lua_plugin(${target} SOURCES ${arg_SOURCE} ${arg_UNPARSED_ARGUMENTS})
endfunction()

# SOURCES: the entrypoint first (copied as the manifest's runtime.entrypoint),
# then other files of the package (copied next to it, by name).
function(_forge_lua_plugin target)
    _forge_default_dirs()
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "PACKAGE;OUTPUT_NAME;OUTPUT_DIRECTORY;SIGN_KEY" "SOURCES;SERVICES")
    if(NOT arg_SOURCES)
        message(FATAL_ERROR "forge_add_plugin(${target}): no SOURCES (.lua)")
    endif()
    set(sources "")
    foreach(source IN LISTS arg_SOURCES)
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        if(NOT EXISTS "${source}")
            message(FATAL_ERROR "forge_add_plugin(${target}): ${source} does not exist")
        endif()
        list(APPEND sources "${source}")
    endforeach()
    list(POP_FRONT sources arg_SOURCE)
    if(sources AND NOT arg_PACKAGE)
        message(FATAL_ERROR "forge_add_plugin(${target}): more than one source needs a MANIFEST (a package)")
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
        set(package_depends "${arg_PACKAGE}" ${sources})
        foreach(source IN LISTS sources)
            cmake_path(GET source FILENAME file)
            list(APPEND outputs "${package}/${file}")
            list(APPEND package_commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${source}" "${package}/${file}")
        endforeach()
    endif()
    cmake_path(GET output PARENT_PATH output_dir)
    set(sign_commands "")
    set(sign_depends "")
    set(sign_targets "")
    if(arg_SIGN_KEY)
        if(NOT arg_PACKAGE)
            message(FATAL_ERROR "forge_add_lua_plugin(${target}): SIGN_KEY signs a package: it needs PACKAGE")
        endif()
        # Signed last, once every file is in the package.
        _forge_sign("${arg_SIGN_KEY}" sign "${package}" sign_commands sign_depends sign_targets)
        list(APPEND outputs "${package}/forge.sig")
    endif()
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_SOURCE}" "${output}"
        ${package_commands}
        ${sign_commands}
        DEPENDS "${arg_SOURCE}" ${package_depends} ${sign_depends}
        COMMENT "Copying Lua plugin ${arg_OUTPUT_NAME}"
        VERBATIM
    )
    add_custom_target(${target} ALL DEPENDS ${outputs})
    if(sign_targets)
        add_dependencies(${target} ${sign_targets})
    endif()
    # The services' Lua definitions, for editors: written along.
    _forge_service_schemas("forge_add_plugin(${target})" "${arg_SERVICES}" schemas schema_targets)
    if(schema_targets)
        add_dependencies(${target} ${schema_targets})
    endif()
    set_target_properties(${target} PROPERTIES FORGE_PLUGIN_FILE "${output}")
    if(arg_PACKAGE)
        set_target_properties(${target} PROPERTIES FORGE_PLUGIN_PACKAGE "${package}")
    endif()
endfunction()
