// The ImGui module (FORGE_MODULE_IMGUI, with the Lua backend): Lua plugins
// drawing in a headless ImGui. What they do wrong fails for them, and leaves
// the host's ImGui as it was.
#include <forge/version.hpp>

#if FORGE_MODULE_IMGUI && FORGE_WITH_LUA

#include <forge/modules/imgui.hpp>
#include <forge/runtime.hpp>

#include <doctest/doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace gui = forge::modules::imgui;

namespace {

// What the plugins report (probe.say).
struct probe_state {
    std::vector<std::string> said;

    [[nodiscard]] bool has(std::string_view part) const
    {
        for (const std::string& s : said) {
            if (s.contains(part)) {
                return true;
            }
        }
        return false;
    }
};

class probe_service {
public:
    explicit probe_service(probe_state& s) : s_(s) { }
    void say(std::string_view text) { s_.said.emplace_back(text); }

private:
    probe_state& s_;
};

// A headless ImGui: frames with no renderer.
struct headless_imgui {
    headless_imgui()
    {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280, 720};
        io.DeltaTime = 1.0F / 60.0F;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // the atlas is built on use, never uploaded
    }
    ~headless_imgui() { ImGui::DestroyContext(); }
    headless_imgui(const headless_imgui&) = delete;
    headless_imgui& operator=(const headless_imgui&) = delete;

    void frame(const std::function<void()>& draw)
    {
        ImGui::NewFrame();
        draw();
        ImGui::Render();
    }
};

struct plugin_source {
    std::string id;
    std::string source;
    std::vector<std::string> permissions = {};
};

// A runtime with the module and probe, and these plugins.
struct world {
    probe_state probe;
    gui::context ui;
    forge::Runtime runtime;

    explicit world(const std::vector<plugin_source>& plugins, const gui::options& o = {})
        : ui(o)
        , runtime(config())
    {
        ui.bind(runtime.registry());
        runtime.registry().add_library("probe", [&](forge::registrar& r) {
            r.service<probe_service>("probe", probe).method<&probe_service::say>("say", {"text"});
        });
        for (const plugin_source& p : plugins) {
            forge::manifest m;
            m.plugin = {p.id, "1.0.0", {}, {}, {}};
            m.runtime.type = "lua";
            m.runtime.entrypoint = "main.lua";
            m.integration.services = {"gui", "probe"};
            m.integration.subscribe = {"gui.frame"};
            m.permissions.required = p.permissions;
            runtime.load_plugin(m, p.source);
        }
        runtime.start();
    }

    static forge::Config config()
    {
        forge::Config c;
        c.log = [](forge::log_level, std::string_view) { };
        return c;
    }

    void draw(double dt = 1.0 / 60.0) { ui.draw_plugins(runtime.events(), dt); }
};

// The plugin's handler of gui.frame: `body`, its errors said with "error: ".
std::string on_frame(std::string_view body)
{
    return std::string(R"lua(
        local gui <const> = forge.service.gui
        local probe <const> = forge.service.probe
        local frames = 0
        local function try(f, ...)
            local ok, e = pcall(f, ...)
            if not ok then probe.say("error: " .. tostring(e)) end
            return ok, e
        end
        forge.events.on("gui.frame", function(dt)
            frames = frames + 1
            )lua") + std::string(body) + R"lua(
        end)
        return {}
    )lua";
}

ImGuiWindow* window_named(std::string_view prefix)
{
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (std::string_view(w->Name).starts_with(prefix)) {
            return w;
        }
    }
    return nullptr;
}

int window_stack()
{
    return ImGui::GetCurrentContext()->CurrentWindowStack.Size;
}

} // namespace

