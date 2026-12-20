// The ImGui module: services gui and draw over the host's Dear ImGui (see
// forge/modules/imgui.hpp, docs/imgui.md).
//
// A plugin's calls come in its turn of draw_plugins. The module keeps the
// stack of what plugins opened (windows, tables, ids...) and checks each
// call against it before ImGui sees it: a call ImGui would assert on fails
// for the plugin instead. After a plugin's turn, what it left open is closed
// in order, and ImGui's own recovery checks nothing is left over.
#include <forge/modules/imgui.hpp>

#include <forge/error.hpp>
#include <forge/registry.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace forge::modules::imgui::detail {

namespace {

// What a plugin can have open.
enum class kind : uint8_t {
    window,
    child,
    group,
    id,
    tree,
    menu_bar,
    menu,
    tab_bar,
    tab_item,
    table,
    popup,
    canvas,
    overlay,
};

constexpr std::string_view name_of(kind k)
{
    switch (k) {
    case kind::window: return "a window (end_window)";
    case kind::child: return "a child region (end_child)";
    case kind::group: return "a group (end_group)";
    case kind::id: return "an id (pop_id)";
    case kind::tree: return "a tree node (tree_pop)";
    case kind::menu_bar: return "a menu bar (end_menu_bar)";
    case kind::menu: return "a menu (end_menu)";
    case kind::tab_bar: return "a tab bar (end_tab_bar)";
    case kind::tab_item: return "a tab (end_tab_item)";
    case kind::table: return "a table (end_table)";
    case kind::popup: return "a popup (end_popup)";
    case kind::canvas: return "a canvas (end_canvas)";
    case kind::overlay: return "an overlay (end_overlay)";
    }
    return "?";
}

struct scope {
    kind k = kind::window;
    std::string owner;
    ImDrawList* draw = nullptr; // canvas, overlay: where shapes go
    ImVec2 origin{}; // canvas, overlay: where (0, 0) is
    int32_t columns = 0; // table
    int32_t declared = 0; // table: columns set up
    bool rows = false; // table: a row was begun (no more set up)
};

struct counts {
    uint32_t windows = 0;
    uint32_t shapes = 0;
};

[[noreturn]] void fail(errc code, std::string message)
{
    throw forge::error(code, std::move(message));
}

// Colors: 0xRRGGBBAA from plugins, ImGui's packed ABGR inside.
ImU32 to_color(int64_t c, std::string_view what)
{
    if (c < 0 || c > 0xFFFF'FFFFLL) {
        fail(errc::invalid_argument, std::format("{}: color {} is not 0xRRGGBBAA", what, c));
    }
    const auto u = static_cast<uint32_t>(c);
    return IM_COL32((u >> 24U) & 0xFFU, (u >> 16U) & 0xFFU, (u >> 8U) & 0xFFU, u & 0xFFU);
}

int64_t from_color(const ImVec4& c)
{
    const auto byte = [](float f) { return static_cast<uint32_t>(std::lround(std::clamp(f, 0.0F, 1.0F) * 255.0F)); };
    return static_cast<int64_t>((byte(c.x) << 24U) | (byte(c.y) << 16U) | (byte(c.z) << 8U) | byte(c.w));
}

// A finite number, as ImGui's float; coordinates far off the screen are
// clamped (floats lose them, ImGui's sizes overflow).
float number(double v, std::string_view what, std::string_view arg, double limit = 1e6)
{
    if (!std::isfinite(v)) {
        fail(errc::invalid_argument, std::format("{}: {} is not a finite number", what, arg));
    }
    return static_cast<float>(std::clamp(v, -limit, limit));
}

} // namespace

class state {
public:
    options opts;
    bool drawing = false;

    // ---- checks, for each call

    // The plugin calling, during its turn; it may only work on its own scopes.
    std::string_view caller(std::string_view what) const
    {
        if (!drawing) {
            fail(errc::failed, std::format("{}: only while drawing (in a handler of event gui.frame)", what));
        }
        const std::string_view c = forge::caller();
        if (c.empty()) {
            fail(errc::failed, std::format("{}: for plugins", what));
        }
        if (!stack_.empty() && stack_.back().owner != c) {
            fail(errc::denied, std::format("{}: what is open is plugin {}'s", what, stack_.back().owner));
        }
        return c;
    }

    // In one of the caller's windows: widgets, layout.
    std::string_view in_window(std::string_view what) const
    {
        const std::string_view c = caller(what);
        for (const scope& s : std::views::reverse(stack_)) {
            if (s.k == kind::window) {
                if (s.owner != c) {
                    break;
                }
                return c;
            }
        }
        fail(errc::failed, std::format("{}: in a window of the plugin's (begin_window)", what));
    }

    // A widget's: its pending width given.
    void widget(std::string_view what, bool sized = true)
    {
        in_window(what);
        if (sized && next_width_) {
            ImGui::SetNextItemWidth(*next_width_);
        }
        if (sized) {
            next_width_.reset();
        }
    }

    // The innermost scope, of kind `k`.
    scope& top(kind k, std::string_view what)
    {
        caller(what);
        if (stack_.empty() || stack_.back().k != k) {
            fail(errc::failed, std::format("{}: {} is open, not {}", what,
                                           stack_.empty() ? "nothing" : name_of(stack_.back().k), name_of(k)));
        }
        return stack_.back();
    }

    [[nodiscard]] bool has_open(kind k, std::string_view c) const
    {
        return std::ranges::any_of(stack_, [&](const scope& s) { return s.k == k && s.owner == c; });
    }

