include(CPM)
CPMAddPackage(NAME doctest GITHUB_REPOSITORY doctest/doctest VERSION 2.4.12 SYSTEM YES)

add_executable(forge-tests
    main.cpp
    # The service SDK on its own: the builder, reflection (a fake host, no runtime).
    sdk/service_test.cpp
    sdk/reflection_test.cpp
    # The kernel, whatever the plugins' language: registry, events, bindings,
    # backends (a fake one, written in the test).
    core/registry_test.cpp
    core/events_test.cpp
    core/describe_test.cpp
    core/backend_test.cpp
    core/schema_test.cpp
    core/codec_test.cpp
    core/manifest_test.cpp
    core/structured_test.cpp
    core/signing_test.cpp
    core/archive_test.cpp
    # Plugins end to end: Lua (and WebAssembly below).
    lua/lua_test.cpp
    # Native plugins: a shared library made with forge/native.hpp.
    native/native_test.cpp
    # Modules: their rules always; the modules themselves when built.
    modules/http_test.cpp
    modules/imgui_test.cpp
)
target_link_libraries(forge-tests PRIVATE forge::forge doctest::doctest)
if(FORGE_BACKEND_WASM)
    # wasmtime directly too: the wasm tests write their plugins in the text format (wat2wasm).
    target_sources(forge-tests PRIVATE wasm/wasm_test.cpp)
    target_link_libraries(forge-tests PRIVATE forge_wasmtime)
endif()
if(FORGE_MODULE_HTTP)
    # A local server for the module to reach: glaze's, as the module's client.
    target_link_libraries(forge-tests PRIVATE glaze::glaze OpenSSL::SSL OpenSSL::Crypto)
    target_include_directories(forge-tests SYSTEM PRIVATE ${forge_asio_includes})
    target_compile_definitions(forge-tests PRIVATE GLZ_ENABLE_SSL)
    set_property(SOURCE modules/http_test.cpp APPEND PROPERTY COMPILE_OPTIONS "${FORGE_ASIO_WARNINGS}")
endif()
if(FORGE_MODULE_IMGUI)
    target_link_libraries(forge-tests PRIVATE forge::module_imgui)
endif()
if(FORGE_BACKEND_NATIVE)
    # The plugin links nothing of forge: forge::sdk for its headers only.
    add_library(forge-test-native-probe MODULE native/probe_plugin.cpp)
    target_link_libraries(forge-test-native-probe PRIVATE forge::sdk)
    set_target_properties(forge-test-native-probe PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden)
    forge_target_defaults(forge-test-native-probe)
    add_dependencies(forge-tests forge-test-native-probe)
    target_compile_definitions(forge-tests PRIVATE
        "FORGE_TEST_NATIVE_PROBE=\"$<TARGET_FILE:forge-test-native-probe>\"")
endif()
forge_target_defaults(forge-tests)

add_test(NAME forge-tests COMMAND forge-tests --no-version)
set_tests_properties(forge-tests PROPERTIES TIMEOUT 120)

# forge-sdk's build script (Rust bindings from schemas): its own tests, when
# a Rust toolchain is there.
find_program(FORGE_RUSTC rustc HINTS "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
if(FORGE_RUSTC)
    set(build_rs "${PROJECT_SOURCE_DIR}/sdk/rust/forge-sdk/build.rs")
    set(build_rs_tests "${CMAKE_CURRENT_BINARY_DIR}/forge-sdk-build-rs-tests${CMAKE_EXECUTABLE_SUFFIX}")
    add_custom_command(
        OUTPUT "${build_rs_tests}"
        COMMAND "${FORGE_RUSTC}" --edition 2024 --test -o "${build_rs_tests}" "${build_rs}"
        DEPENDS "${build_rs}"
        COMMENT "Building the tests of forge-sdk's build script"
        VERBATIM
    )
    add_custom_target(forge-sdk-build-tests ALL DEPENDS "${build_rs_tests}")
    add_test(NAME forge-sdk.build COMMAND "${build_rs_tests}")
endif()

# Schemas are the same cross-compiled (tests/cross): with a MinGW-w64 GCC 16,
# when there is one (32-bit Windows objects against the native ones).
find_program(FORGE_CROSS_CXX NAMES i686-w64-mingw32-g++ x86_64-w64-mingw32-g++)
if(FORGE_CROSS_CXX AND NOT WIN32)
    add_test(NAME schema.cross
             COMMAND "${CMAKE_COMMAND}" "-DFORGE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                     "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/cross" "-DCROSS_CXX=${FORGE_CROSS_CXX}"
                     "-DGENERATOR=${CMAKE_GENERATOR}" -P "${PROJECT_SOURCE_DIR}/tests/cross/compare.cmake")
    set_tests_properties(schema.cross PROPERTIES TIMEOUT 600 LABELS slow)
endif()
