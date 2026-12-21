// The runtime end to end, with plugins written in the WebAssembly text format:
// imports and lowering, errors, the sandbox's limits, events and workers.

#include <forge/runtime.hpp>

#include <doctest/doctest.h>
#include <wasmtime.hh>

#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

// What plugins did, as seen by the host.
struct probe_state {
    std::vector<int64_t> records;
    std::string taken;
    forge::Runtime* runtime = nullptr;
};

struct probe {
    probe_state* s;
    explicit probe(probe_state* state) : s(state) { }

    int64_t add(int64_t a, int64_t b) const { return a + b; }
    std::string echo(std::string_view text) const { return std::string(text) + "!"; }
    void record(int64_t v) { s->records.push_back(v); }
    void take(std::string_view text) { s->taken = text; }
    int32_t count(const forge::args& a) const { return static_cast<int32_t>(a.size()); }
    int64_t fail() const { throw std::runtime_error("boom"); }
    int32_t twice(int32_t x) const { return 2 * x; }
    int32_t reenter() const { return s->runtime->call("re", "ping").value_or(-1); }
};

void register_probe(forge::registrar& r, probe_state& state)
{
    r.service<probe>("probe", &state)
        .method<&probe::add>("add", {"a", "b"})
        .method<&probe::echo>("echo", {"text"})
        .method<&probe::record>("record", {"v"})
        .method<&probe::take>("take", {"text"})
        .method<&probe::count>("count")
        .method<&probe::fail>("fail")
        .method<&probe::twice>("twice", {"x"}, forge::any_thread)
        .method<&probe::reenter>("reenter");
}

std::vector<uint8_t> wasm(std::string_view wat)
{
    auto bytes = wasmtime::wat2wasm(wat);
    if (!bytes) {
        FAIL("invalid test module: ", bytes.err().message());
    }
    return bytes.ok();
}

// Memory, a bump allocator, and the probe's imports.
constexpr std::string_view prelude = R"wat(
  (import "probe" "add(i64,i64)->i64" (func $add (param i64 i64 i32) (result i64)))
  (import "probe" "echo(str)->str" (func $echo (param i32 i32 i32) (result i64)))
  (import "probe" "record(i64)" (func $record (param i64) (result i64)))
  (import "probe" "take(str)" (func $take (param i32 i32) (result i64)))
  (import "probe" "count(args)->i32" (func $count (param i32 i32 i32) (result i64)))
  (import "probe" "fail()->i64" (func $fail (param i32) (result i64)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 32768))
  (func (export "forge_alloc") (param $len i32) (result i32)
    (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $len)))
    (local.get $p))
)wat";

std::vector<uint8_t> plugin(std::string_view body, std::string_view imports = "")
{
    // Imports come before any function.
    return wasm(std::string("(module ") + std::string(imports) + std::string(prelude) + std::string(body) + ")");
}

struct fixture {
    probe_state state;
    forge::Runtime runtime;

    explicit fixture(forge::Config config = quiet()) : runtime(std::move(config))
    {
        state.runtime = &runtime;
        runtime.registry().add_library("probe", [this](forge::registrar& r) { register_probe(r, state); });
    }

    static forge::Config quiet()
    {
        forge::Config c;
        c.log = [](forge::log_level, std::string_view) { };
        return c;
    }
};

} // namespace

TEST_CASE("plugins call services with scalars, strings and variadic arguments")
{
    fixture f;
    f.runtime.load_plugin("wasm", "p", plugin(R"wat(
      (data (i32.const 1024) "hello")
      (func (export "forge_on_load") (result i32)
        ;; add(40, 2) -> out at 0
        (drop (call $add (i64.const 40) (i64.const 2) (i32.const 0)))
        (drop (call $record (i64.load (i32.const 0))))
        ;; echo("hello") -> {ptr, len} at 16, handed back with take
        (drop (call $echo (i32.const 1024) (i32.const 5) (i32.const 16)))
        (drop (call $take (i32.load (i32.const 16)) (i32.load (i32.const 20))))
        ;; count(7, "hello"): two records at 2048
        (i32.store (i32.const 2048) (i32.const 1))
        (i64.store (i32.const 2056) (i64.const 7))
        (i32.store (i32.const 2064) (i32.const 5))
        (i64.store (i32.const 2072) (i64.or (i64.const 1024) (i64.shl (i64.const 5) (i64.const 32))))
        (drop (call $count (i32.const 2048) (i32.const 2) (i32.const 32)))
        (drop (call $record (i64.extend_i32_s (i32.load (i32.const 32)))))
        (i32.const 0))
    )wat"));
    f.runtime.start();
    CHECK(f.state.records == std::vector<int64_t>{42, 2});
    CHECK(f.state.taken == "hello!");
    CHECK(f.runtime.plugins() == std::vector<std::string>{"p"});
}

TEST_CASE("a service's exception is an error value for the plugin")
{
    fixture f;
    f.runtime.load_plugin("wasm", "p", plugin(R"wat(
      (func (export "forge_on_load") (result i32)
        (local $status i64)
        (local.set $status (call $fail (i32.const 0)))
        ;; status = ptr << 32 | len of the message
        ;; status = ptr << 32 | len of the error: its code (4 bytes), then its message
        (drop (call $record (i64.extend_i32_s (i32.load (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32)))))))
        (drop (call $take (i32.add (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32))) (i32.const 4))
                          (i32.sub (i32.wrap_i64 (local.get $status)) (i32.const 4))))
        (i32.const 0))
    )wat"));
    f.runtime.start();
    CHECK(f.state.taken == "boom");
    CHECK(f.state.records == std::vector<int64_t>{FORGE_ERROR_FAILED});
}