    // Before a begin: room for one more scope.
    void reserve(std::string_view what) const
    {
        if (stack_.size() >= opts.max_depth) {
            fail(errc::failed, std::format("{}: more than {} scopes open", what, opts.max_depth));
        }
    }

    void push(scope s) { stack_.push_back(std::move(s)); }
    [[nodiscard]] const scope* innermost() const { return stack_.empty() ? nullptr : &stack_.back(); }

    // Ends the innermost scope, which must be of kind `k`.
    void end(kind k, std::string_view what)
    {
        scope s = top(k, what);
        stack_.pop_back();
        close(s);
    }

    std::string text(std::string_view s, std::string_view what) const
    {
        if (s.size() > opts.max_text_bytes) {
            fail(errc::invalid_argument, std::format("{}: a text of {} bytes (at most {})", what, s.size(),
                                                     opts.max_text_bytes));
        }
        return std::string(s);
    }

    std::vector<std::string> items(const std::vector<std::string>& in, std::string_view what) const
    {
        if (in.size() > opts.max_items) {
            fail(errc::invalid_argument, std::format("{}: {} items (at most {})", what, in.size(), opts.max_items));
        }
        std::vector<std::string> out;
        out.reserve(in.size());
        for (const std::string& s : in) {
            out.push_back(text(s, what));
        }
        return out;
    }

    void count_window(std::string_view c, std::string_view what)
    {
        counts& n = counts_[std::string(c)];
        if (n.windows >= opts.max_windows) {
            fail(errc::failed, std::format("{}: more than {} windows this frame", what, opts.max_windows));
        }
        ++n.windows;
    }

    void count_shapes(std::string_view c, uint32_t shapes, std::string_view what)
    {
        counts& n = counts_[std::string(c)];
        if (shapes > opts.max_shapes - std::min(n.shapes, opts.max_shapes)) {
            fail(errc::failed, std::format("{}: more than {} shapes this frame", what, opts.max_shapes));
        }
        n.shapes += shapes;
    }

    // A table's columns: ImGui asserts if the same table changes its count
    // within a frame.
    void table_columns(ImGuiID id, int32_t columns, std::string_view what)
    {
        const auto [it, added] = tables_.try_emplace(id, columns);
        if (!added && it->second != columns) {
            fail(errc::invalid_argument, std::format("{}: this table had {} columns earlier this frame", what,
                                                     it->second));
        }
    }

    // ---- what is pending for the next window, the next widget

    struct next_window {
        std::optional<std::pair<ImVec2, ImGuiCond>> pos;
        std::optional<std::pair<ImVec2, ImGuiCond>> size;
    };
    next_window next;
    void set_next_width(float w) { next_width_ = w; }

    // ---- frames and turns

    void begin_frame()
    {
        drawing = true;
        counts_.clear();
        tables_.clear();
        ImGui::ErrorRecoveryStoreState(&recovery_);
    }

    // After a plugin's turn: what it left open, closed.
    void end_turn()
    {
        while (!stack_.empty()) {
            scope s = std::move(stack_.back());
            stack_.pop_back();
            close(s);
        }
        next = {};
        next_width_.reset();
        // Nothing should be left: ImGui's own recovery, in case.
        ImGui::ErrorRecoveryTryToRecoverState(&recovery_);
    }

    void end_frame()
    {
        end_turn();
        drawing = false;
    }

private:
    static void close(const scope& s)
    {
        switch (s.k) {
        case kind::window: ImGui::End(); break;
        case kind::child: ImGui::EndChild(); break;
        case kind::group: ImGui::EndGroup(); break;
        case kind::id: ImGui::PopID(); break;
        case kind::tree: ImGui::TreePop(); break;
        case kind::menu_bar: ImGui::EndMenuBar(); break;
        case kind::menu: ImGui::EndMenu(); break;
        case kind::tab_bar: ImGui::EndTabBar(); break;
        case kind::tab_item: ImGui::EndTabItem(); break;
        case kind::table: ImGui::EndTable(); break;
        case kind::popup: ImGui::EndPopup(); break;
        case kind::canvas: s.draw->PopClipRect(); break;
        case kind::overlay: break;
        }
    }

    std::vector<scope> stack_;
    std::unordered_map<std::string, counts> counts_; // this frame, per plugin
    std::unordered_map<ImGuiID, int32_t> tables_; // this frame: tables' columns
    std::optional<float> next_width_;
    ImGuiErrorRecoveryState recovery_{};
};

