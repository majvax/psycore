// Lua plugins end to end: services, hooks, the sandbox and its limits, events
// and workers. The same runtime as the wasm plugins in wasm/wasm_test.cpp.

#include <forge/runtime.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if FORGE_WITH_LUA

namespace {

struct lua_state {
    std::vector<int64_t> records;
    std::string taken;
    std::vector<std::string> log;
    forge::Runtime* runtime = nullptr;
};

struct lua_probe {
    lua_state* s;
    explicit lua_probe(lua_state* state) : s(state) { }

    int64_t add(int64_t a, int64_t b) const { return a + b; }
    int32_t twice(int32_t x) const { return 2 * x; }
    double half(double x) const { return x / 2; }
    bool even(int64_t x) const { return x % 2 == 0; }
    std::string echo(std::string_view text) const { return std::string(text) + "!"; }
    void record(int64_t v) { s->records.push_back(v); }
    void take(std::string_view text) { s->taken = text; }
    int32_t count(const forge::args& a) const { return static_cast<int32_t>(a.size()); }
    std::string kinds(const forge::args& a) const
    {
        std::string out;
        for (const forge::value& v : a) {
            out += std::to_string(v.index());
        }
        return out;
    }
    int64_t fail() const { throw std::runtime_error("boom"); }
    int32_t reenter() const { return s->runtime->call("re", "ping").value_or(-1); }
};

void register_lua_probe(forge::registrar& r, lua_state& state)
{
    r.service<lua_probe>("probe", &state)
        .method<&lua_probe::add>("add", {"a", "b"})
        .method<&lua_probe::twice>("twice", {"x"}, forge::any_thread)
        .method<&lua_probe::half>("half", {"x"})
        .method<&lua_probe::even>("even", {"x"})
        .method<&lua_probe::echo>("echo", {"text"})
        .method<&lua_probe::record>("record", {"v"})
        .method<&lua_probe::take>("take", {"text"})
        .method<&lua_probe::count>("count")
        .method<&lua_probe::kinds>("kinds")
        .method<&lua_probe::fail>("fail")
        .method<&lua_probe::reenter>("reenter");
}

struct spot {
    int32_t x = 0;
    int32_t y = 0;
};

inline constexpr forge::event<int64_t, std::string_view> ping{"t.ping", {"n", "text"}};
inline constexpr forge::event<int64_t, std::string_view, double, bool> pong{"t.pong", {"n", "text", "x", "flag"}};
inline constexpr forge::event<> nothing{"t.x"};
inline constexpr forge::event<std::vector<spot>> spots{"t.spots", {"spots"}};
inline constexpr forge::event<spot, std::optional<std::string>> total{"t.total", {"sum", "label"}};

struct lua_fixture {
    std::shared_ptr<std::mutex> log_mutex = std::make_shared<std::mutex>();
    lua_state state;
    forge::Runtime runtime;

    explicit lua_fixture(forge::Config config = quiet()) : runtime(with_log(std::move(config)))
    {
        state.runtime = &runtime;
        runtime.registry().add_library("probe", [this](forge::registrar& r) {
            register_lua_probe(r, state);
            r.event(ping);
            r.event(pong);
            r.event(nothing);
            r.event(spots);
            r.event(total);
        });
    }

    static forge::Config quiet()
    {
        forge::Config c;
        c.limits.call_timeout = std::chrono::seconds(5);
        return c;
    }

    forge::Config with_log(forge::Config c)
    {
        c.log = [this](forge::log_level, std::string_view message) {
            const std::scoped_lock lock(*log_mutex);
            state.log.emplace_back(message);
        };
        return c;
    }

    bool logged(std::string_view text)
    {
        const std::scoped_lock lock(*log_mutex);
        return std::ranges::any_of(state.log, [&](const std::string& l) { return l.contains(text); });
    }

    // The message of the plugin_error loading `source` throws.
    std::string failure_to_load(std::string_view source)
    {
        try {
            runtime.load_plugin("lua", "failing", source);
        } catch (const forge::plugin_error& e) {
            return e.what();
        }
        return "(loaded)";
    }

    // The message of the plugin_error a hook throws.
    std::string failure(std::string_view plugin, std::string_view hook)
    {
        try {
            runtime.call(plugin, hook);
        } catch (const forge::plugin_error& e) {
            return e.what();
        }
        return "(no error)";
    }
};

} // namespace

TEST_CASE("lua: plugins call services with scalars, strings and variadic arguments")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        local probe <const> = forge.service.probe
        local plugin = {}
        function plugin.on_load()
            probe.record(probe.add(40, 2))
            probe.record(probe.twice(21))
            probe.record(probe.count(1, "two", true, 4.5))
            probe.record(7)
            forge.service.probe.record(probe.even(4) and 1 or 0)
            probe.take(probe.echo("hello") .. probe.kinds(1, 2.5, false, "s") .. probe.half(3))
        end
        return plugin
    )lua");
    CHECK(f.runtime.plugin_type("p") == "lua");
    f.runtime.start();
    CHECK(f.state.records == std::vector<int64_t>{42, 42, 4, 7, 1});
    CHECK(f.state.taken
          == "hello!1234"
             "1.5"); // kinds: i64=1, f64=2, bool=3, str=4
}

TEST_CASE("lua: wrong calls and service exceptions are Lua errors the plugin can catch")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(local probe <const> = forge.service.probe
        local function err(fn, ...)
            local ok, e = pcall(fn, ...)
            assert(not ok)
            assert(getmetatable(e) == false, "a forge.error")
            return tostring(e)
        end
        local plugin = {}
        function plugin.on_load()
            probe.take(table.concat({
                err(function() probe.fail() end),
                err(probe.add, 1),
                err(probe.add, 1, "2"),
                err(probe.add, 1, 2.5),
                err(probe.twice, 1 << 40),
                err(probe.even, true),
                err(probe.count, {}),
            }, "|"))
        end
        return plugin
    )lua");
    f.runtime.start();
    const std::string& t = f.state.taken;
    CAPTURE(t);
    CHECK(t.contains("p.lua:11: boom")); // the service's exception, where the plugin called it
    CHECK(t.contains("probe.add takes 2 arguments, got 1"));
    CHECK(t.contains("bad argument #2 (b) to 'probe.add' (integer expected, got string)"));
    CHECK(t.contains("number has no integer representation"));
    CHECK(t.contains("integer out of the i32 range"));
    CHECK(t.contains("bad argument #1 (x) to 'probe.even' (integer expected, got boolean)"));
    CHECK(t.contains("number, boolean or string expected, got table"));
}

TEST_CASE("lua: hooks return success, failure with a message, or an integer")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        return {
            nothing = function() end,
            yes = function() return true end,
            no = function() return false, "not today" end,
            seven = function() return 7 end,
            raises = function() error("broken") end,
            odd = function() return {} end,
            notafunction = 3,
        }
    )lua");
    CHECK(f.runtime.call("p", "nothing") == 0);
    CHECK(f.runtime.call("p", "yes") == 0);
    CHECK(f.runtime.call("p", "no") == 1);
    CHECK(f.runtime.call("p", "seven") == 7);
    CHECK_FALSE(f.runtime.call("p", "missing").has_value());
    CHECK(f.failure("p", "raises").contains("p.lua:7: broken"));
    CHECK(f.failure("p", "odd").contains("returned a table"));
    CHECK(f.failure("p", "notafunction").contains("is a number, not a function"));
    CHECK_THROWS_AS(f.runtime.call("p", "not a hook"), forge::plugin_error);

    // broadcast logs the failure with its message.
    CHECK(f.runtime.broadcast("no") == 1);
    CHECK(f.logged("Plugin p: no failed: not today"));
}

