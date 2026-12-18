# Signed packages and libraries: forge_add_signing_key() and the SIGN_KEY
# option of the other functions (see Forge.cmake, docs/signing.md).

include_guard(GLOBAL)

# forge_add_signing_key(<target> <prefix> PUBLISHER <name>): a key made by
# forge-sign keygen when it doesn't exist yet: <prefix>.key (secret) and
# <prefix>.pub. For development and CI: a release key lives outside the build
# tree, made once.
function(forge_add_signing_key target prefix)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "PUBLISHER" "")
    if(NOT arg_PUBLISHER)
        message(FATAL_ERROR "forge_add_signing_key(${target}): no PUBLISHER (who the key belongs to)")
    endif()
    cmake_path(ABSOLUTE_PATH prefix BASE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" NORMALIZE)
    _forge_sign_tool(run dep)
    cmake_path(GET prefix PARENT_PATH dir)
    add_custom_command(
        OUTPUT "${prefix}.key" "${prefix}.pub"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
        COMMAND ${run} keygen --publisher "${arg_PUBLISHER}" "${prefix}"
        # No file dependency on forge-sign: a rebuilt tool must not make a new key.
        COMMENT "Making signing key ${prefix}.key"
        VERBATIM
    )
    add_custom_target(${target} DEPENDS "${prefix}.key" "${prefix}.pub")
    if(dep)
        add_dependencies(${target} ${dep})
    endif()
    set_target_properties(${target} PROPERTIES
        FORGE_SECRET_KEY "${prefix}.key"
        FORGE_PUBLIC_KEY "${prefix}.pub")
    set_property(GLOBAL PROPERTY "FORGE_KEY_TARGET:${prefix}.key" ${target})
endfunction()

# The forge-sign command to run, and the target it depends on ("" if imported).
function(_forge_sign_tool out_run out_dep)
    if(NOT TARGET forge::sign)
        message(FATAL_ERROR "forge: signing needs forge::sign (forge-sign: build forge with FORGE_SIGNING)")
    endif()
    _forge_tool_target(forge::sign run dep)
    set(${out_run} "${run}" PARENT_SCOPE)
    set(${out_dep} "${dep}" PARENT_SCOPE)
endfunction()

# _forge_sign(<key> <what> <path> <commands var> <depends var> <targets var>):
# the commands signing <path> (<what>: sign for a package directory,
# sign-file for a file) with secret key <key>, the files they depend on, and
# the targets to build first (forge-sign, the key's forge_add_signing_key).
function(_forge_sign key what path out_commands out_depends out_targets)
    cmake_path(ABSOLUTE_PATH key BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    _forge_sign_tool(run dep)
    get_property(key_target GLOBAL PROPERTY "FORGE_KEY_TARGET:${key}")
    if(NOT key_target AND NOT EXISTS "${key}")
        message(FATAL_ERROR "forge: signing key ${key} does not exist (forge-sign keygen, or forge_add_signing_key)")
    endif()
    set(${out_commands} COMMAND ${run} ${what} "${path}" --key "${key}" PARENT_SCOPE)
    set(${out_depends} "${key}" ${dep} PARENT_SCOPE)
    set(${out_targets} ${key_target} ${dep} PARENT_SCOPE)
endfunction()
