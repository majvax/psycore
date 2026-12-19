// Schemas made at compile time from annotated services (forge/describe.hpp),
// the same as the runtime's of what FORGE_BIND_ANNOTATED registers; and the
// Lua definitions of a schema, for lua-language-server. (The Rust bindings
// are forge-sdk's build.rs: its tests are Rust, tests/CMakeLists.txt.)

#include <forge/describe.hpp>
#include <forge/registry.hpp>
#include <forge/schema.hpp>

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct counter {
    int64_t n = 0;
    int64_t bump(int64_t by) { return n += by; }
    std::string name() const { return "counter"; }
    void log(const forge::args& /*args*/) { }
    bool type(bool self) const { return self; } // Rust keywords as names
};

void register_counter(forge::registrar& r)
{
    r.service<counter>("counter")
        .method<&counter::bump>("bump", {"by"})
        .method<&counter::name>("name", {}, forge::any_thread)
        .method<&counter::log>("log", {"args"})
        .method<&counter::type>("type", {"self"});
}

} // namespace

namespace {

struct lua_words {
    int64_t until(int64_t end) const { return end; } // Lua keywords as names
    double half(double x) const { return x / 2; }
};

void register_lua_words(forge::registrar& r)
{
    r.service<lua_words>("words")
        .method<&lua_words::until>("until", {"end"})
        .method<&lua_words::half>("half", {"x"}, forge::any_thread);
    r.service<lua_words>("string").method<&lua_words::half>("half", {"x"}); // a standard library's name
    r.service<lua_words>("end").method<&lua_words::half>("half", {"x"}); // a keyword
}

} // namespace

TEST_CASE("Lua definitions")
{
    forge::Registry registry;
    registry.add_library("app", register_counter);
    registry.add_library("lua", register_lua_words);
    const std::string lua = forge::schema::lua_definitions(forge::schema::of(registry));

    CHECK(lua.starts_with("---@meta\n"));
    // Services are fields of forge.service, described on local tables: never globals.
    CHECK(lua.contains("---Service `counter` (library `app`): `forge.service.counter`.\n"
                       "---@class forge.service.counter\nlocal forge_service_counter = {}\n"));
    CHECK(lua.contains("---@param by integer\n---@return integer\nfunction forge_service_counter.bump(by) end"));
    CHECK(lua.contains("---@return string\nfunction forge_service_counter.name() end"));
    CHECK(lua.contains("---@param ... integer|number|boolean|string\nfunction forge_service_counter.log(...) end"));
    CHECK(lua.contains("---@param self boolean\n---@return boolean\nfunction forge_service_counter.type(self) end"));
    CHECK(lua.contains("---`words.half` (callable from workers)"));
    // Keywords: renamed parameters, bracketed methods and services.
    CHECK(lua.contains(
        "---@param end_ integer\n---@return integer\nforge_service_words[\"until\"] = function(end_) end"));
    CHECK(lua.contains("function forge_service_string.half(x) end"));
    CHECK(lua.contains("---@class forge.service\n---@field counter forge.service.counter\n"));
    CHECK(lua.contains("---@field string forge.service.string\n"));
    CHECK(lua.contains("---@field [\"end\"] forge.service.end\n"));
    CHECK_FALSE(lua.contains("\ncounter = {}"));
}

namespace {

struct pin {
    double lat = 0;
    std::optional<std::string> label;
};

struct pins {
    std::vector<std::optional<pin>> near(const std::vector<std::byte>&) const { return {}; }
};

} // namespace

TEST_CASE("Lua definitions of structured types")
{
    forge::Registry registry;
    registry.add_library("map",
                         [](forge::registrar& r) { r.service<pins>("pins").method<&pins::near>("near", {"key"}); });
    const std::string lua = forge::schema::lua_definitions(forge::schema::of(registry));
    CHECK(lua.contains("---@class forge.record.pin\n---@field lat number\n---@field label string?\n"));
    CHECK(lua.contains(
        "---@param key string\n---@return (forge.record.pin?)[]\nfunction forge_service_pins.near(key) end"));
}

namespace {

struct spot {
    int32_t x = 0;
    int32_t y = 0;
};

inline constexpr forge::event<int64_t, std::string_view> joined{"app.player_joined", {"id", "name"}};
inline constexpr forge::event<std::vector<spot>, std::optional<bool>> moved{"app.moved", {"path", "end"}};
inline constexpr forge::event<> quit{"quit"};

void register_events(forge::registrar& r)
{
    r.event(joined);
    r.event(moved);
    r.event(quit);
}

} // namespace