TEST_CASE("plugins are confined to their memory")
{
    fixture f;
    f.runtime.load_plugin("wasm", "p", plugin(R"wat(
      (func (export "forge_bad_pointer") (result i32)
        (drop (call $take (i32.const 0xFFFFFF00) (i32.const 1000)))
        (i32.const 0))
      (func (export "forge_bad_out") (result i32)
        (drop (call $echo (i32.const 0) (i32.const 1) (i32.const 0xFFFFFFF0)))
        (i32.const 0))
      (func (export "forge_bad_variadic") (result i32)
        (drop (call $count (i32.const 65530) (i32.const 1000) (i32.const 0)))
        (i32.const 0))
      (func (export "forge_ping") (result i32) (i32.const 5))
    )wat"));
    CHECK_THROWS_AS(f.runtime.call("p", "bad_pointer"), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.call("p", "bad_out"), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.call("p", "bad_variadic"), forge::plugin_error);
    // A trap ends the call, not the plugin.
    CHECK(f.runtime.call("p", "ping") == 5);
    CHECK_FALSE(f.runtime.call("p", "missing").has_value());
    CHECK_THROWS_AS(f.runtime.call("p", "not a hook"), forge::plugin_error);
}

TEST_CASE("plugins only link against the services they may use, with the right types")
{
    fixture f;
    CHECK_THROWS_AS(
        f.runtime.load_plugin("wasm", "unknown", wasm(R"wat((module (import "nope" "x()" (func (result i64)))))wat")),
        forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "mistyped", wasm(R"wat((module
                        (import "probe" "add(i64,i64)->i64" (func (param i32 i32 i32) (result i64)))))wat")),
                    forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "renamed", wasm(R"wat((module
                        (import "probe" "add(i32,i32)->i32" (func (param i32 i32 i32) (result i64)))))wat")),
                    forge::plugin_error);
    CHECK(f.runtime.plugins().empty());

    fixture g;
    const auto uses_probe = plugin("");
    forge::manifest m; // lists no service
    m.plugin = {"com.example.denied", "1.0.0", {}, {}, {}};
    m.runtime.type = "wasm";
    m.runtime.entrypoint = "plugin.wasm";
    CHECK_THROWS_AS(g.runtime.load_plugin(m, uses_probe), forge::plugin_error);
    g.runtime.load_plugin("wasm", "allowed", uses_probe);
    CHECK(g.runtime.has_plugin("allowed"));
    // Registering services after plugins are linked is refused.
    CHECK_THROWS_AS(g.runtime.registry().add_library("late", [](forge::registrar&) { }), forge::registry_error);
}

TEST_CASE("names and sizes are checked before anything runs")
{
    forge::Config config = fixture::quiet();
    config.limits.max_module_bytes = 64;
    fixture f(config);
    const auto module = plugin("");
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "big", module), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "../escape", wasm("(module)")), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "p", std::vector<uint8_t>{1, 2, 3}), forge::plugin_error);
    f.runtime.load_plugin("wasm", "p", wasm("(module)"));
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "p", wasm("(module)")), forge::plugin_error); // taken
}

TEST_CASE("fuel bounds every call")
{
    forge::Config config = fixture::quiet();
    config.limits.fuel_per_call = 1'000'000;
    config.limits.call_timeout.reset();
    fixture f(config);
    f.runtime.load_plugin("wasm", "p", wasm(R"wat((module
      (func (export "forge_spin") (result i32) (loop (br 0)) (i32.const 0))
      (func (export "forge_ping") (result i32) (i32.const 5))))wat"));
    CHECK_THROWS_AS(f.runtime.call("p", "spin"), forge::plugin_error);
    CHECK(f.runtime.call("p", "ping") == 5); // a fresh budget
}

