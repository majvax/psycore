# CMake helpers for projects using Forge; included by find_package(forge) and
# by forge's own build.
#
#   forge_add_library(<target> SOURCES <src>... [REFLECTION] [LINK <dep>...]
#                     [OUTPUT_NAME <name>] [OUTPUT_DIRECTORY <dir>] [NO_BINDINGS])
#       A shared library of services (.dll/.so/.dylib), loaded at run time with
#       Registry::load_library. With REFLECTION, its sources use C++26
#       reflection (FORGE_SERVICE / FORGE_LIBRARY()); they are built by the
#       project compiler if it supports -freflection, else by FORGE_LIBRARY_CXX
#       (which can then only use INTERFACE and STATIC dependencies).
#       Unless NO_BINDINGS, its Rust bindings are generated with forge-bindgen
#       into FORGE_BINDINGS_DIR/<name>.rs.
#
#   forge_add_bindings(<target> COMMAND <cmd>... [OUTPUT_NAME <name>] [DEPENDS <dep>...])
#       Rust bindings written by a command of yours, typically your application
#       calling forge::write_rust_bindings for the services linked into it. The
#       command gets the output path as its last argument.
#
#   forge_add_plugin(<target> MANIFEST <Cargo.toml> [SERVICES <target>...]
#                    [OUTPUT_NAME <name>] [OUTPUT_DIRECTORY <dir>] [CARGO_ARGS <arg>...])
#       A Rust plugin built to wasm32-unknown-unknown with cargo, copied to
#       <dir>/<name>.wasm. SERVICES are forge_add_library / forge_add_bindings
#       targets whose bindings it uses (built first); the forge-sdk crate finds
#       them through FORGE_BINDINGS.
#
# Variables:
#   FORGE_BINDINGS_DIR   where bindings go (default <build>/forge/bindings)
#   FORGE_LIBRARY_DIR    default OUTPUT_DIRECTORY of libraries (<build>/forge/libraries)
#   FORGE_PLUGIN_DIR     default OUTPUT_DIRECTORY of plugins (<build>/forge/plugins)
#   FORGE_LIBRARY_CXX    reflection-capable compiler for REFLECTION libraries
#   FORGE_CARGO          cargo (found on PATH or in ~/.cargo/bin)

include_guard(GLOBAL)

if(NOT DEFINED FORGE_BINDINGS_DIR)
    set(FORGE_BINDINGS_DIR "${CMAKE_BINARY_DIR}/forge/bindings")
endif()
if(NOT DEFINED FORGE_LIBRARY_DIR)
    set(FORGE_LIBRARY_DIR "${CMAKE_BINARY_DIR}/forge/libraries")
