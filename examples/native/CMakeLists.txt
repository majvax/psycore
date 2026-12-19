# Native plugins: shared libraries in C++ (forge/native.hpp) and C
# (forge/native.h), in signed packages. Not sandboxed: docs/native.md.

include(CheckLanguage)
check_language(C)

set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

forge_add_services(native_world HEADERS world.hpp LIBRARY world OUTPUT_NAME world)

add_executable(forge-example-native main.cpp)
target_link_libraries(forge-example-native PRIVATE native_world forge::forge)
target_compile_definitions(forge-example-native PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}"
                           FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-native)

# SERVICES: world.hpp on its include path, for typed calls (never linked).
forge_add_plugin(native_particles TYPE native SOURCES plugins/particles/particles.cpp
                 MANIFEST plugins/particles/forge.toml SERVICES native_world SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
forge_target_defaults(native_particles)
add_dependencies(forge-example-native native_particles)

if(CMAKE_C_COMPILER)
    enable_language(C)
    forge_add_plugin(native_hello_c TYPE native SOURCES plugins/hello_c/hello.c
                     MANIFEST plugins/hello_c/forge.toml SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
    set_target_properties(native_hello_c PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    add_dependencies(forge-example-native native_hello_c)
else()
    message(STATUS "forge: no C compiler, skipping examples/native's C plugin")
endif()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.native COMMAND forge-example-native "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.native PROPERTIES TIMEOUT 60)
endif()