TEST_CASE("a call that runs too long is interrupted")
{
    forge::Config config = fixture::quiet();
    config.limits.call_timeout = std::chrono::milliseconds(50);
    fixture f(config);
    f.runtime.load_plugin("wasm", "p", wasm(R"wat((module
      (func (export "forge_spin") (result i32) (loop (br 0)) (i32.const 0))
      (func (export "forge_ping") (result i32) (i32.const 5))))wat"));
    const auto start = std::chrono::steady_clock::now();
    CHECK_THROWS_AS(f.runtime.call("p", "spin"), forge::plugin_error);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    CHECK(f.runtime.call("p", "ping") == 5);

    // Instantiation (a start function) is bounded too.
    CHECK_THROWS_AS(
        f.runtime.load_plugin("wasm", "stuck", wasm(R"wat((module (func $s (loop (br 0))) (start $s)))wat")),
        forge::plugin_error);
}

TEST_CASE("memory is limited per plugin")
{
    forge::Config config = fixture::quiet();
    config.limits.max_memory_bytes = 1 << 20; // 16 pages
    fixture f(config);
    f.runtime.load_plugin("wasm", "p", plugin(R"wat(
      (func (export "forge_grow_small") (result i32) (memory.grow (i32.const 4)))
      (func (export "forge_grow_big") (result i32) (memory.grow (i32.const 100)))
    )wat"));
    CHECK(f.runtime.call("p", "grow_small") == 1); // the old size in pages
    CHECK(f.runtime.call("p", "grow_big") == -1); // refused, not a crash
    CHECK_THROWS_AS(f.runtime.load_plugin("wasm", "huge", wasm("(module (memory 100))")), forge::plugin_error);
}

TEST_CASE("a manifest lowers the limits and chooses the imports")
{
    forge::Config config = fixture::quiet();
    config.limits.fuel_per_call = 100'000'000;
    fixture f(config); // 64 MiB, 5 s
    forge::manifest m;
    m.plugin = {"com.example.small", "1.0.0", {}, {}, {}};
    m.runtime.type = "wasm";
    m.runtime.entrypoint = "plugin.wasm";
    m.runtime.memory_limit = 1 << 20;
    m.runtime.call_timeout_ms = 50;
    m.runtime.fuel_per_call = 1'000'000;
    f.runtime.load_plugin(m, wasm(R"wat((module
      (memory (export "memory") 1)
      (func (export "forge_grow_small") (result i32) (memory.grow (i32.const 4)))
      (func (export "forge_grow_big") (result i32) (memory.grow (i32.const 100)))
      (func (export "forge_spin") (result i32) (loop (br 0)) (i32.const 0))))wat"));
    CHECK(f.runtime.call("com.example.small", "grow_small") == 1);
    CHECK(f.runtime.call("com.example.small", "grow_big") == -1);
    const auto start = std::chrono::steady_clock::now();
    CHECK_THROWS_WITH_AS(f.runtime.call("com.example.small", "spin"), doctest::Contains("fuel"), forge::plugin_error);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));

    // Importing a service it doesn't list fails to link; listing it works.
    m.plugin.id = "com.example.prober";
    CHECK_THROWS_AS(f.runtime.load_plugin(m, plugin("")), forge::plugin_error);
    m.integration.services = {"probe"};
    f.runtime.load_plugin(m, plugin(""));
    CHECK(f.runtime.has_plugin("com.example.prober"));
}

namespace {

inline constexpr forge::event<int64_t> ping{"t.ping", {"n"}};
inline constexpr forge::event<int64_t> pong{"t.pong", {"n"}};

void register_events(forge::registrar& r)
{
    r.event(ping);
    r.event(pong);
}

} // namespace