TEST_CASE("imgui: a plugin draws a window, its titles its own")
{
    headless_imgui imgui;
    world w({{"com.example.counter", on_frame(R"lua(
        if gui.begin_window("Counter", {"auto_resize"}) then
            gui.text("frames: " .. frames)
            if gui.button("+1") then probe.say("clicked") end
            local on = gui.checkbox("on", true)
            local v = gui.slider_float("speed", 2.5, 0, 10)
            local i = gui.combo("mode", 1, {"a", "b", "c"})
            local c = gui.color_edit("tint", 0xFF0000FF)
            local t = gui.input_text("name", "forge", "hint")
            local room = gui.available()
            if gui.begin_table("t", 2, {"borders"}) then
                gui.table_setup_column("k"); gui.table_setup_column("v"); gui.table_headers_row()
                gui.table_next_row(); gui.table_next_column(); gui.text("a"); gui.table_next_column(); gui.text("1")
                gui.end_table()
            end
            local cv = gui.begin_canvas("plot", 200, 100)
            gui.draw_rect(0, 0, cv.width, cv.height, 0x202020FF, 4, 0)
            gui.draw_line(0, 0, 200, 100, 0xFFFFFFFF, 2)
            gui.draw_polyline({{x = 0, y = 0}, {x = 10, y = 50}, {x = 20, y = 10}}, 0x00FF00FF, false, 1)
            gui.end_canvas()
            if frames == 2 then
                probe.say(string.format("values %s %.1f %d %x %s %d", tostring(on), v, i, c, t,
                                        math.floor(cv.width)))
                probe.say(room.x > 0 and "room" or "no room")
            end
        end
        gui.end_window()
    )lua")}});
    // The host's own window, of the same title.
    imgui.frame([&] {
        ImGui::Begin("Counter");
        ImGui::End();
        w.draw();
    });
    imgui.frame([&] { w.draw(); });
    CHECK_FALSE(w.probe.has("error"));
    CHECK(w.probe.has("values true 2.5 1 ff0000ff forge 200"));
    CHECK(w.probe.has("room"));
    ImGuiWindow* host = ImGui::FindWindowByName("Counter");
    ImGuiWindow* plugin = window_named("Counter [com.example.counter]###forge/com.example.counter/Counter");
    REQUIRE(host != nullptr);
    REQUIRE(plugin != nullptr);
    CHECK(host != plugin);
    CHECK(window_stack() == 0);
}

TEST_CASE("imgui: misuse fails for the plugin, never in ImGui")
{
    headless_imgui imgui;
    world w({{"com.example.bad", on_frame(R"lua(
        try(gui.text, "outside a window")
        try(gui.end_window)
        try(gui.table_next_column)
        try(gui.begin_window, "a###b###c", {})
        try(gui.begin_window, "flags", {"no_title_bar"})
        try(gui.begin_window, "flags", {"wobbly"})
        try(gui.draw_line, 0, 0, 1, 1, 0xFFFFFFFF, 1)
        gui.begin_window("Bad", {})
            try(gui.end_child)
            try(gui.color_edit, "c", -1)
            try(gui.slider_float, "s", 0, 0, 1e308)
            try(gui.slider_int, "i", 0, 0, 2000000000)
            try(gui.begin_table, "t", 0, {})
            try(gui.begin_tab_item, "tab")
            try(gui.draw_line, 0, 0, 0/0, 1, 0xFFFFFFFF, 1)
            if gui.begin_table("t", 2, {}) then
                gui.table_next_row()
                try(gui.table_setup_column, "late")
                gui.end_table()
            end
            try(gui.begin_table, "t", 3, {})               -- the same table, another column count
            try(gui.text, string.rep("x", 20000))
        gui.end_window()
    )lua")}});
    imgui.frame([&] { w.draw(); });
    const auto& p = w.probe;
    CHECK(p.has("gui.text: in a window of the plugin's"));
    CHECK(p.has("gui.end_window: nothing is open"));
    CHECK(p.has("gui.table_next_column: nothing is open, not a table"));
    CHECK(p.has("'###' twice"));
    CHECK(p.has("flag no_title_bar is for begin_overlay_window"));
    CHECK(p.has("unknown flag 'wobbly'"));
    CHECK(p.has("gui.draw_line: in a canvas or an overlay"));
    CHECK(p.has("gui.end_child: a window (end_window) is open, not a child region"));
    CHECK(p.has("is not 0xRRGGBBAA"));
    CHECK(p.has("within ±1e300"));
    CHECK(p.has("gui.slider_int: min and max are within"));
    CHECK(p.has("0 columns"));
    CHECK(p.has("gui.begin_tab_item: a window (end_window) is open, not a tab bar"));
    CHECK(p.has("before the table's first row"));
    CHECK(p.has("had 2 columns earlier this frame"));
    CHECK(p.has("a text of 20000 bytes"));
    CHECK(window_stack() == 0);
}

TEST_CASE("imgui: what a plugin leaves open is closed after its turn")
{
    headless_imgui imgui;
    world w({
        {"com.example.messy", on_frame(R"lua(
            gui.begin_window("Messy", {"menu_bar"})
            gui.push_id("row")
            gui.begin_group()
            gui.begin_child("child", 100, 100, true)
            gui.begin_table("t", 2, {})
            gui.table_next_row()
            gui.table_next_column()
            gui.tree_node("node")
            gui.begin_canvas("c", 50, 50)
            error("gone mid-frame")
        )lua")},
        // The next plugin finds nothing of it open.
        {"com.example.tidy", on_frame(R"lua(
            try(gui.text, "x")
            if gui.begin_window("Tidy", {}) then gui.text("fine") end
            gui.end_window()
            probe.say("tidy drew")
        )lua")},
    });
    for (int i = 0; i < 3; ++i) {
        imgui.frame([&] {
            w.draw();
            CHECK(window_stack() == 1); // ImGui's implicit window only
        });
    }
    CHECK(w.probe.has("error: ") == true); // its gui.text outside a window: Messy's was closed
    CHECK(w.probe.has("tidy drew"));
    CHECK_FALSE(w.probe.has("what is open is plugin"));
}

TEST_CASE("imgui: a plugin cannot keep the frame from the others")
{
    headless_imgui imgui;
    world w({
        {"com.example.greedy", on_frame(R"lua( return true )lua")},
        {"com.example.second", on_frame(R"lua( probe.say("second drew") )lua")},
    });
    imgui.frame([&] { w.draw(); });
    CHECK(w.probe.has("second drew"));
}

TEST_CASE("imgui: dialogs and overlays need their permissions")
{
    headless_imgui imgui;
    const std::string body = R"lua(
        gui.begin_window("W", {})
        -- (a method the manifest has no permission for fails when looked up)
        local ok, e = try(function() return gui.begin_modal("Ask") end)
        if ok and e then gui.text("modal"); gui.end_popup(); probe.say("modal open") end
        gui.end_window()
        local ok2 = try(function() return gui.begin_overlay() end)
        if ok2 then
            gui.draw_circle(10, 10, 5, 0xFFFFFFFF, 0)
            gui.end_overlay()
            probe.say("overlay drawn")
        end
        local ok3 = try(function() return gui.begin_overlay_window("HUD", {"no_title_bar", "no_background"}) end)
        if ok3 then gui.end_window(); probe.say("hud drawn") end
    )lua";
    world w({
        {"com.example.plain", on_frame(body)},
        {"com.example.granted", on_frame(body), {"gui.modal", "gui.overlay"}},
    });
    imgui.frame([&] { w.draw(); });
    imgui.frame([&] { w.draw(); });
    const auto count = [&](std::string_view part) {
        return std::ranges::count_if(w.probe.said, [&](const std::string& s) { return s.contains(part); });
    };
    // The plain one: three refusals a frame; the granted one draws.
    CHECK(count("needs permission gui.modal") == 2);
    CHECK(count("needs permission gui.overlay") == 4);
    CHECK(count("modal open") == 2);
    CHECK(count("overlay drawn") == 2);
    CHECK(count("hud drawn") == 2);
    CHECK(window_named("Ask [com.example.granted]###forge/com.example.granted/Ask") != nullptr);
}

TEST_CASE("imgui: limits, and calls out of a frame")
{
    headless_imgui imgui;
    world w({{"com.example.many", R"lua(
        local gui <const> = forge.service.gui
        local probe <const> = forge.service.probe
        local function on_load_check()
            local ok, e = pcall(gui.text, "loading")
            probe.say(tostring(e))
        end
        forge.events.on("gui.frame", function()
            gui.begin_window("Shapes", {})
            gui.begin_canvas("c", 10, 10)
            local ok, e = pcall(function() for i = 1, 20 do gui.draw_line(0, 0, 1, 1, 0xFFFFFFFF, 1) end end)
            probe.say(tostring(e))
            gui.end_canvas()
            gui.end_window()
            for i = 1, 5 do
                local ok, e = pcall(gui.begin_window, "W" .. i, {})
                if ok then gui.end_window() else probe.say(tostring(e)) end
            end
        end)
        return { on_load = function() on_load_check() end }
    )lua"}},
            {.max_windows = 4, .max_shapes = 10});
    imgui.frame([&] { w.draw(); });
    CHECK(w.probe.has("gui.text: only while drawing"));
    CHECK(w.probe.has("more than 4 windows this frame"));
    CHECK(w.probe.has("more than 10 shapes this frame"));
}

TEST_CASE("imgui: the host draws plugins in a frame, outside its windows")
{
    headless_imgui imgui;
    world w({});
    CHECK_THROWS_AS(w.draw(), std::logic_error); // outside a frame
    imgui.frame([&] {
        ImGui::Begin("Host");
        CHECK_THROWS_AS(w.draw(), std::logic_error);
        ImGui::End();
        CHECK_NOTHROW(w.draw());
    });
}

#endif
