# CMake helpers for projects using Forge; included by find_package(forge) and
# by forge's own build. Everything Forge builds needs C++26 static reflection
# (GCC 16: -std=c++26 -freflection), which forge::sdk passes on.
#
# Services (forge/services.cmake):
#   forge_add_services(<target> HEADERS <header>... [SOURCES <src>...] [SHARED]
#                      [LINK <dep>...] [LIBRARY <name>] [OUTPUT_NAME <name>]
#                      [OUTPUT_DIRECTORY <dir>] [SIGN_KEY <file.key>])
#       Services and their schema. HEADERS declare them: FORGE_SERVICE classes
#       and namespaces, FORGE_EVENT and FORGE_PERMISSION variables. Their
#       schema, made by the compiler with nothing run (so cross-compiling
#       works too), goes to FORGE_BINDINGS_DIR: <name>.forge.json, which Rust
#       plugins build against, and <name>.lua, Lua definitions for editors.
#       SHARED: a shared library (.dll/.so/.dylib) for Registry::load_library,
#       its sources ending with FORGE_LIBRARY(), its schema copied next to it.
#       Otherwise a static library (or, without SOURCES, an interface one) the
#       application links and binds itself. LIBRARY: the library name in the
#       schema (default: OUTPUT_NAME, default the target's).
#       Target properties: FORGE_SCHEMA_FILE, FORGE_LUA_DEFINITIONS (and
#       FORGE_LIBRARY_FILE when SHARED).
#
# Plugins (forge/plugins.cmake):
#   forge_add_plugin(<target> TYPE wasm|lua|native [MANIFEST <forge.toml>]
#                    [CARGO <Cargo.toml>] [SOURCES <file>...]
#                    [SERVICES <target>...] [OUTPUT_NAME <name>]
#                    [OUTPUT_DIRECTORY <dir>] [CARGO_ARGS <arg>...]
#                    [SIGN_KEY <file.key>])
#       A plugin. TYPE wasm: a Rust crate (CARGO) built to
#       wasm32-unknown-unknown by cargo, its forge-sdk generating
#       forge_sdk::services from the SERVICES' schemas (FORGE_SCHEMA). TYPE
#       lua: SOURCES, the entrypoint first. With MANIFEST (forge.toml, .json
#       or .yaml), a package: <dir>/<plugin.id>/ with the manifest, and the
#       module or the sources (the first as its runtime.entrypoint). Without,
#       a development-mode file: <dir>/<name>.wasm or .lua. SERVICES are
#       forge_add_services targets (their schemas are written first). TYPE
#       native: a shared library from SOURCES (C or C++, forge/native.hpp),
#       always a package (MANIFEST), named as its runtime.entrypoint.
#       SERVICES (optional) put their headers on its include path, for typed
#       calls (host::call<^^service::method>); never linked. Not sandboxed:
#       docs/native.md.
#
# Deprecated, for one release: forge_add_library (forge_add_services SHARED),
# forge_add_rust_plugin and forge_add_lua_plugin (forge_add_plugin).
#
# Signing (forge/signing.cmake, docs/signing.md; needs forge::sign):
#   SIGN_KEY <file.key> on the functions above signs what they build: a
#       package's forge.sig, a library's <file>.sig (forge-sign).
#   forge_add_signing_key(<target> <prefix> PUBLISHER <name>)
#       A key for development and CI, made when missing: <prefix>.key and
#       <prefix>.pub (target properties FORGE_SECRET_KEY, FORGE_PUBLIC_KEY).
#       Use its .key as SIGN_KEY; the host trusts its .pub.
#
# Also forge_check_reflection(<var>): whether the C++ compiler has C++26 reflection.
#
# Variables:
#   FORGE_BINDINGS_DIR   where schemas and Lua definitions go (default <build>/forge/bindings)
#   FORGE_LIBRARY_DIR    default OUTPUT_DIRECTORY of libraries (<build>/forge/libraries)
#   FORGE_PLUGIN_DIR     default OUTPUT_DIRECTORY of plugins (<build>/forge/plugins)
#   FORGE_CARGO          cargo (found on PATH or in ~/.cargo/bin)

include_guard(GLOBAL)

# The defaults of the variables above, where they aren't set: in the scope of
# the function calling it (a project that add_subdirectory()'s forge doesn't
# see the variables of forge's own directory).
macro(_forge_default_dirs)
    if(NOT FORGE_BINDINGS_DIR)
        set(FORGE_BINDINGS_DIR "${CMAKE_BINARY_DIR}/forge/bindings")
    endif()
    if(NOT FORGE_LIBRARY_DIR)
        set(FORGE_LIBRARY_DIR "${CMAKE_BINARY_DIR}/forge/libraries")
    endif()
    if(NOT FORGE_PLUGIN_DIR)
        set(FORGE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/forge/plugins")
    endif()
endmacro()
_forge_default_dirs()

include(CheckCXXSourceCompiles)

# forge_check_reflection(<var>): whether the project's C++ compiler has C++26
# static reflection (-std=c++26 -freflection), cached in <var>.
function(forge_check_reflection var)
    if(DEFINED ${var})
        return()
    endif()
    if(MSVC)
        set(${var} OFF CACHE INTERNAL "")
        return()
    endif()
    set(CMAKE_REQUIRED_FLAGS "-std=c++26 -freflection")
    set(CMAKE_REQUIRED_QUIET ON)
    check_cxx_source_compiles([[
        #include <meta>
        struct s { int x; };
        static_assert(std::meta::nonstatic_data_members_of(^^s, std::meta::access_context::unchecked()).size() == 1);
        int main() { return 0; }
    ]] ${var})
    message(STATUS "forge: C++26 reflection in ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}: ${${var}}")
endfunction()

# The target to run, and the one to depend on, for an executable that may be an
# ALIAS (forge's own build) or IMPORTED (installed package).
function(_forge_tool_target name out_run out_dep)
    get_target_property(real ${name} ALIASED_TARGET)
    if(real)
        set(${out_run} "$<TARGET_FILE:${real}>" PARENT_SCOPE)
        set(${out_dep} ${real} PARENT_SCOPE)
    else()
        set(${out_run} "$<TARGET_FILE:${name}>" PARENT_SCOPE)
        set(${out_dep} "" PARENT_SCOPE)
    endif()
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/forge/signing.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/services.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/package.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/rust.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/lua.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/native.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/plugins.cmake")