TEST_CASE("events go both ways, to the handlers plugins subscribe")
{
    fixture f;
    f.runtime.registry().add_library("events", register_events);
    f.runtime.load_plugin("wasm", "p", wasm(R"wat((module
      (import "forge" "subscribe" (func $subscribe (param i32 i32 i32) (result i32)))
      (import "forge" "unsubscribe" (func $unsubscribe (param i32)))
      (import "forge" "emit" (func $emit (param i32 i32 i32 i32) (result i64)))
      (memory (export "memory") 1)
      (data (i32.const 0) "t.ping")
      (data (i32.const 16) "t.pong")
      (data (i32.const 32) "t.none")
      (global $heap (mut i32) (i32.const 32768))
      (global $sub (mut i32) (i32.const -1))
      (func (export "forge_alloc") (param $len i32) (result i32)
        (local $p i32)
        (local.set $p (global.get $heap))
        (global.set $heap (i32.add (global.get $heap) (local.get $len)))
        (local.get $p))
      ;; Handler 7 for t.ping.
      (func (export "forge_on_load") (result i32)
        (global.set $sub (call $subscribe (i32.const 0) (i32.const 6) (i32.const 7)))
        (i32.lt_s (global.get $sub) (i32.const 0)))
      ;; 0 if an undeclared event can't be subscribed to (-1).
      (func (export "forge_none") (result i32)
        (i32.ne (call $subscribe (i32.const 32) (i32.const 6) (i32.const 1)) (i32.const -1)))
      ;; 0 if both emits are refused with an error: undeclared, and 4 bytes for an i64.
      (func (export "forge_bad_emits") (result i32)
        (i32.or
          (i64.eqz (call $emit (i32.const 32) (i32.const 6) (i32.const 0) (i32.const 0)))
          (i64.eqz (call $emit (i32.const 16) (i32.const 6) (i32.const 0) (i32.const 4)))))
      (func (export "forge_stop") (result i32)
        (call $unsubscribe (global.get $sub))
        (i32.const 0))
      ;; Its argument is the encoded i64 at ptr: emits t.pong with it, answers 40 + it.
      (func (export "forge_dispatch") (param $h i32) (param $ptr i32) (param $len i32) (result i32)
        (if (i32.ne (local.get $h) (i32.const 7)) (then (return (i32.const 0))))
        (drop (call $emit (i32.const 16) (i32.const 6) (local.get $ptr) (local.get $len)))
        (i32.add (i32.const 40) (i32.wrap_i64 (i64.load (local.get $ptr)))))))wat"));
    f.runtime.start();
    CHECK(f.runtime.call("p", "none") == 0);
    CHECK(f.runtime.call("p", "bad_emits") == 0);

    int64_t got = 0;
    auto sub = f.runtime.events().subscribe(pong, [&](int64_t n) { got = n; });
    CHECK(f.runtime.events().wanted(ping));
    CHECK(f.runtime.events().send(ping, int64_t{2}) == 42);
    CHECK(got == 0); // posted: delivered by pump
    f.runtime.pump();
    CHECK(got == 2);

    CHECK(f.runtime.call("p", "stop") == 0);
    CHECK_FALSE(f.runtime.events().wanted(ping));
    CHECK(f.runtime.events().send(ping, int64_t{2}) == 0);
}

TEST_CASE("a plugin with a manifest emits its own events, and hears those it lists")
{
    fixture f;
    f.runtime.registry().add_library("events", register_events);
    forge::manifest m;
    m.plugin = {"com.example.w", "1.0.0", {}, {}, {}};
    m.runtime.type = "wasm";
    m.runtime.entrypoint = "plugin.wasm";
    m.integration.emit = {{"w.own", {{"n", "i64"}}}};
    f.runtime.load_plugin(m, wasm(R"wat((module
      (import "forge" "subscribe" (func $subscribe (param i32 i32 i32) (result i32)))
      (import "forge" "emit" (func $emit (param i32 i32 i32 i32) (result i64)))
      (memory (export "memory") 1)
      (data (i32.const 0) "t.ping")
      (data (i32.const 16) "t.pong")
      (data (i32.const 32) "w.own")
      (func (export "forge_alloc") (param i32) (result i32) (i32.const 32768))
      (func (export "forge_dispatch") (param i32 i32 i32) (result i32) (i32.const 0))
      ;; -2: not in its manifest.
      (func (export "forge_listen") (result i32) (call $subscribe (i32.const 0) (i32.const 6) (i32.const 1)))
      ;; Its own event (the i64 at 64) is posted; the host's is refused.
      (func (export "forge_own") (result i32) (i32.wrap_i64 (call $emit (i32.const 32) (i32.const 5) (i32.const 64) (i32.const 8))))
      (func (export "forge_spoof") (result i32)
        (i64.eqz (call $emit (i32.const 16) (i32.const 6) (i32.const 64) (i32.const 8))))))wat"));
    CHECK(f.runtime.call("com.example.w", "listen") == -2);
    CHECK(f.runtime.call("com.example.w", "spoof") == 0); // a non-zero status
    int64_t got = -1;
    constexpr forge::event<int64_t> own{"w.own", {"n"}};
    auto sub = f.runtime.events().subscribe(own, [&](int64_t n) { got = n; });
    CHECK(f.runtime.call("com.example.w", "own") == 0);
    f.runtime.pump();
    CHECK(got == 0);
}

TEST_CASE("plugins built for the guest ABI before typed events are refused")
{
    fixture f;
    for (const char* old : {"forge_on_event", "forge_worker"}) {
        const std::string module = std::format(R"wat((module
          (memory (export "memory") 1)
          (func (export "{}") (param i32 i32 i32 i32) (result i32) (i32.const 0))))wat",
                                               old);
        try {
            f.runtime.load_plugin("wasm", "old", wasm(module));
            FAIL("loaded");
        } catch (const forge::plugin_error& e) {
            CHECK(std::string_view(e.what()).contains("no longer calls"));
        }
    }
}

TEST_CASE("a plugin is never re-entered")
{
    fixture f;
    f.runtime.load_plugin("wasm", "re", wasm(R"wat((module
      (import "probe" "reenter()->i32" (func $reenter (param i32) (result i64)))
      (memory (export "memory") 1)
      (global $heap (mut i32) (i32.const 32768))
      (func (export "forge_alloc") (param $len i32) (result i32)
        (local $p i32)
        (local.set $p (global.get $heap))
        (global.set $heap (i32.add (global.get $heap) (local.get $len)))
        (local.get $p))
      ;; Non-zero status: reenter() failed (the runtime refused to call back in).
      (func (export "forge_go") (result i32)
        (i64.ne (call $reenter (i32.const 0)) (i64.const 0)))
      (func (export "forge_ping") (result i32) (i32.const 5))))wat"));
    CHECK(f.runtime.call("re", "go") == 1);
}