endif()
if(NOT DEFINED FORGE_PLUGIN_DIR)
    set(FORGE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/forge/plugins")
endif()
if(NOT DEFINED FORGE_LIBRARY_CXX)
    set(FORGE_LIBRARY_CXX "")
endif()

include(CheckCXXSourceCompiles)

# forge_check_reflection(<var>): whether the project's C++ compiler has C++26
# static reflection (-std=c++26 -freflection), cached in <var>.
function(forge_check_reflection var)
    if(DEFINED ${var})
        return()
    endif()
    if(MSVC)
        set(${var} OFF CACHE INTERNAL "")
        return()
    endif()
    set(CMAKE_REQUIRED_FLAGS "-std=c++26 -freflection")
    set(CMAKE_REQUIRED_QUIET ON)
    check_cxx_source_compiles([[
        #include <meta>
        struct s { int x; };
        static_assert(std::meta::nonstatic_data_members_of(^^s, std::meta::access_context::unchecked()).size() == 1);
        int main() { return 0; }
    ]] ${var})
    message(STATUS "forge: C++26 reflection in ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}: ${${var}}")
endfunction()

# The target to run, and the one to depend on, for an executable that may be an
# ALIAS (forge's own build) or IMPORTED (installed package).
function(_forge_tool_target name out_run out_dep)
    get_target_property(real ${name} ALIASED_TARGET)
    if(real)
        set(${out_run} "$<TARGET_FILE:${real}>" PARENT_SCOPE)
        set(${out_dep} ${real} PARENT_SCOPE)
    else()
        set(${out_run} "$<TARGET_FILE:${name}>" PARENT_SCOPE)
        set(${out_dep} "" PARENT_SCOPE)
    endif()
endfunction()

function(_forge_bindings_for target library_target library_file name)
    if(NOT TARGET forge::bindgen)
        message(FATAL_ERROR "forge_add_library(${target}): no forge::bindgen to generate bindings "
                            "(build forge with FORGE_BUILD_BINDGEN, or pass NO_BINDINGS)")
    endif()
    _forge_tool_target(forge::bindgen bindgen bindgen_dep)
    set(bindings "${FORGE_BINDINGS_DIR}/${name}.rs")
    add_custom_command(
        OUTPUT "${bindings}"
        COMMAND ${bindgen} -o "${bindings}" "${library_file}"
        DEPENDS ${bindgen_dep} ${library_target} "${library_file}"
        COMMENT "Generating Rust bindings for ${name}"
        VERBATIM
    )
    add_custom_target(${target}_bindings ALL DEPENDS "${bindings}")
    set_target_properties(${target} PROPERTIES FORGE_BINDINGS_TARGET ${target}_bindings)
endfunction()

function(forge_add_library target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "REFLECTION;NO_BINDINGS" "OUTPUT_NAME;OUTPUT_DIRECTORY" "SOURCES;LINK")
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
    set(output "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(sources "")
    foreach(src IN LISTS arg_SOURCES)
        cmake_path(ABSOLUTE_PATH src BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE abs)
        list(APPEND sources "${abs}")
    endforeach()

    set(external OFF)
    if(arg_REFLECTION)
        forge_check_reflection(FORGE_CXX_HAS_REFLECTION)
        if(NOT FORGE_CXX_HAS_REFLECTION)
            if(NOT FORGE_LIBRARY_CXX)
                message(FATAL_ERROR "forge_add_library(${target} REFLECTION): ${CMAKE_CXX_COMPILER_ID} "
                                    "${CMAKE_CXX_COMPILER_VERSION} has no C++26 reflection; set FORGE_LIBRARY_CXX "
                                    "to a compiler that has it (e.g. g++-16)")
            endif()
            set(external ON)
        endif()
    endif()

    if(WIN32)
        set(compile_flags "")
        if(MINGW OR external)
            set(link_flags -static) # libstdc++, libgcc and winpthread linked in
        else()
            set(link_flags "")
        endif()
    elseif(APPLE)
        set(compile_flags -fPIC -fvisibility=hidden)
        set(link_flags "-Wl,-rpath,@loader_path")
    else()
        set(compile_flags -fPIC -fvisibility=hidden)
        # Symbols of static archives stay private to the library; dependencies
        # placed next to it are found through $ORIGIN.
        set(link_flags -static-libstdc++ -Wl,--exclude-libs,ALL "-Wl,-rpath,\$ORIGIN")
    endif()

    if(NOT external)
        add_library(${target} SHARED ${sources})
        target_link_libraries(${target} PRIVATE forge::sdk ${arg_LINK})
        target_compile_features(${target} PRIVATE cxx_std_20)
        if(arg_REFLECTION)
            target_compile_features(${target} PRIVATE cxx_std_26)
            # Only the library's own sources: reflection makes compilation slower.
            set_property(SOURCE ${sources} TARGET_DIRECTORY ${target} APPEND PROPERTY COMPILE_OPTIONS -freflection)
        endif()
        target_link_options(${target} PRIVATE ${link_flags})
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
        set(library_file "$<TARGET_FILE:${target}>")
    else()
        # Built by FORGE_LIBRARY_CXX directly: each source compiled separately
        # (in parallel), then linked. Only INTERFACE dependencies (their include
        # directories, definitions and INTERFACE_SOURCES) and STATIC ones (linked
        # in whole) can be used.
        get_target_property(sdk_includes forge::abi INTERFACE_INCLUDE_DIRECTORIES)
        set(dep_flags "")
        set(dep_sources "")
        set(dep_libs "")
        set(dep_targets "")
        foreach(include IN LISTS sdk_includes)
            string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.*)>$" "\\1" include "${include}")
            if(NOT include MATCHES "^\\$<")
                list(APPEND dep_flags "-I${include}")
            endif()
        endforeach()
        foreach(dep IN LISTS arg_LINK)
            get_target_property(type ${dep} TYPE)
            if(type STREQUAL "STATIC_LIBRARY")
                list(APPEND dep_libs "$<TARGET_FILE:${dep}>")
                list(APPEND dep_targets ${dep})
            elseif(NOT type STREQUAL "INTERFACE_LIBRARY")
                message(FATAL_ERROR "forge_add_library(${target}): ${dep} is neither an INTERFACE nor a STATIC "
                                    "library; libraries built with FORGE_LIBRARY_CXX can only use those")
            endif()
            list(APPEND dep_flags
                "$<LIST:TRANSFORM,$<TARGET_PROPERTY:${dep},INTERFACE_INCLUDE_DIRECTORIES>,PREPEND,-I>"
                "$<LIST:TRANSFORM,$<TARGET_PROPERTY:${dep},INTERFACE_COMPILE_DEFINITIONS>,PREPEND,-D>")
            get_target_property(srcs ${dep} INTERFACE_SOURCES)
            if(srcs)
                list(APPEND dep_sources ${srcs})
            endif()
        endforeach()

        set(obj_dir "${CMAKE_CURRENT_BINARY_DIR}/forge_obj/${target}")
        file(MAKE_DIRECTORY "${obj_dir}")
        set(objects "")
        foreach(src IN LISTS sources dep_sources)
            get_filename_component(file "${src}" NAME)
            if(src IN_LIST sources)
                set(object "${obj_dir}/${file}.o")
                set(reflection -freflection)
            else()
                set(object "${obj_dir}/dep_${file}.o")
                set(reflection "")
            endif()
            add_custom_command(
                OUTPUT "${object}"
                COMMAND ${FORGE_LIBRARY_CXX} -std=c++26 ${reflection} -O2 ${compile_flags} ${dep_flags}
                        -MD -MF "${object}.d" -c "${src}" -o "${object}"
                DEPENDS "${src}"
                DEPFILE "${object}.d"
                COMMENT "Compiling ${target}: ${file}"
                VERBATIM
                COMMAND_EXPAND_LISTS
            )
            list(APPEND objects "${object}")
        endforeach()
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${FORGE_LIBRARY_CXX} -shared ${link_flags} ${objects} ${dep_libs} -o "${output}"
            DEPENDS ${objects} ${dep_targets}
            COMMENT "Linking ${target} with ${FORGE_LIBRARY_CXX}"
            VERBATIM
            COMMAND_EXPAND_LISTS
        )
        add_custom_target(${target} ALL DEPENDS "${output}")

        # Never built: only gives clangd compile commands for these sources.
        add_library(${target}_tooling OBJECT EXCLUDE_FROM_ALL ${sources})
        target_link_libraries(${target}_tooling PRIVATE forge::sdk ${arg_LINK})
        target_compile_features(${target}_tooling PRIVATE cxx_std_20)
        set(library_file "${output}")
    endif()

    set_target_properties(${target} PROPERTIES FORGE_LIBRARY_FILE "${output}")
    if(NOT arg_NO_BINDINGS)
        _forge_bindings_for(${target} ${target} "${library_file}" "${arg_OUTPUT_NAME}")
    endif()
