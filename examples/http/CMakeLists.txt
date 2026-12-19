# The HTTP module: a Lua plugin calls an API its manifest lists, from a task.
# The host serves that API itself on 127.0.0.1 (glaze's server), so the
# example runs offline; pass a URL to call another (an https one, listed in
# the plugin's manifest).

set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-http main.cpp)
target_link_libraries(forge-example-http PRIVATE forge::forge glaze::glaze OpenSSL::SSL OpenSSL::Crypto)
target_include_directories(forge-example-http SYSTEM PRIVATE ${forge_asio_includes})
target_compile_definitions(forge-example-http PRIVATE GLZ_ENABLE_SSL FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}"
                                                      FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-http)
target_compile_options(forge-example-http PRIVATE ${FORGE_ASIO_WARNINGS}) # after forge's warnings

forge_add_plugin(http_weather TYPE lua SOURCES plugins/weather/main.lua MANIFEST plugins/weather/forge.toml
                     SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})

if(FORGE_BUILD_TESTS)
    add_test(NAME example.http COMMAND forge-example-http)
    set_tests_properties(example.http PROPERTIES TIMEOUT 60 PASS_REGULAR_EXPRESSION "weather: 200 sunny, 21")
endif()
