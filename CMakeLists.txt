cmake_minimum_required(VERSION 3.25)

project(forge
    VERSION 0.1.0
    DESCRIPTION "A sandboxed plugin system for C++ applications: WebAssembly and Lua plugins"
    HOMEPAGE_URL "https://github.com/majvax/psycore"
    LANGUAGES CXX
)

# ---------------------------------------------------------------- options
#
# Everything is configurable from the cache (cmake -D..., CMakePresets.json, or
# set() before add_subdirectory / FetchContent_MakeAvailable / CPMAddPackage).

option(FORGE_BUILD_RUNTIME "Build the plugin runtime (forge::forge)" ON)
option(FORGE_SHARED_LIBRARIES "Let the runtime load services from shared libraries (.dll/.so/.dylib). \
OFF: services can only be linked into the application, and no native code is ever loaded at run time" ON)
# Backends: the plugin languages the runtime comes with. Any can be off
# (Runtime::add_backend adds your own); a runtime with none still builds.
option(FORGE_BACKEND_WASM "WebAssembly plugins (.wasm), each in its own wasmtime sandbox (needs cargo, or FORGE_WASMTIME_ROOT)" ON)
if(DEFINED FORGE_LUA AND NOT DEFINED CACHE{FORGE_BACKEND_LUA})
    message(DEPRECATION "forge: FORGE_LUA is now FORGE_BACKEND_LUA")
    set(FORGE_BACKEND_LUA ${FORGE_LUA} CACHE BOOL "")
endif()
option(FORGE_BACKEND_LUA "Lua plugins (.lua), each in its own sandboxed Lua 5.4 state" ON)
option(FORGE_BACKEND_NATIVE "Native plugins (shared libraries, not sandboxed), if the host turns them on \
(Config::native_plugins). Needs FORGE_SHARED_LIBRARIES" ON)
if(FORGE_BACKEND_NATIVE AND NOT FORGE_SHARED_LIBRARIES)
    message(STATUS "forge: FORGE_SHARED_LIBRARIES is off, so there is no native backend (FORGE_BACKEND_NATIVE)")
    set(FORGE_BACKEND_NATIVE OFF)
