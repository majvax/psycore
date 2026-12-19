# _forge_native_plugin(): forge_add_plugin(... TYPE native ...), see Forge.cmake.
#
# A native plugin is a MODULE library built from SOURCES against forge::sdk
# (headers only: forge/native.hpp), in a package: the runtime never loads a
# bare native file. SERVICES (optional) put their headers within reach, for
# typed calls; without, the plugin calls services by name. The library is the package's entrypoint, named as the
# manifest says; the manifest is copied next to it, and the package signed
# with SIGN_KEY, after each build.

include_guard(GLOBAL)

function(_forge_native_plugin target)
    _forge_default_dirs()
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "PACKAGE;OUTPUT_NAME;OUTPUT_DIRECTORY;SIGN_KEY" "SOURCES;SERVICES")
    if(NOT arg_SOURCES)
        message(FATAL_ERROR "forge_add_plugin(${target}): TYPE native needs SOURCES (C or C++)")
    endif()
    if(NOT arg_PACKAGE)
        message(FATAL_ERROR "forge_add_plugin(${target}): TYPE native needs a MANIFEST: native plugins load "
                            "only from packages")
    endif()
    if(arg_OUTPUT_NAME)
        message(FATAL_ERROR "forge_add_plugin(${target}): TYPE native is named by its manifest's entrypoint, "
                            "not OUTPUT_NAME")
    endif()
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY "${FORGE_PLUGIN_DIR}")
    endif()
    _forge_package("${arg_PACKAGE}" "${arg_OUTPUT_DIRECTORY}" package entry manifest_copy)
    cmake_path(ABSOLUTE_PATH arg_PACKAGE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    cmake_path(GET entry FILENAME entry_file)
    cmake_path(GET entry PARENT_PATH entry_dir)

    add_library(${target} MODULE ${arg_SOURCES})
    target_link_libraries(${target} PRIVATE forge::sdk)
    # $<1:...>: no per-configuration subdirectory (multi-config generators).
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        SUFFIX ""
        OUTPUT_NAME "${entry_file}"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${entry_dir}>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${entry_dir}>"
        CXX_VISIBILITY_PRESET hidden
        C_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        FORGE_PLUGIN_FILE "${entry}"
        FORGE_PLUGIN_PACKAGE "${package}"
    )
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${arg_PACKAGE}")
    # SERVICES (optional): their headers, for typed calls (host::call<^^...>):
    # their directories, and the include directories and definitions their
    # targets pass on. Never linked: the plugin calls the host's services.
    foreach(service IN LISTS arg_SERVICES)
        if(NOT TARGET ${service})
            message(FATAL_ERROR "forge_add_plugin(${target}): SERVICES ${service} is not a target")
        endif()
        get_target_property(dirs ${service} FORGE_SERVICE_HEADER_DIRS)
        if(NOT dirs)
            message(FATAL_ERROR "forge_add_plugin(${target}): ${service} was not made by forge_add_services")
        endif()
        target_include_directories(${target} PRIVATE ${dirs}
                                   "$<TARGET_PROPERTY:${service},INTERFACE_INCLUDE_DIRECTORIES>")
        target_compile_definitions(${target} PRIVATE "$<TARGET_PROPERTY:${service},INTERFACE_COMPILE_DEFINITIONS>")
    endforeach()
    set(sign_commands "")
    if(arg_SIGN_KEY)
        # Signed last, once every file is in the package.
        _forge_sign("${arg_SIGN_KEY}" sign "${package}" sign_commands sign_depends sign_targets)
        if(sign_targets)
            add_dependencies(${target} ${sign_targets})
        endif()
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_PACKAGE}" "${manifest_copy}"
        ${sign_commands}
        COMMENT "Packaging native plugin ${target}"
        VERBATIM
    )
endfunction()
