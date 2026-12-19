# Services in shared libraries (FORGE_SERVICE + FORGE_LIBRARY()).


set(FORGE_BINDINGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/bindings")
set(FORGE_LIBRARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/libraries")
set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

# fmt + spdlog (header-only), for the log library.
include(CPM)
CPMAddPackage(NAME fmt GITHUB_REPOSITORY fmtlib/fmt GIT_TAG 11.2.0 SYSTEM YES)
CPMAddPackage(NAME spdlog GITHUB_REPOSITORY gabime/spdlog VERSION 1.15.3
              OPTIONS "SPDLOG_FMT_EXTERNAL_HO ON" SYSTEM YES)

# Each library: its services (HEADERS, here also a source that declares
# them), its schema written next to it and in the bindings directory.
forge_add_services(log SHARED HEADERS log/main.cpp SOURCES log/main.cpp LINK spdlog::spdlog_header_only
                   SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
forge_add_services(store SHARED HEADERS store/counter.hpp store/kv.hpp store/text.hpp
                   SOURCES store/library.cpp store/kv.cpp store/counter.cpp store/text.cpp
                   SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})

# The host's own declarations: an event (app.hpp).
forge_add_services(libraries_app HEADERS app.hpp LIBRARY app OUTPUT_NAME app)

add_executable(forge-example-libraries main.cpp)
target_link_libraries(forge-example-libraries PRIVATE libraries_app forge::forge)
target_compile_definitions(forge-example-libraries PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}"
    FORGE_EXAMPLE_LIBRARY_DIR="${FORGE_LIBRARY_DIR}"
    FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}"
)
add_dependencies(forge-example-libraries log store)
forge_target_defaults(forge-example-libraries)

# Each plugin is a package: <plugin dir>/<its id>/, with its forge.toml.
forge_add_plugin(libraries_hello TYPE wasm CARGO plugins/hello/Cargo.toml MANIFEST plugins/hello/forge.toml
                 SERVICES log libraries_app SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
forge_add_plugin(libraries_notes TYPE wasm CARGO plugins/notes/Cargo.toml MANIFEST plugins/notes/forge.toml
                 SERVICES log store libraries_app SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
if(FORGE_BACKEND_LUA)
    forge_add_plugin(libraries_tally TYPE lua SOURCES plugins/tally/main.lua MANIFEST plugins/tally/forge.toml
                     SERVICES store SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endif()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.libraries COMMAND forge-example-libraries "${FORGE_LIBRARY_DIR}" "${FORGE_PLUGIN_DIR}")
    set_tests_properties(example.libraries PROPERTIES TIMEOUT 60)
endif()