endif()
option(FORGE_MANIFEST_TOML "Read plugin manifests written in TOML (forge.toml, with toml++)" ON)
option(FORGE_MANIFEST_JSON "Read plugin manifests written in JSON (forge.json)" OFF)
option(FORGE_MANIFEST_YAML "Read plugin manifests written in YAML (forge.yaml)" OFF)
option(FORGE_ARCHIVES "Packages as one file (zip archives, with miniz)" ON)
option(FORGE_SIGNING "Signed packages and libraries: Ed25519 with Monocypher, and the forge-sign tool" ON)
option(FORGE_MODULE_HTTP "The HTTP client module (forge/modules/http.hpp): glaze's networking, asio and OpenSSL" OFF)
option(FORGE_MODULE_IMGUI "The ImGui module (forge/modules/imgui.hpp, target forge::module_imgui): plugins draw in \
the host's Dear ImGui" OFF)
option(FORGE_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_INSTALL "Generate install rules and a CMake package" ${PROJECT_IS_TOP_LEVEL})
option(FORGE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (forge's own targets)" OFF)
option(FORGE_CLANG_TIDY "Run clang-tidy while compiling forge's own targets" OFF)
option(FORGE_SANITIZERS "Build forge's own targets with AddressSanitizer and UBSan (GCC/Clang, not MinGW)" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GNUInstallDirs)
include("${PROJECT_SOURCE_DIR}/cmake/build/warnings.cmake")

if(PROJECT_IS_TOP_LEVEL)
    # build/<preset>/compile_commands.json for clangd (see .clangd).
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

# Everything forge compiles needs C++26 static reflection: fail now, clearly,
# rather than on the first service. (Headers only: nothing is compiled.)
include(Forge)
if(FORGE_BUILD_RUNTIME)
    forge_check_reflection(FORGE_CXX_HAS_REFLECTION)
    if(NOT FORGE_CXX_HAS_REFLECTION)
        message(FATAL_ERROR "forge needs a C++ compiler with C++26 static reflection (GCC 16: -std=c++26 "
                            "-freflection); ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} has none")
    endif()
endif()

# ---------------------------------------------------------------- headers
#
# forge::abi  the C ABI (C99), for native libraries in any language.
# forge::sdk  the C++ service SDK. C++26 with static reflection, which it passes
#             on to whatever links it (GCC 16: -std=c++26 -freflection).

configure_file(cmake/build/version.hpp.in "${PROJECT_BINARY_DIR}/include/forge/version.hpp" @ONLY)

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
target_compile_features(forge_sdk INTERFACE cxx_std_26)
target_compile_options(forge_sdk INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:-freflection>")
set_target_properties(forge_sdk PROPERTIES EXPORT_NAME sdk)

# ---------------------------------------------------------------- runtime

if(FORGE_BUILD_RUNTIME)
    add_library(forge STATIC
        # The kernel: the runtime, whatever the plugins' language.
        src/kernel/archive.cpp
        src/kernel/events.cpp
        src/kernel/grants.cpp
        src/kernel/log.cpp
        src/kernel/manifest.cpp
        src/kernel/plugin.cpp
        src/kernel/registry.cpp
        src/kernel/runtime.cpp
        src/kernel/signing.cpp
        src/modules/http/rules.cpp
        src/kernel/types.cpp
        # The schema: what bindings are generated from (JSON by glaze).
        src/schema/schema.cpp
    )
    add_library(forge::forge ALIAS forge)
    include("${PROJECT_SOURCE_DIR}/cmake/build/glaze.cmake")
    # Header-only and private: forge.a needs nothing of it at link time.
    target_link_libraries(forge PRIVATE "$<BUILD_INTERFACE:glaze::glaze>")
    if(FORGE_MANIFEST_TOML)
        include("${PROJECT_SOURCE_DIR}/cmake/build/tomlplusplus.cmake")
        target_link_libraries(forge PRIVATE "$<BUILD_INTERFACE:tomlplusplus::tomlplusplus>")
    endif()
    if(FORGE_ARCHIVES)
        include("${PROJECT_SOURCE_DIR}/cmake/build/miniz.cmake")
        target_include_directories(forge SYSTEM PRIVATE "$<BUILD_INTERFACE:${FORGE_MINIZ_INCLUDE_DIR}>")
        set_property(SOURCE src/kernel/archive.cpp TARGET_DIRECTORY forge APPEND PROPERTY
                     COMPILE_DEFINITIONS ${FORGE_MINIZ_DEFINITIONS})
    endif()
    if(FORGE_SIGNING)
        include("${PROJECT_SOURCE_DIR}/cmake/build/monocypher.cmake")
        target_sources(forge PRIVATE ${FORGE_MONOCYPHER_SOURCES})
        target_include_directories(forge SYSTEM PRIVATE "$<BUILD_INTERFACE:${FORGE_MONOCYPHER_INCLUDE_DIR}>")
        set_property(SOURCE src/kernel/signing.cpp TARGET_DIRECTORY forge APPEND PROPERTY
                     COMPILE_DEFINITIONS "MONOCYPHER_CPP_NAMESPACE=forge_monocypher")
        if(WIN32)
            # BCryptGenRandom (signing.cpp).
            target_link_libraries(forge PRIVATE bcrypt)
        endif()
    endif()
    if(FORGE_MODULE_HTTP)
        include("${PROJECT_SOURCE_DIR}/cmake/build/http.cmake")
        target_sources(forge PRIVATE src/modules/http/http.cpp)
        # Only the module's sources see asio and GLZ_ENABLE_SSL.
        set_property(SOURCE src/modules/http/http.cpp TARGET_DIRECTORY forge APPEND PROPERTY
                     COMPILE_DEFINITIONS GLZ_ENABLE_SSL)
        # asio, inlined at -O2, trips GCC's flow-based -Wnull-dereference in
        # the files that include it (SYSTEM headers don't cover inlined code).
        set(FORGE_ASIO_WARNINGS "$<$<CXX_COMPILER_ID:GNU,Clang>:-Wno-null-dereference>")
        set_property(SOURCE src/modules/http/http.cpp TARGET_DIRECTORY forge APPEND PROPERTY
                     COMPILE_OPTIONS "${FORGE_ASIO_WARNINGS}")
        get_target_property(forge_asio_includes glaze::asio INTERFACE_INCLUDE_DIRECTORIES)
        target_include_directories(forge SYSTEM PRIVATE "$<BUILD_INTERFACE:${forge_asio_includes}>")
        target_link_libraries(forge PRIVATE OpenSSL::SSL OpenSSL::Crypto)
        if(WIN32)
            target_link_libraries(forge PRIVATE ws2_32 mswsock crypt32)
        endif()
    endif()
    if(FORGE_BACKEND_WASM)
        include("${PROJECT_SOURCE_DIR}/cmake/build/wasmtime.cmake")
        target_sources(forge PRIVATE src/backends/wasm/backend.cpp src/backends/wasm/plugin.cpp)
        target_link_libraries(forge PRIVATE "$<BUILD_INTERFACE:forge_wasmtime>" "$<INSTALL_INTERFACE:forge::wasmtime>")
    endif()
    if(FORGE_BACKEND_LUA)
        include("${PROJECT_SOURCE_DIR}/cmake/build/lua.cmake")
        target_sources(forge PRIVATE src/backends/lua/plugin.cpp src/backends/lua/vm/vm.cpp)
        # Lua's headers are the runtime's business only, never part of its interface;
        # SYSTEM: its macros are not held to forge's warnings where they expand.
        target_include_directories(forge SYSTEM PRIVATE "$<BUILD_INTERFACE:${FORGE_LUA_INCLUDE_DIR}>")
        # Lua's own sources are not held to forge's warnings or linters.
        if(MSVC)
            set_property(SOURCE src/backends/lua/vm/vm.cpp TARGET_DIRECTORY forge APPEND PROPERTY COMPILE_OPTIONS /w)
        else()
            set_property(SOURCE src/backends/lua/vm/vm.cpp TARGET_DIRECTORY forge APPEND PROPERTY COMPILE_OPTIONS -w)
        endif()
        set_property(SOURCE src/backends/lua/vm/vm.cpp TARGET_DIRECTORY forge PROPERTY SKIP_LINTING ON)
    endif()
    if(FORGE_BACKEND_NATIVE)
        target_sources(forge PRIVATE src/backends/native/backend.cpp)
    endif()
    if(FORGE_SHARED_LIBRARIES)
        if(WIN32)
            target_sources(forge PRIVATE src/kernel/platform/shared_library_windows.cpp)
        else()
            target_sources(forge PRIVATE src/kernel/platform/shared_library_posix.cpp)
            target_link_libraries(forge PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endif()
    target_link_libraries(forge PUBLIC forge::sdk)
    target_include_directories(forge PRIVATE src)
    set_target_properties(forge PROPERTIES
        EXPORT_NAME forge
        POSITION_INDEPENDENT_CODE ON
    )
    forge_target_defaults(forge)
endif()

# ---------------------------------------------------------------- modules (own targets)

if(FORGE_BUILD_RUNTIME AND FORGE_MODULE_IMGUI)
    # A target of its own: only the hosts that use it link ImGui.
    include("${PROJECT_SOURCE_DIR}/cmake/build/imgui.cmake")
    add_library(forge_module_imgui STATIC src/modules/imgui/imgui.cpp)
    add_library(forge::module_imgui ALIAS forge_module_imgui)
    target_link_libraries(forge_module_imgui PUBLIC forge::forge ${FORGE_IMGUI_LINK})
    set_target_properties(forge_module_imgui PROPERTIES EXPORT_NAME module_imgui POSITION_INDEPENDENT_CODE ON)
    forge_target_defaults(forge_module_imgui)
endif()

# ---------------------------------------------------------------- tools

if(FORGE_BUILD_RUNTIME AND FORGE_SIGNING)
    add_executable(forge-sign tools/forge-sign/main.cpp)
    add_executable(forge::sign ALIAS forge-sign)
    target_link_libraries(forge-sign PRIVATE forge::forge)
    set_target_properties(forge-sign PROPERTIES EXPORT_NAME sign)
    if(MINGW)
        target_link_options(forge-sign PRIVATE -static)
    endif()
    forge_target_defaults(forge-sign)
endif()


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
    include("${PROJECT_SOURCE_DIR}/cmake/build/install.cmake")
endif()
