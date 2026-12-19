# Rust plugins, compiled to WebAssembly: forge_add_plugin(TYPE wasm), and
# forge_add_rust_plugin(), its old name (see Forge.cmake).

include_guard(GLOBAL)

# The schemas of `services` (forge_add_services targets) as a FORGE_SCHEMA
# path list, and the targets writing them.
function(_forge_service_schemas who services out_list out_targets)
    set(files "")
    set(targets "")
    foreach(service IN LISTS services)
        if(NOT TARGET ${service})
            message(FATAL_ERROR "${who}: SERVICES ${service} is not a target")
        endif()
        get_target_property(schema ${service} FORGE_SCHEMA_FILE)
        get_target_property(schema_target ${service} FORGE_SCHEMA_TARGET)
        if(NOT schema)
            message(FATAL_ERROR "${who}: ${service} has no schema (not made by forge_add_services)")
        endif()
        list(APPEND files "${schema}")
        list(APPEND targets ${schema_target})
    endforeach()
    if(CMAKE_HOST_WIN32)
        list(JOIN files "$<SEMICOLON>" path)
    else()
        list(JOIN files ":" path)
    endif()
    set(${out_list} "${path}" PARENT_SCOPE)
    set(${out_targets} ${targets} PARENT_SCOPE)
endfunction()

# Deprecated: forge_add_plugin(<target> TYPE wasm CARGO <Cargo.toml> MANIFEST <forge.toml> ...).
function(forge_add_rust_plugin target)
    message(DEPRECATION "forge_add_rust_plugin(${target}) is deprecated: use forge_add_plugin(${target} TYPE wasm "
                        "CARGO <Cargo.toml> MANIFEST <forge.toml> ...)")
    _forge_cargo_plugin(${target} ${ARGN})
endfunction()

function(_forge_cargo_plugin target)
    _forge_default_dirs()
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "MANIFEST;PACKAGE;OUTPUT_NAME;OUTPUT_DIRECTORY;SIGN_KEY" "SERVICES;CARGO_ARGS")
    if(NOT arg_MANIFEST)
        message(FATAL_ERROR "forge_add_plugin(${target}): no CARGO (Cargo.toml)")
    endif()
    cmake_path(ABSOLUTE_PATH arg_MANIFEST BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    if(NOT EXISTS "${arg_MANIFEST}")
        message(FATAL_ERROR "forge_add_rust_plugin(${target}): ${arg_MANIFEST} does not exist")
    endif()
    if(NOT arg_OUTPUT_NAME)
        set(arg_OUTPUT_NAME ${target})
    endif()
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY "${FORGE_PLUGIN_DIR}")
    endif()
    file(MAKE_DIRECTORY "${arg_OUTPUT_DIRECTORY}")
    _forge_service_schemas("forge_add_plugin(${target})" "${arg_SERVICES}" schemas schema_targets)
    # Where the module goes: a package's entrypoint, or a development-mode file.
    set(output "${arg_OUTPUT_DIRECTORY}/${arg_OUTPUT_NAME}.wasm")
    set(package_commands "")
    if(arg_PACKAGE)
        _forge_package("${arg_PACKAGE}" "${arg_OUTPUT_DIRECTORY}" package output manifest_copy)
        cmake_path(ABSOLUTE_PATH arg_PACKAGE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        cmake_path(GET output PARENT_PATH output_dir)
        set(package_commands
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${arg_PACKAGE}" "${manifest_copy}")
    endif()

    if(NOT FORGE_CARGO)
        find_program(FORGE_CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin" REQUIRED)
    endif()

    # The crate's name, from [package] name = "...": its .wasm is named after it.
    file(STRINGS "${arg_MANIFEST}" name_line REGEX "^[ \t]*name[ \t]*=" LIMIT_COUNT 1)
    string(REGEX REPLACE "^[ \t]*name[ \t]*=[ \t]*\"([^\"]+)\".*" "\\1" crate "${name_line}")
    string(REPLACE "-" "_" crate "${crate}")

    # Signed last, once every file is in the package.
    set(sign_commands "")
    set(sign_targets "")
    set(signature "")
    if(arg_SIGN_KEY)
        if(NOT arg_PACKAGE)
            message(FATAL_ERROR "forge_add_rust_plugin(${target}): SIGN_KEY signs a package: it needs PACKAGE")
        endif()
        _forge_sign("${arg_SIGN_KEY}" sign "${package}" sign_commands sign_depends sign_targets)
        set(signature "${package}/forge.sig")
    endif()

    cmake_path(GET arg_MANIFEST PARENT_PATH dir)
    set(target_dir "${CMAKE_BINARY_DIR}/forge/cargo")
    add_custom_target(${target} ALL
        COMMAND "${CMAKE_COMMAND}" -E env "FORGE_SCHEMA=${schemas}"
                "${FORGE_CARGO}" build --release --target wasm32-unknown-unknown
                --manifest-path "${arg_MANIFEST}" --target-dir "${target_dir}" ${arg_CARGO_ARGS}
        ${package_commands}
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${target_dir}/wasm32-unknown-unknown/release/${crate}.wasm" "${output}"
        ${sign_commands}
        BYPRODUCTS "${output}" ${manifest_copy} ${signature}
        WORKING_DIRECTORY "${dir}"
        COMMENT "Building plugin ${arg_OUTPUT_NAME} (cargo)"
        VERBATIM
        USES_TERMINAL
    )
    if(sign_targets)
        add_dependencies(${target} ${sign_targets})
    endif()
    if(schema_targets)
        add_dependencies(${target} ${schema_targets})
    endif()
    set_target_properties(${target} PROPERTIES FORGE_PLUGIN_FILE "${output}")
    if(arg_PACKAGE)
        set_target_properties(${target} PROPERTIES FORGE_PLUGIN_PACKAGE "${package}")
    endif()
endfunction()
