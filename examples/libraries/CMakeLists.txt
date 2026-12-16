# Services in shared libraries, written with C++26 reflection.

forge_check_reflection(FORGE_CXX_HAS_REFLECTION)
if(NOT FORGE_CXX_HAS_REFLECTION AND NOT FORGE_LIBRARY_CXX)
    message(STATUS "forge: ${CMAKE_CXX_COMPILER_ID} has no C++26 reflection and FORGE_LIBRARY_CXX is not set, "
                   "skipping examples/libraries")
    return()
endif()

set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_LIBRARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/libraries")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

# fmt + spdlog, header-only: libraries built with FORGE_LIBRARY_CXX can only use
# header-only (INTERFACE) or STATIC dependencies.
include(CPM)
CPMAddPackage(NAME fmt GITHUB_REPOSITORY fmtlib/fmt GIT_TAG 11.2.0 SYSTEM YES)
CPMAddPackage(NAME spdlog GITHUB_REPOSITORY gabime/spdlog VERSION 1.15.3
              OPTIONS "SPDLOG_FMT_EXTERNAL_HO ON" SYSTEM YES)

forge_add_library(log REFLECTION SOURCES log/main.cpp LINK spdlog::spdlog_header_only)
forge_add_library(store REFLECTION SOURCES store/library.cpp store/kv.cpp store/counter.cpp)

add_executable(forge-example-libraries main.cpp)
target_link_libraries(forge-example-libraries PRIVATE forge::forge)
target_compile_features(forge-example-libraries PRIVATE cxx_std_23)
target_compile_definitions(forge-example-libraries PRIVATE
    FORGE_EXAMPLE_LIBRARY_DIR="${FORGE_LIBRARY_DIR}"
    FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}"
)
add_dependencies(forge-example-libraries log store)
forge_target_defaults(forge-example-libraries)

forge_add_plugin(libraries_hello MANIFEST plugins/hello/Cargo.toml OUTPUT_NAME hello SERVICES log)
forge_add_plugin(libraries_notes MANIFEST plugins/notes/Cargo.toml OUTPUT_NAME notes SERVICES log store)

if(FORGE_BUILD_TESTS)
    add_test(NAME example.libraries COMMAND forge-example-libraries "${FORGE_LIBRARY_DIR}" "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.libraries PROPERTIES TIMEOUT 60)
endif()