TEST_CASE("forge.log goes to the host's log, tagged with the plugin")
{
    std::vector<std::pair<forge::log_level, std::string>> lines;
    forge::Config config;
    config.log = [&](forge::log_level l, std::string_view m) {
        if (m.contains("Plugin logger")) {
            lines.emplace_back(l, m);
        }
    };
    fixture f(config);
    f.runtime.load_plugin("wasm", "logger",
                          plugin(R"wat(
      (data (i32.const 0) "hello")
      (data (i32.const 8) "careful")
      (func (export "forge_say") (result i32)
        (call $log (i32.const 2) (i32.const 0) (i32.const 5))
        (call $log (i32.const 3) (i32.const 8) (i32.const 7))
        (call $log (i32.const 99) (i32.const 0) (i32.const 5)) ;; past error: error
        (i32.const 0))
    )wat",
                                 R"wat(
      (import "forge" "log" (func $log (param i32 i32 i32)))
    )wat"));
    f.runtime.start();
    CHECK(f.runtime.call("logger", "say") == 0);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == std::pair{forge::log_level::info, std::string("Plugin logger: hello")});
    CHECK(lines[1] == std::pair{forge::log_level::warn, std::string("Plugin logger: careful")});
    CHECK(lines[2].first == forge::log_level::error);
}

