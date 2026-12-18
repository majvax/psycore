# Plugin packages: the PACKAGE option of forge_add_rust_plugin and
# forge_add_lua_plugin (see Forge.cmake).

include_guard(GLOBAL)

# _forge_package(<manifest> <output directory> <dir var> <entry var>
#                <manifest copy var>): where a plugin built with manifest
# <manifest> goes. Its package is <output directory>/<plugin.id>; the
# entrypoint and the manifest's copy are paths in it. The id and the
# entrypoint are read from the manifest (forge.toml, forge.json or
# forge.yaml: the key's first occurrence); the runtime checks the rest.
function(_forge_package manifest out_dir dir_var entry_var copy_var)
    cmake_path(ABSOLUTE_PATH manifest BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    if(NOT EXISTS "${manifest}")
        message(FATAL_ERROR "forge: package manifest ${manifest} does not exist")
    endif()
    cmake_path(GET manifest FILENAME file)
    if(NOT file MATCHES "^forge\\.(toml|json|yaml)$")
        message(FATAL_ERROR "forge: a package manifest is forge.toml, forge.json or forge.yaml, not ${file}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(READ "${manifest}" text)
    foreach(key id entrypoint)
        # id = "x" (TOML), "id": "x" (JSON), id: x (YAML).
        string(REGEX MATCH "(^|\n)[ \t]*\"?${key}\"?[ \t]*[=:][ \t]*\"?([^\"\n]+)" match "${text}")
        if(NOT match)
            message(FATAL_ERROR "forge: ${manifest} has no ${key}")
        endif()
        string(STRIP "${CMAKE_MATCH_2}" value)
        set(${key} "${value}")
    endforeach()
    if(NOT id MATCHES "^[a-z0-9_-]+(\\.[a-z0-9_-]+)+$")
        message(FATAL_ERROR "forge: ${manifest}: '${id}' is not a plugin id (reverse DNS: com.example.name)")
    endif()
    set(${dir_var} "${out_dir}/${id}" PARENT_SCOPE)
    set(${entry_var} "${out_dir}/${id}/${entrypoint}" PARENT_SCOPE)
    set(${copy_var} "${out_dir}/${id}/${file}" PARENT_SCOPE)
endfunction()
