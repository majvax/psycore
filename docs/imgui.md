# The ImGui module

Plugins draw windows and widgets in the host's [Dear ImGui](https://github.com/ocornut/imgui)
through service `gui` (`<forge/modules/imgui.hpp>`). It is built with
`FORGE_MODULE_IMGUI`, off by default, as a target of its own,
`forge::module_imgui`, so only the hosts that use it link ImGui.

The host keeps everything ImGui needs: the window, the context, the
platform and renderer backends, its own UI. The module adds one step to the
host's frame, in which each plugin draws in its turn:

```cpp
#include <forge/modules/imgui.hpp>

forge::modules::imgui::context gui({.max_windows = 8});   // outlives the runtime
forge::Runtime runtime(config);
gui.bind(runtime.registry());                              // library "imgui"
runtime.load_plugins("plugins");
runtime.start();

while (running) {
    // ... the backends' NewFrame
    ImGui::NewFrame();
    draw_my_own_ui();
    gui.draw_plugins(runtime.events(), io.DeltaTime);      // event gui.frame(dt)
    ImGui::Render();
    // ... the renderer
    runtime.pump();
}
```

`draw_plugins` must be called on the main thread, inside an ImGui frame,
outside any of the host's windows. Otherwise it throws `std::logic_error`.
It sends event `gui.frame` with `Events::broadcast`: every subscriber gets
it, whatever an earlier one returned. After each plugin's handler, the
module closes anything that plugin left open.

## One ImGui

The module and the host must use the same copy of ImGui. ImGui keeps its
current context in a global, so a second copy would have none.

- The host has its own ImGui target: set `FORGE_IMGUI_TARGET` to it, and
  define that target before Forge. The module links it. In this case
  `cmake --install` leaves the module out, because it depends on a target
  that isn't Forge's.
- Otherwise Forge fetches Dear ImGui `FORGE_IMGUI_VERSION` (1.93.1 by
  default) and builds its core as `forge::imgui`, without any backend. The
  host links that target and compiles the backends it uses from
  `FORGE_IMGUI_SOURCE_DIR/backends` (examples/imgui does this for GLFW and
  OpenGL 3).

When `draw_plugins` finds no ImGui context, it says so.

## In a plugin

```toml
[integration]
services = ["gui"]

[integration.events]
subscribe = ["gui.frame"]
```

```lua
local gui <const> = forge.service.gui
local count = 0

forge.events.on("gui.frame", function(dt)
    gui.set_next_window_size(300, 0, false)        -- its first frame only
    if gui.begin_window("Counter", {}) then
        if gui.button("+1") then count = count + 1 end
        gui.same_line()
        gui.text("count: " .. count)
    end
    gui.end_window()                               -- always, as ImGui::End
end)
```

It's immediate mode, as in ImGui. The plugin keeps its own state and draws
all of it on every frame. A widget that edits a value takes the current
value and returns the new one, for example
`speed = gui.slider_float("speed", speed, 0, 10)`. Labels work as in ImGui:
`"Save##2"` shows "Save", and `gui.push_id` scopes ids, so rows can reuse
the same labels. Sizes are ImGui pixels. Colors are integers written
`0xRRGGBBAA`, so `0xFF0000FF` is opaque red.

| | |
| --- | --- |
| windows | `begin_window(title, flags)` and `end_window()`, `set_next_window_pos/size(…, always)`, `begin_child(id, w, h, border)` and `end_child()`, `is_window_focused()` |
| layout | `same_line`, `new_line`, `separator`, `separator_text`, `spacing`, `indent`, `unindent`, `dummy`, `begin_group`/`end_group`, `set_next_item_width`, `available() -> gui_vec2`, `push_id`/`pop_id` |
| text | `text`, `text_colored`, `text_disabled`, `text_wrapped`, `bullet_text`, `label_text` |
| widgets | `button`, `small_button`, `checkbox`, `radio_button`, `selectable`, `slider_float`, `slider_int`, `drag_float`, `drag_int`, `input_double`, `input_int`, `input_text`, `input_multiline`, `combo`, `list_box`, `color_edit`, `progress_bar` |
| the last widget | `is_item_hovered`, `is_item_active`, `is_item_clicked`, `tooltip(text)` |
| trees, menus, tabs | `tree_node`/`tree_pop`, `collapsing_header`, `begin_menu_bar`/`end_menu_bar`, `begin_menu`/`end_menu`, `menu_item`, `begin_tab_bar`/`end_tab_bar`, `begin_tab_item`/`end_tab_item` |
| tables | `begin_table(id, columns, flags)`, `table_setup_column`, `table_headers_row`, `table_next_row`, `table_next_column`, `end_table` |
| popups | `open_popup(id)`, `begin_popup(id)`, `begin_modal(title)` (permission `gui.modal`), `end_popup`, `close_popup` |
| shapes | `begin_canvas(id, w, h) -> gui_canvas` and `end_canvas()`, `begin_overlay()` and `end_overlay()` (permission `gui.overlay`), `draw_line`, `draw_rect`, `draw_circle`, `draw_triangle`, `draw_polyline`, `draw_text` |

