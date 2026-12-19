# An installer: plugins' permissions shown to a (scripted) user, the answers
# kept in a grant file. Lua plugins only: no Rust toolchain needed.

set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-installer main.cpp)
target_link_libraries(forge-example-installer PRIVATE forge::forge)
target_compile_definitions(forge-example-installer PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}" FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-installer)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
foreach(plugin journal cloud greedy)
    forge_add_plugin(installer_${plugin} TYPE lua SOURCES plugins/${plugin}/main.lua MANIFEST plugins/${plugin}/forge.toml
                     SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endforeach()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.installer
             COMMAND forge-example-installer "${FORGE_PLUGIN_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/grants.json")
    set_tests_properties(example.installer PROPERTIES TIMEOUT 60)
endif()