namespace {

// A window's (or dialog's) ImGui name: what it shows, the plugin's id after
// it (options::label_windows), and an id under the plugin's ("###forge/<plugin>/..."),
// so that no title reaches the host's windows or another plugin's.
std::string window_name(const state& s, std::string_view plugin, std::string_view title, std::string_view what)
{
    const std::string t = s.text(title, what);
    std::string_view shown = t;
    std::string_view id = t;
    if (const size_t hidden = t.find("###"); hidden != std::string::npos) {
        shown = std::string_view(t).substr(0, hidden);
        id = std::string_view(t).substr(hidden + 3);
    } else if (const size_t suffix = t.find("##"); suffix != std::string::npos) {
        shown = std::string_view(t).substr(0, suffix);
    }
    // ImGui starts a window's id again at each "###": one more in the id
    // would leave the plugin's prefix out of it.
    if (id.find("###") != std::string_view::npos) {
        fail(errc::invalid_argument, std::format("{}: '###' twice in a title", what));
    }
    std::string name(shown);
    if (s.opts.label_windows) {
        name += std::format(" [{}]", plugin);
    }
    name += std::format("###forge/{}/{}", plugin, id);
    return name;
}

struct flag {
    std::string_view name;
    int value;
    bool overlay; // needs begin_overlay_window
};

constexpr flag window_flags[] = {
    {"no_resize", ImGuiWindowFlags_NoResize, false},
    {"no_collapse", ImGuiWindowFlags_NoCollapse, false},
    {"no_scrollbar", ImGuiWindowFlags_NoScrollbar, false},
    {"auto_resize", ImGuiWindowFlags_AlwaysAutoResize, false},
    {"menu_bar", ImGuiWindowFlags_MenuBar, false},
    {"horizontal_scrollbar", ImGuiWindowFlags_HorizontalScrollbar, false},
    {"no_saved_settings", ImGuiWindowFlags_NoSavedSettings, false},
    {"no_title_bar", ImGuiWindowFlags_NoTitleBar, true},
    {"no_background", ImGuiWindowFlags_NoBackground, true},
    {"no_move", ImGuiWindowFlags_NoMove, true},
};

constexpr flag table_flags[] = {
    {"borders", ImGuiTableFlags_Borders, false},
    {"row_bg", ImGuiTableFlags_RowBg, false},
    {"resizable", ImGuiTableFlags_Resizable, false},
    {"sizing_fixed", ImGuiTableFlags_SizingFixedFit, false},
};

int parse_flags(std::span<const flag> known, const std::vector<std::string>& given, bool overlay,
                std::string_view what)
{
    int out = 0;
    for (const std::string& name : given) {
        const auto it = std::ranges::find(known, name, &flag::name);
        if (it == known.end()) {
            std::string list;
            for (const flag& f : known) {
                if (overlay || !f.overlay) {
                    list += (list.empty() ? "" : ", ") + std::string(f.name);
                }
            }
            fail(errc::invalid_argument, std::format("{}: unknown flag '{}' (one of {})", what, name, list));
        }
        if (it->overlay && !overlay) {
            fail(errc::invalid_argument,
                 std::format("{}: flag {} is for begin_overlay_window (permission gui.overlay)", what, name));
        }
        out |= it->value;
    }
    return out;
}

bool begin_window(state& s, std::string_view title, const std::vector<std::string>& flags, bool overlay,
                  std::string_view what)
{
    const std::string_view c = s.caller(what);
    const int f = parse_flags(window_flags, flags, overlay, what);
    const std::string name = window_name(s, c, title, what);
    s.reserve(what);
    s.count_window(c, what);
    if (s.next.pos) {
        ImGui::SetNextWindowPos(s.next.pos->first, s.next.pos->second);
    }
    if (s.next.size) {
        ImGui::SetNextWindowSize(s.next.size->first, s.next.size->second);
    }
    s.next = {};
    const bool open = ImGui::Begin(name.c_str(), nullptr, f);
    s.push({.k = kind::window, .owner = std::string(c)});
    return open;
}

// Text in ImGui: never a format string.
void unformatted(const std::string& t)
{
    ImGui::TextUnformatted(t.data(), t.data() + t.size());
}

// A text field's new text: edited in a buffer of the largest text allowed.
std::string edit_text(const state& s, const std::string& label, std::string_view value, const std::string* hint,
                      const ImVec2* multiline, std::string_view what)
{
    std::string buffer = s.text(value, what);
    buffer.resize(size_t{s.opts.max_text_bytes} + 1, '\0');
    if (multiline != nullptr) {
        ImGui::InputTextMultiline(label.c_str(), buffer.data(), buffer.size(), *multiline);
    } else if (hint != nullptr && !hint->empty()) {
        ImGui::InputTextWithHint(label.c_str(), hint->c_str(), buffer.data(), buffer.size());
    } else {
        ImGui::InputText(label.c_str(), buffer.data(), buffer.size());
    }
    buffer.resize(std::char_traits<char>::length(buffer.c_str()));
    return buffer;
}

std::vector<const char*> pointers(const std::vector<std::string>& items)
{
    std::vector<const char*> out;
    out.reserve(items.size());
    for (const std::string& s : items) {
        out.push_back(s.c_str());
    }
    return out;
}

// A shape's draw list and origin: the innermost scope, a canvas or an overlay.
const scope& shape_target(state& s, uint32_t shapes, std::string_view what)
{
    const std::string_view c = s.caller(what);
    const scope* t = s.innermost();
    if (t == nullptr || (t->k != kind::canvas && t->k != kind::overlay)) {
        fail(errc::failed, std::format("{}: in a canvas or an overlay (begin_canvas, begin_overlay)", what));
    }
    s.count_shapes(c, shapes, what);
    return *t;
}

ImVec2 point(const scope& t, double x, double y, std::string_view what)
{
    return {t.origin.x + number(x, what, "x"), t.origin.y + number(y, what, "y")};
}

} // namespace

} // namespace forge::modules::imgui::detail

