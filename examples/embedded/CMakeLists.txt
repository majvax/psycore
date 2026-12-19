# Services linked into the application (no shared libraries), bound by reflection.
# Plugins in Rust (wasm) and, if FORGE_BACKEND_LUA, in Lua.

set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

# The application's services: services.hpp, linked in (header-only here).
# Their schema, app.forge.json (and app.lua), is what the plugins build
# against: written by the compiler from the header, nothing run.
forge_add_services(embedded_app HEADERS services.hpp LIBRARY app OUTPUT_NAME app)

add_executable(forge-example-embedded main.cpp)
target_link_libraries(forge-example-embedded PRIVATE embedded_app forge::forge)
target_compile_definitions(forge-example-embedded PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}" FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-embedded)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
forge_add_plugin(embedded_greeter TYPE wasm CARGO plugins/greeter/Cargo.toml MANIFEST plugins/greeter/forge.toml
                 SERVICES embedded_app SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
forge_add_plugin(embedded_rogue TYPE wasm CARGO plugins/rogue/Cargo.toml MANIFEST plugins/rogue/forge.toml
                 SERVICES embedded_app SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
if(FORGE_BACKEND_LUA)
    forge_add_plugin(embedded_announcer TYPE lua SOURCES plugins/announcer/main.lua MANIFEST plugins/announcer/forge.toml
                     SERVICES embedded_app SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endif()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.embedded COMMAND forge-example-embedded "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.embedded PROPERTIES TIMEOUT 60)
endif()
