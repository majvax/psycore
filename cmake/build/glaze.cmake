# glaze (https://github.com/stephenberry/glaze): the kernel's serializer. JSON
# for the schema (.forge.json) now; TOML and YAML manifests later. Header-only,
# and private to the runtime: no glaze header is part of forge's interface.
#
# FORGE_GLAZE_VERSION  the release fetched (a git tag without its "v")

include_guard(GLOBAL)
include(CPM)

set(FORGE_GLAZE_VERSION "9.1.0" CACHE STRING "glaze version compiled into the runtime")

if(NOT TARGET glaze::glaze)
    CPMAddPackage(
        NAME glaze
        GITHUB_REPOSITORY stephenberry/glaze
        GIT_TAG "v${FORGE_GLAZE_VERSION}"
        SYSTEM YES
        OPTIONS "glaze_DEVELOPER_MODE OFF" "glaze_ENABLE_FUZZING OFF"
    )
endif()
