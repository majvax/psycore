// Events between the host and plugins, without a runtime: declarations, the
// checks every send and post goes through, typed host handlers.

#include <forge/events.hpp>
#include <forge/registry.hpp>
#include <forge/value.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <format>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct point {
    int32_t x = 0;
    int32_t y = 0;
};

inline constexpr forge::event<std::string_view, std::string_view> text{"t.text", {"head", "tail"}};
inline constexpr forge::event<int64_t> tick{"t.tick", {"dt"}};
inline constexpr forge::event<std::vector<point>, bool> path{"t.path", {"points", "closed"}};
inline constexpr forge::event<int64_t> undeclared{"t.undeclared"};
// The same name as tick, with other types.
inline constexpr forge::event<std::string_view> bad_tick{"t.tick"};

// Events, and a registry declaring to them (destroyed first, as in a runtime).
struct fixture {
    std::vector<std::string> log;
    std::mutex log_mutex;
    forge::Events events{[this](forge::log_level, std::string_view m) {
        const std::scoped_lock lock(log_mutex);
        log.emplace_back(m);
    }};
    forge::Registry registry{events, [](forge::log_level, std::string_view) { }};

    fixture()
    {
        registry.add_library("t", [](forge::registrar& r) {
            r.event(text);
            r.event(tick);
            r.event(path);
        });
    }

    [[nodiscard]] bool logged(std::string_view what)
    {
        const std::scoped_lock lock(log_mutex);
        return std::ranges::any_of(log, [&](const std::string& l) { return l.contains(what); });
    }
};

} // namespace

TEST_CASE("events: names are dotted identifiers")
{
    CHECK(forge::valid_event_name("app.tick"));
    CHECK(forge::valid_event_name("tick"));
    CHECK(forge::valid_event_name("a.b_c.D9"));
    CHECK_FALSE(forge::valid_event_name(""));
    CHECK_FALSE(forge::valid_event_name("app."));
    CHECK_FALSE(forge::valid_event_name(".app"));
    CHECK_FALSE(forge::valid_event_name("app..tick"));
    CHECK_FALSE(forge::valid_event_name("app.9lives"));
    CHECK_FALSE(forge::valid_event_name("app tick"));
    CHECK_FALSE(forge::valid_event_name(std::string(129, 'a')));
}

TEST_CASE("events: declared by libraries, with their types")
{
    fixture f;
    const forge::Event* e = f.registry.find_event("t.path");
    REQUIRE(e != nullptr);
    CHECK(e->library == "t");
    CHECK(e->signature.names == std::vector<std::string>{"points", "closed"});
    CHECK(f.registry.types().name_of(e->signature.params[0]) == "list<point>");
    const int32_t id = f.events.find("t.path");
    CHECK(id >= 0);
    CHECK(f.events.declaration(id) == e);
    CHECK(f.events.find("t.nothing") == -1);

    // The same declaration from another library is fine; other types are not.
    f.registry.add_library("u", [](forge::registrar& r) { r.event(tick); });
    CHECK_THROWS_AS(f.registry.add_library("v", [](forge::registrar& r) { r.event(bad_tick); }), forge::registry_error);
    CHECK(f.registry.find_event("t.tick")->library == "t");
    // An invalid name.
    static constexpr forge::event<> invalid{"t..x"};
    CHECK_THROWS_AS(f.registry.add_library("w", [](forge::registrar& r) { r.event(invalid); }), forge::registry_error);
}

TEST_CASE("events: a library that fails takes its declarations with it")
{
    fixture f;
    static constexpr forge::event<int32_t> late{"t.late"};
    CHECK_THROWS_AS(f.registry.add_library("fails",
                                           [](forge::registrar& r) {
                                               r.event(late);
                                               throw std::runtime_error("no");
                                           }),
                    forge::registry_error);
    CHECK(f.registry.find_event("t.late") == nullptr);
    CHECK(f.events.find("t.late") == -1);
}

TEST_CASE("events: posted events keep their strings while the queue grows")
{
    fixture f;
    std::vector<std::string> received;
    auto sub = f.events.subscribe(text, [&](std::string_view head, std::string_view tail) {
        received.emplace_back(head);
        received.back() += tail;
    });
    // Short and long strings (inline and heap-allocated in std::string), and
    // enough events that the queue reallocates many times before the pump.
    std::vector<std::string> expected;
    for (int i = 0; i < 1000; ++i) {
        const std::string head = "event number " + std::to_string(i);
        const std::string tail = i % 2 == 0 ? std::string("") : std::string(static_cast<size_t>(i % 50), 'x');
        f.events.post(text, head, tail);
        expected.push_back(head + tail);
    }
    f.events.pump();
    CHECK(received == expected);
}

