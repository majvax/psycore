// The service SDK on its own: registration through the C ABI and the thunks
// that marshal calls, with a fake host.

#include <forge/service.hpp>

#include "fake_host.hpp"

#include <doctest/doctest.h>

#include <cstring>
#include <expected>
#include <string>
#include <vector>

namespace {

using forge_test::fake_host;
using forge_test::invoke;

struct calculator {
    int64_t base = 0;
    explicit calculator(int64_t b) : base(b) { }

    int64_t add(int64_t a, int64_t b) const { return base + a + b; }
    double half(double x) const { return x / 2; }
    bool even(int32_t x) const { return x % 2 == 0; }
    std::string greet(std::string_view who, const std::string& punct) { return "hi " + std::string(who) + punct; }
    int32_t count(const forge::args& a) { return static_cast<int32_t>(a.size()) + (a.caller() == "tester" ? 100 : 0); }
    int32_t explode() { throw std::runtime_error("boom"); }
};

int64_t triple(calculator& c, int64_t x)
{
    return c.base + 3 * x;
}

void register_calc(forge::registrar& r)
{
    r.service<calculator>("calc", int64_t{1000})
        .method<&calculator::add>("add", {"a", "b"})
        .method<&calculator::half>("half", {"x"}, forge::any_thread)
        .method<&calculator::even>("even")
        .method<&calculator::greet>("greet", {"who"})
        .method<&calculator::count>("count")
        .method<&calculator::explode>("explode")
        .method<&triple>("triple", {"x"});
}

} // namespace

TEST_CASE("the builder registers signatures, names and flags")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, register_calc) == 0);

    const auto& add = host.find("calc", "add");
    CHECK(add.params == std::vector<forge::type_ref>{FORGE_TYPE_I64, FORGE_TYPE_I64});
    CHECK(add.names == std::vector<std::string>{"a", "b"});
    CHECK(add.result == FORGE_TYPE_I64);
    CHECK(add.flags == 0);

    CHECK(host.find("calc", "half").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(host.find("calc", "even").names == std::vector<std::string>{"arg0"});
    CHECK(host.find("calc", "greet").names == std::vector<std::string>{"who", "arg1"});
    CHECK(host.find("calc", "greet").result == FORGE_TYPE_STR);
    CHECK(host.find("calc", "count").params == std::vector<forge::type_ref>{FORGE_TYPE_ARGS});
}

TEST_CASE("thunks marshal arguments and results")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, register_calc) == 0);

    auto add = invoke(host, "calc", "add", {forge::to_abi(int64_t{2}), forge::to_abi(int64_t{3})});
    CHECK_FALSE(add.failed);
    CHECK(add.value.type == FORGE_TYPE_I64);
    CHECK(add.value.as.i64 == 1005);

    CHECK(invoke(host, "calc", "half", {forge::to_abi(3.0)}).value.as.f64 == doctest::Approx(1.5));
    CHECK(invoke(host, "calc", "even", {forge::to_abi(int32_t{4})}).value.as.b);
    CHECK(invoke(host, "calc", "triple", {forge::to_abi(int64_t{5})}).value.as.i64 == 1015);

    auto greet = invoke(host, "calc", "greet", {forge::to_abi("ada"), forge::to_abi("!")});
    CHECK(greet.str == "hi ada!");

    auto count = invoke(host, "calc", "count", {forge::to_abi(1), forge::to_abi("x"), forge::to_abi(true)});
    CHECK(count.value.as.i32 == 103);
}

TEST_CASE("exceptions and bad calls become failures, never unwinding")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, register_calc) == 0);

    auto boom = invoke(host, "calc", "explode", {});
    CHECK(boom.failed);
    CHECK(boom.error == "boom");

    auto wrong = invoke(host, "calc", "add", {forge::to_abi(int64_t{1})});
    CHECK(wrong.failed);
}

TEST_CASE("init fails cleanly on a taken name or another ABI version")
{
    fake_host host;
    forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r, register_calc) == 0);
    CHECK(forge::run_library_init(&r, register_calc) == 1); // "calc" again

    r.abi_version = FORGE_ABI_VERSION + 1;
    CHECK(forge::run_library_init(&r, [](forge::registrar&) { }) == 1);
}

TEST_CASE("values convert only without loss")
{
    const forge::value i = int32_t{7};
    CHECK(forge::as<int64_t>(i) == 7);
    CHECK_FALSE(forge::as<double>(i).has_value()); // int -> double narrows: refused
    CHECK_FALSE(forge::as<std::string_view>(i).has_value());
    const forge::value big = int64_t{1} << 40;
    CHECK_FALSE(forge::as<int32_t>(big).has_value());
    CHECK(forge::to_string(forge::value{std::string_view("x")}) == "x");
    CHECK(std::format("{}", forge::value{true}) == "true");
}

namespace {

int64_t square(int64_t x)
{
    return x * x;
}

std::string join(const forge::args& a)
{
    std::string out;
    for (const forge::value& v : a) {
        out += forge::to_string(v);
    }
    return out;
}

struct base_counter {
    int64_t n = 0;
    int64_t bump() { return ++n; }
};

struct derived_counter : base_counter {
    int64_t twice() { return 2 * bump(); }
};

} // namespace

