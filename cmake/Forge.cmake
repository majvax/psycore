# CMake helpers for projects using Forge; included by find_package(forge) and
# by forge's own build. Everything Forge builds needs C++26 static reflection
# (GCC 16: -std=c++26 -freflection), which forge::sdk passes on.
#
# Services (forge/libraries.cmake):
#   forge_add_library(<target> SOURCES <src>... [LINK <dep>...]
#                     [OUTPUT_NAME <name>] [OUTPUT_DIRECTORY <dir>] [NO_BINDINGS]
#                     [SIGN_KEY <file.key>])
#       A shared library of services (.dll/.so/.dylib), loaded at run time with
#       Registry::load_library; its sources end with FORGE_LIBRARY(). Unless
#       NO_BINDINGS, forge-bindgen writes what plugins build against into
#       FORGE_BINDINGS_DIR: <name>.rs (Rust) and <name>.lua (Lua).
#
# Rust plugins, compiled to WebAssembly (forge/rust.cmake):
#   forge_add_rust_bindings(<target> COMMAND <cmd>... [OUTPUT_NAME <name>] [DEPENDS <dep>...])
#       Rust bindings written by a command of yours, typically your application
#       calling forge::write_rust_bindings for the services linked into it. The
#       command gets the output path (FORGE_BINDINGS_DIR/<name>.rs) as its last
#       argument.
#   forge_add_rust_plugin(<target> MANIFEST <Cargo.toml> [PACKAGE <forge.toml>]
#                         [SERVICES <target>...] [OUTPUT_NAME <name>]
#                         [OUTPUT_DIRECTORY <dir>] [CARGO_ARGS <arg>...]
#                         [SIGN_KEY <file.key>])
#       A Rust plugin built to wasm32-unknown-unknown with cargo. With PACKAGE
#       (its manifest: forge.toml, .json or .yaml), a package: <dir>/<plugin.id>/
#       with the manifest and the module as its runtime.entrypoint. Without, a
#       development-mode file: <dir>/<name>.wasm. SERVICES are forge_add_library
#       / forge_add_rust_bindings targets whose bindings it uses (built first);
#       the forge-sdk crate finds them through FORGE_BINDINGS.
#
# Lua plugins (forge/lua.cmake):
#   forge_add_lua_definitions(<target> COMMAND <cmd>... [OUTPUT_NAME <name>] [DEPENDS <dep>...])
#       Lua definitions (for lua-language-server) written by a command of yours,
#       typically your application calling forge::write_lua_definitions. The
#       command gets the output path (FORGE_BINDINGS_DIR/<name>.lua) as its last
#       argument.
#   forge_add_lua_plugin(<target> SOURCE <file.lua> [PACKAGE <forge.toml>]
#                        [OUTPUT_NAME <name>] [OUTPUT_DIRECTORY <dir>] [SIGN_KEY <file.key>])
#       A Lua plugin. With PACKAGE, a package: <dir>/<plugin.id>/ with the
#       manifest and the source as its runtime.entrypoint. Without, a
#       development-mode file: <dir>/<name>.lua (name: the source's stem).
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
#   FORGE_BINDINGS_DIR   where bindings go (default <build>/forge/bindings)
#   FORGE_LIBRARY_DIR    default OUTPUT_DIRECTORY of libraries (<build>/forge/libraries)
#   FORGE_PLUGIN_DIR     default OUTPUT_DIRECTORY of plugins (<build>/forge/plugins)
#   FORGE_CARGO          cargo (found on PATH or in ~/.cargo/bin)

include_guard(GLOBAL)

if(NOT DEFINED FORGE_BINDINGS_DIR)
    set(FORGE_BINDINGS_DIR "${CMAKE_BINARY_DIR}/forge/bindings")
endif()
if(NOT DEFINED FORGE_LIBRARY_DIR)
    set(FORGE_LIBRARY_DIR "${CMAKE_BINARY_DIR}/forge/libraries")
endif()
if(NOT DEFINED FORGE_PLUGIN_DIR)
    set(FORGE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/forge/plugins")
endif()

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

# A target running `command <output>`, where the command itself leaves
# <output> unchanged when it would not change (so that plugins are not rebuilt
# for nothing). Records it as a bindings target (FORGE_BINDINGS_TARGET).
function(_forge_generated target output what command depends)
    file(MAKE_DIRECTORY "${FORGE_BINDINGS_DIR}")
    add_custom_target(${target} ALL
        COMMAND ${command} "${output}"
        BYPRODUCTS "${output}"
        DEPENDS ${depends}
        COMMENT "Generating ${what}"
        VERBATIM
        COMMAND_EXPAND_LISTS
    )
    set_target_properties(${target} PROPERTIES FORGE_BINDINGS_TARGET ${target})
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/forge/signing.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/libraries.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/package.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/rust.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/forge/lua.cmake")