TEST_CASE("tasks run in their own instance, with only any-thread services")
{
    forge::Config config = fixture::quiet();
    config.worker_threads = 1;
    fixture f(config);
    f.runtime.load_plugin("wasm", "w",
                          plugin(R"wat(
      (data (i32.const 0) "job")
      (data (i32.const 4) "fail")
      (data (i32.const 8) "refused")
      (data (i32.const 16) "allowed")
      (data (i32.const 24) "abc")
      (data (i32.const 28) "nope")
      ;; Two tasks: "job" (handler 5) and "fail" (handler 6), ids at 64 and 72.
      (func (export "forge_on_load") (result i32)
        (i32.wrap_i64 (i64.or
          (call $spawn (i32.const 0) (i32.const 3) (i32.const 24) (i32.const 3) (i32.const 5) (i32.const 64))
          (call $spawn (i32.const 4) (i32.const 4) (i32.const 0) (i32.const 0) (i32.const 6) (i32.const 72)))))
      ;; "job" (its arguments: 3 bytes): record() is main-thread only, refused;
      ;; twice() is any-thread, allowed.
      (func (export "forge_task_job") (param $args i32) (param $len i32) (result i32)
        (if (i32.ne (local.get $len) (i32.const 3)) (then (return (i32.const 1))))
        (if (i64.ne (call $record (i64.const 1)) (i64.const 0))
          (then
            (if (i64.eq (call $twice (i32.const 21) (i32.const 96)) (i64.const 0))
              (then (call $result (i32.const 8) (i32.const 7)))
              (else (call $result (i32.const 16) (i32.const 7))))))
        (i32.const 0))
      ;; "fail": error 1234.
      (func (export "forge_task_fail") (param i32 i32) (result i32)
        (call $error (i32.const 28) (i32.const 4))
        (i32.const 1234))
      ;; 0 if a task it doesn't export is refused at once (not found).
      (func (export "forge_unknown") (result i32)
        (local $status i64)
        (local.set $status
          (call $spawn (i32.const 8) (i32.const 7) (i32.const 0) (i32.const 0) (i32.const 9) (i32.const 64)))
        (if (i64.eqz (local.get $status)) (then (return (i32.const 1))))
        (i32.ne (i32.load (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32)))) (i32.const 4)))
      ;; Handler 5: 1, then the result (taken). Handler 6: 0, the code (recorded), the message (taken).
      (func (export "forge_dispatch") (param $h i32) (param $ptr i32) (param $len i32) (result i32)
        (if (i32.eq (local.get $h) (i32.const 5))
          (then
            (drop (call $record (i64.extend_i32_u (i32.load8_u (local.get $ptr)))))
            (drop (call $take (i32.add (local.get $ptr) (i32.const 1)) (i32.sub (local.get $len) (i32.const 1))))))
        (if (i32.eq (local.get $h) (i32.const 6))
          (then
            (drop (call $record (i64.extend_i32_s (i32.load (i32.add (local.get $ptr) (i32.const 1))))))
            (drop (call $take (i32.add (local.get $ptr) (i32.const 9)) (i32.load (i32.add (local.get $ptr) (i32.const 5)))))))
        (i32.const 0))
    )wat",
                                 R"wat(
      (import "forge" "spawn" (func $spawn (param i32 i32 i32 i32 i32 i32) (result i64)))
      (import "forge" "result" (func $result (param i32 i32)))
      (import "forge" "error" (func $error (param i32 i32)))
      (import "probe" "twice(i32)->i32" (func $twice (param i32 i32) (result i64)))
    )wat"));
    f.runtime.start();
    CHECK(f.runtime.call("w", "unknown") == 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (f.state.records.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        f.runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    // One worker: in order. The job's outcome (ok, "refused"), then the failure's (1234, "nope").
    CHECK(f.state.records == std::vector<int64_t>{1, 1234});
    CHECK(f.state.taken == "nope");
}

namespace {
int64_t wait_ms(int64_t ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    return ms;
}
} // namespace

TEST_CASE("a worker_only call is refused on the main thread, and its time is not the task's")
{
    forge::Config config = fixture::quiet();
    config.worker_threads = 2;
    config.limits.call_timeout = std::chrono::milliseconds(100);
    fixture f(config);
    f.runtime.registry().add_library(
        "slow", [](forge::registrar& r) { r.service("slow").function<&wait_ms>("wait", {"ms"}, forge::worker_only); });
    f.runtime.load_plugin("wasm", "w",
                          plugin(R"wat(
      (data (i32.const 0) "job")
      (data (i32.const 4) "spin")
      (func (export "forge_on_load") (result i32)
        (i32.wrap_i64 (i64.or
          (call $spawn (i32.const 0) (i32.const 3) (i32.const 0) (i32.const 0) (i32.const 5) (i32.const 64))
          (call $spawn (i32.const 4) (i32.const 4) (i32.const 0) (i32.const 0) (i32.const 5) (i32.const 72)))))
      ;; 1 if wait is refused here, on the main thread.
      (func (export "forge_main") (result i32)
        (i64.ne (call $wait (i64.const 1) (i32.const 96)) (i64.const 0)))
      ;; Blocked for 3x its budget, then computing: fine.
      (func (export "forge_task_job") (param i32 i32) (result i32)
        (local $i i32)
        (if (i64.ne (call $wait (i64.const 300) (i32.const 96)) (i64.const 0)) (then (return (i32.const 1))))
        (loop $l
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br_if $l (i32.lt_u (local.get $i) (i32.const 1000000))))
        (i32.const 0))
      ;; Computing for ever: stopped by call_timeout.
      (func (export "forge_task_spin") (param i32 i32) (result i32)
        (loop $l (br $l))
        (i32.const 0))
      ;; Handler 5: whether the task succeeded.
      (func (export "forge_dispatch") (param $h i32) (param $ptr i32) (param $len i32) (result i32)
        (drop (call $record (i64.extend_i32_u (i32.load8_u (local.get $ptr)))))
        (i32.const 0))
    )wat",
                                 R"wat(
      (import "forge" "spawn" (func $spawn (param i32 i32 i32 i32 i32 i32) (result i64)))
      (import "slow" "wait(i64)->i64" (func $wait (param i64 i32) (result i64)))
    )wat"));
    CHECK(f.runtime.call("w", "main") == 1);
    f.runtime.start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (f.state.records.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        f.runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::ranges::sort(f.state.records);
    CHECK(f.state.records == std::vector<int64_t>{0, 1});
}

TEST_CASE("without workers, spawn fails with an error")
{
    forge::Config config = fixture::quiet();
    config.worker_threads = 0;
    fixture f(config);
    f.runtime.load_plugin("wasm", "w", wasm(R"wat((module
      (import "forge" "spawn" (func $spawn (param i32 i32 i32 i32 i32 i32) (result i64)))
      (memory (export "memory") 1)
      (data (i32.const 0) "job")
      (global $heap (mut i32) (i32.const 32768))
      (func (export "forge_alloc") (param $len i32) (result i32)
        (local $p i32)
        (local.set $p (global.get $heap))
        (global.set $heap (i32.add (global.get $heap) (local.get $len)))
        (local.get $p))
      (func (export "forge_task_job") (param i32 i32) (result i32) (i32.const 0))
      (func (export "forge_dispatch") (param i32 i32 i32) (result i32) (i32.const 0))
      ;; 1: spawn returned an error status.
      (func (export "forge_go") (result i32)
        (i64.ne (call $spawn (i32.const 0) (i32.const 3) (i32.const 0) (i32.const 0) (i32.const 1) (i32.const 64))
                (i64.const 0)))))wat"));
    CHECK(f.runtime.call("w", "go") == 1);
}

namespace {

struct cell {
    int32_t x = 0;
    int32_t y = 0;
};

struct grid {
    cell sum(const std::vector<cell>& cells) const
    {
        cell out;
        for (const cell& c : cells) {
            out.x += c.x;
            out.y += c.y;
        }
        return out;
    }
};

} // namespace

TEST_CASE("plugins pass and get structured values, encoded")
{
    fixture f;
    f.runtime.registry().add_library(
        "grid", [](forge::registrar& r) { r.service<grid>("grid").method<&grid::sum>("sum", {"cells"}); });
    f.runtime.load_plugin("wasm", "p",
                          plugin(R"wat(
      ;; list<cell>: count 2, then {1, 2} and {3, 4}
      (data (i32.const 1024) "\02\00\00\00\01\00\00\00\02\00\00\00\03\00\00\00\04\00\00\00")
      ;; a count the bytes cannot hold
      (data (i32.const 1100) "\ff\ff\ff\7f\01\00\00\00\02\00\00\00")
      (func (export "forge_sum") (result i32)
        (drop (call $sum (i32.const 1024) (i32.const 20) (i32.const 64)))
        ;; the result: {ptr, len} at 64, a cell of 8 bytes at ptr
        (i32.add (i32.mul (i32.load (i32.load (i32.const 64))) (i32.const 100))
                 (i32.load offset=4 (i32.load (i32.const 64)))))
      (func (export "forge_hostile") (result i32)
        (local $status i64)
        (local.set $status (call $sum (i32.const 1100) (i32.const 12) (i32.const 64)))
        ;; status = ptr << 32 | len of the error: its code (4 bytes), then its message
        (drop (call $record (i64.extend_i32_s (i32.load (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32)))))))
        (drop (call $take (i32.add (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32))) (i32.const 4))
                          (i32.sub (i32.wrap_i64 (local.get $status)) (i32.const 4))))
        (i32.const 0))
    )wat",
                                 R"wat(
      (import "grid" "sum(list<cell>)->cell" (func $sum (param i32 i32 i32) (result i64)))
    )wat"));
    CHECK(f.runtime.call("p", "sum") == 406);
    CHECK(f.runtime.call("p", "hostile") == 0);
    CHECK(f.state.records == std::vector<int64_t>{FORGE_ERROR_INVALID_ARGUMENT});
    CHECK(f.state.taken
          == "grid.sum: argument 1 (cells) is not a valid list<cell>: list of 2147483647 elements in 8 bytes");
}

