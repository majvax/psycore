# Services in shared libraries (FORGE_SERVICE + FORGE_LIBRARY()).


set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_LIBRARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/libraries")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

# fmt + spdlog (header-only), for the log library.
include(CPM)
CPMAddPackage(NAME fmt GITHUB_REPOSITORY fmtlib/fmt GIT_TAG 11.2.0 SYSTEM YES)
CPMAddPackage(NAME spdlog GITHUB_REPOSITORY gabime/spdlog VERSION 1.15.3
              OPTIONS "SPDLOG_FMT_EXTERNAL_HO ON" SYSTEM YES)

forge_add_library(log SOURCES log/main.cpp LINK spdlog::spdlog_header_only
                  SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
forge_add_library(store SOURCES store/library.cpp store/kv.cpp store/counter.cpp store/text.cpp
                  SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})

add_executable(forge-example-libraries main.cpp)
target_link_libraries(forge-example-libraries PRIVATE forge::forge)
target_compile_definitions(forge-example-libraries PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}"
    FORGE_EXAMPLE_LIBRARY_DIR="${FORGE_LIBRARY_DIR}"
    FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}"
)
add_dependencies(forge-example-libraries log store)
forge_target_defaults(forge-example-libraries)

# The bindings of the host's own declarations (its event).
forge_add_rust_bindings(libraries_app_bindings
    OUTPUT_NAME app
    COMMAND forge-example-libraries --rust-bindings
    DEPENDS forge-example-libraries
)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
forge_add_rust_plugin(libraries_hello MANIFEST plugins/hello/Cargo.toml PACKAGE plugins/hello/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY}
                      SERVICES log libraries_app_bindings)
forge_add_rust_plugin(libraries_notes MANIFEST plugins/notes/Cargo.toml PACKAGE plugins/notes/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY}
                      SERVICES log store libraries_app_bindings)
if(FORGE_BACKEND_LUA)
    forge_add_lua_plugin(libraries_tally SOURCE plugins/tally/main.lua PACKAGE plugins/tally/forge.toml
        SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endif()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.libraries COMMAND forge-example-libraries "${FORGE_LIBRARY_DIR}" "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.libraries PROPERTIES TIMEOUT 60)
endif()
