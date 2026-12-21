// Native plugins end to end: tests/native/probe_plugin.cpp, a shared library
// made with forge/native.hpp, loaded by the native backend.

#include <forge/forge.hpp>
#include <forge/runtime.hpp>
#include <forge/version.hpp>

#include "typed_probe.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if FORGE_WITH_NATIVE

namespace {

std::vector<uint8_t> probe_bytes()
{
    std::ifstream in(FORGE_TEST_NATIVE_PROBE, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct spot {
    int32_t x = 0;
    int32_t y = 0;
};

struct native_state {
    std::mutex mutex;
    std::vector<int64_t> records;
    std::vector<std::string> taken;
    std::vector<std::string> log;
};

struct native_probe {
    native_state* s;
    explicit native_probe(native_state* state) : s(state) { }

    int64_t add(int64_t a, int64_t b) const { return a + b; }
    int32_t twice(int32_t x) const { return 2 * x; }
    int32_t count(const forge::args& a) const { return static_cast<int32_t>(a.size()); }
    std::string echo(std::string_view text) const { return std::string(text) + "!"; }
    void record(int64_t v)
    {
        const std::scoped_lock lock(s->mutex);
        s->records.push_back(v);
    }
    void take(std::string_view text)
    {
        const std::scoped_lock lock(s->mutex);
        s->taken.emplace_back(text);
    }
    int64_t fail() const { throw std::runtime_error("boom"); }
    spot total(const std::vector<spot>& spots) const
    {
        spot t;
        for (const spot& p : spots) {
            t.x += p.x;
            t.y += p.y;
        }
        return t;
    }
    bool secret() const { return true; }
};

inline constexpr forge::event<int64_t, std::string_view> ping{"t.ping", {"n", "text"}};

struct native_fixture {
    native_state state;
    forge::Runtime runtime;

    explicit native_fixture(forge::Config config = native_config()) : runtime(with_log(std::move(config)))
    {
        runtime.registry().add_library("probe", [](forge::registrar& r) { r.event(ping); });
        runtime.registry().add_library("probe_services", [this](forge::registrar& r) {
            r.service<native_probe>("probe", &state)
                .method<&native_probe::add>("add", {"a", "b"})
                .method<&native_probe::twice>("twice", {"x"}, forge::any_thread)
                .method<&native_probe::count>("count")
                .method<&native_probe::echo>("echo", {"text"})
                .method<&native_probe::record>("record", {"v"})
                .method<&native_probe::take>("take", {"text"})
                .method<&native_probe::fail>("fail")
                .method<&native_probe::total>("total", {"spots"})
                .method<&native_probe::secret>("secret", {}, forge::requires_("probe.secret"));
            forge::bind<native_typed::typed_probe>(r, "typed");
        });
    }

    static forge::Config native_config()
    {
        forge::Config c;
        c.native_plugins = true;
        c.worker_threads = 1;
        return c;
    }

    forge::Config with_log(forge::Config c)
    {
        c.log = [this](forge::log_level, std::string_view message) {
            const std::scoped_lock lock(state.mutex);
            state.log.emplace_back(message);
        };
        return c;
    }

    std::vector<int64_t> records()
    {
        const std::scoped_lock lock(state.mutex);
        return state.records;
    }
    std::vector<std::string> taken()
    {
        const std::scoped_lock lock(state.mutex);
        return state.taken;
    }
    bool logged(std::string_view text)
    {
        const std::scoped_lock lock(state.mutex);
        return std::ranges::any_of(state.log, [&](const std::string& l) { return l.contains(text); });
    }

    // Pumps until `done` or 5 s.
    template <class F>
    bool pump_until(F done)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            runtime.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

    std::string failure_to_load(std::string_view name)
    {
        try {
            runtime.load_plugin("native", name, probe_bytes());
        } catch (const forge::plugin_error& e) {
            return e.what();
        }
        return "(loaded)";
    }
};

struct temp_dir {
    std::filesystem::path path =
        std::filesystem::temp_directory_path()
        / std::format("forge-native-test-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(),
                      std::random_device{}());
    temp_dir() { std::filesystem::create_directories(path); }
    ~temp_dir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    temp_dir(const temp_dir&) = delete;
    temp_dir& operator=(const temp_dir&) = delete;
};

#if FORGE_MANIFEST_TOML
// A package of the probe plugin in `dir`.
std::filesystem::path package(const std::filesystem::path& dir, std::string_view publisher = "tests")
{
    const std::filesystem::path pkg = dir / "probe";
    std::filesystem::create_directories(pkg);
    std::filesystem::copy_file(FORGE_TEST_NATIVE_PROBE, pkg / "probe.so");
    std::ofstream(pkg / "forge.toml") << std::format(R"toml(manifest_version = 1
[plugin]
id = "com.tests.probe"
name = "Probe"
version = "1.0.0"
publisher = "{}"
[runtime]
type = "native"
entrypoint = "probe.so"
[integration]
services = ["probe"]
[integration.events]
subscribe = ["t.ping"]
)toml",
                                                     publisher);
    return pkg;
}

#endif

} // namespace

TEST_CASE("native: no native backend unless the host turns it on")
{
    native_fixture f(forge::Config{});
    CHECK(f.failure_to_load("p").contains("no native backend"));
}

TEST_CASE("native: plugins call services, and their hooks run")
{
    native_fixture f;
    f.runtime.load_plugin("native", "p", probe_bytes());
    CHECK(f.runtime.plugin_type("p") == "native");
    f.runtime.start();
    CHECK(f.records() == std::vector<int64_t>{1});

    CHECK(f.runtime.call("p", "calls") == 0);
    CHECK(f.records() == std::vector<int64_t>{1, 42, 42, 4});
    CHECK(f.taken() == std::vector<std::string>{"hi!"});

    CHECK(f.runtime.call("p", "structured") == 0);
    CHECK(f.records().back() == 406);

    CHECK(f.runtime.call("p", "failing_call") == 0);
    CHECK(f.records().back() == FORGE_ERROR_FAILED);
    CHECK(f.taken().back().contains("boom"));

    CHECK(f.runtime.call("p", "unknown_method") == 0);
    CHECK(f.records().back() == FORGE_ERROR_NOT_FOUND);

    CHECK(f.runtime.call("p", "fails") == 4321);
    CHECK_FALSE(f.runtime.call("p", "no_such_hook").has_value());

    f.runtime.unload_plugin("p");
    CHECK(f.records().back() == -1);
}

TEST_CASE("native: typed calls, from a service's header (host::call<^^...>)")
{
    native_fixture f;
    f.runtime.load_plugin("native", "p", probe_bytes());
    CHECK(f.runtime.call("p", "typed") == 0);
    CHECK(f.records() == std::vector<int64_t>{42, 3, 406, 45});
    CHECK(f.taken() == std::vector<std::string>{"why?"});
}

TEST_CASE("native: events, both ways")
{
    native_fixture f;
    f.runtime.load_plugin("native", "p", probe_bytes());
    f.runtime.start();

    CHECK(f.runtime.events().send(ping, 7, "handled") == 1);
    CHECK(f.records().back() == 7);
    CHECK(f.taken().back() == "handled");
    CHECK(f.runtime.events().send(ping, 8, "not") == 0);

    CHECK(f.runtime.call("p", "emit") == 0);
    f.runtime.pump();
    CHECK(f.records().back() == 5);
    CHECK(f.taken().back() == "from the plugin");

    CHECK(f.runtime.call("p", "emit_bad") == 0);
    CHECK(f.records().back() == FORGE_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("native: tasks run on workers, with the worker's rules")
{
    native_fixture f;
    f.runtime.load_plugin("native", "p", probe_bytes());
    f.runtime.start();

    CHECK(f.runtime.call("p", "spawn") == 0);
    CHECK(f.pump_until([&] { return !f.taken().empty(); }));
    CHECK(f.taken().back() == "42"); // on a worker (+0), any_thread method

    CHECK(f.runtime.call("p", "spawn_main_only") == 0);
    CHECK(f.pump_until([&] { return f.taken().size() == 2; }));
    CHECK(f.taken().back().starts_with("failed: "));
    CHECK(f.taken().back().contains("probe.add"));

    CHECK(f.runtime.call("p", "spawn_throws") == 0);
    CHECK(f.pump_until([&] { return f.taken().size() == 3; }));
    CHECK(f.records().back() == 1234);
    CHECK(f.taken().back() == "the task failed");
}

TEST_CASE("native: each plugin is its own copy of its library")
{
    native_fixture f;
    f.runtime.load_plugin("native", "a", probe_bytes());
    f.runtime.load_plugin("native", "b", probe_bytes());
    CHECK(f.runtime.call("a", "instances") == 0);
    CHECK(f.runtime.call("b", "instances") == 0);
    CHECK(f.records() == std::vector<int64_t>{1, 1}); // not 2: no state shared through the library
    f.runtime.unload_plugin("a");
    f.runtime.load_plugin("native", "c", probe_bytes());
    CHECK(f.runtime.call("c", "instances") == 0);
    CHECK(f.records().back() == 1);
}

TEST_CASE("native: permissions are the kernel's")
{
    native_fixture f;
    f.runtime.load_plugin("native", "p", probe_bytes());
    CHECK(f.runtime.call("p", "holds") == 0);
    CHECK(f.records().back() == 1); // no manifest: every permission
}

TEST_CASE("native: a plugin that fails to initialize is not loaded")
{
    native_fixture f;
    const std::string why = f.failure_to_load("throws");
    CHECK(why.contains("the constructor refused"));
    CHECK_FALSE(f.runtime.has_plugin("throws"));
    CHECK(f.failure_to_load("p") == "(loaded)"); // and the backend still works
}

#if FORGE_MANIFEST_TOML
TEST_CASE("native: packages need a trusted signature, even in development mode")
{
    const temp_dir d;
    const std::filesystem::path pkg = package(d.path);

    forge::Config c = native_fixture::native_config();
    c.development_mode = true;
    {
        native_fixture f(c);
        try {
            f.runtime.load_plugin(pkg);
            FAIL("an unsigned native package loaded");
        } catch (const forge::plugin_error& e) {
            CHECK(std::string_view(e.what()).contains("not sandboxed"));
        }
    }
    {
        // Never as a bare file (named as this platform's libraries are, outside the package).
        const auto bare = d.path / ("probe" + std::string(forge::Registry::shared_library_extension()));
        std::filesystem::copy_file(pkg / "probe.so", bare);
        native_fixture f(c);
        CHECK_THROWS_WITH_AS(f.runtime.load_plugin(bare), doctest::Contains("never as bare files"),
                             forge::plugin_error);
    }
    {
        // The host's policy may accept it.
        forge::Config accepting = c;
        accepting.policy.on_verify = [](const forge::manifest& m, const forge::signature_info&) {
            return m.plugin.publisher == "tests";
        };
        native_fixture f(accepting);
        f.runtime.load_plugin(pkg);
        CHECK(f.runtime.has_plugin("com.tests.probe"));
        CHECK(f.runtime.call("com.tests.probe", "calls") == 0);
        CHECK(f.records().size() == 3);
        CHECK(f.runtime.call("com.tests.probe", "holds") == 0);
        CHECK(f.records().back() == 0); // its manifest doesn't list probe.secret
    }
#if FORGE_SIGNING
    {
        const forge::secret_key key = forge::generate_key("tests");
        forge::sign_package(pkg, key);
        forge::Config signed_config = native_fixture::native_config();
        signed_config.trust.add(key.public_part());
        native_fixture f(signed_config);
        f.runtime.load_plugin(pkg);
        CHECK(f.runtime.has_plugin("com.tests.probe"));
        CHECK(f.logged("signed by tests"));
    }
#endif
}
#endif // FORGE_MANIFEST_TOML

#endif
