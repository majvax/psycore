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
    core/bindgen_test.cpp
    core/backend_test.cpp
    core/schema_test.cpp
    core/codec_test.cpp
    core/manifest_test.cpp
    core/structured_test.cpp
    core/signing_test.cpp
    # Plugins end to end: Lua (and WebAssembly below).
    lua/lua_test.cpp
)
target_link_libraries(forge-tests PRIVATE forge::forge doctest::doctest)
if(FORGE_BACKEND_WASM)
    # wasmtime directly too: the wasm tests write their plugins in the text format (wat2wasm).
    target_sources(forge-tests PRIVATE wasm/wasm_test.cpp)
    target_link_libraries(forge-tests PRIVATE forge_wasmtime)
endif()
forge_target_defaults(forge-tests)

add_test(NAME forge-tests COMMAND forge-tests --no-version)
set_tests_properties(forge-tests PROPERTIES TIMEOUT 120)
