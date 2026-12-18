// Services described by C++26 reflection: classes, namespaces, annotations,
// and what FORGE_LIBRARY() / FORGE_BIND_ANNOTATED find. Built only by a
// compiler with reflection (see tests/CMakeLists.txt).

#include <forge/service.hpp>

#include "fake_host.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using forge_test::fake_host;
using forge_test::invoke;

// ---------------------------------------------------------------- bound one at a time

namespace shop {

// State the host owns: the service gets it through its constructor.
struct stock {
    int64_t apples = 0;
};

class inventory {
public:
    explicit inventory(stock& s) : stock_(s) { }

    int64_t add(int64_t count) { return stock_.apples += count; }
    FORGE_ANY_THREAD int64_t count() const { return stock_.apples; }
    std::string describe(std::string_view who) const { return std::string(who) + " has " + std::to_string(count()); }
    FORGE_IGNORE void dump(std::FILE* to) const { std::fputs("inventory", to); } // not a plugin type
    static int64_t capacity() { return 100; } // static: not exported
    int64_t operator[](int64_t i) const { return i; } // operators: not exported

private:
    void restock() { } // private: not exported
    stock& stock_;
};

} // namespace shop

struct base_greeter {
    std::string greet(std::string_view who) const { return "hello " + std::string(who); }
    int64_t version() const { return 1; }
};

struct FORGE_ANY_THREAD polite_greeter_t : base_greeter {
    int64_t version() const { return 2; } // hides base_greeter::version
    std::string bye(std::string_view who) const { return "bye " + std::string(who); }
};

namespace geometry {

inline int64_t area(int64_t w, int64_t h)
{
    return w * h;
}
FORGE_ANY_THREAD inline double half(double x)
{
    return x / 2;
}
inline int32_t count(const forge::args& a)
{
    return static_cast<int32_t>(a.size());
}
FORGE_IGNORE inline void debug(const int*)
{
}

namespace inner {
inline int64_t hidden()
{
    return 0;
} // a nested namespace's: not geometry's
} // namespace inner

} // namespace geometry

TEST_CASE("bind<T> exports the public methods of a class, on an object made from arguments")
{
    shop::stock stock{5};
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, [&](forge::registrar& reg) { forge::bind<shop::inventory>(reg, "inv", stock); })
            == 0);

    std::vector<std::string> names;
    for (const auto& m : host.services.at(0).methods) {
        names.push_back(m.name);
    }
    CHECK(names == std::vector<std::string>{"add", "count", "describe"});
    CHECK(host.find("inv", "add").names == std::vector<std::string>{"count"});
    CHECK(host.find("inv", "add").flags == 0);
    CHECK(host.find("inv", "count").flags == FORGE_METHOD_ANY_THREAD);

    CHECK(invoke(host, "inv", "add", {forge::to_abi(int64_t{3})}).value.as.i64 == 8);
    CHECK(stock.apples == 8); // the host's state
    CHECK(invoke(host, "inv", "describe", {forge::to_abi("ada")}).str == "ada has 8");
}

TEST_CASE("inherited methods are exported, hidden ones are not, and FORGE_ANY_THREAD on a class covers all")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, [](forge::registrar& reg) { forge::bind<polite_greeter_t>(reg); }) == 0);

    REQUIRE(host.services.size() == 1);
    CHECK(host.services[0].name == "polite_greeter"); // trailing _t dropped
    std::vector<std::string> names;
    for (const auto& m : host.services[0].methods) {
        names.push_back(m.name);
        CHECK(m.flags == FORGE_METHOD_ANY_THREAD);
    }
    CHECK(names == std::vector<std::string>{"version", "bye", "greet"});
    CHECK(invoke(host, "polite_greeter", "version", {}).value.as.i64 == 2);
    CHECK(invoke(host, "polite_greeter", "greet", {forge::to_abi("bob")}).str == "hello bob");
}

