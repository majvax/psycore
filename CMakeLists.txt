cmake_minimum_required(VERSION 3.25)

project(forge
    VERSION 0.1.0
    DESCRIPTION "A sandboxed WebAssembly plugin system for C++ applications"
    HOMEPAGE_URL "https://github.com/majvax/psycore"
    LANGUAGES CXX
)

# ---------------------------------------------------------------- options
#
# Everything is configurable from the cache (cmake -D..., CMakePresets.json, or
# set() before add_subdirectory / FetchContent_MakeAvailable / CPMAddPackage).

option(FORGE_BUILD_RUNTIME "Build the plugin runtime (forge::forge; needs wasmtime and cargo)" ON)
option(FORGE_SHARED_LIBRARIES "Let the runtime load services from shared libraries (.dll/.so/.dylib). \
OFF: services can only be linked into the application, and no native code is ever loaded at run time" ON)
option(FORGE_BUILD_BINDGEN "Build forge-bindgen (Rust bindings from shared libraries)" ${FORGE_SHARED_LIBRARIES})
option(FORGE_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_INSTALL "Generate install rules and a CMake package" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (forge's own targets)" OFF)
option(FORGE_CLANG_TIDY "Run clang-tidy while compiling forge's own targets" OFF)
option(FORGE_SANITIZERS "Build forge's own targets with AddressSanitizer and UBSan (GCC/Clang, not MinGW)" OFF)

set(FORGE_LIBRARY_CXX "" CACHE STRING
    "Reflection-capable C++ compiler for forge_add_library(... REFLECTION) when the project compiler has none")

if(FORGE_BUILD_BINDGEN AND NOT FORGE_SHARED_LIBRARIES)
    message(FATAL_ERROR "FORGE_BUILD_BINDGEN needs FORGE_SHARED_LIBRARIES (it loads shared libraries)")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GNUInstallDirs)
include(ForgeWarnings)

if(PROJECT_IS_TOP_LEVEL)
    # build/<preset>/compile_commands.json for clangd (see .clangd).
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

# ---------------------------------------------------------------- headers
#
# forge::abi  the C ABI (C99), for native libraries in any language.
# forge::sdk  the C++ service SDK (C++20; C++26 reflection optional).

configure_file(cmake/version.hpp.in "${PROJECT_BINARY_DIR}/include/forge/version.hpp" @ONLY)

add_library(forge_abi INTERFACE)
add_library(forge::abi ALIAS forge_abi)
target_include_directories(forge_abi INTERFACE
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
set_target_properties(forge_abi PROPERTIES EXPORT_NAME abi)

add_library(forge_sdk INTERFACE)
add_library(forge::sdk ALIAS forge_sdk)
target_link_libraries(forge_sdk INTERFACE forge::abi)
target_compile_features(forge_sdk INTERFACE cxx_std_20)
set_target_properties(forge_sdk PROPERTIES EXPORT_NAME sdk)

# ---------------------------------------------------------------- runtime

if(FORGE_BUILD_RUNTIME)
    include(ForgeDependencies)

    add_library(forge STATIC
        src/bindgen.cpp
        src/events.cpp
        src/log.cpp
        src/plugin.cpp
        src/registry.cpp
        src/runtime.cpp
    )
    add_library(forge::forge ALIAS forge)
    if(FORGE_SHARED_LIBRARIES)
        if(WIN32)
            target_sources(forge PRIVATE src/platform/shared_library_windows.cpp)
        else()
            target_sources(forge PRIVATE src/platform/shared_library_posix.cpp)
            target_link_libraries(forge PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endif()
    target_link_libraries(forge
        PUBLIC forge::sdk
        PRIVATE "$<BUILD_INTERFACE:forge_wasmtime>" "$<INSTALL_INTERFACE:forge::wasmtime>"
    )
    target_include_directories(forge PRIVATE src)
    target_compile_features(forge PUBLIC cxx_std_20)
    set_target_properties(forge PROPERTIES
        EXPORT_NAME forge
        POSITION_INDEPENDENT_CODE ON
    )
    forge_target_defaults(forge)
endif()

# ---------------------------------------------------------------- tools

if(FORGE_BUILD_RUNTIME AND FORGE_BUILD_BINDGEN)
    add_executable(forge-bindgen tools/forge-bindgen/main.cpp)
    add_executable(forge::bindgen ALIAS forge-bindgen)
    target_link_libraries(forge-bindgen PRIVATE forge::forge)
    target_compile_features(forge-bindgen PRIVATE cxx_std_23) # <print>
    set_target_properties(forge-bindgen PROPERTIES EXPORT_NAME bindgen)
    if(MINGW)
        # Self-contained: no libstdc++/libgcc/libwinpthread DLLs to ship or find.
        target_link_options(forge-bindgen PRIVATE -static)
    endif()
    forge_target_defaults(forge-bindgen)
endif()

# forge_add_library(), forge_add_plugin(), forge_add_bindings().
include(Forge)

# ---------------------------------------------------------------- formatting
#
# cmake --build <dir> --target format        rewrite sources with clang-format
# cmake --build <dir> --target format-check  fail if any source is not formatted

if(PROJECT_IS_TOP_LEVEL)
    find_program(FORGE_CLANG_FORMAT_EXE NAMES clang-format
        PATHS "$ENV{LOCALAPPDATA}/Kiln/packages/clang-format/venv/Scripts") # also where kiln installs it
    if(FORGE_CLANG_FORMAT_EXE)
        file(GLOB_RECURSE forge_format_sources CONFIGURE_DEPENDS
            include/*.h include/*.hpp src/*.cpp src/*.hpp tools/*.cpp tests/*.cpp examples/*.cpp examples/*.hpp)
        add_custom_target(format
            COMMAND "${FORGE_CLANG_FORMAT_EXE}" -i ${forge_format_sources}
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" COMMENT "clang-format" VERBATIM)
        add_custom_target(format-check
            COMMAND "${FORGE_CLANG_FORMAT_EXE}" --dry-run --Werror ${forge_format_sources}
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" COMMENT "clang-format (check)" VERBATIM)
    endif()
endif()

# ---------------------------------------------------------------- examples, tests

if(FORGE_BUILD_TESTS)
    enable_testing() # before the examples: they add tests too
endif()

if(FORGE_BUILD_EXAMPLES)
    if(NOT FORGE_BUILD_RUNTIME)
        message(FATAL_ERROR "FORGE_BUILD_EXAMPLES needs FORGE_BUILD_RUNTIME")
    endif()
    add_subdirectory(examples)
endif()

if(FORGE_BUILD_TESTS)
    if(NOT FORGE_BUILD_RUNTIME)
        message(FATAL_ERROR "FORGE_BUILD_TESTS needs FORGE_BUILD_RUNTIME")
    endif()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------- install

if(FORGE_INSTALL)
    include(ForgeInstall)
endif()
