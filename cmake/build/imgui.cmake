# The ImGui module (FORGE_MODULE_IMGUI, src/modules/imgui): plugins' windows
# and widgets in the host's Dear ImGui. It must link the ImGui the host
# draws with (one ImGui context, one copy of its code):
#   - FORGE_IMGUI_TARGET: the host's ImGui target (its core sources compiled,
#     its headers public), when the host has one;
#   - otherwise Dear ImGui FORGE_IMGUI_VERSION is fetched, and its core built
#     as forge::imgui (no backend: the host adds those it uses), for the
#     host to link too.
# Provides FORGE_IMGUI_LINK, the target to link.

include_guard(GLOBAL)

set(FORGE_IMGUI_TARGET "" CACHE STRING "The host's Dear ImGui target, for the ImGui module (empty: fetch Dear ImGui)")
set(FORGE_IMGUI_VERSION "1.93.1" CACHE STRING "The Dear ImGui release fetched when FORGE_IMGUI_TARGET is empty")

if(FORGE_IMGUI_TARGET)
    if(NOT TARGET "${FORGE_IMGUI_TARGET}")
        message(FATAL_ERROR "forge: FORGE_IMGUI_TARGET is ${FORGE_IMGUI_TARGET}, which is not a target (yet: "
                            "define it before forge)")
    endif()
    set(FORGE_IMGUI_LINK "${FORGE_IMGUI_TARGET}")
    return()
endif()

include(CPM)
CPMAddPackage(
    NAME imgui
    GITHUB_REPOSITORY ocornut/imgui
    GIT_TAG "v${FORGE_IMGUI_VERSION}"
    GIT_SHALLOW TRUE
    DOWNLOAD_ONLY YES
)
add_library(forge_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/imgui_demo.cpp"
    "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp"
)
add_library(forge::imgui ALIAS forge_imgui)
# SYSTEM: its headers are not held to forge's warnings where users include them.
target_include_directories(forge_imgui SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${imgui_SOURCE_DIR}>"
    "$<BUILD_INTERFACE:${imgui_SOURCE_DIR}/misc/cpp>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/forge/imgui>")
set_target_properties(forge_imgui PROPERTIES EXPORT_NAME imgui POSITION_INDEPENDENT_CODE ON SKIP_LINTING ON)
# Where the host finds the backends it compiles (imgui_impl_glfw.cpp...).
set(FORGE_IMGUI_SOURCE_DIR "${imgui_SOURCE_DIR}" CACHE INTERNAL "")
set(FORGE_IMGUI_LINK forge_imgui)