TEST_CASE("lua: the sandbox has no files, processes, native code, bytecode or debug hooks")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        local missing = {}
        for _, name in ipairs({"io", "os", "debug", "package", "dofile", "loadfile"}) do
            if rawget(_G, name) ~= nil then missing[#missing + 1] = name end
        end
        assert(string.dump == nil, "string.dump")
        assert(not pcall(require, "io"), "require io")
        assert(not pcall(require, "nope"), "require nope")
        assert(require("string") == string)
        assert(require("forge") == forge)
        -- load compiles text, never bytecode
        assert(load("return 1 + 1")() == 2)
        local f, e = load("\27Lua...", "x", "b")
        assert(f == nil and e:find("attempt to load a binary chunk"), e)
        -- deterministic random numbers
        local a = math.random(1, 1000000)
        math.randomseed(0)
        assert(math.random(1, 1000000) == a)
        assert(forge.name == "p" and forge.worker == false)
        return { ok = function() return #missing == 0, table.concat(missing, ",") end }
    )lua");
    CHECK(f.runtime.call("p", "ok") == 0);

    // Precompiled chunks are refused outright.
    CHECK_THROWS_AS(f.runtime.load_plugin("lua", "bytecode", "\x1bLua\x54\x00"), forge::plugin_error);
}

TEST_CASE("lua: load errors are reported, and nothing is left behind")
{
    lua_fixture f;
    try {
        f.runtime.load_plugin("lua", "syntax", "local x = = 1");
        FAIL("loaded");
    } catch (const forge::plugin_error& e) {
        CHECK(std::string(e.what()).contains("syntax.lua:1:"));
    }
    CHECK_THROWS_AS(f.runtime.load_plugin("lua", "number", "return 42"), forge::plugin_error);
    // It subscribed, then failed: no event reaches it any more.
    CHECK_THROWS_AS(f.runtime.load_plugin("lua", "half", "forge.events.on('t.x', print) error('no')"),
                    forge::plugin_error);
    CHECK_FALSE(f.runtime.events().wanted(nothing));
    CHECK(f.runtime.plugins().empty());

    // A BOM and a #! line are fine.
    f.runtime.load_plugin("lua", "script", "\xEF\xBB\xBF#!/usr/bin/env lua\nreturn { ping = function() return 5 end }");
    CHECK(f.runtime.call("script", "ping") == 5);
}

TEST_CASE("lua: time and fuel budgets cannot be caught by the plugin")
{
    forge::Config config = lua_fixture::quiet();
    config.limits.call_timeout = std::chrono::milliseconds(50);
    lua_fixture f(config);
    f.runtime.load_plugin("lua", "p", R"lua(
        return {
            spin = function() while true do end end,
            stubborn = function()
                while true do pcall(function() while true do end end) end
            end,
            coroutines = function()
                while true do
                    coroutine.resume(coroutine.create(function() while true do end end))
                end
            end,
            ping = function() return 5 end,
        }
    )lua");
    for (const char* hook : {"spin", "stubborn", "coroutines"}) {
        CAPTURE(hook);
        const auto start = std::chrono::steady_clock::now();
        CHECK(f.failure("p", hook).contains("time limit exceeded"));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
        CHECK(f.runtime.call("p", "ping") == 5); // a fresh budget
    }
    // The top level is bounded too.
    CHECK_THROWS_AS(f.runtime.load_plugin("lua", "stuck", "while true do end"), forge::plugin_error);

    forge::Config fueled = lua_fixture::quiet();
    fueled.limits.call_timeout.reset();
    fueled.limits.fuel_per_call = 100'000;
    lua_fixture g(fueled);
    g.runtime.load_plugin("lua", "p", R"lua(
        return {
            spin = function() while true do end end,
            short = function() local n = 0 for i = 1, 1000 do n = n + i end return 0 end,
        }
    )lua");
    CHECK(g.failure("p", "spin").contains("out of fuel"));
    CHECK(g.runtime.call("p", "short") == 0);
}

TEST_CASE("lua: pattern matching, which runs in C, is bounded too")
{
    forge::Config config = lua_fixture::quiet();
    config.limits.call_timeout = std::chrono::milliseconds(50);
    lua_fixture f(config);
    // Exponential backtracking: hours of work in a single string.find call.
    f.runtime.load_plugin("lua", "p", R"lua(
        local subject = ("a"):rep(100000)
        return {
            find = function() string.find(subject, ".-.-.-.-b") end,
            gsub = function() subject:gsub(".-.-.-b", "") end,
            gmatch = function() for _ in subject:gmatch(".-.-.-b") do end end,
            caught = function() while true do pcall(string.find, subject, ".-.-.-.-b") end end,
            fine = function() return select(2, ("x y z"):gsub("%a", "%0%0")) end,
        }
    )lua");
    for (const char* hook : {"find", "gsub", "gmatch", "caught"}) {
        CAPTURE(hook);
        const auto start = std::chrono::steady_clock::now();
        CHECK(f.failure("p", hook).contains("time limit exceeded"));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    }
    CHECK(f.runtime.call("p", "fine") == 3);

    forge::Config fueled = lua_fixture::quiet();
    fueled.limits.call_timeout.reset();
    fueled.limits.fuel_per_call = 1'000'000;
    lua_fixture g(fueled);
    g.runtime.load_plugin("lua", "p", R"lua(
        return { find = function() string.find(("a"):rep(100000), ".-.-.-.-b") end }
    )lua");
    CHECK(g.failure("p", "find").contains("out of fuel"));
}

