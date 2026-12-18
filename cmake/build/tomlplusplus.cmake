# toml++ (https://github.com/marzer/tomlplusplus): reads forge.toml manifests
# (FORGE_MANIFEST_TOML). glaze reads typed TOML, but not the free-form tables
# a manifest has ([permissions.<name>], [extensions.<name>]): toml++ parses
# the document, and glaze's strict reader does the rest (src/kernel/manifest.cpp).
# Header-only, private to the runtime.
#
# FORGE_TOMLPLUSPLUS_VERSION  the git tag or commit fetched. 3.4.0, the last
#   release, trips an assertion (an assumption in release builds: undefined
#   behaviour) on a table header such as [\x]: the default is a later commit
#   of master, where it is a parse error (tests/core/manifest_test.cpp).

include_guard(GLOBAL)
include(CPM)

set(FORGE_TOMLPLUSPLUS_VERSION "bbb44ded55b9ac74b51828d6e74da16ad45d8a3a"
    CACHE STRING "toml++ tag or commit compiled into the runtime")

if(NOT TARGET tomlplusplus::tomlplusplus)
    CPMAddPackage(
        NAME tomlplusplus
        GITHUB_REPOSITORY marzer/tomlplusplus
        GIT_TAG "${FORGE_TOMLPLUSPLUS_VERSION}"
        SYSTEM YES
        DOWNLOAD_ONLY YES
    )
    add_library(forge_tomlplusplus INTERFACE)
    target_include_directories(forge_tomlplusplus SYSTEM INTERFACE "${tomlplusplus_SOURCE_DIR}/include")
    # Only the parser: no formatters, no exceptions escaping a parse (toml::parse_result).
    target_compile_definitions(forge_tomlplusplus INTERFACE TOML_ENABLE_FORMATTERS=0 TOML_EXCEPTIONS=0
                                                            TOML_HEADER_ONLY=1)
    add_library(tomlplusplus::tomlplusplus ALIAS forge_tomlplusplus)
endif()
