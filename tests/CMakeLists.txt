include(CPM)
CPMAddPackage(NAME doctest GITHUB_REPOSITORY doctest/doctest VERSION 2.4.12 SYSTEM YES)

add_executable(forge-tests
    main.cpp
    service_test.cpp
    registry_test.cpp
    runtime_test.cpp
)
# wasmtime directly too: the tests write their plugins in the text format (wat2wasm).
target_link_libraries(forge-tests PRIVATE forge::forge forge_wasmtime doctest::doctest)
target_compile_features(forge-tests PRIVATE cxx_std_23)
forge_target_defaults(forge-tests)

add_test(NAME forge-tests COMMAND forge-tests --no-version)
set_tests_properties(forge-tests PROPERTIES TIMEOUT 120)