TEST_CASE("lua: memory is limited per plugin")
{
    forge::Config config = lua_fixture::quiet();
    config.limits.max_memory_bytes = 4u << 20;
    lua_fixture f(config);
    f.runtime.load_plugin("lua", "p", R"lua(
        return {
            big = function() local s = string.rep("x", 16 * 1024 * 1024) end,
            caught = function() return pcall(string.rep, "x", 16 * 1024 * 1024) and 1 or 0 end,
            grow = function() local t = {} while true do t[#t + 1] = {} end end,
            small = function() local s = string.rep("x", 1024 * 1024) return #s == 1024 * 1024 end,
        }
    )lua");
    CHECK(f.failure("p", "big").contains("out of memory"));
    CHECK(f.runtime.call("p", "caught") == 0); // pcall sees "not enough memory"
    CHECK(f.failure("p", "grow").contains("out of memory"));
    CHECK(f.runtime.call("p", "small") == 0); // the garbage is collected, the plugin goes on
}

TEST_CASE("lua: a manifest lowers the limits and chooses the services")
{
    lua_fixture f; // 64 MiB, 5 s
    forge::manifest m;
    m.plugin = {"com.example.small", "1.0.0", {}, {}, {}};
    m.runtime.type = "lua";
    m.runtime.entrypoint = "main.lua";
    m.runtime.memory_limit = 2u << 20;
    m.runtime.call_timeout_ms = 50;
    f.runtime.load_plugin(m, R"lua(
        return {
            big = function() local s = string.rep("x", 4 * 1024 * 1024) end,
            spin = function() while true do end end,
            probe = function() return forge.service.probe.twice(2) end,
        }
    )lua");
    CHECK(f.failure("com.example.small", "big").contains("out of memory"));
    const auto start = std::chrono::steady_clock::now();
    CHECK(f.failure("com.example.small", "spin").contains("time limit exceeded"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    // It lists no service: probe, which the host has, is not there for it.
    CHECK(f.failure("com.example.small", "probe").contains("probe"));

    m.plugin.id = "com.example.prober";
    m.integration.services = {"probe"};
    f.runtime.load_plugin(m, R"lua(return { probe = function() return forge.service.probe.twice(2) end })lua");
    CHECK(f.runtime.call("com.example.prober", "probe") == 4);
}

TEST_CASE("lua: plugins declare their own events in their manifest")
{
    lua_fixture f;
    const auto lua_manifest = [](std::string id) {
        forge::manifest m;
        m.plugin = {std::move(id), "1.0.0", {}, {}, {}};
        m.runtime.type = "lua";
        m.runtime.entrypoint = "main.lua";
        return m;
    };

    forge::manifest crm = lua_manifest("com.example.crm");
    crm.integration.emit = {{"crm.synced", {{"count", "i64"}, {"names", "list<str>"}}}};
    f.runtime.load_plugin(crm, R"lua(
        return {
            sync = function() forge.events.emit("crm.synced", 3, {"a", "b"}) return 0 end,
            spoof = function() forge.events.emit("t.ping", 1, "x") return 0 end,
        }
    )lua");

    // The host hears it, typed.
    constexpr forge::event<int64_t, std::vector<std::string>> synced{"crm.synced", {"count", "names"}};
    int64_t heard = 0;
    auto sub = f.runtime.events().subscribe(synced, [&](int64_t n, const std::vector<std::string>& names) {
        heard = n + static_cast<int64_t>(names.size());
    });

    // So does a plugin that lists it; one that doesn't may not subscribe.
    forge::manifest listener = lua_manifest("com.example.listener");
    listener.integration.subscribe = {"crm.synced"};
    f.runtime.load_plugin(listener, R"lua(
        local got = 0
        return {
            on_load = function() forge.events.on("crm.synced", function(n) got = n end) end,
            got = function() return got end,
            other = function() forge.events.on("t.ping", function() end) return 0 end,
        }
    )lua");
    forge::manifest deaf = lua_manifest("com.example.deaf");
    f.runtime.load_plugin(deaf, R"lua(
        return { listen = function() forge.events.on("crm.synced", function() end) return 0 end }
    )lua");

    f.runtime.start();
    CHECK(f.runtime.call("com.example.crm", "sync") == 0);
    f.runtime.pump();
    CHECK(heard == 5);
    CHECK(f.runtime.call("com.example.listener", "got") == 3);
    CHECK(f.failure("com.example.listener", "other").contains("does not list event t.ping"));
    CHECK(f.failure("com.example.deaf", "listen").contains("does not list event crm.synced"));
    // It emits only what it declares: not the host's events.
    CHECK(f.failure("com.example.crm", "spoof").contains("does not declare event t.ping"));

    // Nobody else may declare its event, or the host's.
    forge::manifest thief = lua_manifest("com.example.thief");
    thief.integration.emit = {{"crm.synced", {{"count", "i64"}}}};
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(thief, "return {}"),
                         doctest::Contains("which is plugin com.example.crm's"), forge::plugin_error);
    thief.integration.emit = {{"t.ping", {{"n", "i64"}, {"text", "str"}}}};
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(thief, "return {}"), doctest::Contains("which is the host's"),
                         forge::plugin_error);
    thief.integration.emit = {{"thief.x", {{"p", "point"}}}};
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(thief, "return {}"), doctest::Contains("doesn't know"),
                         forge::plugin_error);

    // Gone with its plugin; then it may be declared again.
    f.runtime.unload_plugin("com.example.crm");
    CHECK(f.runtime.events().declaration(f.runtime.events().find("crm.synced")) == nullptr);
    thief.integration.emit = {{"crm.synced", {{"count", "i64"}}}};
    f.runtime.load_plugin(thief, "return {}");

    // Without a manifest (from memory, development mode): any declared event.
    f.runtime.load_plugin("lua", "free", R"lua(
        return { ping = function() forge.events.emit("t.ping", 1, "x") return 0 end }
    )lua");
    CHECK(f.runtime.call("free", "ping") == 0);
}

TEST_CASE("lua: events go both ways, to the handlers plugins subscribe")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(local probe <const> = forge.service.probe
        local plugin = {}
        local first
        function plugin.on_load()
            first = forge.events.on("t.ping", function(n, text)
                forge.events.emit("t.pong", n, text .. "?", 1.5, false)
                return 40 + n -- handled: the next handler doesn't get it
            end)
            forge.events.on("t.ping", function(n) probe.record(n) end)
        end
        function plugin.stop() first:cancel() end
        function plugin.errors()
            local ok, e = pcall(forge.events.on, "t.none", print)
            assert(not ok and e.code == forge.errors.not_found, tostring(e))
            ok, e = pcall(forge.events.emit, "t.none")
            assert(not ok and e.code == forge.errors.not_found, tostring(e))
            ok, e = pcall(forge.events.emit, "t.pong", 1)
            assert(not ok and e.code == forge.errors.invalid_argument, tostring(e))
            assert(tostring(e):find("takes 4 arguments, got 1"), tostring(e))
            ok, e = pcall(forge.events.emit, "t.pong", "one", "x", 1.5, false)
            assert(not ok and e.code == forge.errors.invalid_argument, tostring(e))
            assert(tostring(e):find("bad argument #1 %(n%)"), tostring(e))
            assert(not pcall(first.cancel, {}))
        end
        return plugin
    )lua");
    f.runtime.start();
    CHECK(f.runtime.call("p", "errors") == 0);

    std::string got;
    auto sub = f.runtime.events().subscribe(pong, [&](int64_t n, std::string_view text, double x, bool flag) {
        got = std::format("{} {} {} {}", n, text, x, flag);
    });
    CHECK(f.runtime.events().wanted(ping));
    CHECK(f.runtime.events().send(ping, int64_t{2}, "hi") == 42);
    CHECK(f.state.records.empty());
    f.runtime.pump();
    CHECK(got == "2 hi? 1.5 false");

    // Cancelled: the second handler gets it now.
    CHECK(f.runtime.call("p", "stop") == 0);
    CHECK(f.runtime.events().send(ping, int64_t{3}, "x") == 0);
    CHECK(f.state.records == std::vector<int64_t>{3});
}

TEST_CASE("lua: events carry structured values as tables")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        forge.events.on("t.spots", function(list)
            local sum = { x = 0, y = 0 }
            for _, s in ipairs(list) do sum.x = sum.x + s.x; sum.y = sum.y + s.y end
            forge.events.emit("t.total", sum, #list > 1 and "many" or nil)
        end)
        return {
            wrong = function()
                local ok, e = pcall(forge.events.emit, "t.total", { x = 1 }, nil)
                assert(not ok and tostring(e):find("y"), tostring(e))
            end,
        }
    )lua");
    std::vector<std::string> got;
    auto sub = f.runtime.events().subscribe(total, [&](const spot& sum, const std::optional<std::string>& label) {
        got.push_back(std::format("{},{} {}", sum.x, sum.y, label.value_or("-")));
    });
    f.runtime.events().send(spots, std::vector<spot>{{1, 2}, {3, 4}});
    f.runtime.events().send(spots, std::vector<spot>{{5, 6}});
    f.runtime.pump();
    CHECK(got == std::vector<std::string>{"4,6 many", "5,6 -"});
    CHECK(f.runtime.call("p", "wrong") == 0);
}

TEST_CASE("lua: the hooks before typed events are refused")
{
    lua_fixture f;
    CHECK(f.failure_to_load("return { on_event = function() end }").contains("forge.events.on"));
    CHECK(f.failure_to_load("return { worker = function() end }").contains("plugin.tasks"));
    CHECK(f.failure_to_load("return { tasks = 3 }").contains("not a table"));
    CHECK(f.failure_to_load("return { tasks = { ['a b'] = print } }").contains("task names"));
    CHECK(f.runtime.plugins().empty());
}

TEST_CASE("lua: print and forge.log go to the host's log")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        print("hello", 1, true)
        forge.log("warn", "careful")
        assert(not pcall(forge.log, "loud", "x"))
    )lua");
    CHECK(f.logged("[p] hello\t1\ttrue"));
    CHECK(f.logged("[p] careful"));
}

