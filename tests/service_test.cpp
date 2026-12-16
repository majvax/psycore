// The service SDK on its own: registration through the C ABI and the thunks
// that marshal calls, with a fake host.

#include <forge/service.hpp>

#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

struct fake_host {
    struct method {
        std::string name;
        std::vector<uint8_t> params;
        std::vector<std::string> names;
        uint8_t result;
        uint32_t flags;
        forge_method_fn fn;
    };
    struct service {
        std::string name;
        void* instance;
        void (*destroy)(void*);
        std::vector<method> methods;
    };
    std::vector<service> services;

    ~fake_host()
    {
        for (auto& s : services) {
            s.destroy(s.instance);
        }
    }

    forge_registrar registrar()
    {
        return {FORGE_ABI_VERSION, this, nullptr,
                [](void* host, const char* name, void* instance, void (*destroy)(void*)) {
                    auto& self = *static_cast<fake_host*>(host);
                    for (const auto& s : self.services) {
                        if (s.name == name) {
                            return -1;
                        }
                    }
                    self.services.push_back({name, instance, destroy, {}});
                    return static_cast<int32_t>(self.services.size() - 1);
                },
                [](void* host, int32_t svc, const char* name, const forge_signature* sig, forge_method_fn fn) {
                    auto& self = *static_cast<fake_host*>(host);
                    method m{name, {sig->params, sig->params + sig->param_count}, {}, sig->result, sig->flags, fn};
                    for (uint32_t i = 0; i < sig->param_count; ++i) {
                        m.names.emplace_back(sig->param_names[i]);
                    }
                    self.services[static_cast<size_t>(svc)].methods.push_back(std::move(m));
                    return 0;
                }};
    }

    const method& find(std::string_view s, std::string_view m) const
    {
        for (const auto& svc : services) {
            for (const auto& meth : svc.methods) {
                if (svc.name == s && meth.name == m) {
                    return meth;
                }
            }
        }
        throw std::runtime_error("no such method");
    }

    void* instance(std::string_view s) const
    {
        for (const auto& svc : services) {
            if (svc.name == s) {
                return svc.instance;
            }
        }
        return nullptr;
    }
};

// One call through a thunk, as a host makes it.
struct call_result {
    forge_value value{};
    std::string str;
    std::string error;
    bool failed = false;
};

call_result invoke(const fake_host& host, std::string_view s, std::string_view m, std::vector<forge_value> args)
{
    call_result out;
    forge_call call{
        "tester",
        args.data(),
        args.size(),
        {},
        &out,
        [](void* ctx, const char* data, size_t len) { static_cast<call_result*>(ctx)->str.assign(data, len); },
        [](void* ctx, const char* msg, size_t len) {
            auto& r = *static_cast<call_result*>(ctx);
            r.failed = true;
            r.error.assign(msg, len);
        }};
    host.find(s, m).fn(host.instance(s), &call);
    out.value = call.result;
    return out;
}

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
    CHECK(add.params == std::vector<uint8_t>{FORGE_TYPE_I64, FORGE_TYPE_I64});
    CHECK(add.names == std::vector<std::string>{"a", "b"});
    CHECK(add.result == FORGE_TYPE_I64);
    CHECK(add.flags == 0);

    CHECK(host.find("calc", "half").flags == FORGE_METHOD_ANY_THREAD);
    CHECK(host.find("calc", "even").names == std::vector<std::string>{"arg0"});
    CHECK(host.find("calc", "greet").names == std::vector<std::string>{"who", "arg1"});
    CHECK(host.find("calc", "greet").result == FORGE_TYPE_STR);
    CHECK(host.find("calc", "count").params == std::vector<uint8_t>{FORGE_TYPE_ARGS});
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