TEST_CASE("bind<^^ns> exports the functions of a namespace, with no object")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r,
                                    [](forge::registrar& reg) {
                                        forge::bind<^^geometry>(reg);
                                        forge::bind<^^geometry>(reg, "geo"); // under another name
                                    })
            == 0);

    CHECK(host.instance("geometry") == nullptr);
    std::vector<std::string> names;
    for (const auto& m : host.services.at(0).methods) {
        names.push_back(m.name);
    }
    CHECK(names == std::vector<std::string>{"area", "half", "count"});
    CHECK(host.find("geometry", "area").names == std::vector<std::string>{"w", "h"});
    CHECK(host.find("geometry", "half").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(host.find("geometry", "area").flags == 0);

    CHECK(invoke(host, "geo", "area", {forge::to_abi(int64_t{6}), forge::to_abi(int64_t{7})}).value.as.i64 == 42);
    CHECK(invoke(host, "geo", "half", {forge::to_abi(5.0)}).value.as.f64 == doctest::Approx(2.5));
    CHECK(invoke(host, "geo", "count", {forge::to_abi(1), forge::to_abi("x")}).value.as.i32 == 2);
}

// ---------------------------------------------------------------- found by annotation

namespace game {

struct FORGE_SERVICE dice_t {
    int64_t roll() const { return 4; } // chosen by fair dice roll
};

namespace FORGE_SERVICE FORGE_ANY_THREAD rules {
inline bool valid(int64_t score)
{
    return score >= 0;
}
} // namespace FORGE_SERVICEFORGE_ANY_THREAD rules

} // namespace game

namespace {

struct FORGE_SERVICE local_t {
    int64_t one() const { return 1; }
};

} // namespace

TEST_CASE("FORGE_BIND_ANNOTATED finds annotated classes and namespaces at any depth")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, [](forge::registrar& reg) { FORGE_BIND_ANNOTATED(reg); }) == 0);

    std::vector<std::string> services;
    for (const auto& s : host.services) {
        services.push_back(s.name);
    }
    std::ranges::sort(services);
    CHECK(services == std::vector<std::string>{"dice", "local", "rules"});
    CHECK(invoke(host, "dice", "roll", {}).value.as.i64 == 4);
    CHECK(invoke(host, "rules", "valid", {forge::to_abi(int64_t{-1})}).value.as.b == false);
    CHECK(host.find("rules", "valid").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(invoke(host, "local", "one", {}).value.as.i64 == 1);
}

// ---------------------------------------------------------------- permissions

namespace accounts {

class FORGE_SERVICE[[= forge::perm::scoped("read")]] user_t {
public:
    int64_t get(int64_t id) const { return id; } // user.read

    [[= forge::perm::scoped("write")]][[= forge::perm::global("networking")]] int64_t fetch_and_update()
    {
        return 2;
    } // user.read, user.write, networking
};

namespace FORGE_SERVICE audit {
[[= forge::perm::global("admin")]] inline int64_t entries()
{
    return 0;
}
inline int64_t open() // none
{
    return 1;
}
} // namespace FORGE_SERVICE audit

} // namespace accounts

TEST_CASE("permission annotations: a class's apply to each method, a method's add to them")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r,
                                    [](forge::registrar& reg) {
                                        forge::bind<accounts::user_t>(reg);
                                        forge::bind<accounts::user_t>(
                                            reg, "member"); // scoped ones follow the service's name
                                        forge::bind<^^accounts::audit>(reg);
                                    })
            == 0);
    using names = std::vector<std::string>;
    CHECK(host.find("user", "get").permissions == names{"user.read"});
    CHECK(host.find("user", "fetch_and_update").permissions == names{"user.read", "user.write", "networking"});
    CHECK(host.find("member", "fetch_and_update").permissions == names{"member.read", "member.write", "networking"});
    CHECK(host.find("audit", "entries").permissions == names{"admin"});
    CHECK(host.find("audit", "open").permissions.empty());
}

TEST_CASE("permissions by hand: requires_, registrar::permission, an event's permission")
{
    struct box {
        int64_t open() { return 1; }
    };
    static constexpr forge::event<int64_t> opened{"box.opened", {"count"}, "box.watch"};
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r,
                                    [](forge::registrar& reg) {
                                        reg.permission("networking", "Access the network");
                                        reg.service<box>("box").method<&box::open>(
                                            "open", {}, forge::requires_("box.open", "networking"), forge::any_thread);
                                        reg.event(opened);
                                    })
            == 0);
    using names = std::vector<std::string>;
    CHECK(host.permissions.size() == 1);
    CHECK(host.permissions.at(0).name == "networking");
    CHECK(host.permissions.at(0).description == "Access the network");
    CHECK(host.find("box", "open").permissions == names{"box.open", "networking"});
    CHECK(host.find("box", "open").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(host.events.at(0).permissions == names{"box.watch"});
}
