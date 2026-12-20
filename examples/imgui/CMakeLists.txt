# The ImGui module: Lua plugins draw windows in the host's Dear ImGui. In a
# window with GLFW and OpenGL 3 when they are found; otherwise (and with
# --headless N) without one, printing the plugins' windows.

set(FORGE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugins")

add_executable(forge-example-imgui main.cpp)
target_link_libraries(forge-example-imgui PRIVATE forge::module_imgui)
target_compile_definitions(forge-example-imgui PRIVATE FORGE_EXAMPLE_TRUST="${FORGE_EXAMPLE_TRUST}"
                                                       FORGE_EXAMPLE_PLUGIN_DIR="${FORGE_PLUGIN_DIR}")

# The window: ImGui's GLFW and OpenGL 3 backends, compiled here (the host
# picks its backends; the module needs none).
find_package(glfw3 3.3 QUIET)
find_package(OpenGL QUIET)
if(glfw3_FOUND AND OpenGL_FOUND AND FORGE_IMGUI_SOURCE_DIR)
    target_sources(forge-example-imgui PRIVATE "${FORGE_IMGUI_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
                                               "${FORGE_IMGUI_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp")
    set_source_files_properties("${FORGE_IMGUI_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
                                "${FORGE_IMGUI_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
                                PROPERTIES SKIP_LINTING ON COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU,Clang>:-w>")
    target_include_directories(forge-example-imgui SYSTEM PRIVATE "${FORGE_IMGUI_SOURCE_DIR}/backends")
    target_link_libraries(forge-example-imgui PRIVATE glfw OpenGL::GL)
    target_compile_definitions(forge-example-imgui PRIVATE FORGE_EXAMPLE_GLFW=1)
else()
    message(STATUS "forge: GLFW or OpenGL not found: examples/imgui runs headless only")
    target_compile_definitions(forge-example-imgui PRIVATE FORGE_EXAMPLE_GLFW=0)
endif()
forge_target_defaults(forge-example-imgui)

# The module's schema (imgui.forge.json, and imgui.lua for lua-language-server),
# for plugin authors: made from its header, like any library's.
forge_add_services(forge_example_imgui_schema OUTPUT_NAME imgui LIBRARY imgui
                   HEADERS "${PROJECT_SOURCE_DIR}/include/forge/modules/imgui.hpp" LINK forge::module_imgui)

foreach(plugin todo scope)
    forge_add_plugin(imgui_${plugin} TYPE lua SOURCES plugins/${plugin}/main.lua
                     MANIFEST plugins/${plugin}/forge.toml SIGN_KEY ${FORGE_EXAMPLE_SIGN_KEY})
endforeach()

if(FORGE_BUILD_TESTS)
    add_test(NAME example.imgui COMMAND forge-example-imgui --headless 3)
    set_tests_properties(example.imgui PROPERTIES TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "window: Scope \\[example.scope\\].*window: To do \\[example.todo\\]|window: To do \\[example.todo\\].*window: Scope \\[example.scope\\]"
                         FAIL_REGULAR_EXPRESSION "error|failed")
endif()
