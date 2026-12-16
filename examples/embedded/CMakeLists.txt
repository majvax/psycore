# Services linked into the application; no shared libraries, no reflection.

set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-embedded main.cpp)
target_link_libraries(forge-example-embedded PRIVATE forge::forge)
target_compile_features(forge-example-embedded PRIVATE cxx_std_23)
target_compile_definitions(forge-example-embedded PRIVATE FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-embedded)

# The application writes the bindings of its own services.
forge_add_bindings(embedded_bindings
    OUTPUT_NAME app
    COMMAND forge-example-embedded --bindings
    DEPENDS forge-example-embedded
)

forge_add_plugin(embedded_greeter MANIFEST plugins/greeter/Cargo.toml OUTPUT_NAME greeter SERVICES embedded_bindings)
forge_add_plugin(embedded_rogue MANIFEST plugins/rogue/Cargo.toml OUTPUT_NAME rogue SERVICES embedded_bindings)

if(FORGE_BUILD_TESTS)
    add_test(NAME example.embedded COMMAND forge-example-embedded "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.embedded PROPERTIES TIMEOUT 60)
endif()