TEST_CASE("Lua definitions of events")
{
    forge::Registry registry;
    registry.add_library("app", register_events);
    const std::string lua = forge::schema::lua_definitions(forge::schema::of(registry));
    CHECK(lua.contains("---@alias forge.event_name\n---| \"app.player_joined\"\n---| \"app.moved\"\n---| \"quit\"\n"));
    CHECK(lua.contains("---@overload fun(name: \"app.player_joined\", handler: fun(id: integer, name: string): "
                       "boolean|integer|nil): forge.subscription\n"));
    // Lua keywords as argument names.
    CHECK(lua.contains("handler: fun(path: forge.record.spot[], end_: boolean?)"));
    CHECK(lua.contains("---@overload fun(name: \"quit\", handler: fun(): boolean|integer|nil): forge.subscription\n"
                       "function forge.events.on(name, handler) end\n"));
    CHECK(lua.contains("---@overload fun(name: \"app.player_joined\", id: integer, name: string)\n"));
    CHECK(lua.contains("---@overload fun(name: \"quit\")\nfunction forge.events.emit(name, ...) end\n"));
}

// ---------------------------------------------------------------- annotated

namespace annotated {

struct place {
    std::string name;
    std::optional<double> height;
};

FORGE_PERMISSION inline constexpr forge::permission_info radio{"radio", "Talk on the radio"};

// Constructor arguments: described all the same (the host binds it).
class[[= forge::name("atlas")]] FORGE_SERVICE[[= forge::perm::scoped("read")]] atlas_service {
public:
    explicit atlas_service(int base) : base_(base) { }
    int64_t count() const { return base_; }
    std::vector<place> near(const place& from, [[maybe_unused]] int32_t limit) const { return {from}; }
    [[= forge::perm::scoped("write")]][[= forge::perm::global("radio")]] void
    rename([[maybe_unused]] std::string_view name)
    {
    }
    FORGE_WORKER_ONLY std::optional<place> fetch([[maybe_unused]] std::string_view url) { return {}; }
    [[= forge::name("size_of")]] int64_t size(const std::vector<std::byte>& b) const
    {
        return static_cast<int64_t>(b.size());
    }
    FORGE_IGNORE void hidden() { }

private:
    int base_;
};

namespace FORGE_SERVICE FORGE_ANY_THREAD units {
inline double km(double miles)
{
    return miles * 1.609;
}
} // namespace FORGE_SERVICEFORGE_ANY_THREAD units

struct FORGE_SERVICE clock_t {
    int64_t now() const { return 42; }
};

FORGE_EVENT inline constexpr forge::event<std::string_view, place> visited{"atlas.visited", {"who"}, "atlas.observe"};
FORGE_EVENT inline constexpr forge::event<int64_t> ticked{"clock.ticked", {"tick"}};
// Not annotated: not the library's.
inline constexpr forge::event<int64_t> other{"other.thing", {"n"}};

constexpr const char* json = FORGE_ANNOTATED_JSON("geo");
constexpr const char* lua = FORGE_ANNOTATED_LUA("geo");

// What the host registers, by hand where it must (atlas has constructor
// arguments): the same, in the same order, as FORGE_BIND_ANNOTATED would.
void register_geo(forge::registrar& r)
{
    r.permission(radio.name, radio.description);
    forge::bind<atlas_service>(r, "atlas", 7);
    forge::bind<^^units>(r);
    forge::bind<clock_t>(r);
    r.event(visited);
    r.event(ticked);
}

} // namespace annotated

TEST_CASE("The compile-time schema is the runtime's")
{
    forge::Registry registry;
    registry.add_library("geo", annotated::register_geo);
    const forge::schema::document runtime = forge::schema::of(registry);
    const forge::schema::document compiled = forge::schema::from_json(annotated::json);
    CHECK(compiled == runtime);
    CHECK(forge::schema::json_text(runtime) == annotated::json);
    CHECK(forge::schema::lua_definitions(runtime) == annotated::lua);

    REQUIRE(compiled.services.size() == 3);
    const auto& atlas = compiled.services[0];
    CHECK(atlas.name == "atlas");
    REQUIRE(atlas.methods.size() == 5); // hidden is FORGE_IGNORE
    CHECK(atlas.methods[1].result == "list<place>");
    CHECK(atlas.methods[2].permissions == std::vector<std::string>{"radio", "atlas.read", "atlas.write"});
    CHECK(atlas.methods[3].worker_only);
    CHECK(atlas.methods[3].result == "option<place>");
    CHECK(atlas.methods[4].name == "size_of");
    CHECK(atlas.methods[4].params[0].type == "bytes");
    CHECK(compiled.services[1].methods[0].any_thread);
    CHECK(compiled.services[2].name == "clock");
    REQUIRE(compiled.events.size() == 2);
    CHECK(compiled.events[0].params[1].name == "arg1");
    CHECK(compiled.events[0].permissions == std::vector<std::string>{"atlas.observe"});
    REQUIRE(compiled.permissions.size() == 4);
    CHECK(compiled.permissions[0].description == "Talk on the radio");
}

TEST_CASE("Schema JSON escapes in ASCII")
{
    forge::schema::document doc;
    doc.permissions.push_back({"p", "quote \" back \\ tab \t é 😀", "lib"});
    const std::string json = forge::schema::json_text(doc);
    CHECK(json.contains(R"("quote \" back \\ tab \t \u00e9 \ud83d\ude00")"));
    CHECK(forge::schema::from_json(json).permissions[0].description == doc.permissions[0].description);
}
