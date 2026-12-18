# Monocypher (https://monocypher.org): Ed25519 signatures and SHA-512, for
# signed packages and libraries (FORGE_SIGNING). Compiled as C++ into the
# runtime, in a namespace of its own (MONOCYPHER_CPP_NAMESPACE): its symbols
# cannot clash with a Monocypher your application links itself.
#
# FORGE_MONOCYPHER_VERSION  the release fetched
# FORGE_MONOCYPHER_SOURCE_DIR  sources to use instead (its src/ directory, or the tree)

include_guard(GLOBAL)

set(FORGE_MONOCYPHER_VERSION "4.0.2" CACHE STRING "Monocypher version compiled into the runtime")
set(FORGE_MONOCYPHER_SOURCE_DIR "" CACHE PATH "Monocypher sources to use instead of downloading them")

if(NOT FORGE_MONOCYPHER_SOURCE_DIR)
    include(CPM)
    CPMAddPackage(
        NAME forge_monocypher
        GITHUB_REPOSITORY LoupVaillant/Monocypher
        GIT_TAG "${FORGE_MONOCYPHER_VERSION}"
        GIT_SHALLOW TRUE
        DOWNLOAD_ONLY YES
    )
    set(forge_monocypher_dir "${forge_monocypher_SOURCE_DIR}")
else()
    set(forge_monocypher_dir "${FORGE_MONOCYPHER_SOURCE_DIR}")
endif()
if(EXISTS "${forge_monocypher_dir}/src/monocypher.c")
    set(forge_monocypher_dir "${forge_monocypher_dir}/src")
endif()
if(NOT EXISTS "${forge_monocypher_dir}/monocypher.c" OR NOT EXISTS "${forge_monocypher_dir}/optional/monocypher-ed25519.c")
    message(FATAL_ERROR "forge: no Monocypher sources in ${forge_monocypher_dir} (set FORGE_MONOCYPHER_SOURCE_DIR, or FORGE_SIGNING=OFF)")
endif()

set(FORGE_MONOCYPHER_INCLUDE_DIR "${forge_monocypher_dir}")
set(FORGE_MONOCYPHER_SOURCES
    "${forge_monocypher_dir}/monocypher.c"
    "${forge_monocypher_dir}/optional/monocypher-ed25519.c"
)
set_source_files_properties(${FORGE_MONOCYPHER_SOURCES} TARGET_DIRECTORY forge PROPERTIES
    LANGUAGE CXX
    COMPILE_DEFINITIONS "MONOCYPHER_CPP_NAMESPACE=forge_monocypher"
    COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>"
    SKIP_LINTING ON
)
