// The ImGui module (docs/imgui.md): plugins draw windows and widgets in the
// host's Dear ImGui. Built with FORGE_MODULE_IMGUI, as target
// forge::module_imgui, linked against the ImGui the host draws with (one
// ImGui, one context: cmake/build/imgui.cmake).
//
// The host keeps the window, the ImGui context and the renderer. It makes
// the module's context, binds it to the runtime, then lets plugins draw once
// per frame, between ImGui::NewFrame() and ImGui::Render(), after its own
// windows:
//
//     forge::modules::imgui::context gui;        // outlives the runtime
//     gui.bind(runtime.registry());
//     ...
//     ImGui::NewFrame();
//     draw_my_own_ui();
//     gui.draw_plugins(runtime.events(), io.DeltaTime);   // event gui.frame(dt)
//     ImGui::Render();
//
// A plugin draws when it gets event gui.frame, with service gui:
//
//     forge.events.on("gui.frame", function(dt)
//         if gui.begin_window("Counter", {}) then
//             if gui.button("+1") then count = count + 1 end
//             gui.text("count: " .. count)
//         end
//         gui.end_window()                 -- always, as ImGui::End
//     end)
//
// Immediate mode, as ImGui: widgets take the current value and return the
// new one. What the module adds, so that a plugin cannot break the host's UI:
//   - every plugin draws in its turn: none can keep the event from the next
//     (Events::broadcast), and what it left open is closed after it;
//   - scopes are checked: an end that doesn't match what is open, a widget
//     outside a window, a table column before its table... are errors for
//     the plugin, never an ImGui assertion in the host;
//   - its windows are its own: their ImGui ids carry the plugin's id (it
//     cannot draw into the host's or another plugin's window) and their
//     titles show it (options::label_windows);
//   - what blocks or covers the host's UI needs a permission: modal dialogs
//     gui.modal; windows without a title bar, background or move, and
//     drawing over the whole window, gui.overlay. Other shapes go in a
//     canvas, a region of the plugin's own window, clipped to it;
//   - a frame's windows, scopes and shapes are bounded (options).
//
// Sizes are ImGui's pixels. Colors are 0xRRGGBBAA (0xFF0000FF: opaque red).
#pragma once

#include <forge/events.hpp>
#include <forge/service.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace forge {
class Registry;
}

namespace forge::modules {

// Library "imgui", what plugins see. Its schema (imgui.forge.json, and
// imgui.lua for lua-language-server), for plugin authors:
//     forge_add_services(imgui_schema OUTPUT_NAME imgui LIBRARY imgui
//                        HEADERS <forge's include dir>/forge/modules/imgui.hpp LINK forge::module_imgui)
namespace FORGE_ANNOTATE(forge::library("imgui")) imgui {

struct options {
    // Windows (and modal dialogs) a plugin may begin in a frame.
    uint32_t max_windows = 16;
    // Scopes a plugin may have open at once (windows, tables, trees, ids...).
    uint32_t max_depth = 64;
    // Shapes a plugin may draw in a frame.
    uint32_t max_shapes = 65'536;
    // Longest text or label, in bytes.
    uint32_t max_text_bytes = 16 * 1024;
    // Most items in a combo or a list box, points in a polyline.
    uint32_t max_items = 4096;
    // Its windows' titles end with the plugin's id ("Notes [com.example.notes]"),
    // so a plugin cannot pass its window off as the host's.
    bool label_windows = true;
};

struct gui_vec2 {
    double x = 0;
    double y = 0;

    bool operator==(const gui_vec2&) const = default;
};

// A canvas as begin_canvas made it: its size, and the mouse over it (in its
// coordinates).
struct gui_canvas {
    double width = 0;
    double height = 0;
    double mouse_x = 0;
    double mouse_y = 0;
    bool hovered = false;
    bool held = false; // the left button went down on it, and is still down
    bool clicked = false; // released on it this frame