TEST_CASE("lua: tasks run in their own state, with only any-thread services")
{
    forge::Config config = lua_fixture::quiet();
    config.worker_threads = 1;
    lua_fixture f(config);
    f.runtime.load_plugin("lua", "w", R"lua(local probe <const> = forge.service.probe
        local plugin = { tasks = {} }
        assert(not pcall(forge.tasks.spawn, "work", "x", {})) -- not while loading

        -- On a worker, in a state of its own: values are copied in and out.
        function plugin.tasks.work(a, t)
            assert(forge.worker)
            local refused = not pcall(probe.record, 1) -- main thread only
            return a .. ":" .. probe.twice(21) .. ":" .. tostring(refused), { n = t.n + 1, list = { 1, 2, 3 } }, nil, 7
        end
        function plugin.tasks.fail()
            probe.record(1) -- raises a forge.error (denied)
        end

        function plugin.on_load()
            forge.tasks.spawn("work", "x", { n = 1 }):then_(function(ok, s, t, none, seven)
                assert(ok and none == nil and seven == 7, tostring(s))
                assert(t.n == 2 and #t.list == 3)
                probe.take(s)
            end)
            forge.tasks.spawn("fail"):then_(function(ok, e)
                assert(not ok)
                assert(tostring(e):find("main thread"), tostring(e))
                probe.record(e.code)
            end)
            forge.tasks.spawn("fail") -- no continuation: its failure is logged
            local ok, e = pcall(forge.tasks.spawn, "nothing")
            assert(not ok and e.code == forge.errors.not_found, tostring(e))
            ok, e = pcall(forge.tasks.spawn, "work", print)
            assert(not ok and e.code == forge.errors.invalid_argument, tostring(e))
            local task = forge.tasks.spawn("work", "y", { n = 0 })
            task:then_(print)
            assert(not pcall(task.then_, task, print)) -- one continuation
        end
        return plugin
    )lua");
    f.runtime.start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while ((f.state.taken.empty() || f.state.records.empty() || !f.logged("has no continuation"))
           && std::chrono::steady_clock::now() < deadline) {
        f.runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(f.state.taken == "x:42:true");
    CHECK(f.state.records == std::vector<int64_t>{FORGE_ERROR_DENIED});
    CHECK(f.logged("has no continuation"));
}

namespace {
int64_t wait_ms(int64_t ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    return ms;
}
} // namespace

TEST_CASE("lua: a worker_only call is refused on the main thread, and its time is not the task's")
{
    forge::Config config = lua_fixture::quiet();
    config.worker_threads = 2;
    config.limits.call_timeout = std::chrono::milliseconds(100);
    lua_fixture f(config);
    f.runtime.registry().add_library(
        "slow", [](forge::registrar& r) { r.service("slow").function<&wait_ms>("wait", {"ms"}, forge::worker_only); });
    f.runtime.load_plugin("lua", "w", R"lua(local slow <const> = forge.service.slow
        local probe <const> = forge.service.probe
        local plugin = { tasks = {} }
        function plugin.tasks.blocked()                                  -- 3x the budget, blocked, then computing
            local v = slow.wait(300) + slow.wait(10)
            local n = 0
            for i = 1, 200000 do n = n + i end
            return v
        end
        function plugin.tasks.spin() while true do end end                          -- the budget, computing
        function plugin.on_load()
            local ok, e = pcall(slow.wait, 1)
            assert(not ok and e.code == forge.errors.denied and tostring(e):find("call it from a task"), tostring(e))
            forge.tasks.spawn("blocked"):then_(function(ok, v) probe.record((ok and v == 310) and 1 or -1) end)
            forge.tasks.spawn("spin"):then_(function(ok, e)
                probe.record((not ok and tostring(e):find("time limit")) and 2 or -2)
            end)
        end
        return plugin
    )lua");
    f.runtime.start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (f.state.records.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        f.runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::ranges::sort(f.state.records);
    CHECK(f.state.records == std::vector<int64_t>{1, 2});
}

TEST_CASE("lua: plugins only see the services they may use")
{
    lua_fixture f;
    forge::manifest m;
    m.plugin = {"com.example.denied", "1.0.0", {}, {}, {}};
    m.runtime.type = "lua";
    m.runtime.entrypoint = "main.lua";
    f.runtime.load_plugin(m, R"lua(
        local ok, e = pcall(function() return forge.service.probe end)
        assert(not ok and e.code == forge.errors.denied, tostring(e))
        assert(tostring(e):find("service 'probe' is not available to plugin com.example.denied"), tostring(e))
        assert(not pcall(require, "probe"))
    )lua");
    f.runtime.load_plugin("lua", "allowed", "assert(forge.service.probe.twice(2) == 4)");
    CHECK(f.runtime.plugins() == std::vector<std::string>{"com.example.denied", "allowed"});
}

TEST_CASE("lua: a plugin is never re-entered")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "re", R"lua(local probe <const> = forge.service.probe
        return {
            go = function() return pcall(probe.reenter) and 0 or 1 end,
            ping = function() return 5 end,
        }
    )lua");
    CHECK(f.runtime.call("re", "go") == 1);
    CHECK(f.runtime.call("re", "ping") == 5);
}

TEST_CASE("lua: load_plugins loads .lua files next to .wasm ones (development mode)")
{
    forge::Config config = lua_fixture::quiet();
    config.development_mode = true;
    lua_fixture f(config);
    const auto dir = std::filesystem::current_path() / "lua_test_plugins";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "a.lua") << "return { ping = function() return 1 end }";
    std::ofstream(dir / "b.lua") << "this is not lua";
    std::ofstream(dir / "c.txt") << "ignored";
    CHECK(f.runtime.load_plugins(dir) == 1);
    CHECK(f.runtime.call("local.a", "ping") == 1);
    CHECK(f.logged("cannot load plugin local.b"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("lua: finalizers, which no budget could stop, are refused")
{
    forge::Config config = lua_fixture::quiet();
    config.limits.call_timeout = std::chrono::milliseconds(50);
    lua_fixture f(config);
    f.runtime.load_plugin("lua", "p", R"lua(
        local ok, e = pcall(setmetatable, {}, { __gc = function() while true do end end })
        assert(not ok and e:find("__gc metamethods are not available"), e)
        -- Other metatables are fine, and a __gc added later finalizes nothing.
        local mt = { __index = function(_, k) return k .. "!" end }
        local t = setmetatable({}, mt)
        assert(t.x == "x!")
        mt.__gc = function() while true do end end
        t = nil
        collectgarbage()
        -- to-be-closed variables run with the budget on
        return { close = function() local x <close> = setmetatable({}, { __close = function() while true do end end }) end }
    )lua");
    CHECK(f.failure("p", "close").contains("time limit exceeded"));
}

namespace {

struct lua_item {
    std::string name;
    int32_t qty = 0;
};

struct lua_order {
    int64_t id = 0;
    std::vector<lua_item> items;
    std::optional<std::string> note;
    std::vector<std::byte> blob;
};

struct lua_shop {
    int32_t total(const lua_order& o) const
    {
        int32_t n = 0;
        for (const lua_item& i : o.items) {
            n += i.qty;
        }
        return n + static_cast<int32_t>(o.blob.size()) * 100;
    }
    lua_order find(int64_t id) const { return {id, {{"tea", 2}, {"cake", 3}}, std::nullopt, {std::byte{65}}}; }
    std::optional<lua_item> first(const std::vector<lua_item>& items) const
    {
        return items.empty() ? std::nullopt : std::optional(items.front());
    }
    std::vector<std::vector<int32_t>> grid(int32_t n) const
    {
        return std::vector<std::vector<int32_t>>(static_cast<size_t>(n), std::vector<int32_t>{1, 2});
    }
};

void register_lua_shop(forge::registrar& r)
{
    r.service<lua_shop>("shop")
        .method<&lua_shop::total>("total", {"o"})
        .method<&lua_shop::find>("find", {"id"})
        .method<&lua_shop::first>("first", {"items"})
        .method<&lua_shop::grid>("grid", {"n"});
}

} // namespace

TEST_CASE("lua: structured values are tables")
{
    lua_fixture f;
    f.runtime.registry().add_library("shop", register_lua_shop);
    f.runtime.load_plugin("lua", "p",
                          R"lua(local probe <const> = forge.service.probe local shop <const> = forge.service.shop
        local plugin = {}
        function plugin.on_load()
            probe.record(shop.total({ id = 1, items = { { name = "tea", qty = 2 }, { name = "cake", qty = 3 } },
                                      blob = "xy" }))                                  -- note: nil
            local o = shop.find(9)
            probe.record(o.id)
            probe.record(#o.items)
            probe.take(o.items[2].name .. tostring(o.note) .. o.blob)
            probe.record(shop.first({}) == nil and 1 or 0)
            probe.record(shop.first({ { name = "x", qty = 4 } }).qty)
            probe.record(#shop.grid(3) * 10 + shop.grid(3)[3][2])
            probe.record(shop.total(shop.find(1)))                       -- a result passed back
        end
        return plugin
    )lua");
    f.runtime.start();
    CHECK(f.state.records == std::vector<int64_t>{205, 9, 2, 1, 4, 32, 105});
    CHECK(f.state.taken == "cakenilA");
}

TEST_CASE("lua: wrong tables are errors that say where")
{
    lua_fixture f;
    f.runtime.registry().add_library("shop", register_lua_shop);
    f.runtime.load_plugin("lua", "p",
                          R"lua(local probe <const> = forge.service.probe local shop <const> = forge.service.shop
        local function try(o) local ok, err = pcall(shop.total, o); probe.take(tostring(err)) end
        return {
            missing  = function() try({ id = 1, items = { { name = "tea" } }, blob = "" }) end,
            typo     = function() try({ id = 1, items = {}, blob = "", nmae = 1 }) end,
            not_list = function() try({ id = 1, items = 5, blob = "" }) end,
            range    = function() try({ id = 1, items = { { name = "a", qty = 1 << 40 } }, blob = "" }) end,
            utf8     = function() try({ id = 1, items = { { name = "\xff", qty = 1 } }, blob = "" }) end,
            keys     = function() try({ id = 1, items = {}, blob = "", [1] = true }) end,
        }
    )lua");
    const auto error = [&](std::string_view hook) {
        f.runtime.call("p", hook);
        return f.state.taken;
    };
    CHECK(error("missing").ends_with("bad argument #1 (o) to 'shop.total' (items[1].qty: integer expected, got nil)"));
    CHECK(error("typo").ends_with("(lua_order has no field 'nmae')"));
    CHECK(error("not_list").ends_with("(items: list<lua_item> (a sequence) expected, got number)"));
    CHECK(error("range").ends_with("(items[1].qty: integer out of the i32 range)"));
    CHECK(error("utf8").ends_with("(items[1].name: string is not valid UTF-8)"));
    CHECK(error("keys").ends_with("(lua_order has a key that is not a field name)"));
}

TEST_CASE("lua: structured values are bounded")
{
    forge::Config c = lua_fixture::quiet();
    c.limits.max_string_bytes = 200;
    c.limits.max_value_depth = 2;
    lua_fixture f(c);
    f.runtime.registry().add_library("shop", register_lua_shop);
    f.runtime.load_plugin("lua", "p",
                          R"lua(local probe <const> = forge.service.probe local shop <const> = forge.service.shop
        local function try(o) local ok, err = pcall(shop.total, o); probe.take(tostring(err)) end
        return {
            big  = function() try({ id = 1, items = {}, blob = string.rep("x", 300) }) end,
            many = function()
                local items = {}
                for i = 1, 100 do items[i] = { name = "n", qty = 1 } end
                local ok, err = pcall(shop.first, items); probe.take(tostring(err))   -- list > item: within the depth
            end,
            deep = function() try({ id = 1, items = { { name = "a", qty = 1 } }, blob = "" }) end,
        }
    )lua");
    f.runtime.call("p", "big");
    CHECK(f.state.taken.ends_with("(blob: value exceeds the limit (200 bytes))"));
    f.runtime.call("p", "many");
    CHECK(f.state.taken.contains("value exceeds the limit (200 bytes)"));
    f.runtime.call("p", "deep"); // order > items > item
    CHECK(f.state.taken.ends_with("(items[1]: values nested deeper than 2)"));
}

namespace {

struct lua_user {
    int64_t id = 0;
    std::string name;
};

struct lua_users {
    std::expected<std::vector<lua_user>, forge::error> list(int32_t n) const
    {
        if (n < 0) {
            return std::unexpected(forge::error(forge::errc::not_found, "no such page"));
        }
        return std::vector<lua_user>(static_cast<size_t>(n), lua_user{7, "ada"});
    }
    std::expected<void, forge::error> clear() const { return std::unexpected(forge::error(1001, "read only")); }
};

} // namespace

TEST_CASE("lua: a std::expected is its value, or a raised forge.error with its code")
{
    lua_fixture f;
    f.runtime.registry().add_library("users", [](forge::registrar& r) {
        r.service<lua_users>("users").method<&lua_users::list>("list", {"n"}).method<&lua_users::clear>("clear");
    });
    f.runtime.load_plugin("lua", "p",
                          R"lua(local probe <const> = forge.service.probe local users <const> = forge.service.users
        local plugin = {}
        function plugin.on_load()
            local page = users.list(2)
            probe.record(#page)
            probe.record(page[2].id)
            local ok, e = pcall(users.list, -1)
            probe.record(e.code == forge.errors.not_found and 1 or 0)
            probe.take(e.message .. "|" .. tostring(e))
            ok, e = pcall(users.clear)
            probe.record(e.code)
            ok, e = pcall(users.list, "x")
            probe.record(e.code == forge.errors.invalid_argument and 1 or 0)
            ok, e = pcall(probe.fail)
            probe.record(e.code == forge.errors.failed and 1 or 0)
        end
        function plugin.uncaught() users.list(-1) end
        return plugin
    )lua");
    f.runtime.start();
    CHECK(f.state.records == std::vector<int64_t>{2, 7, 1, 1001, 1, 1});
    CHECK(f.state.taken == "no such page|no such page"); // called by pcall itself: no position
    // Uncaught, it fails the hook with its text.
    CHECK(f.failure("p", "uncaught").ends_with("p.lua:17: no such page"));
}

TEST_CASE("lua: services are reached through forge.service only, which is strict")
{
    lua_fixture f;
    f.runtime.registry().add_library("shop", register_lua_shop);
    f.runtime.load_plugin("lua", "p", R"lua(
        local probe <const> = forge.service.probe
        local function fails(code, text, fn, ...)
            local ok, e = pcall(fn, ...)
            assert(not ok, "no error: " .. text)
            assert(e.code == code, ("code %s: %s"):format(e.code, tostring(e)))
            assert(tostring(e):find(text, 1, true), tostring(e))
        end
        local errors <const> = forge.errors
        -- No globals, no require; the tables are proxies (rawget finds nothing).
        assert(rawget(_G, "probe") == nil and rawget(forge.service, "probe") == nil)
        assert(not pcall(require, "probe"))
        -- Unknown names raise, as do the old forge.services and misspellings.
        fails(errors.not_found, "unknown service 'prob'", function() return forge.service.prob end)
        fails(errors.not_found, "unknown method 'probe.ad'", function() return probe.ad end)
        fails(errors.not_found, "unknown field 'forge.services'", function() return forge.services end)
        fails(errors.not_found, "unknown field 'forge.events.onn'", function() return forge.events.onn end)
        fails(errors.not_found, "unknown field 'forge.errors.notfound'", function() return errors.notfound end)
        -- Read-only, with locked metatables.
        fails(errors.denied, "forge.service.probe is read-only", function() probe.add = print end)
        fails(errors.denied, "forge.service is read-only", function() forge.service.x = {} end)
        fails(errors.denied, "forge is read-only", function() forge.extra = 1 end)
        assert(getmetatable(probe) == false and getmetatable(forge.service) == false)
        assert(not pcall(setmetatable, probe, nil))
        -- Colon calls are refused, with the right call in the message.
        fails(errors.invalid_argument, "call it with a dot, probe.record(...), not with a colon",
              function() probe:record(1) end)
        -- pairs lists what there is.
        local names = {}
        for name in pairs(forge.service) do names[#names + 1] = name end
        table.sort(names)
        probe.take(table.concat(names, ","))
    )lua");
    CHECK(f.state.taken == "probe,shop");
}

TEST_CASE("lua: strict globals")
{
    lua_fixture f;
    f.runtime.load_plugin("lua", "p", R"lua(
        counter = 0          -- declared by the top level
        maybe = nil          -- declared too, as nil
        local plugin = {}
        function plugin.bump() counter = counter + 1 return counter end
        function plugin.read_maybe() return maybe == nil end
        function plugin.typo() return countr end
        function plugin.create() created = 1 end
        function plugin.via_rawset() rawset(_G, "created", 2) return created end
        return plugin
    )lua");
    CHECK(f.runtime.call("p", "bump") == 1);
    CHECK(f.runtime.call("p", "bump") == 2);
    CHECK(f.runtime.call("p", "read_maybe") == 0); // true: success
    CHECK(f.failure("p", "typo").contains("p.lua:7: undefined global 'countr'"));
    CHECK(f.failure("p", "create").contains("p.lua:8: assignment to undeclared global 'created'"));
    // rawset is the way around it, on purpose.
    CHECK(f.runtime.call("p", "via_rawset") == 2);

    // Undefined globals at the top level fail the load, with their line.
    CHECK(f.failure_to_load("local x = 1\nprint(undefined_thing)").contains("failing.lua:2: undefined global"));
    // The standard globals and forge are all there, and the metatable is locked.
    f.runtime.load_plugin("lua", "std", R"lua(
        assert(type(string) == "table" and type(forge) == "table" and type(print) == "function")
        assert(getmetatable(_G) == false)
    )lua");

    // Config::lua.strict_globals off: globals are free, and nil when undefined.
    forge::Config config = lua_fixture::quiet();
    config.lua.strict_globals = false;
    lua_fixture loose(config);
    loose.runtime.load_plugin("lua", "p", R"lua(
        return { go = function() created = undefined_thing return created == nil end }
    )lua");
    CHECK(loose.runtime.call("p", "go") == 0);
}

// ---------------------------------------------------------------- permissions

namespace {

struct vault {
    int64_t gold = 100;
    int64_t open() const { return gold; }
    int64_t peek() const { return gold / 10; }
    int64_t spend(int64_t n) { return gold -= n; }
};

inline constexpr forge::event<int64_t> vault_opened{"vault.opened", {"gold"}, "vault.watch"};

// A runtime with a vault service: open needs vault.open, peek vault.peek,
// spend vault.open and money (global); event vault.opened needs vault.watch.
struct vault_fixture {
    forge::Runtime runtime;

    explicit vault_fixture(forge::Config config = lua_fixture::quiet()) : runtime(silent(std::move(config)))
    {
        runtime.registry().declare_permission("money", "Spend the player's gold");
        runtime.registry().add_library("bank", [](forge::registrar& r) {
            r.service<vault>("vault")
                .method<&vault::open>("open", {}, forge::requires_("vault.open"))
                .method<&vault::peek>("peek", {}, forge::requires_("vault.peek"))
                .method<&vault::spend>("spend", {"n"}, forge::requires_("vault.open", "money"));
            r.event(vault_opened);
        });
    }

    static forge::Config silent(forge::Config c)
    {
        c.log = [](forge::log_level, std::string_view) { };
        return c;
    }

    static forge::manifest manifest(std::string id, std::vector<std::string> required,
                                    std::vector<std::string> optional = {})
    {
        forge::manifest m;
        m.plugin = {std::move(id), "1.0.0", {}, {}, {}};
        m.runtime.type = "lua";
        m.runtime.entrypoint = "main.lua";
        m.integration.services = {"vault"};
        m.permissions.required = std::move(required);
        m.permissions.optional = std::move(optional);
        return m;
    }

    std::string failure(std::string_view plugin, std::string_view hook)
    {
        try {
            static_cast<void>(runtime.call(plugin, hook));
        } catch (const forge::plugin_error& e) {
            return e.what();
        }
        return {};
    }
};

constexpr std::string_view vault_plugin = R"lua(
    local vault <const> = forge.service.vault
    local function code(f) local ok, e = pcall(f) return ok and 0 or e.code end
    return {
        open = function() return vault.open() end,
        peek = function() return vault.peek() end,
        peek_code = function() return code(vault.peek) end,
        spend = function() return vault.spend(1) end,
        spend_code = function() return code(function() return vault.spend end) end,
    }
)lua";

} // namespace

TEST_CASE("permissions: required ones are granted, optional ones not; unlisted methods don't exist")
{
    vault_fixture f;
    f.runtime.load_plugin(vault_fixture::manifest("com.example.thief", {"vault.open"}, {"vault.peek"}), vault_plugin);
    const std::string id = "com.example.thief";
    CHECK(f.runtime.granted(id) == std::vector<std::string>{"vault.open"});
    CHECK(f.runtime.call(id, "open") == 100);

    // Listed, not granted: there, but denied.
    CHECK(f.runtime.call(id, "peek_code") == FORGE_ERROR_DENIED);
    CHECK(
        f.failure(id, "peek").contains("needs permission vault.peek, which plugin com.example.thief was not granted"));
    // Not listed (money): not even there.
    CHECK(f.runtime.call(id, "spend_code") == FORGE_ERROR_DENIED);
    CHECK(f.failure(id, "spend")
              .contains("vault.spend needs permission money, which plugin com.example.thief's manifest doesn't list"));

    // The host changes its mind.
    f.runtime.grant(id, "vault.peek");
    CHECK(f.runtime.call(id, "peek") == 10);
    f.runtime.revoke(id, "vault.open");
    CHECK(f.failure(id, "open").contains("needs permission vault.open"));
    CHECK(f.runtime.granted(id) == std::vector<std::string>{"vault.peek"});
    CHECK_THROWS_WITH_AS(f.runtime.grant(id, "money"), doctest::Contains("doesn't list permission money"),
                         forge::plugin_error);
    CHECK_THROWS_WITH_AS(f.runtime.grant(id, "nope"), doctest::Contains("no permission nope"), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.grant("nobody", "vault.peek"), forge::plugin_error);

    // Trusted code (no manifest) holds them all.
    f.runtime.load_plugin("lua", "host", vault_plugin);
    CHECK(f.runtime.granted("host") == std::vector<std::string>{"money", "vault.open", "vault.peek", "vault.watch"});
    CHECK(f.runtime.call("host", "spend") == 99);
}

TEST_CASE("permissions: the host's policy decides at install, and required ones it refuses stop the load")
{
    forge::Config config = lua_fixture::quiet();
    std::vector<std::string> asked;
    config.policy.on_install = [&](const forge::manifest& m, std::span<const std::string> required,
                                   std::span<const std::string> optional) {
        std::string line = m.plugin.id + ":";
        for (const std::string& p : required) {
            line += " +" + p;
        }
        for (const std::string& p : optional) {
            line += " ?" + p;
        }
        asked.push_back(line);
        if (m.plugin.id == "com.example.refused") {
            return std::vector<std::string>{};
        }
        return std::vector<std::string>{"vault.open", "vault.peek", "money"}; // money: not asked for, ignored
    };
    vault_fixture f(config);

    f.runtime.load_plugin(vault_fixture::manifest("com.example.ok", {"vault.open"}, {"vault.peek", "unknown.perm"}),
                          vault_plugin);
    CHECK(f.runtime.granted("com.example.ok") == std::vector<std::string>{"vault.open", "vault.peek"});
    CHECK(f.runtime.call("com.example.ok", "peek") == 10);

    CHECK_THROWS_WITH_AS(
        f.runtime.load_plugin(vault_fixture::manifest("com.example.refused", {"vault.open"}), vault_plugin),
        doctest::Contains("requires permission vault.open, which the host did not grant"), forge::plugin_error);
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(vault_fixture::manifest("com.example.greedy", {"root"}), vault_plugin),
                         doctest::Contains("requires permission root, which this host doesn't have"),
                         forge::plugin_error);
    // Nothing asked: the policy isn't called.
    f.runtime.load_plugin(vault_fixture::manifest("com.example.none", {}), "return {}");
    CHECK(asked
          == std::vector<std::string>{"com.example.ok: +vault.open ?vault.peek", "com.example.refused: +vault.open"});
    CHECK(f.runtime.plugins() == std::vector<std::string>{"com.example.ok", "com.example.none"});
}

TEST_CASE("permissions: an event needing one is subscribed to if listed, delivered if granted")
{
    vault_fixture f;
    forge::manifest watcher = vault_fixture::manifest("com.example.watcher", {}, {"vault.watch"});
    watcher.integration.subscribe = {"vault.opened"};
    f.runtime.load_plugin(watcher, R"lua(
        local seen = 0
        return {
            on_load = function() forge.events.on("vault.opened", function(gold) seen = seen + gold end) end,
            seen = function() return seen end,
        }
    )lua");
    forge::manifest blind = vault_fixture::manifest("com.example.blind", {});
    blind.integration.subscribe = {"vault.opened"};
    f.runtime.load_plugin(blind, R"lua(
        return { listen = function() forge.events.on("vault.opened", function() end) return 0 end }
    )lua");
    f.runtime.start();

    vault_opened.send(5);
    CHECK(f.runtime.call("com.example.watcher", "seen") == 0); // listed, not granted
    f.runtime.grant("com.example.watcher", "vault.watch");
    vault_opened.send(7);
    vault_opened.post(1);
    f.runtime.pump();
    CHECK(f.runtime.call("com.example.watcher", "seen") == 8);
    f.runtime.revoke("com.example.watcher", "vault.watch");
    vault_opened.post(100);
    f.runtime.pump();
    CHECK(f.runtime.call("com.example.watcher", "seen") == 8);

    CHECK(f.failure("com.example.blind", "listen")
              .contains("event vault.opened needs permission vault.watch, which plugin com.example.blind's manifest "
                        "doesn't list"));
}

TEST_CASE("permissions: plugins check and request them; the policy answers, now or later")
{
    forge::Config config = lua_fixture::quiet();
    std::vector<std::function<void(bool)>> pending;
    std::vector<std::string> asked;
    config.policy.on_permission_request = [&](const forge::manifest& m, std::string_view permission,
                                              std::function<void(bool)> reply) {
        asked.push_back(std::format("{} {}", m.plugin.id, permission));
        pending.push_back(std::move(reply)); // answered later, as a dialog would
    };
    vault_fixture f(config);
    f.runtime.load_plugin(vault_fixture::manifest("com.example.asker", {"vault.open"}, {"vault.peek", "vault.watch"}),
                          R"lua(
        local perm <const> = forge.permissions
        local answers = {}
        local function ask(name)
            perm.request(name):then_(function(granted) answers[#answers + 1] = name .. "=" .. tostring(granted) end)
        end
        local function code(f, ...) local ok, e = pcall(f, ...) return ok and 0 or e.code end
        return {
            has_open = function() return perm.has("vault.open") end,
            has_peek = function() return perm.has("vault.peek") end,
            has_nothing = function() return perm.has("nope") end,
            count = function() return #perm.granted() end,
            ask = function() ask("vault.open") ask("vault.peek") ask("vault.watch") return 0 end,
            answers = function() return #answers end,
            report = function() forge.log("info", table.concat(answers, " ")) return 0 end,
            first = function() return answers[1] == "vault.open=true" end,
            peek_answer = function() return answers[2] == "vault.peek=true" end,
            watch_answer = function() return answers[3] == "vault.watch=false" end,
            unlisted = function() return code(perm.request, "money") end,
            unknown = function() return code(perm.request, "nope") end,
            peek = function() return forge.service.vault.peek() end,
        }
    )lua");
    const std::string id = "com.example.asker";
    f.runtime.start();
    CHECK(f.runtime.call(id, "has_open") == 0);
    CHECK(f.runtime.call(id, "has_peek") != 0);
    CHECK(f.runtime.call(id, "has_nothing") != 0);
    CHECK(f.runtime.call(id, "count") == 1);
    CHECK(f.runtime.call(id, "unlisted") == FORGE_ERROR_DENIED);
    CHECK(f.runtime.call(id, "unknown") == FORGE_ERROR_NOT_FOUND);

    CHECK(f.runtime.call(id, "ask") == 0);
    // Held already: no question, answered on the next pump.
    CHECK(asked == std::vector<std::string>{id + " vault.peek", id + " vault.watch"});
    CHECK(f.runtime.call(id, "answers") == 0);
    f.runtime.pump();
    CHECK(f.runtime.call(id, "answers") == 1);
    CHECK(f.runtime.call(id, "first") == 0);

    // The user answers, from another thread for one of them.
    std::thread([&] { pending.at(0)(true); }).join();
    pending.at(1)(false);
    pending.at(1)(true); // once only
    CHECK(f.runtime.call(id, "has_peek") != 0); // not before the pump
    f.runtime.pump();
    CHECK(f.runtime.call(id, "answers") == 3);
    CHECK(f.runtime.call(id, "peek_answer") == 0);
    CHECK(f.runtime.call(id, "watch_answer") == 0);
    CHECK(f.runtime.call(id, "peek") == 10);
    CHECK(f.runtime.granted(id) == std::vector<std::string>{"vault.open", "vault.peek"});
}

TEST_CASE("permissions: without a policy for requests, they are refused; a reply after the runtime is gone is harmless")
{
    std::function<void(bool)> late;
    {
        vault_fixture f;
        f.runtime.load_plugin(vault_fixture::manifest("com.example.asker", {}, {"vault.peek"}), R"lua(
            local got
            return {
                ask = function() forge.permissions.request("vault.peek"):then_(function(g) got = g end) return 0 end,
                got = function() return got == false end,
            }
        )lua");
        f.runtime.start();
        CHECK(f.runtime.call("com.example.asker", "ask") == 0);
        f.runtime.pump();
        CHECK(f.runtime.call("com.example.asker", "got") == 0);
    }
    forge::Config config = lua_fixture::quiet();
    config.policy.on_permission_request = [&](const forge::manifest&, std::string_view,
                                              std::function<void(bool)> reply) { late = std::move(reply); };
    {
        vault_fixture f(config);
        f.runtime.load_plugin(vault_fixture::manifest("com.example.asker", {}, {"vault.peek"}), R"lua(
            return { ask = function() forge.permissions.request("vault.peek") return 0 end }
        )lua");
        f.runtime.start();
        CHECK(f.runtime.call("com.example.asker", "ask") == 0);
    }
    REQUIRE(late);
    late(true); // the runtime is gone
}

TEST_CASE("permissions: the grant store remembers decisions, and an update is asked only about new ones")
{
    const auto dir = std::filesystem::temp_directory_path() / std::format("forge-grants-{}", std::random_device{}());
    std::filesystem::create_directories(dir);
    const auto path = dir / "grants.json";
    std::vector<std::string> asked;
    const auto config = [&] {
        forge::Config c = lua_fixture::quiet();
        c.grants = forge::file_grant_store(path);
        c.policy.on_install = [&](const forge::manifest& m, std::span<const std::string> required,
                                  std::span<const std::string> optional) {
            std::string line = m.plugin.id + ":";
            for (const std::string& p : required) {
                line += " +" + p;
            }
            for (const std::string& p : optional) {
                line += " ?" + p;
            }
            asked.push_back(line);
            std::vector<std::string> out(required.begin(), required.end());
            if (std::ranges::contains(optional, std::string("vault.peek"))) {
                out.emplace_back("vault.peek");
            }
            return out;
        };
        return c;
    };
    const std::string id = "com.example.saver";
    {
        vault_fixture f(config());
        f.runtime.load_plugin(vault_fixture::manifest(id, {"vault.open"}, {"vault.peek", "vault.watch"}), "return {}");
        CHECK(f.runtime.granted(id) == std::vector<std::string>{"vault.open", "vault.peek"});
        f.runtime.revoke(id, "vault.peek");
    }
    CHECK(asked == std::vector<std::string>{id + ": +vault.open ?vault.peek ?vault.watch"});
    {
        // The next run: nothing to ask; the revoke stayed.
        vault_fixture f(config());
        f.runtime.load_plugin(vault_fixture::manifest(id, {"vault.open"}, {"vault.peek", "vault.watch"}), "return {}");
        CHECK(f.runtime.granted(id) == std::vector<std::string>{"vault.open"});
        f.runtime.grant(id, "vault.watch");
    }
    CHECK(asked.size() == 1);
    {
        // An update that needs money too: asked about money only.
        vault_fixture f(config());
        f.runtime.load_plugin(vault_fixture::manifest(id, {"vault.open", "money"}, {"vault.peek", "vault.watch"}),
                              "return {}");
        CHECK(f.runtime.granted(id) == std::vector<std::string>{"money", "vault.open", "vault.watch"});
    }
    CHECK(asked == std::vector<std::string>{id + ": +vault.open ?vault.peek ?vault.watch", id + ": +money"});

    // What is in the file, and what a broken one does.
    const auto store = forge::file_grant_store(path);
    const auto record = store->load(id, "");
    REQUIRE(record);
    CHECK(record->granted == std::vector<std::string>{"vault.open", "vault.watch", "money"});
    CHECK(record->refused == std::vector<std::string>{"vault.peek"});
    CHECK_FALSE(store->load(id, "another-key"));
    CHECK_FALSE(store->load("com.example.other", ""));
    std::ofstream(path) << R"({"version":1,"plugins":[],"extra":1})";
    CHECK_THROWS_AS(static_cast<void>(forge::file_grant_store(path)), std::runtime_error);
    std::filesystem::remove_all(dir);
    CHECK_FALSE(forge::file_grant_store(path)->load(id, "")); // missing: empty
}

TEST_CASE("permissions: a service reads the arguments the caller's manifest gives a permission")
{
    struct gate {
        std::string allowed() const
        {
            return std::format("{} {}", forge::caller(), forge::permission_arguments("gate.pass"));
        }
    };
    forge::Runtime runtime(vault_fixture::silent(lua_fixture::quiet()));
    runtime.registry().add_library("app", [](forge::registrar& r) {
        r.service<gate>("gate").method<&gate::allowed>("allowed", {}, forge::requires_("gate.pass"));
    });
    forge::manifest m = vault_fixture::manifest("com.example.visitor", {"gate.pass"});
    m.integration.services = {"gate"};
    m.permissions.arguments["gate.pass"] = R"({"hosts":["a.example"]})";
    runtime.load_plugin(m, R"lua(
        return { check = function()
            return forge.service.gate.allowed() == 'com.example.visitor {"hosts":["a.example"]}'
        end }
    )lua");
    CHECK(runtime.call("com.example.visitor", "check") == 0);
}

namespace {

// Events of the host's that plugins may emit (forge::plugins_emit): one for
// any plugin listing it, one needing a permission too.
inline constexpr forge::event<std::string_view> settings_show{"settings.show", {"section"}, {}, forge::plugins_emit};
inline constexpr forge::event<int64_t> settings_reset{"settings.reset", {"n"}, "settings.write", forge::plugins_emit};

forge::manifest emitter(std::string id, std::vector<forge::manifest_event> emit, std::vector<std::string> required = {})
{
    forge::manifest m = vault_fixture::manifest(std::move(id), std::move(required));
    m.integration.services = {};
    m.integration.emit = std::move(emit);
    return m;
}

constexpr std::string_view emitter_plugin = R"lua(
    return {
        show = function() forge.events.emit("settings.show", "vim") return 0 end,
        reset = function() forge.events.emit("settings.reset", 3) return 0 end,
        ping = function() forge.events.emit("t.ping", 1, "x") return 0 end,
    }
)lua";

} // namespace

TEST_CASE("events: plugins emit the host's events it lets them, holding their permissions")
{
    forge::Runtime runtime(vault_fixture::silent(lua_fixture::quiet()));
    runtime.registry().declare_permission("settings.write", "Change the settings");
    runtime.registry().add_library("settings", [](forge::registrar& r) {
        r.event(settings_show);
        r.event(settings_reset);
        r.event(ping); // the host's only
    });
    std::vector<std::string> heard;
    auto show = runtime.events().subscribe(settings_show, [&](std::string_view s) { heard.emplace_back(s); });
    auto reset = runtime.events().subscribe(settings_reset, [&](int64_t n) { heard.push_back(std::to_string(n)); });

    // Listed without arguments (the host's), or with the host's own.
    runtime.load_plugin(emitter("com.example.packages", {{"settings.show", {}}, {"settings.reset", {}}}),
                        emitter_plugin);
    runtime.load_plugin(emitter("com.example.admin", {{"settings.show", {{"section", "str"}}}, {"settings.reset", {}}},
                                {"settings.write"}),
                        emitter_plugin);
    runtime.load_plugin(emitter("com.example.quiet", {}), emitter_plugin);
    runtime.start();

    CHECK(runtime.call("com.example.packages", "show") == 0);
    CHECK(runtime.call("com.example.admin", "show") == 0);
    CHECK(runtime.call("com.example.admin", "reset") == 0);
    runtime.pump();
    CHECK(heard == std::vector<std::string>{"vim", "vim", "3"});

    const auto failure = [&](std::string_view plugin, std::string_view hook) {
        try {
            static_cast<void>(runtime.call(plugin, hook));
        } catch (const forge::plugin_error& e) {
            return std::string(e.what());
        }
        return std::string();
    };
    CHECK(failure("com.example.packages", "reset")
              .contains("event settings.reset needs permission settings.write, which plugin com.example.packages "
                        "doesn't hold"));
    CHECK(failure("com.example.quiet", "show").contains("does not declare event settings.show"));

    // Other arguments than the host's, or one it doesn't let plugins emit: refused at load.
    CHECK_THROWS_WITH_AS(runtime.load_plugin(emitter("com.example.wrong", {{"settings.show", {{"n", "i64"}}}}),
                                             emitter_plugin),
                         doctest::Contains("list it without arguments"), forge::plugin_error);
    CHECK_THROWS_WITH_AS(runtime.load_plugin(emitter("com.example.spoof", {{"t.ping", {}}}), emitter_plugin),
                         doctest::Contains("plugins may not emit it"), forge::plugin_error);
}

namespace [[= forge::library("ledger")]] ledger {

// The application's own object: plugins call into it, and so does the host.
class FORGE_SERVICE tally_t {
public:
    explicit tally_t(int* destroyed) : destroyed_(destroyed) { }
    tally_t(const tally_t&) = default;
    tally_t& operator=(const tally_t&) = delete;
    ~tally_t() { ++*destroyed_; }

    void add(int64_t n) { total_ += n; }
    [[nodiscard]] int64_t total() const { return total_; }

private:
    int* destroyed_;
    int64_t total_ = 0;
};

} // namespace ledger

TEST_CASE("services: an object the host owns is bound as it is, never copied nor destroyed")
{
    int destroyed = 0;
    {
        ledger::tally_t mine(&destroyed);
        ledger::tally_t annotated(&destroyed);
        {
            forge::Runtime runtime(vault_fixture::silent(lua_fixture::quiet()));
            runtime.registry().add_library("app", [&](forge::registrar& r) { r.bind("mine", mine); });
            // add_library<^^ns>(object): a T among the arguments is the service itself, though T is copyable.
            runtime.registry().add_library<^^ledger>(annotated);
            runtime.load_plugin("lua", "counter", R"lua(
                return { count = function()
                    forge.service.mine.add(2)
                    forge.service.tally.add(5)
                    return forge.service.mine.total() + forge.service.tally.total()
                end }
            )lua");
            runtime.start();
            CHECK(runtime.call("counter", "count") == 7);
            mine.add(10); // the host's calls and the plugin's reach the same object
            CHECK(runtime.call("counter", "count") == 24);
        }
        CHECK(destroyed == 0); // the runtime is gone, the objects are not
        CHECK(mine.total() == 14);
        CHECK(annotated.total() == 10);
    }
    CHECK(destroyed == 2);
}

#else

TEST_CASE("lua: unavailable in this build")
{
    forge::Runtime runtime;
    CHECK_FALSE(runtime.supports("lua"));
    CHECK_THROWS_AS(runtime.load_plugin("lua", "p", "return {}"), forge::plugin_error);
}

#endif
