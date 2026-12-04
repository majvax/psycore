cmake_minimum_required(VERSION 3.28)

project(Forge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# build/compile_commands.json for clangd (see .clangd).
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(FORGE_LIBRARY_OUTPUT "${CMAKE_BINARY_DIR}/library")
set(FORGE_PLUGIN_OUTPUT "${CMAKE_BINARY_DIR}/plugin")
set(FORGE_BINDINGS "${CMAKE_BINARY_DIR}/bindings")
file(MAKE_DIRECTORY "${FORGE_LIBRARY_OUTPUT}" "${FORGE_PLUGIN_OUTPUT}" "${FORGE_BINDINGS}")

# ---------------------------------------------------------------- wasmtime

include(Dependencies.cmake)

# ---------------------------------------------------------------- host + tools

# Library loading and binding generation, shared by the host and forge-bindgen.
add_library(forge_core STATIC
    src/registry.cpp
    src/bindgen.cpp
)
target_include_directories(forge_core PUBLIC src sdk)
target_link_libraries(forge_core PUBLIC ${CMAKE_DL_LIBS})

add_executable(Forge
    src/main.cpp
    src/plugin_host.cpp
)
target_include_directories(Forge PRIVATE "${wasmtime_SOURCE_DIR}/crates/c-api/include")
target_link_libraries(Forge PRIVATE forge_core wasmtime)
target_compile_definitions(Forge PRIVATE
    FORGE_LIBRARY_DIR="${FORGE_LIBRARY_OUTPUT}"
    FORGE_PLUGIN_DIR="${FORGE_PLUGIN_OUTPUT}"
)

# forge-bindgen [-o out.rs] <library|dir>...: typed Rust bindings for libraries.
add_executable(forge-bindgen src/bindgen_main.cpp)
target_link_libraries(forge-bindgen PRIVATE forge_core)

# ---------------------------------------------------------------- libraries (C++26 reflection)
#
# Libraries need a compiler with C++26 reflection. Either the project compiler
# supports -freflection, or point FORGE_LIBRARY_CXX at one (e.g. g++-16-isolated).
# They only share the C ABI with the host, so the compilers may differ.

set(FORGE_LIBRARY_CXX "" CACHE STRING "Reflection-capable C++ compiler for Forge libraries")

include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-freflection FORGE_HAS_REFLECTION)

set(FORGE_SDK_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/forge_abi.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp/forgelibsdk.hpp"
)
set(FORGE_BINDING_TARGETS "")