    bool operator==(const gui_canvas&) const = default;
};

FORGE_PERMISSION inline constexpr forge::permission_info modal_permission{
    "gui.modal", "Show dialogs that block the application until they are closed"};
FORGE_PERMISSION inline constexpr forge::permission_info overlay_permission{
    "gui.overlay", "Draw over the whole application window, and windows without a title bar"};

// Sent by draw_plugins, once per frame, to each plugin in its turn: `dt` is
// the time since the last frame, in seconds.
FORGE_EVENT inline constexpr forge::event<double> frame{"gui.frame", {"dt"}};

namespace detail {
class state;
}

// Windows, layout and widgets. Its methods are for a plugin's handler of
// gui.frame: elsewhere they fail.
class FORGE_ANNOTATE(forge::name("gui")) FORGE_SERVICE gui_service {
public:
    explicit gui_service(detail::state& s) : s_(s) { }

    // ---- windows

    // A window of the plugin's: `title` as ImGui ("Title", "Title##id",
    // "Shown###id"), `flags` among no_resize, no_collapse, no_scrollbar,
    // auto_resize, menu_bar, horizontal_scrollbar, no_saved_settings.
    // false: collapsed or hidden, draw nothing in it. Always followed by
    // end_window(), whatever it returned.
    bool begin_window(std::string_view title, const std::vector<std::string>& flags);
    // The same with the flags that hide or pin it too: no_title_bar,
    // no_background, no_move.
    FORGE_ANNOTATE(forge::perm::global("gui.overlay"))
    bool begin_overlay_window(std::string_view title, const std::vector<std::string>& flags);
    void end_window();
    // The next window's position and size, for its first frame only unless
    // `always`. A size of 0 is automatic in that direction.
    void set_next_window_pos(double x, double y, bool always);
    void set_next_window_size(double width, double height, bool always);
    // A scrolling region, `width` × `height` (0: the rest; < 0: the rest
    // minus it). Always followed by end_child().
    bool begin_child(std::string_view id, double width, double height, bool border);
    void end_child();
    [[nodiscard]] bool is_window_focused();

    // ---- layout

    void same_line();
    void new_line();
    void separator();
    void separator_text(std::string_view text);
    void spacing();
    void indent(double width); // 0: the style's
    void unindent(double width);
    void dummy(double width, double height);
    void begin_group();
    void end_group();
    // The next widget's width (< 0: up to the right edge minus it).
    void set_next_item_width(double width);
    // The room left in the window.
    [[nodiscard]] gui_vec2 available();
    // Scopes widget ids, for the same labels in several places.
    void push_id(std::string_view id);
    void pop_id();

    // ---- text

    void text(std::string_view text);
    void text_colored(int64_t color, std::string_view text);
    void text_disabled(std::string_view text);
    void text_wrapped(std::string_view text);
    void bullet_text(std::string_view text);
    void label_text(std::string_view label, std::string_view text);

    // ---- widgets: true when clicked, or the new value

    bool button(std::string_view label);
    bool small_button(std::string_view label);
    bool checkbox(std::string_view label, bool value);
    bool radio_button(std::string_view label, bool active);
    bool selectable(std::string_view label, bool selected);
    double slider_float(std::string_view label, double value, double min, double max);
    int32_t slider_int(std::string_view label, int32_t value, int32_t min, int32_t max);
    // min == max: unbounded.
    double drag_float(std::string_view label, double value, double speed, double min, double max);
    int32_t drag_int(std::string_view label, int32_t value, double speed, int32_t min, int32_t max);
    double input_double(std::string_view label, double value);
    int32_t input_int(std::string_view label, int32_t value);
    // `hint` shows while it is empty.
    std::string input_text(std::string_view label, std::string_view value, std::string_view hint);
    // `width` × `height` (0: ImGui's default).
    std::string input_multiline(std::string_view label, std::string_view value, double width, double height);
    // The index of the item chosen in `items` (`current` if none was).
    int32_t combo(std::string_view label, int32_t current, const std::vector<std::string>& items);
    // `height_in_items` <= 0: ImGui's default.
    int32_t list_box(std::string_view label, int32_t current, const std::vector<std::string>& items,
                     int32_t height_in_items);
    int64_t color_edit(std::string_view label, int64_t color);
    // `fraction` 0..1, `overlay` over it ("": the percentage).
    void progress_bar(double fraction, std::string_view overlay);

    // ---- the last widget

    [[nodiscard]] bool is_item_hovered();
    [[nodiscard]] bool is_item_active();
    [[nodiscard]] bool is_item_clicked();
    // Its tooltip, shown while it is hovered.
    void tooltip(std::string_view text);