TEST_CASE("events: host handlers get typed arguments, structured ones decoded")
{
    fixture f;
    std::vector<point> got;
    bool closed = false;
    auto sub = f.events.subscribe(path, [&](const std::vector<point>& points, bool c) {
        got = points;
        closed = c;
        return true; // handled
    });
    CHECK(f.events.wanted(path));
    CHECK(f.events.send(path, std::vector<point>{{1, 2}, {3, 4}}, true) == 1);
    REQUIRE(got.size() == 2);
    CHECK(got[1].x == 3);
    CHECK(closed);

    // Posted: copied, encoded values too.
    {
        std::vector<point> temporary{{5, 6}};
        f.events.post(path, temporary, false);
    }
    f.events.pump();
    REQUIRE(got.size() == 1);
    CHECK(got[0].y == 6);
    CHECK_FALSE(closed);

    sub.reset();
    CHECK_FALSE(f.events.wanted(path));
}

TEST_CASE("events: a broadcast reaches every subscriber, whatever they return")
{
    fixture f;
    std::vector<std::string> order;
    auto first = f.events.subscribe(tick, [&](int64_t) {
        order.emplace_back("first");
        return true; // handled: a send stops here
    });
    auto second = f.events.subscribe(tick, [&](int64_t dt) { order.push_back("second " + std::to_string(dt)); });
    CHECK(f.events.send(tick, int64_t{3}) == 1);
    CHECK(order == std::vector<std::string>{"first"});
    order.clear();
    int turns = 0;
    f.events.broadcast_with(tick, [&] { order.push_back(std::format("after {}", ++turns)); }, int64_t{4});
    CHECK(order == std::vector<std::string>{"first", "after 1", "second 4", "after 2"});
    // Refused like send: values that don't match.
    order.clear();
    const forge_value wrong = forge::to_abi(std::string_view("x"));
    f.events.broadcast(f.events.find("t.tick"), std::span(&wrong, 1));
    CHECK(order.empty());
    CHECK(f.logged("t.tick"));
}

TEST_CASE("events: undeclared events and wrong values are refused, and logged once")
{
    fixture f;
    // A host handler needs a declared event, with the same types.
    CHECK_THROWS_AS(static_cast<void>(f.events.subscribe(undeclared, [](int64_t) { })), std::invalid_argument);
    CHECK_THROWS_AS(static_cast<void>(f.events.subscribe(bad_tick, [](std::string_view) { })), std::invalid_argument);

    int ticks = 0;
    auto sub = f.events.subscribe(tick, [&](int64_t) { ++ticks; });
    // Raw values (what a C library passes) are checked against the declaration.
    const int32_t id = f.events.find("t.tick");
    const forge_value wrong[] = {forge::to_abi(std::string_view("one"))};
    CHECK(f.events.send(id, wrong) == 0);
    f.events.post(id, wrong);
    f.events.post(id, {});
    f.events.pump();
    CHECK(ticks == 0);
    CHECK(f.events.check(id, wrong).contains("argument 1 (dt) is a str, expected a i64"));
    CHECK(f.events.check(id, {}).contains("takes 1 argument, got 0"));
    CHECK(f.logged("Event t.tick refused"));
    {
        const std::scoped_lock lock(f.log_mutex);
        CHECK(std::ranges::count_if(f.log, [](const std::string& l) { return l.contains("t.tick refused"); }) == 1);
    }

    // Invalid encoded values never reach a handler.
    const int32_t path_id = f.events.find("t.path");
    const std::string garbage = "\xff\xff\xff\xff";
    forge_value bytes{FORGE_TYPE_ENCODED, {}};
    bytes.as.str = {garbage.data(), garbage.size()};
    const forge_value bad_path[] = {bytes, forge::to_abi(true)};
    CHECK(f.events.check(path_id, bad_path).contains("is not a valid list<point>"));

    // An undeclared event is refused too, even with subscribers' names interned.
    const int32_t other = f.events.intern("t.undeclared");
    CHECK(f.events.declaration(other) == nullptr);
    CHECK(f.events.check(other, {}).contains("not declared"));

    f.events.send(tick, int64_t{3});
    CHECK(ticks == 1);
}

TEST_CASE("events: a registry without a runtime still knows its events")
{
    forge::Registry registry;
    registry.add_library("t", [](forge::registrar& r) { r.event(tick); });
    REQUIRE(registry.find_event("t.tick") != nullptr);
    CHECK(registry.events().size() == 1);
}
