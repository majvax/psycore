# Lua plugins: a host scripted in Lua, with no Rust toolchain needed. The host
# binds its services with C++26 reflection (forge::bind).


set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-lua main.cpp)
target_link_libraries(forge-example-lua PRIVATE forge::forge)
target_compile_definitions(forge-example-lua PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}" FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")
forge_target_defaults(forge-example-lua)

# Definitions of the game's services for lua-language-server (see plugins/.luarc.json).
forge_add_lua_definitions(lua_game_definitions
    OUTPUT_NAME game
    COMMAND forge-example-lua --lua-definitions
    DEPENDS forge-example-lua
)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
foreach(plugin quests loot sloppy)
    forge_add_lua_plugin(lua_${plugin} SOURCE plugins/${plugin}/main.lua PACKAGE plugins/${plugin}/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endforeach()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.lua COMMAND forge-example-lua "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.lua PROPERTIES TIMEOUT 60)
endif()
