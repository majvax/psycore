include(cmake/CPM.cmake)

# fmt + spdlog, header-only: libraries built with FORGE_LIBRARY_CXX can only use
# header-only dependencies (see forge_add_library). spdlog_header_only pulls in
# fmt::fmt-header-only through SPDLOG_FMT_EXTERNAL_HO.
CPMAddPackage("gh:fmtlib/fmt#11.2.0")
CPMAddPackage(URI "gh:gabime/spdlog@1.15.3" OPTIONS "SPDLOG_FMT_EXTERNAL_HO ON")

CPMAddPackage(
    NAME wasmtime
    GITHUB_REPOSITORY bytecodealliance/wasmtime
    GIT_TAG v49.0.2
    GIT_SHALLOW TRUE
    DOWNLOAD_ONLY YES
)

add_subdirectory(
    "${wasmtime_SOURCE_DIR}/crates/c-api"
    "${wasmtime_BINARY_DIR}/c-api"
)