    // ---- trees, menus, tabs: a begin that returns true is followed by its end

    bool tree_node(std::string_view label);
    void tree_pop();
    bool collapsing_header(std::string_view label); // nothing to end
    bool begin_menu_bar(); // in a window with flag menu_bar
    void end_menu_bar();
    bool begin_menu(std::string_view label);
    void end_menu();
    // `shortcut` is only shown.
    bool menu_item(std::string_view label, std::string_view shortcut, bool selected);
    bool begin_tab_bar(std::string_view id);
    void end_tab_bar();
    bool begin_tab_item(std::string_view label); // in a tab bar
    void end_tab_item();

    // ---- tables: begin_table, then table_setup_column for some columns and
    // table_headers_row, before the first row; then table_next_row, and
    // table_next_column before each cell. end_table if begin_table was true.
    // Flags among borders, row_bg, resizable, sizing_fixed.

    bool begin_table(std::string_view id, int32_t columns, const std::vector<std::string>& flags);
    void table_setup_column(std::string_view label);
    void table_headers_row();
    void table_next_row();
    bool table_next_column();
    void end_table();

    // ---- popups: open_popup(id) once, then begin_popup(id) every frame,
    // true while it is open (then end_popup).

    void open_popup(std::string_view id);
    bool begin_popup(std::string_view id);
    // A dialog over the whole application, which blocks it, opened by its
    // first call: true while it is open (then end_popup), false once the
    // user closed it (its close button, Escape): stop calling it then, or it
    // opens again.
    FORGE_ANNOTATE(forge::perm::global("gui.modal")) bool begin_modal(std::string_view title);
    void end_popup();
    // Closes the popup (or dialog) being drawn.
    void close_popup();

    // ---- shapes: in a canvas (a region of the plugin's window, in its
    // coordinates, clipped to it), or over the whole application window (an
    // overlay, in its pixels). Each shape goes to the innermost one.

    // A canvas where the next widget goes, `width` × `height` (<= 0: the
    // room left), and the mouse over it. Always followed by end_canvas().
    gui_canvas begin_canvas(std::string_view id, double width, double height);
    void end_canvas();
    // Over everything: the window's size. Always followed by end_overlay().
    FORGE_ANNOTATE(forge::perm::global("gui.overlay")) gui_vec2 begin_overlay();
    void end_overlay();

    // A `thickness` <= 0 fills the shape (a line: 1 pixel). A polyline
    // counts as a shape per point (options::max_shapes).
    void draw_line(double x1, double y1, double x2, double y2, int64_t color, double thickness);
    void draw_rect(double x1, double y1, double x2, double y2, int64_t color, double rounding, double thickness);
    void draw_circle(double x, double y, double radius, int64_t color, double thickness);
    void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, int64_t color,
                       double thickness);
    void draw_polyline(const std::vector<gui_vec2>& points, int64_t color, bool closed, double thickness);
    void draw_text(double x, double y, int64_t color, std::string_view text);

private:
    detail::state& s_;
};

// ---- for the host

// The module, for a host: what its plugins have open, its options. It
// outlives the runtimes it is bound to. Several contexts may draw in one
// ImGui frame (several runtimes), one after another.
class context {
public:
    explicit context(const options& o = {});
    ~context();
    context(const context&) = delete;
    context& operator=(const context&) = delete;
    context(context&&) = delete;
    context& operator=(context&&) = delete;

    // Registers library "imgui" with `registry`: service gui, event
    // gui.frame, permissions gui.modal and gui.overlay.
    void bind(Registry& registry);

    // Lets the plugins draw this frame: gui.frame(dt) to each in its turn,
    // what it left open closed after it. On the main thread, inside an
    // ImGui frame, outside the host's own windows. Throws std::logic_error
    // otherwise, or if the ImGui linked into the module has no context
    // (another copy of ImGui: see FORGE_IMGUI_TARGET).
    void draw_plugins(Events& events, double dt);

private:
    std::unique_ptr<detail::state> state_;
};

// clang-format off: its namespace-comment fixer misreads FORGE_ANNOTATE(...).
} // namespace imgui
// clang-format on

} // namespace forge::modules