namespace forge::modules::imgui {

using detail::kind;

// ------------------------------------------------------------------ gui: windows

bool gui_service::begin_window(std::string_view title, const std::vector<std::string>& flags)
{
    return detail::begin_window(s_, title, flags, false, "gui.begin_window");
}

bool gui_service::begin_overlay_window(std::string_view title, const std::vector<std::string>& flags)
{
    return detail::begin_window(s_, title, flags, true, "gui.begin_overlay_window");
}

void gui_service::end_window()
{
    s_.end(kind::window, "gui.end_window");
}

void gui_service::set_next_window_pos(double x, double y, bool always)
{
    constexpr std::string_view what = "gui.set_next_window_pos";
    s_.caller(what);
    s_.next.pos = {{detail::number(x, what, "x"), detail::number(y, what, "y")},
                   always ? ImGuiCond_Always : ImGuiCond_FirstUseEver};
}

void gui_service::set_next_window_size(double width, double height, bool always)
{
    constexpr std::string_view what = "gui.set_next_window_size";
    s_.caller(what);
    const ImVec2 size{std::max(0.0F, detail::number(width, what, "width")),
                      std::max(0.0F, detail::number(height, what, "height"))};
    s_.next.size = {size, always ? ImGuiCond_Always : ImGuiCond_FirstUseEver};
}

bool gui_service::begin_child(std::string_view id, double width, double height, bool border)
{
    constexpr std::string_view what = "gui.begin_child";
    const std::string_view c = s_.in_window(what);
    const std::string label = s_.text(id, what);
    const ImVec2 size{detail::number(width, what, "width"), detail::number(height, what, "height")};
    s_.reserve(what);
    const bool visible = ImGui::BeginChild(label.c_str(), size, border ? ImGuiChildFlags_Borders : ImGuiChildFlags_None);
    s_.push({.k = kind::child, .owner = std::string(c)});
    return visible;
}

void gui_service::end_child()
{
    s_.end(kind::child, "gui.end_child");
}

bool gui_service::is_window_focused()
{
    s_.in_window("gui.is_window_focused");
    return ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
}

// ------------------------------------------------------------------ gui: layout

void gui_service::same_line()
{
    s_.widget("gui.same_line", false);
    ImGui::SameLine();
}

void gui_service::new_line()
{
    s_.widget("gui.new_line", false);
    ImGui::NewLine();
}

void gui_service::separator()
{
    s_.widget("gui.separator", false);
    ImGui::Separator();
}

void gui_service::separator_text(std::string_view text)
{
    constexpr std::string_view what = "gui.separator_text";
    s_.widget(what, false);
    ImGui::SeparatorText(s_.text(text, what).c_str());
}

void gui_service::spacing()
{
    s_.widget("gui.spacing", false);
    ImGui::Spacing();
}

void gui_service::indent(double width)
{
    constexpr std::string_view what = "gui.indent";
    s_.widget(what, false);
    ImGui::Indent(detail::number(width, what, "width", 1e4));
}

void gui_service::unindent(double width)
{
    constexpr std::string_view what = "gui.unindent";
    s_.widget(what, false);
    ImGui::Unindent(detail::number(width, what, "width", 1e4));
}

void gui_service::dummy(double width, double height)
{
    constexpr std::string_view what = "gui.dummy";
    s_.widget(what, false);
    ImGui::Dummy({std::max(0.0F, detail::number(width, what, "width")),
                  std::max(0.0F, detail::number(height, what, "height"))});
}

void gui_service::begin_group()
{
    constexpr std::string_view what = "gui.begin_group";
    const std::string_view c = s_.in_window(what);
    s_.reserve(what);
    ImGui::BeginGroup();
    s_.push({.k = kind::group, .owner = std::string(c)});
}

void gui_service::end_group()
{
    s_.end(kind::group, "gui.end_group");
}

void gui_service::set_next_item_width(double width)
{
    constexpr std::string_view what = "gui.set_next_item_width";
    s_.in_window(what);
    s_.set_next_width(detail::number(width, what, "width"));
}

gui_vec2 gui_service::available()
{
    s_.in_window("gui.available");
    const ImVec2 a = ImGui::GetContentRegionAvail();
    return {.x = static_cast<double>(a.x), .y = static_cast<double>(a.y)};
}

void gui_service::push_id(std::string_view id)
{
    constexpr std::string_view what = "gui.push_id";
    const std::string_view c = s_.in_window(what);
    const std::string i = s_.text(id, what);
    s_.reserve(what);
    ImGui::PushID(i.data(), i.data() + i.size());
    s_.push({.k = kind::id, .owner = std::string(c)});
}

void gui_service::pop_id()
{
    s_.end(kind::id, "gui.pop_id");
}

// ------------------------------------------------------------------ gui: text

void gui_service::text(std::string_view text)
{
    constexpr std::string_view what = "gui.text";
    s_.widget(what, false);
    detail::unformatted(s_.text(text, what));
}

void gui_service::text_colored(int64_t color, std::string_view text)
{
    constexpr std::string_view what = "gui.text_colored";
    s_.widget(what, false);
    const std::string t = s_.text(text, what);
    ImGui::PushStyleColor(ImGuiCol_Text, detail::to_color(color, what));
    detail::unformatted(t);
    ImGui::PopStyleColor();
}

void gui_service::text_disabled(std::string_view text)
{
    constexpr std::string_view what = "gui.text_disabled";
    s_.widget(what, false);
    const std::string t = s_.text(text, what);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    detail::unformatted(t);
    ImGui::PopStyleColor();
}

void gui_service::text_wrapped(std::string_view text)
{
    constexpr std::string_view what = "gui.text_wrapped";
    s_.widget(what, false);
    const std::string t = s_.text(text, what);
    ImGui::PushTextWrapPos(0.0F);
    detail::unformatted(t);
    ImGui::PopTextWrapPos();
}

void gui_service::bullet_text(std::string_view text)
{
    constexpr std::string_view what = "gui.bullet_text";
    s_.widget(what, false);
    ImGui::Bullet();
    detail::unformatted(s_.text(text, what));
}

void gui_service::label_text(std::string_view label, std::string_view text)
{
    constexpr std::string_view what = "gui.label_text";
    s_.widget(what);
    ImGui::LabelText(s_.text(label, what).c_str(), "%s", s_.text(text, what).c_str());
}

// ------------------------------------------------------------------ gui: widgets

bool gui_service::button(std::string_view label)
{
    constexpr std::string_view what = "gui.button";
    s_.widget(what, false);
    return ImGui::Button(s_.text(label, what).c_str());
}

bool gui_service::small_button(std::string_view label)
{
    constexpr std::string_view what = "gui.small_button";
    s_.widget(what, false);
    return ImGui::SmallButton(s_.text(label, what).c_str());
}

bool gui_service::checkbox(std::string_view label, bool value)
{
    constexpr std::string_view what = "gui.checkbox";
    s_.widget(what, false);
    ImGui::Checkbox(s_.text(label, what).c_str(), &value);
    return value;
}

bool gui_service::radio_button(std::string_view label, bool active)
{
    constexpr std::string_view what = "gui.radio_button";
    s_.widget(what, false);
    return ImGui::RadioButton(s_.text(label, what).c_str(), active);
}

bool gui_service::selectable(std::string_view label, bool selected)
{
    constexpr std::string_view what = "gui.selectable";
    s_.widget(what, false);
    return ImGui::Selectable(s_.text(label, what).c_str(), selected);
}

double gui_service::slider_float(std::string_view label, double value, double min, double max)
{
    constexpr std::string_view what = "gui.slider_float";
    s_.widget(what);
    // ImGui asserts on ranges past half the largest double.
    constexpr double limit = 1e300;
    if (!std::isfinite(value) || !std::isfinite(min) || !std::isfinite(max) || std::abs(min) > limit
        || std::abs(max) > limit) {
        detail::fail(errc::invalid_argument, std::format("{}: value, min and max are finite, within ±1e300", what));
    }
    ImGui::SliderScalar(s_.text(label, what).c_str(), ImGuiDataType_Double, &value, &min, &max, "%.3f");
    return value;
}

int32_t gui_service::slider_int(std::string_view label, int32_t value, int32_t min, int32_t max)
{
    constexpr std::string_view what = "gui.slider_int";
    s_.widget(what);
    // ImGui asserts on ranges past half the int32 range.
    constexpr int32_t limit = std::numeric_limits<int32_t>::max() / 2;
    if (min < -limit || max > limit) {
        detail::fail(errc::invalid_argument, std::format("{}: min and max are within ±{}", what, limit));
    }
    int v = value;
    ImGui::SliderInt(s_.text(label, what).c_str(), &v, min, max);
    return v;
}

double gui_service::drag_float(std::string_view label, double value, double speed, double min, double max)
{
    constexpr std::string_view what = "gui.drag_float";
    s_.widget(what);
    if (!std::isfinite(value) || !std::isfinite(speed) || !std::isfinite(min) || !std::isfinite(max)) {
        detail::fail(errc::invalid_argument, std::format("{}: value, speed, min and max are finite", what));
    }
    ImGui::DragScalar(s_.text(label, what).c_str(), ImGuiDataType_Double, &value, static_cast<float>(speed),
                      min == max ? nullptr : &min, min == max ? nullptr : &max, "%.3f");
    return value;
}

int32_t gui_service::drag_int(std::string_view label, int32_t value, double speed, int32_t min, int32_t max)
{
    constexpr std::string_view what = "gui.drag_int";
    s_.widget(what);
    int v = value;
    ImGui::DragInt(s_.text(label, what).c_str(), &v, detail::number(speed, what, "speed"), min, max);
    return v;
}

double gui_service::input_double(std::string_view label, double value)
{
    constexpr std::string_view what = "gui.input_double";
    s_.widget(what);
    if (!std::isfinite(value)) {
        detail::fail(errc::invalid_argument, std::format("{}: value is not a finite number", what));
    }
    ImGui::InputDouble(s_.text(label, what).c_str(), &value);
    return std::isfinite(value) ? value : 0.0;
}

int32_t gui_service::input_int(std::string_view label, int32_t value)
{
    constexpr std::string_view what = "gui.input_int";
    s_.widget(what);
    int v = value;
    ImGui::InputInt(s_.text(label, what).c_str(), &v);
    return v;
}

std::string gui_service::input_text(std::string_view label, std::string_view value, std::string_view hint)
{
    constexpr std::string_view what = "gui.input_text";
    s_.widget(what);
    const std::string l = s_.text(label, what);
    const std::string h = s_.text(hint, what);
    return detail::edit_text(s_, l, value, &h, nullptr, what);
}

std::string gui_service::input_multiline(std::string_view label, std::string_view value, double width,
                                         double height)
{
    constexpr std::string_view what = "gui.input_multiline";
    s_.widget(what);
    const std::string l = s_.text(label, what);
    const ImVec2 size{detail::number(width, what, "width"), detail::number(height, what, "height")};
    return detail::edit_text(s_, l, value, nullptr, &size, what);
}

int32_t gui_service::combo(std::string_view label, int32_t current, const std::vector<std::string>& items)
{
    constexpr std::string_view what = "gui.combo";
    s_.widget(what);
    const std::string l = s_.text(label, what);
    const std::vector<std::string> list = s_.items(items, what);
    const std::vector<const char*> p = detail::pointers(list);
    int v = current;
    ImGui::Combo(l.c_str(), &v, p.data(), static_cast<int>(p.size()));
    return v;
}

int32_t gui_service::list_box(std::string_view label, int32_t current, const std::vector<std::string>& items,
                              int32_t height_in_items)
{
    constexpr std::string_view what = "gui.list_box";
    s_.widget(what);
    const std::string l = s_.text(label, what);
    const std::vector<std::string> list = s_.items(items, what);
    const std::vector<const char*> p = detail::pointers(list);
    int v = current;
    ImGui::ListBox(l.c_str(), &v, p.data(), static_cast<int>(p.size()),
                   height_in_items <= 0 ? -1 : std::min(height_in_items, 1000));
    return v;
}

int64_t gui_service::color_edit(std::string_view label, int64_t color)
{
    constexpr std::string_view what = "gui.color_edit";
    s_.widget(what);
    ImVec4 c = ImGui::ColorConvertU32ToFloat4(detail::to_color(color, what));
    ImGui::ColorEdit4(s_.text(label, what).c_str(), &c.x);
    return detail::from_color(c);
}

void gui_service::progress_bar(double fraction, std::string_view overlay)
{
    constexpr std::string_view what = "gui.progress_bar";
    s_.widget(what);
    const std::string o = s_.text(overlay, what);
    ImGui::ProgressBar(std::clamp(detail::number(fraction, what, "fraction"), 0.0F, 1.0F), {-FLT_MIN, 0.0F},
                       o.empty() ? nullptr : o.c_str());
}

// ------------------------------------------------------------------ gui: the last widget

bool gui_service::is_item_hovered()
{
    s_.in_window("gui.is_item_hovered");
    return ImGui::IsItemHovered();
}

bool gui_service::is_item_active()
{
    s_.in_window("gui.is_item_active");
    return ImGui::IsItemActive();
}

bool gui_service::is_item_clicked()
{
    s_.in_window("gui.is_item_clicked");
    return ImGui::IsItemClicked();
}

void gui_service::tooltip(std::string_view text)
{
    constexpr std::string_view what = "gui.tooltip";
    s_.in_window(what);
    const std::string t = s_.text(text, what);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", t.c_str());
    }
}

