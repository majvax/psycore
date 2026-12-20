// The ImGui module: sandboxed Lua plugins draw windows in the host's Dear
// ImGui. The host owns the window, ImGui and the renderer (GLFW and OpenGL
// 3 here), draws its own UI, then lets the plugins draw theirs, each in its
// turn (gui.frame).
//
//   forge-example-imgui [--headless N] [plugin_dir]
//
// The host's window lists the plugins, with a button to reload each: edit
// a plugin's main.lua, click Reload, and its window changes. --headless N
// draws N frames without a window (or when the build has no GLFW), and
// prints the plugins' windows.

#include <forge/forge.hpp>
#include <forge/modules/imgui.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#if FORGE_EXAMPLE_GLFW
#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#endif

#include <charconv>
#include <exception>
#include <print>
#include <span>
#include <string>
#include <string_view>

namespace {

// The host's own window: drawn before the plugins'.
void host_window(forge::Runtime& runtime)
{
    ImGui::SetNextWindowPos({940, 60}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize({300, 0}, ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Host")) {
        ImGui::Text("%.0f fps", static_cast<double>(ImGui::GetIO().Framerate));
        ImGui::SeparatorText("Plugins");
        for (const std::string& name : runtime.plugins()) {
            ImGui::PushID(name.c_str());
            ImGui::TextUnformatted(name.c_str());
            ImGui::SameLine(ImGui::GetContentRegionMax().x - 60);
            if (ImGui::SmallButton("Reload")) {
                try {
                    runtime.reload_plugin(name); // its windows are back next frame
                } catch (const std::exception& e) {
                    std::println(stderr, "reload {}: {}", name, e.what());
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::End();
}

// One frame of the host's: its UI, then the plugins'.
void draw(forge::Runtime& runtime, forge::modules::imgui::context& gui)
{
    host_window(runtime);
    gui.draw_plugins(runtime.events(), static_cast<double>(ImGui::GetIO().DeltaTime));
}

int headless(forge::Runtime& runtime, forge::modules::imgui::context& gui, int frames)
{
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280, 720};
    io.DeltaTime = 1.0F / 60.0F;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // nothing is uploaded
    for (int i = 0; i < frames; ++i) {
        ImGui::NewFrame();
        draw(runtime, gui);
        ImGui::Render();
        runtime.pump();
    }
    // The plugins' windows: their ImGui names carry "###forge/<plugin>/".
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        const std::string_view name = w->Name;
        if (const size_t at = name.find("###forge/"); at != std::string_view::npos && w->WasActive) {
            std::println("window: {}", name.substr(0, at));
        }
    }
    ImGui::DestroyContext();
    return 0;
}

#if FORGE_EXAMPLE_GLFW
int windowed(forge::Runtime& runtime, forge::modules::imgui::context& gui)
{
    if (glfwInit() == 0) {
        std::println(stderr, "error: no display (GLFW); try --headless 60");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window = glfwCreateWindow(1280, 720, "Forge: ImGui plugins", nullptr, nullptr);
    if (window == nullptr) {
        glfwTerminate();
        std::println(stderr, "error: cannot open a window");
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    ImGui::CreateContext();
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    while (glfwWindowShouldClose(window) == 0) {
        glfwPollEvents();
        runtime.pump(); // what plugins posted, their tasks' results
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        draw(runtime, gui);
        ImGui::Render();
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        glViewport(0, 0, width, height);
        glClearColor(0.09F, 0.10F, 0.12F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv)
{
    std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    int frames = FORGE_EXAMPLE_GLFW ? 0 : 60; // headless: how many frames
    if (args.size() >= 2 && std::string_view(args[0]) == "--headless") {
        const std::string_view n = args[1];
        if (std::from_chars(n.data(), n.data() + n.size(), frames).ec != std::errc{} || frames <= 0) {
            std::println(stderr, "usage: forge-example-imgui [--headless N] [plugin_dir]");
            return 2;
        }
        args = args.subspan(2);
    }
    try {
        forge::Config config;
        // Its plugins are signed by the examples' key, made by the build
        // (docs/signing.md); without signing support, development mode loads them.
        if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
            config.development_mode = true;
        } else {
            config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
        }
        config.log = forge::stderr_sink(forge::log_level::info);
        // Outlives the runtime, which holds its services.
        forge::modules::imgui::context gui({.max_windows = 8});
        forge::Runtime runtime(config);
        gui.bind(runtime.registry());
        runtime.load_plugins(!args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR);
        runtime.start();
        int status = 0;
#if FORGE_EXAMPLE_GLFW
        status = frames > 0 ? headless(runtime, gui, frames) : windowed(runtime, gui);
#else
        status = headless(runtime, gui, frames);
#endif
        runtime.stop();
        return status;
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
}