Window flags are `no_resize`, `no_collapse`, `no_scrollbar`, `auto_resize`,
`menu_bar`, `horizontal_scrollbar` and `no_saved_settings`.
`begin_overlay_window` also accepts `no_title_bar`, `no_background` and
`no_move`, and needs `gui.overlay`. Table flags are `borders`, `row_bg`,
`resizable` and `sizing_fixed`.

### Shapes

A shape is drawn in a **canvas**: a region of the plugin's own window, laid
out like a widget. Its coordinates start at the canvas's top left corner,
and the shape is clipped to it. `begin_canvas` returns the canvas's size
and the mouse over it:

```lua
local c = gui.begin_canvas("plot", 0, 200)          -- the width left, 200 high
gui.draw_rect(0, 0, c.width, c.height, 0x15181DFF, 6, 0)          -- thickness 0: filled
gui.draw_polyline(points, 0x4FC3F7FF, false, 2)     -- points: { {x=, y=}, ... }
if c.hovered then gui.draw_circle(c.mouse_x, c.mouse_y, 4, 0xFFFFFFFF, 0) end
gui.end_canvas()
```

An **overlay** draws over the whole application window, in its pixels, and
needs permission `gui.overlay`.

## What a plugin cannot do to the host

ImGui trusts its caller: a missing `End()` or an extra `PopID()` is an
assertion, and any window can be drawn over any other. The module stands
between plugins and ImGui:

- **Every call is checked first.** The module keeps the stack of what each
  plugin opened. Calls ImGui would assert on fail for the plugin instead, as
  an error it can catch with `pcall`:
  - an end that doesn't match what is open;
  - a widget outside a window;
  - a table column after the first row, or a table that changes its column
    count within a frame;
  - a slider range ImGui refuses;
  - a number that isn't finite.

  The plugin's error says what is open, for example
  `gui.end_child: a window (end_window) is open, not a child region`.
- **What a plugin leaves open is closed.** This covers a forgotten end, an
  error halfway through a window, or a handler that returns early. After the
  module's own unwinding, ImGui's error recovery checks that the stack is
  back where the host left it.
- **Its windows are its own.** A plugin's window `Settings` gets the ImGui
  name `Settings [com.example.notes]###forge/com.example.notes/Settings`:
  - its id is under the plugin's own, so it never reaches the host's
    `Settings` window or another plugin's;
  - its title shows which plugin it is (`options::label_windows`);
  - a title with a second `###`, which would restart the id, is refused.

  Dialogs are named the same way.
- **Covering the host's UI needs a permission.** Without permissions, a
  plugin draws in windows with a title bar, which the user can move,
  collapse and see the owner of, and its shapes stay inside its own canvases.
  - `gui.modal` allows dialogs that block the application. The user can
    always close one, with its close button or Escape.
  - `gui.overlay` allows drawing over the whole window, and windows without
    a title bar, a background or moving, such as a HUD.
- **A plugin can't take the frame away from the others.** `gui.frame` goes
  out by broadcast, so a handler that returns `true` doesn't stop the
  plugins after it.
- **A frame is bounded.** Each plugin may begin `max_windows` windows and
  draw `max_shapes` shapes per frame, and keep at most `max_depth` scopes
  open. Texts are at most `max_text_bytes`, lists and polylines at most
  `max_items` items (`options`). The plugin's CPU time per call is bounded
  like any other call (`Config::limits`).

Calls outside a turn fail too: for example, from `on_load`, from a task, or
after the frame.

## Bindings

The module is a library like any other, so its schema comes from its
header:

```cmake
forge_add_services(imgui_schema OUTPUT_NAME imgui LIBRARY imgui
                   HEADERS "${forge_SOURCE_DIR}/include/forge/modules/imgui.hpp" LINK forge::module_imgui)
```

This gives `imgui.forge.json` for Rust plugins (`FORGE_SCHEMA`) and
`imgui.lua` for lua-language-server, with every method documented.

## The example

`examples/imgui` is a host with GLFW and OpenGL 3, and two Lua plugins: a
to-do list (text fields, checkboxes, buttons) and an oscilloscope (sliders,
a canvas with polylines, the mouse over it). The host's own window lists the
plugins with a Reload button for each: edit a plugin's `main.lua` and click
Reload. `--headless N` draws N frames without a window and prints the
plugins' windows. CI runs the example this way, and so does a build without
GLFW.

```sh
cmake --preset modules && cmake --build --preset modules
./build/modules/examples/imgui/forge-example-imgui
```
