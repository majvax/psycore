# forge_add_library(): shared libraries of services (see Forge.cmake).

include_guard(GLOBAL)

function(_forge_bindings_for target library_file name)
    if(NOT TARGET forge::bindgen)
        message(FATAL_ERROR "forge_add_library(${target}): no forge::bindgen to generate bindings "
                            "(build forge with FORGE_BUILD_BINDGEN, or pass NO_BINDINGS)")
    endif()
    _forge_tool_target(forge::bindgen bindgen bindgen_dep)
    set(rust "${FORGE_BINDINGS_DIR}/${name}.rs")
    set(lua "${FORGE_BINDINGS_DIR}/${name}.lua")
    add_custom_command(
        OUTPUT "${rust}" "${lua}"
        COMMAND ${bindgen} -o "${rust}" "${library_file}"
        COMMAND ${bindgen} --lua -o "${lua}" "${library_file}"
        DEPENDS ${bindgen_dep} ${target} "${library_file}"
        COMMENT "Generating Rust bindings and Lua definitions for ${name}"
        VERBATIM
    )
    add_custom_target(${target}_bindings ALL DEPENDS "${rust}" "${lua}")
    set_target_properties(${target} PROPERTIES FORGE_BINDINGS_TARGET ${target}_bindings)
endfunction()

function(forge_add_library target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "NO_BINDINGS" "OUTPUT_NAME;OUTPUT_DIRECTORY;SIGN_KEY" "SOURCES;LINK")
    if(NOT arg_SOURCES)
        message(FATAL_ERROR "forge_add_library(${target}): no SOURCES")
    endif()
    if(NOT arg_OUTPUT_NAME)
        set(arg_OUTPUT_NAME ${target})
    endif()
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY "${FORGE_LIBRARY_DIR}")
    endif()
    file(MAKE_DIRECTORY "${arg_OUTPUT_DIRECTORY}" "${FORGE_BINDINGS_DIR}")

    add_library(${target} SHARED ${arg_SOURCES})
    target_link_libraries(${target} PRIVATE forge::sdk ${arg_LINK})
    if(WIN32)
        if(MINGW)
            target_link_options(${target} PRIVATE -static) # libstdc++, libgcc and winpthread linked in
        endif()
    elseif(APPLE)
        target_link_options(${target} PRIVATE "-Wl,-rpath,@loader_path")
    else()
        # Symbols of static archives stay private to the library; dependencies
        # placed next to it are found through $ORIGIN.
        target_link_options(${target} PRIVATE -static-libstdc++ -Wl,--exclude-libs,ALL "-Wl,-rpath,\$ORIGIN")
    endif()
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${arg_OUTPUT_NAME}"
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        LIBRARY_OUTPUT_DIRECTORY "${arg_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY "${arg_OUTPUT_DIRECTORY}"
    )
    # Multi-config generators: no per-config subdirectory.
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" config)
        set_target_properties(${target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${config} "${arg_OUTPUT_DIRECTORY}"
            RUNTIME_OUTPUT_DIRECTORY_${config} "${arg_OUTPUT_DIRECTORY}"
        )
    endforeach()

    if(arg_SIGN_KEY)
        # <library>.sig next to it, after each link.
        _forge_sign("${arg_SIGN_KEY}" sign-file "$<TARGET_FILE:${target}>" sign_commands sign_depends sign_targets)
        add_custom_command(TARGET ${target} POST_BUILD ${sign_commands} VERBATIM)
        # A new key: linked (and signed) again.
        cmake_path(ABSOLUTE_PATH arg_SIGN_KEY BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE key)
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${key}")
        add_dependencies(${target} ${sign_targets})
    endif()
    set_target_properties(${target} PROPERTIES
        FORGE_LIBRARY_FILE "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    if(NOT arg_NO_BINDINGS)
        _forge_bindings_for(${target} "$<TARGET_FILE:${target}>" "${arg_OUTPUT_NAME}")
    endif()
endfunction()
