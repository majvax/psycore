# Provides FORGE_LUA_SOURCE_DIR: the Lua 5.4 sources the runtime compiles into
# itself (src/backends/lua/vm/vm.cpp), from (first match wins)
#   1. FORGE_LUA_SOURCE_DIR: a Lua source tree you provide (lapi.c, lua.h... in
#      it or in its src/ directory),
#   2. the official repository (github.com/lua/lua), tag v${FORGE_LUA_VERSION}.
#
# Lua is compiled as C++ inside a namespace, never as a separate library: its
# errors are C++ exceptions (destructors run), and its symbols cannot clash
# with a Lua your application links itself. Only the core and the safe
# standard libraries are compiled: no io, os, package or debug.

set(FORGE_LUA_VERSION "5.4.8" CACHE STRING "Lua version compiled into the runtime (5.4.x)")
set(FORGE_LUA_SOURCE_DIR "" CACHE PATH "Lua sources to use instead of downloading them")

if(NOT FORGE_LUA_SOURCE_DIR)
    include(CPM)
    CPMAddPackage(
        NAME forge_lua
        GITHUB_REPOSITORY lua/lua
        GIT_TAG "v${FORGE_LUA_VERSION}"
        GIT_SHALLOW TRUE
        DOWNLOAD_ONLY YES
    )
    set(forge_lua_dir "${forge_lua_SOURCE_DIR}")
else()
    set(forge_lua_dir "${FORGE_LUA_SOURCE_DIR}")
endif()

# Release tarballs keep the sources in src/, the repository at its root.
if(EXISTS "${forge_lua_dir}/src/lapi.c")
    set(forge_lua_dir "${forge_lua_dir}/src")
endif()
if(NOT EXISTS "${forge_lua_dir}/lapi.c" OR NOT EXISTS "${forge_lua_dir}/lua.h")
    message(FATAL_ERROR "forge: no Lua sources in ${forge_lua_dir} (set FORGE_LUA_SOURCE_DIR, or FORGE_BACKEND_LUA=OFF)")
endif()
file(STRINGS "${forge_lua_dir}/lua.h" forge_lua_version_line REGEX "^#define LUA_VERSION_MINOR")
if(NOT forge_lua_version_line MATCHES "\"4\"")
    message(FATAL_ERROR "forge: the Lua sources in ${forge_lua_dir} are not Lua 5.4")
endif()

set(FORGE_LUA_INCLUDE_DIR "${forge_lua_dir}" CACHE INTERNAL "")
message(STATUS "forge: Lua plugins with the Lua sources in ${forge_lua_dir}")