// ------------------------------------------------------------------ gui: trees, menus, tabs

bool gui_service::tree_node(std::string_view label)
{
    constexpr std::string_view what = "gui.tree_node";
    const std::string_view c = s_.in_window(what);
    const std::string l = s_.text(label, what);
    s_.reserve(what);
    if (!ImGui::TreeNode(l.c_str())) {
        return false;
    }
    s_.push({.k = kind::tree, .owner = std::string(c)});
    return true;
}

void gui_service::tree_pop()
{
    s_.end(kind::tree, "gui.tree_pop");
}

bool gui_service::collapsing_header(std::string_view label)
{
    constexpr std::string_view what = "gui.collapsing_header";
    s_.widget(what, false);
    return ImGui::CollapsingHeader(s_.text(label, what).c_str());
}

bool gui_service::begin_menu_bar()
{
    constexpr std::string_view what = "gui.begin_menu_bar";
    const std::string_view c = s_.in_window(what);
    s_.reserve(what);
    if (!ImGui::BeginMenuBar()) {
        return false;
    }
    s_.push({.k = kind::menu_bar, .owner = std::string(c)});
    return true;
}

void gui_service::end_menu_bar()
{
    s_.end(kind::menu_bar, "gui.end_menu_bar");
}

bool gui_service::begin_menu(std::string_view label)
{
    constexpr std::string_view what = "gui.begin_menu";
    const std::string_view c = s_.in_window(what);
    const std::string l = s_.text(label, what);
    s_.reserve(what);
    if (!ImGui::BeginMenu(l.c_str())) {
        return false;
    }
    s_.push({.k = kind::menu, .owner = std::string(c)});
    return true;
}

