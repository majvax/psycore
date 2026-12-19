# Lua plugins: a host scripted in Lua, with no Rust toolchain needed. The host
# binds its services with C++26 reflection (forge::bind).


set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

# The game's services (game.hpp), and their definitions for lua-language-server
# (bindings/game.lua: see plugins/.luarc.json), written by the compiler.
forge_add_services(lua_game HEADERS game.hpp LIBRARY game OUTPUT_NAME game)

add_executable(forge-example-lua main.cpp)
target_link_libraries(forge-example-lua PRIVATE lua_game forge::forge)
target_compile_definitions(forge-example-lua PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}" FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-lua)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
foreach(plugin quests loot sloppy)
    forge_add_plugin(lua_${plugin} TYPE lua SOURCES plugins/${plugin}/main.lua MANIFEST plugins/${plugin}/forge.toml
                     SERVICES lua_game SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endforeach()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.lua COMMAND forge-example-lua "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.lua PROPERTIES TIMEOUT 60)
endif()