namespace {

struct user {
    int64_t id = 0;
    std::string name;
};

struct users {
    // A result: the users, or an error with a code the plugin sees.
    std::expected<std::vector<user>, forge::error> list(int32_t n) const
    {
        if (n < 0) {
            return std::unexpected(forge::error(forge::errc::not_found, "no such page"));
        }
        std::vector<user> out;
        for (int32_t i = 0; i < n; ++i) {
            out.push_back({i + 1, "u"});
        }
        return out;
    }
    void clear() const { throw forge::error(forge::errc::user, "read only"); }
};

} // namespace

TEST_CASE("results: a std::expected's value, or its error and code, reach the plugin")
{
    fixture f;
    f.runtime.registry().add_library("users", [](forge::registrar& r) {
        r.service<users>("users").method<&users::list>("list", {"n"}).method<&users::clear>("clear");
    });
    f.runtime.load_plugin("wasm", "p",
                          plugin(R"wat(
      (func $code (param $status i64)
        (drop (call $record (i64.extend_i32_s (i32.load (i32.wrap_i64 (i64.shr_u (local.get $status) (i64.const 32))))))))
      (func (export "forge_run") (result i32)
        ;; list(3): {ptr, len} at 64; the count first, then the second user's id
        (drop (call $list (i32.const 3) (i32.const 64)))
        (drop (call $record (i64.extend_i32_s (i32.load (i32.load (i32.const 64))))))
        (drop (call $record (i64.load offset=17 (i32.load (i32.const 64)))))
        (call $code (call $list (i32.const -1) (i32.const 64)))
        (call $code (call $clear))
        (i32.const 0))
    )wat",
                                 R"wat(
      (import "users" "list(i32)->list<user>" (func $list (param i32 i32) (result i64)))
      (import "users" "clear()" (func $clear (result i64)))
    )wat"));
    CHECK(f.runtime.call("p", "run") == 0);
    // 3 users; user 2's id (after the count, 4 bytes, and user 1: 8 + 4 + 1);
    // not_found; a service's own code.
    CHECK(f.state.records == std::vector<int64_t>{3, 2, FORGE_ERROR_NOT_FOUND, FORGE_ERROR_USER});
}