TEST_CASE("services of plain functions have no object")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(
                &r,
                [](forge::registrar& reg) {
                    reg.service("math").function<&square>("square", {"x"}, forge::any_thread).function<&join>("join");
                })
            == 0);
    CHECK(host.instance("math") == nullptr);
    CHECK(host.find("math", "square").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(host.find("math", "square").names == std::vector<std::string>{"x"});
    CHECK(invoke(host, "math", "square", {forge::to_abi(int64_t{7})}).value.as.i64 == 49);
    CHECK(invoke(host, "math", "join", {forge::to_abi(1), forge::to_abi("a")}).str == "1a");
}

TEST_CASE("a service's methods may come from its base classes")
{
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r,
                                    [](forge::registrar& reg) {
                                        reg.service<derived_counter>("counter")
                                            .method<&derived_counter::bump>("bump") // declared in base_counter
                                            .method<&derived_counter::twice>("twice");
                                    })
            == 0);
    CHECK(invoke(host, "counter", "bump", {}).value.as.i64 == 1);
    CHECK(invoke(host, "counter", "twice", {}).value.as.i64 == 4);
}

namespace {

struct vault {
    std::expected<int64_t, forge::error> open(int64_t pin) const
    {
        if (pin != 1234) {
            return std::unexpected(forge::error(forge::errc::denied, "wrong pin"));
        }
        return 42;
    }
    std::expected<void, forge::error> lock() const { return {}; }
    void burn() const { throw forge::error(forge::errc::user, "on fire"); }
    void crash() const { throw std::runtime_error("crashed"); }
};

} // namespace

TEST_CASE("std::expected results and forge::error carry a code")
{
    forge_test::fake_host host;
    const forge_registrar abi = host.registrar();
    forge::run_library_init(&abi, [](forge::registrar& r) {
        r.service<vault>("vault")
            .method<&vault::open>("open", {"pin"})
            .method<&vault::lock>("lock")
            .method<&vault::burn>("burn")
            .method<&vault::crash>("crash");
    });
    CHECK(host.find("vault", "open").result == FORGE_TYPE_I64); // the value's type
    CHECK(host.find("vault", "lock").result == FORGE_TYPE_VOID);

    auto r = forge_test::invoke(host, "vault", "open", {forge::to_abi(int64_t{1234})});
    CHECK_FALSE(r.failed);
    CHECK(r.value.as.i64 == 42);
    r = forge_test::invoke(host, "vault", "open", {forge::to_abi(int64_t{0})});
    CHECK(r.failed);
    CHECK(r.code == FORGE_ERROR_DENIED);
    CHECK(r.error == "wrong pin");
    CHECK_FALSE(forge_test::invoke(host, "vault", "lock", {}).failed);
    r = forge_test::invoke(host, "vault", "burn", {});
    CHECK(r.code == FORGE_ERROR_USER);
    CHECK(r.error == "on fire");
    r = forge_test::invoke(host, "vault", "crash", {});
    CHECK(r.code == FORGE_ERROR_FAILED);
    CHECK(r.error == "crashed");
}

namespace {

struct spot {
    int32_t x = 0;
    int32_t y = 0;
};

inline constexpr forge::event<int64_t> ticked{"app.tick", {"dt"}};
inline constexpr forge::event<std::string_view, std::vector<spot>> moved{"app.moved"}; // unnamed: argN
inline constexpr forge::event<> quit{"app.quit"};

} // namespace

TEST_CASE("events are declared with the types of their arguments")
{
    static_assert(ticked.name() == "app.tick" && ticked.arity == 1);
    fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(&r,
                                    [](forge::registrar& reg) {
                                        reg.event(ticked);
                                        reg.event(moved);
                                        reg.event(quit);
                                    })
            == 0);
    REQUIRE(host.events.size() == 3);
    CHECK(host.events[0].name == "app.tick");
    CHECK(host.events[0].params == std::vector<forge::type_ref>{FORGE_TYPE_I64});
    CHECK(host.events[0].names == std::vector<std::string>{"dt"});
    // Structured types are registered first, like a method's.
    REQUIRE(host.events[1].params.size() == 2);
    CHECK(host.events[1].params[0] == FORGE_TYPE_STR);
    CHECK(host.types.name_of(host.events[1].params[1]) == "list<spot>");
    CHECK(host.events[1].names == std::vector<std::string>{"arg0", "arg1"});
    CHECK(host.events[2].params.empty());

    // Without a host's events (a bindings generator), sending does nothing.
    CHECK(ticked.send(int64_t{1}) == 0);
    CHECK_FALSE(ticked.wanted());
}

TEST_CASE("a method reads its caller and the arguments of a permission during the call")
{
    struct net {
        std::string who() const { return std::string(forge::caller()); }
        std::string hosts() const { return std::string(forge::permission_arguments("networking")); }
        std::string other() const { return std::string(forge::permission_arguments("storage")); }
    };
    forge_test::fake_host host;
    const forge_registrar r = host.registrar();
    REQUIRE(forge::run_library_init(
                &r,
                [](forge::registrar& reg) {
                    reg.service<net>("net").method<&net::who>("who").method<&net::hosts>("hosts").method<&net::other>(
                        "other");
                })
            == 0);
    CHECK(forge_test::invoke(host, "net", "who", {}).str == "tester");
    CHECK(forge_test::invoke(host, "net", "hosts", {}).str == R"({"hosts":["example.com"]})");
    CHECK(forge_test::invoke(host, "net", "other", {}).str.empty());
    CHECK(forge::caller().empty()); // outside a call
}
