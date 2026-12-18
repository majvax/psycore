# Services linked into the application (no shared libraries), bound by reflection.
# Plugins in Rust (wasm) and, if FORGE_BACKEND_LUA, in Lua.

set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-embedded main.cpp)
target_link_libraries(forge-example-embedded PRIVATE forge::forge)
target_compile_definitions(forge-example-embedded PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}" FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-embedded)

# The application writes the bindings of its own services.
forge_add_rust_bindings(embedded_bindings
    OUTPUT_NAME app
    COMMAND forge-example-embedded --rust-bindings
    DEPENDS forge-example-embedded
)

# ...and the definitions Lua plugins (and their editors) read.
forge_add_lua_definitions(embedded_lua_definitions
    OUTPUT_NAME app
    COMMAND forge-example-embedded --lua-definitions
    DEPENDS forge-example-embedded
)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
forge_add_rust_plugin(embedded_greeter MANIFEST plugins/greeter/Cargo.toml PACKAGE plugins/greeter/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY}
                      SERVICES embedded_bindings)
forge_add_rust_plugin(embedded_rogue MANIFEST plugins/rogue/Cargo.toml PACKAGE plugins/rogue/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY}
                      SERVICES embedded_bindings)
if(FORGE_BACKEND_LUA)
    forge_add_lua_plugin(embedded_announcer SOURCE plugins/announcer/main.lua PACKAGE plugins/announcer/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endif()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.embedded COMMAND forge-example-embedded "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.embedded PROPERTIES TIMEOUT 60)
endif()