void gui_service::end_menu()
{
    s_.end(kind::menu, "gui.end_menu");
}

bool gui_service::menu_item(std::string_view label, std::string_view shortcut, bool selected)
{
    constexpr std::string_view what = "gui.menu_item";
    s_.widget(what, false);
    const std::string l = s_.text(label, what);
    const std::string k = s_.text(shortcut, what);
    return ImGui::MenuItem(l.c_str(), k.empty() ? nullptr : k.c_str(), selected);
}

bool gui_service::begin_tab_bar(std::string_view id)
{
    constexpr std::string_view what = "gui.begin_tab_bar";
    const std::string_view c = s_.in_window(what);
    const std::string i = s_.text(id, what);
    s_.reserve(what);
    if (!ImGui::BeginTabBar(i.c_str())) {
        return false;
    }
    s_.push({.k = kind::tab_bar, .owner = std::string(c)});
    return true;
}

void gui_service::end_tab_bar()
{
    s_.end(kind::tab_bar, "gui.end_tab_bar");
}

bool gui_service::begin_tab_item(std::string_view label)
{
    constexpr std::string_view what = "gui.begin_tab_item";
    s_.top(kind::tab_bar, what);
    const std::string_view c = s_.in_window(what);
    const std::string l = s_.text(label, what);
    s_.reserve(what);
    if (!ImGui::BeginTabItem(l.c_str())) {
        return false;
    }
    s_.push({.k = kind::tab_item, .owner = std::string(c)});
    return true;
}

void gui_service::end_tab_item()
{
    s_.end(kind::tab_item, "gui.end_tab_item");
}

// ------------------------------------------------------------------ gui: tables

bool gui_service::begin_table(std::string_view id, int32_t columns, const std::vector<std::string>& flags)
{
    constexpr std::string_view what = "gui.begin_table";
    const std::string_view c = s_.in_window(what);
    if (columns < 1 || columns >= IMGUI_TABLE_MAX_COLUMNS) {
        detail::fail(errc::invalid_argument,
                     std::format("{}: {} columns (1 to {})", what, columns, IMGUI_TABLE_MAX_COLUMNS - 1));
    }
    const int f = detail::parse_flags(detail::table_flags, flags, false, what);
    const std::string i = s_.text(id, what);
    s_.reserve(what);
    s_.table_columns(ImGui::GetID(i.c_str()), columns, what);
    if (!ImGui::BeginTable(i.c_str(), columns, f)) {
        return false;
    }
    s_.push({.k = kind::table, .owner = std::string(c), .columns = columns});
    return true;
}