endfunction()

function(forge_add_bindings target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "OUTPUT_NAME" "COMMAND;DEPENDS")
    if(NOT arg_COMMAND)
        message(FATAL_ERROR "forge_add_bindings(${target}): no COMMAND")
    endif()
    if(NOT arg_OUTPUT_NAME)
        set(arg_OUTPUT_NAME ${target})
    endif()
    file(MAKE_DIRECTORY "${FORGE_BINDINGS_DIR}")
    set(bindings "${FORGE_BINDINGS_DIR}/${arg_OUTPUT_NAME}.rs")
    # The command decides whether the file changes (write_rust_bindings keeps
    # it as is when it would not): plugins are not rebuilt for nothing.
    add_custom_target(${target} ALL
        COMMAND ${arg_COMMAND} "${bindings}"
        BYPRODUCTS "${bindings}"
        DEPENDS ${arg_DEPENDS}
        COMMENT "Generating Rust bindings ${arg_OUTPUT_NAME}.rs"
        VERBATIM
        COMMAND_EXPAND_LISTS
    )
    set_target_properties(${target} PROPERTIES FORGE_BINDINGS_TARGET ${target})
endfunction()

function(forge_add_plugin target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "MANIFEST;OUTPUT_NAME;OUTPUT_DIRECTORY" "SERVICES;CARGO_ARGS")
    if(NOT arg_MANIFEST)
        message(FATAL_ERROR "forge_add_plugin(${target}): no MANIFEST (Cargo.toml)")
    endif()
    cmake_path(ABSOLUTE_PATH arg_MANIFEST BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    if(NOT EXISTS "${arg_MANIFEST}")
        message(FATAL_ERROR "forge_add_plugin(${target}): ${arg_MANIFEST} does not exist")
    endif()
    if(NOT arg_OUTPUT_NAME)
        set(arg_OUTPUT_NAME ${target})
    endif()
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY "${FORGE_PLUGIN_DIR}")
    endif()
    file(MAKE_DIRECTORY "${arg_OUTPUT_DIRECTORY}" "${FORGE_BINDINGS_DIR}")

    if(NOT FORGE_CARGO)
        find_program(FORGE_CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin" REQUIRED)
    endif()

    # The crate's name, from [package] name = "...": its .wasm is named after it.
    file(STRINGS "${arg_MANIFEST}" name_line REGEX "^[ \t]*name[ \t]*=" LIMIT_COUNT 1)
    string(REGEX REPLACE "^[ \t]*name[ \t]*=[ \t]*\"([^\"]+)\".*" "\\1" crate "${name_line}")
    string(REPLACE "-" "_" crate "${crate}")

    cmake_path(GET arg_MANIFEST PARENT_PATH dir)
    set(target_dir "${CMAKE_BINARY_DIR}/forge/cargo")
    add_custom_target(${target} ALL
        COMMAND "${CMAKE_COMMAND}" -E env "FORGE_BINDINGS=${FORGE_BINDINGS_DIR}"
                "${FORGE_CARGO}" build --release --target wasm32-unknown-unknown
                --manifest-path "${arg_MANIFEST}" --target-dir "${target_dir}" ${arg_CARGO_ARGS}
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${target_dir}/wasm32-unknown-unknown/release/${crate}.wasm"
                "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}.wasm"
        BYPRODUCTS "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}.wasm"
        WORKING_DIRECTORY "${dir}"
        COMMENT "Building plugin ${arg_OUTPUT_NAME} (cargo)"
        VERBATIM
        USES_TERMINAL
    )
    foreach(service IN LISTS arg_SERVICES)
        get_target_property(bindings ${service} FORGE_BINDINGS_TARGET)
        if(NOT bindings)
            message(FATAL_ERROR "forge_add_plugin(${target}): ${service} has no bindings "
                                "(not made by forge_add_library or forge_add_bindings, or NO_BINDINGS)")
        endif()
        add_dependencies(${target} ${bindings})
    endforeach()
    set_target_properties(${target} PROPERTIES FORGE_PLUGIN_FILE "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}.wasm")
endfunction()
