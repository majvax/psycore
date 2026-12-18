// Bindings for plugin authors, generated from a registry: Rust modules for the
// forge-sdk crate, and Lua definitions for lua-language-server.

#include <forge/bindgen.hpp>
#include <forge/registry.hpp>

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

TEST_CASE("Rust bindings")
{
    forge::Registry registry;
    registry.add_library("app", register_counter);
    const std::string rs = forge::rust_bindings(registry);

    CHECK(rs.find("pub mod counter {") != std::string::npos);
    CHECK(rs.find("#[link(wasm_import_module = \"counter\")]") != std::string::npos);
    CHECK(rs.find("#[link_name = \"bump(i64)->i64\"]") != std::string::npos);
    CHECK(rs.find("pub fn bump(by: i64) -> Result<i64>") != std::string::npos);
    CHECK(rs.find("pub fn name() -> Result<String>") != std::string::npos);
    CHECK(rs.find("pub fn log(args: impl Args) -> Result<()>") != std::string::npos);
    // Keywords: raw identifiers, or renamed when they cannot be raw.
    CHECK(rs.find("pub fn r#type(self_: bool) -> Result<bool>") != std::string::npos);
}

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
}

} // namespace

TEST_CASE("Lua definitions")
{
    forge::Registry registry;
    registry.add_library("app", register_counter);
    registry.add_library("lua", register_lua_words);
    const std::string lua = forge::lua_definitions(registry);

    CHECK(lua.starts_with("---@meta\n"));
    CHECK(lua.find("---@class forge.services.counter\ncounter = {}") != std::string::npos);
    CHECK(lua.find("---@param by integer\n---@return integer\nfunction counter.bump(by) end") != std::string::npos);
    CHECK(lua.find("---@return string\nfunction counter.name() end") != std::string::npos);
    CHECK(lua.find("---@param ... integer|number|boolean|string\nfunction counter.log(...) end") != std::string::npos);
    CHECK(lua.find("---@param self boolean\n---@return boolean\nfunction counter.type(self) end") != std::string::npos);
    CHECK(lua.find("---`words.half` (callable from workers)") != std::string::npos);
    // Keywords: renamed parameters, bracketed methods.
    CHECK(lua.find("---@param end_ integer\n---@return integer\nwords[\"until\"] = function(end_) end")
          != std::string::npos);
    // A service named like a standard library is no global: forge.services only.
    CHECK(lua.find("local forge_service_string = {}") != std::string::npos);
    CHECK(lua.find("function forge_service_string.half(x) end") != std::string::npos);
    CHECK(lua.find("---@class forge.services\n---@field counter forge.services.counter\n") != std::string::npos);
    CHECK(lua.find("---@field string forge.services.string\n") != std::string::npos);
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
    const std::string lua = forge::lua_definitions(registry);
    CHECK(lua.contains("---@class forge.record.pin\n---@field lat number\n---@field label string?\n"));
    CHECK(lua.contains("---@param key string\n---@return (forge.record.pin?)[]\nfunction pins.near(key) end"));
}

TEST_CASE("Rust bindings of structured types")
{
    forge::Registry registry;
    registry.add_library("map",
                         [](forge::registrar& r) { r.service<pins>("pins").method<&pins::near>("near", {"key"}); });
    const std::string rust = forge::rust_bindings(registry);
    CHECK(rust.contains("pub struct Pin {\n    pub lat: f64,\n    pub label: Option<String>,\n}"));
    CHECK(rust.contains("impl crate::codec::Decode for Pin {"));
    CHECK(rust.contains("#[link_name = \"near(bytes)->list<option<pin>>\"]\n"
                        "        fn raw_near(p0_ptr: *const u8, p0_len: usize, out: *mut [u32; 2]) -> u64;"));
    CHECK(rust.contains("pub fn near(key: &[u8]) -> Result<Vec<Option<super::Pin>>> {\n"
                        "        let mut __p0 = Vec::new();\n"
                        "        crate::codec::encode_bytes(key, &mut __p0);\n"));

    // Two records whose Rust names would collide.
    struct a_b {
        int32_t x = 0;
    };
    struct aB {
        int32_t x = 0;
    };
    struct both {
        int32_t f(const a_b&, const aB&) const { return 0; }
    };
    forge::Registry clash;
    clash.add_library("c", [](forge::registrar& r) { r.service<both>("both").method<&both::f>("f"); });
    CHECK_THROWS_WITH(static_cast<void>(forge::rust_bindings(clash)),
                      "record a_b and record aB would both be the Rust type AB");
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

TEST_CASE("Rust bindings of events")
{
    forge::Registry registry;
    registry.add_library("app", register_events);
    const std::string rust = forge::rust_bindings(registry);
    CHECK(rust.contains("pub struct AppPlayerJoined;\n\n"
                        "impl crate::Event for AppPlayerJoined {\n"
                        "    const NAME: &'static str = \"app.player_joined\";\n"
                        "    type Args = (i64, String, );\n"));
    CHECK(rust.contains("pub fn emit(id: i64, name: &str) -> crate::Result<()> {"));
    CHECK(rust.contains("type Args = (Vec<Spot>, Option<bool>, );"));
    CHECK(rust.contains("pub fn emit(path: &[Spot], end: &Option<bool>) -> crate::Result<()> {"));
    CHECK(rust.contains("        crate::codec::Encode::encode(&path, &mut __args);\n"));
    CHECK(rust.contains("pub struct Quit;"));
    CHECK(rust.contains("type Args = ();"));
    CHECK(rust.contains("pub fn emit() -> crate::Result<()> {"));

    // An event and a record whose Rust names would collide.
    struct app_moved {
        int32_t x = 0;
    };
    struct uses {
        int32_t f(const app_moved&) const { return 0; }
    };
    forge::Registry clash;
    clash.add_library("c", [](forge::registrar& r) {
        r.service<uses>("uses").method<&uses::f>("f");
        r.event(moved);
    });
    CHECK_THROWS_WITH(static_cast<void>(forge::rust_bindings(clash)),
                      "record app_moved and event app.moved would both be the Rust type AppMoved");
}

TEST_CASE("Lua definitions of events")
{
    forge::Registry registry;
    registry.add_library("app", register_events);
    const std::string lua = forge::lua_definitions(registry);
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