void gui_service::table_setup_column(std::string_view label)
{
    constexpr std::string_view what = "gui.table_setup_column";
    detail::scope& t = s_.top(kind::table, what);
    if (t.rows) {
        detail::fail(errc::failed, std::format("{}: before the table's first row", what));
    }
    if (t.declared >= t.columns) {
        detail::fail(errc::failed, std::format("{}: the table has {} columns", what, t.columns));
    }
    ImGui::TableSetupColumn(s_.text(label, what).c_str());
    ++t.declared;
}

void gui_service::table_headers_row()
{
    detail::scope& t = s_.top(kind::table, "gui.table_headers_row");
    t.rows = true;
    ImGui::TableHeadersRow();
}

void gui_service::table_next_row()
{
    detail::scope& t = s_.top(kind::table, "gui.table_next_row");
    t.rows = true;
    ImGui::TableNextRow();
}

bool gui_service::table_next_column()
{
    detail::scope& t = s_.top(kind::table, "gui.table_next_column");
    t.rows = true;
    return ImGui::TableNextColumn();
}

void gui_service::end_table()
{
    s_.end(kind::table, "gui.end_table");
}

// ------------------------------------------------------------------ gui: popups

void gui_service::open_popup(std::string_view id)
{
    constexpr std::string_view what = "gui.open_popup";
    s_.in_window(what);
    ImGui::OpenPopup(s_.text(id, what).c_str());
}

bool gui_service::begin_popup(std::string_view id)
{
    constexpr std::string_view what = "gui.begin_popup";
    const std::string_view c = s_.in_window(what);
    const std::string i = s_.text(id, what);
    s_.reserve(what);
    if (!ImGui::BeginPopup(i.c_str())) {
        return false;
    }
    s_.push({.k = kind::popup, .owner = std::string(c)});
    return true;
}

bool gui_service::begin_modal(std::string_view title)
{
    constexpr std::string_view what = "gui.begin_modal";
    const std::string_view c = s_.in_window(what);
    // A dialog is a window, named as the plugin's windows are.
    const std::string name = detail::window_name(s_, c, title, what);
    s_.reserve(what);
    s_.count_window(c, what);
    if (!ImGui::IsPopupOpen(name.c_str())) {
        ImGui::OpenPopup(name.c_str());
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, {0.5F, 0.5F});
    bool open = true;
    if (!ImGui::BeginPopupModal(name.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        return false;
    }
    if (!open || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
                  && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return false;
    }
    s_.push({.k = kind::popup, .owner = std::string(c)});
    return true;
}

void gui_service::end_popup()
{
    s_.end(kind::popup, "gui.end_popup");
}

void gui_service::close_popup()
{
    constexpr std::string_view what = "gui.close_popup";
    const std::string_view c = s_.caller(what);
    if (!s_.has_open(kind::popup, c)) {
        detail::fail(errc::failed, std::format("{}: in a popup (begin_popup, begin_modal)", what));
    }
    ImGui::CloseCurrentPopup();
}

// ------------------------------------------------------------------ gui: shapes

gui_canvas gui_service::begin_canvas(std::string_view id, double width, double height)
{
    constexpr std::string_view what = "gui.begin_canvas";
    const std::string_view c = s_.in_window(what);
    const std::string i = s_.text(id, what);
    const float w = detail::number(width, what, "width");
    const float h = detail::number(height, what, "height");
    s_.reserve(what);
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const ImVec2 size{std::max(1.0F, w > 0 ? w : room.x), std::max(1.0F, h > 0 ? h : room.y)};
    ImGui::InvisibleButton(i.c_str(), size);
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool hovered = ImGui::IsItemHovered();
    gui_canvas out{
        .width = static_cast<double>(b.x - a.x),
        .height = static_cast<double>(b.y - a.y),
        .mouse_x = static_cast<double>(mouse.x - a.x),
        .mouse_y = static_cast<double>(mouse.y - a.y),
        .hovered = hovered,
        .held = ImGui::IsItemActive(),
        .clicked = ImGui::IsItemDeactivated() && hovered,
    };
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(a, b, true);
    s_.push({.k = kind::canvas, .owner = std::string(c), .draw = draw, .origin = a});
    return out;
}

void gui_service::end_canvas()
{
    s_.end(kind::canvas, "gui.end_canvas");
}

gui_vec2 gui_service::begin_overlay()
{
    constexpr std::string_view what = "gui.begin_overlay";
    const std::string_view c = s_.caller(what);
    s_.reserve(what);
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    s_.push({.k = kind::overlay, .owner = std::string(c), .draw = ImGui::GetForegroundDrawList(viewport),
             .origin = viewport->Pos});
    return {.x = static_cast<double>(viewport->Size.x), .y = static_cast<double>(viewport->Size.y)};
}

void gui_service::end_overlay()
{
    s_.end(kind::overlay, "gui.end_overlay");
}

void gui_service::draw_line(double x1, double y1, double x2, double y2, int64_t color, double thickness)
{
    constexpr std::string_view what = "gui.draw_line";
    const detail::scope& t = detail::shape_target(s_, 1, what);
    const float th = detail::number(thickness, what, "thickness", 1e3);
    t.draw->AddLine(detail::point(t, x1, y1, what), detail::point(t, x2, y2, what), detail::to_color(color, what),
                    th > 0 ? th : 1.0F);
}

void gui_service::draw_rect(double x1, double y1, double x2, double y2, int64_t color, double rounding, double thickness)
{
    constexpr std::string_view what = "gui.draw_rect";
    const detail::scope& t = detail::shape_target(s_, 1, what);
    const ImVec2 a = detail::point(t, x1, y1, what);
    const ImVec2 b = detail::point(t, x2, y2, what);
    const ImU32 col = detail::to_color(color, what);
    const float r = std::max(0.0F, detail::number(rounding, what, "rounding", 1e4));
    const float th = detail::number(thickness, what, "thickness", 1e3);
    if (th > 0) {
        t.draw->AddRect(a, b, col, r, ImDrawFlags_None, th);
    } else {
        t.draw->AddRectFilled(a, b, col, r);
    }
}

void gui_service::draw_circle(double x, double y, double radius, int64_t color, double thickness)
{
    constexpr std::string_view what = "gui.draw_circle";
    const detail::scope& t = detail::shape_target(s_, 1, what);
    const ImVec2 center = detail::point(t, x, y, what);
    const float r = std::max(0.0F, detail::number(radius, what, "radius", 1e5));
    const ImU32 col = detail::to_color(color, what);
    const float th = detail::number(thickness, what, "thickness", 1e3);
    if (th > 0) {
        t.draw->AddCircle(center, r, col, 0, th);
    } else {
        t.draw->AddCircleFilled(center, r, col);
    }
}

void gui_service::draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, int64_t color,
                            double thickness)
{
    constexpr std::string_view what = "gui.draw_triangle";
    const detail::scope& t = detail::shape_target(s_, 1, what);
    const ImVec2 a = detail::point(t, x1, y1, what);
    const ImVec2 b = detail::point(t, x2, y2, what);
    const ImVec2 c = detail::point(t, x3, y3, what);
    const ImU32 col = detail::to_color(color, what);
    const float th = detail::number(thickness, what, "thickness", 1e3);
    if (th > 0) {
        t.draw->AddTriangle(a, b, c, col, th);
    } else {
        t.draw->AddTriangleFilled(a, b, c, col);
    }
}