TEST_CASE("permissions: unlisted methods fail to link, ungranted ones return denied")
{
    struct vault {
        int64_t open() const { return 100; }
        int64_t spend(int64_t n) const { return 100 - n; }
    };
    forge::Runtime runtime(fixture::quiet());
    runtime.registry().declare_permission("money", "Spend gold");
    runtime.registry().add_library("bank", [](forge::registrar& r) {
        r.service<vault>("vault")
            .method<&vault::open>("open", {}, forge::requires_("vault.open"))
            .method<&vault::spend>("spend", {"n"}, forge::requires_("money"));
    });
    forge::manifest m;
    m.plugin = {"com.example.wasm", "1.0.0", {}, {}, {}};
    m.runtime.type = "wasm";
    m.runtime.entrypoint = "plugin.wasm";
    m.integration.services = {"vault"};
    m.permissions.optional = {"vault.open"};

    // A status: 0, or the error's code (read from the error it points to).
    const auto opener = wasm(R"wat((module
      (import "vault" "open()->i64" (func $open (param i32) (result i64)))
      (memory (export "memory") 1)
      (global $heap (mut i32) (i32.const 1024))
      (func (export "forge_alloc") (param $len i32) (result i32)
        (local $p i32)
        (local.set $p (global.get $heap))
        (global.set $heap (i32.add (global.get $heap) (local.get $len)))
        (local.get $p))
      (func (export "forge_open") (result i32)
        (local $s i64)
        (local.set $s (call $open (i32.const 0)))
        (if (result i32) (i64.eqz (local.get $s))
          (then (i32.wrap_i64 (i64.load (i32.const 0))))
          (else (i32.sub (i32.const 0) (i32.load (i32.wrap_i64 (i64.shr_u (local.get $s) (i64.const 32))))))))))wat");
    runtime.load_plugin(m, opener);
    CHECK(runtime.call("com.example.wasm", "open") == -FORGE_ERROR_DENIED);
    runtime.grant("com.example.wasm", "vault.open");
    CHECK(runtime.call("com.example.wasm", "open") == 100);

    const auto spender = wasm(R"wat((module
      (import "vault" "spend(i64)->i64" (func $spend (param i64 i32) (result i64)))))wat");
    m.plugin.id = "com.example.spender";
    CHECK_THROWS_WITH_AS(runtime.load_plugin(m, spender),
                         doctest::Contains("it imports vault.spend, which needs permission money: list it in its "
                                           "manifest's [permissions]"),
                         forge::plugin_error);
    m.permissions.required = {"money"};
    runtime.load_plugin(m, spender);
    CHECK(runtime.granted("com.example.spender") == std::vector<std::string>{"money"});
}

TEST_CASE("permissions: forge.permission tells, forge.request asks, the answer comes to forge_dispatch")
{
    struct vault {
        int64_t open() const { return 100; }
    };
    forge::Config config = fixture::quiet();
    config.policy.on_permission_request = [](const forge::manifest&, std::string_view permission,
                                             std::function<void(bool)> reply) { reply(permission == "vault.open"); };
    forge::Runtime runtime(config);
    runtime.registry().add_library("bank", [](forge::registrar& r) {
        r.service<vault>("vault").method<&vault::open>("open", {}, forge::requires_("vault.open"));
        r.permission("vault.close");
    });
    forge::manifest m;
    m.plugin = {"com.example.asker", "1.0.0", {}, {}, {}};
    m.runtime.type = "wasm";
    m.runtime.entrypoint = "plugin.wasm";
    m.integration.services = {"vault"};
    m.permissions.optional = {"vault.open", "vault.close"};
    // answers: handler * 10 + granted, summed at 0.
    runtime.load_plugin(m, wasm(R"wat((module
      (import "forge" "permission" (func $permission (param i32 i32) (result i32)))
      (import "forge" "request" (func $request (param i32 i32 i32) (result i64)))
      (memory (export "memory") 1)
      (data (i32.const 64) "vault.open")
      (data (i32.const 80) "vault.close")
      (data (i32.const 96) "money")
      (global $heap (mut i32) (i32.const 1024))
      (func (export "forge_alloc") (param $len i32) (result i32)
        (local $p i32)
        (local.set $p (global.get $heap))
        (global.set $heap (i32.add (global.get $heap) (local.get $len)))
        (local.get $p))
      (func (export "forge_dispatch") (param $h i32) (param $ptr i32) (param $len i32) (result i32)
        (i32.store (i32.const 0) (i32.add (i32.load (i32.const 0))
          (i32.add (i32.mul (local.get $h) (i32.const 10)) (i32.load8_u (local.get $ptr)))))
        (i32.const 0))
      (func (export "forge_has") (result i32) (call $permission (i32.const 64) (i32.const 10)))
      (func (export "forge_ask") (result i32)
        (drop (call $request (i32.const 64) (i32.const 10) (i32.const 1)))
        (drop (call $request (i32.const 80) (i32.const 11) (i32.const 2)))
        (i32.wrap_i64 (call $request (i32.const 96) (i32.const 5) (i32.const 3)))) ;; unknown: an error
      (func (export "forge_answers") (result i32) (i32.load (i32.const 0)))))wat"));
    const std::string id = "com.example.asker";
    runtime.start();
    CHECK(runtime.call(id, "has") == 0);
    CHECK(runtime.call(id, "ask") != 0);
    runtime.pump();
    CHECK(runtime.call(id, "answers") == 11 + 20);
    CHECK(runtime.call(id, "has") == 1);
    CHECK(runtime.granted(id) == std::vector<std::string>{"vault.open"});
}