# forge_add_library(<name> <sources>...): builds <name>.so/.dll from sources
# under library/<name>/, then generates its Rust bindings (bindings/<name>.rs).
# Dependencies go after LINK. With FORGE_LIBRARY_CXX the library is compiled by
# that compiler directly, so only header-only (INTERFACE) dependencies can be
# used: their include directories and definitions are passed on the command line.
function(forge_add_library name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "LINK")
    set(ARGN ${arg_UNPARSED_ARGUMENTS})
    list(TRANSFORM ARGN PREPEND "library/${name}/")
    set(output "${FORGE_LIBRARY_OUTPUT}/${name}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    # PE/COFF (Windows) has no PIC or ELF visibility: exports are __declspec(dllexport).
    # Linux: $ORIGIN rpath so dependencies placed next to the library are found
    # (Windows gets the same from LoadLibraryExW in the host).
    if(WIN32)
        set(pic_flags "")
    else()
        set(pic_flags -fPIC -fvisibility=hidden "-Wl,-rpath,\$ORIGIN")
    endif()
    if(FORGE_LIBRARY_CXX)
        list(TRANSFORM ARGN PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" OUTPUT_VARIABLE sources)
        file(GLOB headers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/library/${name}/*.hpp")
        set(dep_flags "")
        foreach(dep IN LISTS arg_LINK)
            get_target_property(type ${dep} TYPE)
            if(NOT type STREQUAL "INTERFACE_LIBRARY")
                message(FATAL_ERROR "forge_add_library(${name}): ${dep} is not header-only; "
                                    "FORGE_LIBRARY_CXX builds can only use header-only dependencies")
            endif()
            list(APPEND dep_flags
                "$<LIST:TRANSFORM,$<TARGET_PROPERTY:${dep},INTERFACE_INCLUDE_DIRECTORIES>,PREPEND,-I>"
                "$<LIST:TRANSFORM,$<TARGET_PROPERTY:${dep},INTERFACE_COMPILE_DEFINITIONS>,PREPEND,-D>")
        endforeach()
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${FORGE_LIBRARY_CXX} -std=c++26 -freflection -O2 -shared ${pic_flags}
                    -static-libstdc++ -static-libgcc
                    "-I${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp" ${dep_flags} ${sources} -o "${output}"
            DEPENDS ${sources} ${headers} ${FORGE_SDK_HEADERS}
            COMMENT "Building library ${name} with ${FORGE_LIBRARY_CXX}"
            VERBATIM
            COMMAND_EXPAND_LISTS
        )
        add_custom_target(library_${name} ALL DEPENDS "${output}")

        # Never built: only gives clangd compile commands for these sources.
        add_library(library_${name}_clangd OBJECT EXCLUDE_FROM_ALL ${ARGN})
        target_include_directories(library_${name}_clangd PRIVATE sdk/cpp)
        target_link_libraries(library_${name}_clangd PRIVATE ${arg_LINK})
    else()
        add_library(library_${name} SHARED ${ARGN})
        target_include_directories(library_${name} PRIVATE sdk/cpp)
        target_compile_options(library_${name} PRIVATE -freflection)
        target_link_libraries(library_${name} PRIVATE ${arg_LINK})
        if(MINGW)
            # Self-contained DLL: no libstdc++-6.dll / libgcc_s to ship or find.
            target_link_options(library_${name} PRIVATE -static-libstdc++ -static-libgcc)
        endif()
        set_target_properties(library_${name} PROPERTIES
            OUTPUT_NAME "${name}"
            PREFIX ""
            CXX_VISIBILITY_PRESET hidden
            BUILD_RPATH "\$ORIGIN"
            INSTALL_RPATH "\$ORIGIN"
            LIBRARY_OUTPUT_DIRECTORY "${FORGE_LIBRARY_OUTPUT}"
            RUNTIME_OUTPUT_DIRECTORY "${FORGE_LIBRARY_OUTPUT}"
        )
    endif()

    set(bindings "${FORGE_BINDINGS}/${name}.rs")
    add_custom_command(
        OUTPUT "${bindings}"
        COMMAND forge-bindgen -o "${bindings}" "${output}"
        DEPENDS forge-bindgen library_${name} "${output}"
        COMMENT "Generating Rust bindings for ${name}"
        VERBATIM
    )
    add_custom_target(bindings_${name} ALL DEPENDS "${bindings}")
    set(FORGE_BINDING_TARGETS ${FORGE_BINDING_TARGETS} bindings_${name} PARENT_SCOPE)
endfunction()

if(FORGE_LIBRARY_CXX OR FORGE_HAS_REFLECTION)
    forge_add_library(log main.cpp LINK spdlog::spdlog_header_only)
    forge_add_library(store library.cpp kv.cpp counter.cpp)
else()
    message(WARNING "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} lacks C++26 reflection: "
                    "Forge libraries will not be built. Set FORGE_LIBRARY_CXX to a compiler that has it.")
endif()

# ---------------------------------------------------------------- bindings + plugins (Rust -> wasm)

find_program(CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)

function(forge_add_plugin name)
    set(dir "${CMAKE_CURRENT_SOURCE_DIR}/plugin/${name}")
    set(target_dir "${CMAKE_BINARY_DIR}/cargo")
    string(REPLACE "-" "_" crate "forge-${name}")
    add_custom_target(plugin_${name} ALL
        COMMAND "${CMAKE_COMMAND}" -E env "FORGE_BINDINGS=${FORGE_BINDINGS}"
                "${CARGO}" build --release --target wasm32-unknown-unknown
                --manifest-path "${dir}/Cargo.toml" --target-dir "${target_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy
                "${target_dir}/wasm32-unknown-unknown/release/${crate}.wasm"
                "${FORGE_PLUGIN_OUTPUT}/${name}.wasm"
        WORKING_DIRECTORY "${dir}"
        COMMENT "Building plugin ${name}"
        VERBATIM
    )
    if(FORGE_BINDING_TARGETS)
        add_dependencies(plugin_${name} ${FORGE_BINDING_TARGETS})
    endif()
endfunction()

forge_add_plugin(test)
forge_add_plugin(notes)