void gui_service::draw_polyline(const std::vector<gui_vec2>& points, int64_t color, bool closed, double thickness)
{
    constexpr std::string_view what = "gui.draw_polyline";
    if (points.size() > s_.opts.max_items) {
        detail::fail(errc::invalid_argument,
                     std::format("{}: {} points (at most {})", what, points.size(), s_.opts.max_items));
    }
    // One shape per point: what it costs ImGui.
    const detail::scope& t = detail::shape_target(s_, static_cast<uint32_t>(std::max<size_t>(1, points.size())), what);
    std::vector<ImVec2> p;
    p.reserve(points.size());
    for (const gui_vec2& v : points) {
        p.push_back(detail::point(t, v.x, v.y, what));
    }
    const ImU32 col = detail::to_color(color, what);
    const float th = detail::number(thickness, what, "thickness", 1e3);
    if (p.size() < 2) {
        return;
    }
    if (th <= 0 && closed) {
        t.draw->AddConcavePolyFilled(p.data(), static_cast<int>(p.size()), col);
    } else {
        t.draw->AddPolyline(p.data(), static_cast<int>(p.size()), col, closed ? ImDrawFlags_Closed : ImDrawFlags_None,
                            th > 0 ? th : 1.0F);
    }
}

void gui_service::draw_text(double x, double y, int64_t color, std::string_view text)
{
    constexpr std::string_view what = "gui.draw_text";
    const detail::scope& t = detail::shape_target(s_, 1, what);
    const std::string s = s_.text(text, what);
    t.draw->AddText(detail::point(t, x, y, what), detail::to_color(color, what), s.data(), s.data() + s.size());
}

// ------------------------------------------------------------------ the host

context::context(const options& o) : state_(std::make_unique<detail::state>())
{
    state_->opts = o;
}

context::~context() = default;

void context::bind(Registry& registry)
{
#if FORGE_HAS_REFLECTION // (editors without reflection: FORGE_TOOLING_ONLY)
    registry.add_library<^^forge::modules::imgui>(*state_);
#else
    (void)registry;
#endif
}

void context::draw_plugins(Events& events, double dt)
{
    detail::state& s = *state_;
    if (s.drawing) {
        throw std::logic_error("forge::modules::imgui::context::draw_plugins: called while its plugins draw");
    }
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (g == nullptr) {
        throw std::logic_error("forge::modules::imgui::context::draw_plugins: no ImGui context in the module's "
                               "ImGui (is the host's another copy? Link one ImGui: FORGE_IMGUI_TARGET)");
    }
    if (!g->WithinFrameScope) {
        throw std::logic_error("forge::modules::imgui::context::draw_plugins: outside an ImGui frame "
                               "(between ImGui::NewFrame() and ImGui::Render())");
    }
    // NewFrame leaves ImGui's implicit window open: anything over it is the host's.
    if (g->CurrentWindowStack.Size > 1) {
        throw std::logic_error("forge::modules::imgui::context::draw_plugins: in a window of the host's (end it "
                               "first)");
    }
    s.begin_frame();
    struct done {
        explicit done(detail::state& st) : s(st) { }
        done(const done&) = delete;
        done& operator=(const done&) = delete;
        done(done&&) = delete;
        done& operator=(done&&) = delete;
        ~done() { s.end_frame(); }
        detail::state& s;
    } guard{s};
    events.broadcast_with(frame, [&s] { s.end_turn(); }, std::isfinite(dt) ? dt : 0.0);
}

} // namespace forge::modules::imgui
