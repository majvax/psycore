// The backend interface, with a backend written here: what a user's own
// language plugs into. Also the kernel's call path (forge::invoke) and the
// plugin lifecycle (unload, reload), whatever the language.

#include <forge/archive.hpp>
#include <forge/runtime.hpp>
#include <forge/signing.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int64_t add(int64_t a, int64_t b)
{
    return a + b;
}

std::string shout(std::string_view s)
{
    return std::string(s) + "!";
}

// What the fake plugins did, for the tests to check.
struct journal {
    std::vector<std::string> lines;
    void write(std::string line) { lines.push_back(std::move(line)); }
    [[nodiscard]] bool has(std::string_view line) const { return std::ranges::find(lines, line) != lines.end(); }
};

// A fake language. A plugin's "source" is its version, written to the journal
// when it loads. Its hooks: on_load, on_unload, "add" (calls probe.add(2, 3)
// through the kernel), "bad" (probe.add with a string), "spawn" and
// "spawn_sleep" (tasks), anything else returns 7. Its task "add" calls
// probe.add, which is not any_thread; "sleep" sleeps.
class fake_plugin final : public forge::plugin {
public:
    fake_plugin(forge::plugin_host& h, forge::plugin_spec spec, std::string source, journal& j)
        : plugin(std::move(spec))
        , host_(h)
        , j_(j)
    {
        j_.write(std::format("{} load {}", this->name(), source));
        std::string imports;
        for (const forge::Service* s : services()) {
            imports += imports.empty() ? s->name : "," + s->name;
        }
        j_.write(std::format("{} services {}", this->name(), imports));
        j_.write(std::format("{} memory {}", this->name(), limits().max_memory_bytes));
        for (const forge::Service* s : services()) {
            if (s->name == "probe") {
                probe_ = s;
            }
        }
    }
    ~fake_plugin() override { j_.write(std::format("{} destroyed", name())); }
    fake_plugin(const fake_plugin&) = delete;
    fake_plugin& operator=(const fake_plugin&) = delete;

    [[nodiscard]] std::string_view type() const override { return "fake"; }

    std::optional<int32_t> call(std::string_view hook) override
    {
        j_.write(std::format("{} {}", name(), hook));
        if (hook == "on_load" || hook == "on_unload") {
            return 0;
        }
        if (hook == "spawn" || hook == "spawn_sleep") {
            host_.spawn(*this, hook == "spawn" ? "add" : "sleep", "args");
            return 0;
        }
        if (hook == "spawn_bad_name" || hook == "spawn_big") {
            try {
                const bool big = hook == "spawn_big";
                host_.spawn(*this, big ? "sleep" : "no such!", std::string(big ? 100 : 0, 'x'));
            } catch (const forge::plugin_error& e) {
                error_ = e.what();
                j_.write(std::format("{} refused: {}", name(), error_));
                return 1;
            }
            return 0;
        }
        if (hook == "add" || hook == "bad") {
            const forge::value a = hook == "add" ? forge::value(int64_t{2}) : forge::value(std::string_view("two"));
            const forge_value args[] = {forge::to_abi(a), forge::to_abi(int64_t{3})};
            const forge::call_result r = run(args, forge::call_site::main);
            if (!r.ok()) {
                error_ = r.error();
                return 1;
            }
            j_.write(std::format("{} got {}", name(), r.value().as.i64));
            return 0;
        }
        return 7;
    }
    [[nodiscard]] const std::string& last_error() const override { return error_; }

    int32_t deliver(int32_t, std::span<const forge_value>) override { return 0; }

    // "<name> task <ok> <code> <data>".
    void complete(int64_t, forge::task_outcome outcome) override
    {
        j_.write(std::format("{} task {} {} {}", name(), outcome.ok, outcome.code, outcome.data));
    }

    [[nodiscard]] bool has_tasks() const override { return true; }
    std::unique_ptr<forge::plugin_worker> make_worker() override;

    forge::call_result run(std::span<const forge_value> args, forge::call_site site) const
    {
        if (probe_ == nullptr) {
            throw forge::plugin_error("no probe");
        }
        return forge::invoke(*this, limits(), *probe_, probe_->methods.at(0), args, site);
    }

private:
    forge::plugin_host& host_;
    journal& j_;
    const forge::Service* probe_ = nullptr;
    std::string error_;
};

class fake_worker final : public forge::plugin_worker {
public:
    explicit fake_worker(const fake_plugin& p) : p_(p) { }
    forge::task_outcome run(std::string_view task, std::string_view args) override
    {
        if (task == "sleep") {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return {true, 0, std::format("slept with {}", args)};
        }
        const forge_value values[] = {forge::to_abi(int64_t{1}), forge::to_abi(int64_t{1})};
        const forge::call_result r = p_.run(values, forge::call_site::worker);
        return {r.ok(), r.error_code(), r.ok() ? "ok" : r.error()};
    }

private:
    const fake_plugin& p_;
};

std::unique_ptr<forge::plugin_worker> fake_plugin::make_worker()
{
    return std::make_unique<fake_worker>(*this);
}

class fake_backend final : public forge::backend {
public:
    explicit fake_backend(journal& j) : j_(j) { }
    [[nodiscard]] std::string_view type() const override { return "fake"; }
    [[nodiscard]] std::string_view extension() const override { return ".fake"; }
    std::unique_ptr<forge::plugin> load(forge::plugin_host& h, forge::plugin_spec spec,
                                        std::span<const uint8_t> bytes) override
    {
        std::string source(bytes.begin(), bytes.end());
        if (source == "broken") {
            throw forge::plugin_error("this plugin is broken");
        }
        return std::make_unique<fake_plugin>(h, std::move(spec), std::move(source), j_);
    }

private:
    journal& j_;
};

struct fixture {
    journal j;
    forge::Runtime runtime;

    explicit fixture(forge::Config config = quiet()) : runtime(std::move(config))
    {
        runtime.add_backend(std::make_unique<fake_backend>(j));
        runtime.registry().add_library("test", [](forge::registrar& r) {
            r.service("probe").function<&add>("add", {"a", "b"});
            r.service("text").function<&shout>("shout", {"s"}, forge::any_thread);
        });
    }

    static forge::Config quiet()
    {
        forge::Config c;
        c.log = [](forge::log_level, std::string_view) { };
        c.worker_threads = 1;
        c.development_mode = true;
        return c;
    }
};

// A temporary directory, removed afterwards.
struct temp_dir {
    std::filesystem::path path;
    temp_dir()
        : path(std::filesystem::temp_directory_path()
               / std::format("forge-backend-test-{}", std::chrono::steady_clock::now().time_since_epoch().count()))
    {
        std::filesystem::create_directories(path);
    }
    ~temp_dir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    temp_dir(const temp_dir&) = delete;
    temp_dir& operator=(const temp_dir&) = delete;

    std::filesystem::path write(std::string_view name, std::string_view content) const
    {
        std::ofstream(path / name, std::ios::binary) << content;
        return path / name;
    }
};

} // namespace

TEST_CASE("backends: a backend of the host's own")
{
    fixture f;
    CHECK(f.runtime.supports("fake"));
    CHECK_FALSE(f.runtime.supports("cobol"));
    const auto types = f.runtime.backend_types();
    CHECK(std::ranges::find(types, std::string("fake")) != types.end());

    journal other;
    CHECK_THROWS_AS(f.runtime.add_backend(std::make_unique<fake_backend>(other)), forge::plugin_error); // taken
    CHECK_THROWS_AS(f.runtime.add_backend(nullptr), forge::plugin_error);

    f.runtime.load_plugin("fake", "p", "v1");
    CHECK(f.runtime.plugin_type("p") == "fake");
    CHECK(f.j.has("p load v1"));
    f.runtime.start();
    CHECK(f.j.has("p on_load"));
    CHECK(f.runtime.call("p", "other") == 7);

    CHECK_THROWS_AS(f.runtime.load_plugin("cobol", "q", "x"), forge::plugin_error);
    CHECK_THROWS_AS(f.runtime.load_plugin("fake", "broken", "broken"), forge::plugin_error);
    CHECK_FALSE(f.runtime.has_plugin("broken"));
}

// Pumps until `done()`, for up to 5 seconds.
template <class F>
static bool pump_until(forge::Runtime& runtime, F done)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        runtime.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
}

TEST_CASE("backends: a plugin's service calls go through the kernel")
{
    fixture f;
    f.runtime.load_plugin("fake", "p", "v1");

    CHECK(f.runtime.call("p", "add") == 0);
    CHECK(f.j.has("p got 5"));

    // A string where an i64 is expected: refused before the service runs.
    CHECK(f.runtime.call("p", "bad") == 1);
}

TEST_CASE("backends: forge::invoke checks the call site, types and limits")
{
    fixture f;
    f.runtime.load_plugin("fake", "p", "v1");
    const forge::Service* probe = f.runtime.registry().find("probe");
    const forge::Service* text = f.runtime.registry().find("text");
    REQUIRE(probe != nullptr);
    REQUIRE(text != nullptr);

    journal j;
    fake_backend b(j);
    struct no_host final : forge::plugin_host {
        forge::Registry reg;
        forge::Events ev;
        forge::Config cfg;
        forge::log_sink sink;
        const forge::Registry& registry() const override { return reg; }
        forge::Events& events() override { return ev; }
        const forge::Config& config() const override { return cfg; }
        const forge::log_sink& log() const override { return sink; }
        int64_t spawn(forge::plugin&, std::string, std::string) override { return 0; }
        int64_t request_permission(forge::plugin&, std::string_view) override { return 0; }
    } h;
    const auto caller = b.load(h, forge::plugin_spec{"caller", {}, {}, {}, {}, {}}, {});
    forge::Limits limits;

    const forge_value two_ints[] = {forge::to_abi(int64_t{2}), forge::to_abi(int64_t{40})};
    auto r = forge::invoke(*caller, limits, *probe, probe->methods[0], two_ints, forge::call_site::main);
    REQUIRE(r.ok());
    CHECK(r.value().type == FORGE_TYPE_I64);
    CHECK(r.value().as.i64 == 42);

    r = forge::invoke(*caller, limits, *probe, probe->methods[0], two_ints, forge::call_site::worker);
    CHECK_FALSE(r.ok());
    CHECK(r.error().contains("not from a worker"));

    const forge_value one_int[] = {forge::to_abi(int64_t{2})};
    r = forge::invoke(*caller, limits, *probe, probe->methods[0], one_int, forge::call_site::main);
    CHECK_FALSE(r.ok());
    CHECK(r.error().contains("takes 2 arguments, got 1"));

    const forge_value wrong[] = {forge::to_abi(int64_t{2}), forge::to_abi(true)};
    r = forge::invoke(*caller, limits, *probe, probe->methods[0], wrong, forge::call_site::main);
    CHECK_FALSE(r.ok());
    CHECK(r.error().contains("argument 2 (b) is a bool, expected a i64"));

    // any_thread: fine from a worker. Strings come back owned by the result.
    const forge_value word[] = {forge::to_abi(std::string_view("hey"))};
    r = forge::invoke(*caller, limits, *text, text->methods[0], word, forge::call_site::worker);
    REQUIRE(r.ok());
    CHECK(std::string_view(r.value().as.str.data, r.value().as.str.len) == "hey!");

    limits.max_string_bytes = 2;
    r = forge::invoke(*caller, limits, *text, text->methods[0], word, forge::call_site::main);
    CHECK_FALSE(r.ok());
    CHECK(r.error().contains("exceeds the limit"));
}

TEST_CASE("backends: a worker_only method is refused on the main thread")
{
    forge::Registry reg;
    reg.add_library(
        "slow", [](forge::registrar& r) { r.service("slow").function<&shout>("fetch", {"s"}, forge::worker_only); });
    const forge::Service* slow = reg.find("slow");
    REQUIRE(slow != nullptr);
    const forge::Method& m = slow->methods[0];
    CHECK(m.worker_only());
    CHECK(m.any_thread());

    journal j;
    fake_backend b(j);
    struct no_host final : forge::plugin_host {
        forge::Registry reg;
        forge::Events ev;
        forge::Config cfg;
        forge::log_sink sink;
        const forge::Registry& registry() const override { return reg; }
        forge::Events& events() override { return ev; }
        const forge::Config& config() const override { return cfg; }
        const forge::log_sink& log() const override { return sink; }
        int64_t spawn(forge::plugin&, std::string, std::string) override { return 0; }
        int64_t request_permission(forge::plugin&, std::string_view) override { return 0; }
    } h;
    const auto caller = b.load(h, forge::plugin_spec{"caller", {}, {}, {}, {}, {}}, {});
    const forge_value word[] = {forge::to_abi(std::string_view("hi"))};
    auto r = forge::invoke(*caller, forge::Limits{}, *slow, m, word, forge::call_site::main);
    CHECK_FALSE(r.ok());
    CHECK(r.error_code() == FORGE_ERROR_DENIED);
    CHECK(r.error().contains("call it from a task"));
    r = forge::invoke(*caller, forge::Limits{}, *slow, m, word, forge::call_site::worker);
    CHECK(r.ok());
}

TEST_CASE("backends: a worker may only call any_thread methods")
{
    fixture f;
    f.runtime.load_plugin("fake", "p", "v1");
    f.runtime.start();
    // The fake task calls probe.add (main thread only); its outcome comes
    // back to the plugin, with the error's code.
    CHECK(f.runtime.call("p", "spawn") == 0);
    REQUIRE(pump_until(f.runtime, [&] { return f.j.lines.back().starts_with("p task"); }));
    CHECK(f.j.lines.back()
          == std::format("p task false {} probe.add: can only be called from the main thread, not from a worker",
                         int32_t{FORGE_ERROR_DENIED}));
}

TEST_CASE("tasks: arguments reach the worker, outcomes come back by pump")
{
    fixture f;
    f.runtime.load_plugin("fake", "p", "v1");
    CHECK(f.runtime.call("p", "spawn_sleep") == 0);
    // Nothing arrives without a pump.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_FALSE(f.j.lines.back().starts_with("p task"));
    REQUIRE(pump_until(f.runtime, [&] { return f.j.lines.back().starts_with("p task"); }));
    CHECK(f.j.lines.back() == "p task true 0 slept with args");
}

TEST_CASE("tasks: names and sizes are checked, and workers can be turned off")
{
    forge::Config config = fixture::quiet();
    config.limits.max_string_bytes = 8;
    fixture f(config);
    f.runtime.load_plugin("fake", "p", "v1");
    CHECK(f.runtime.call("p", "spawn_bad_name") == 1);
    CHECK(f.j.lines.back().contains("invalid task name 'no such!'"));
    CHECK(f.runtime.call("p", "spawn_big") == 1);
    CHECK(f.j.lines.back().contains("arguments of 100 bytes exceed the limit (8)"));

    forge::Config none = fixture::quiet();
    none.worker_threads = 0;
    fixture g(none);
    g.runtime.load_plugin("fake", "p", "v1");
    CHECK(g.runtime.call("p", "spawn_big") == 1);
    CHECK(g.j.lines.back().contains("workers are disabled"));
}

TEST_CASE("lifecycle: unloading drops a plugin's pending worker tasks and results")
{
    fixture f;
    f.runtime.load_plugin("fake", "a", "v1");
    f.runtime.load_plugin("fake", "b", "v1");
    f.runtime.start();
    // One worker: a's first task runs, the others wait behind it.
    CHECK(f.runtime.call("a", "spawn_sleep") == 0);
    CHECK(f.runtime.call("a", "spawn_sleep") == 0);
    CHECK(f.runtime.call("b", "spawn_sleep") == 0);
    f.runtime.unload_plugin("a");
    // b's task still runs once the workers are back; nothing reaches a.
    REQUIRE(pump_until(f.runtime, [&] { return f.j.has("b task true 0 slept with args"); }));
    CHECK_FALSE(f.j.has("a task true 0 slept with args"));
}

TEST_CASE("lifecycle: unload a plugin")
{
    fixture f;
    f.runtime.load_plugin("fake", "a", "v1");
    f.runtime.load_plugin("fake", "b", "v1");
    f.runtime.start();

    f.runtime.unload_plugin("a");
    CHECK(f.j.has("a on_unload"));
    CHECK(f.j.has("a destroyed"));
    CHECK_FALSE(f.runtime.has_plugin("a"));
    CHECK(f.runtime.plugins() == std::vector<std::string>{"b"});
    CHECK_THROWS_AS(f.runtime.unload_plugin("a"), forge::plugin_error);

    // Its name can be used again.
    f.runtime.load_plugin("fake", "a", "v2");
    CHECK(f.j.has("a load v2"));

    // Not started: no on_unload.
    fixture g;
    g.runtime.load_plugin("fake", "c", "v1");
    g.runtime.unload_plugin("c");
    CHECK_FALSE(g.j.has("c on_unload"));
    CHECK(g.j.has("c destroyed"));
}

TEST_CASE("lifecycle: reload a plugin from its file")
{
    temp_dir dir;
    fixture f;
    const auto path = dir.write("p.fake", "v1");
    f.runtime.load_plugin(path);
    f.runtime.start();
    CHECK(f.j.has("local.p load v1"));

    dir.write("p.fake", "v2");
    f.runtime.reload_plugin("local.p");
    CHECK(f.j.has("local.p on_unload"));
    CHECK(f.j.has("local.p load v2"));
    CHECK(f.j.lines.back() == "local.p on_load");
    CHECK(f.runtime.has_plugin("local.p"));

    // A plugin loaded from memory has no file to reload.
    f.runtime.load_plugin("fake", "mem", "v1");
    CHECK_THROWS_AS(f.runtime.reload_plugin("mem"), forge::plugin_error);
    CHECK(f.runtime.has_plugin("mem"));

    // A new version that fails: the plugin is gone.
    dir.write("p.fake", "broken");
    CHECK_THROWS_AS(f.runtime.reload_plugin("local.p"), forge::plugin_error);
    CHECK_FALSE(f.runtime.has_plugin("local.p"));
}

TEST_CASE("lifecycle: load_plugins finds every backend's files")
{
    temp_dir dir;
    dir.write("one.fake", "v1");
    dir.write("two.fake", "v1");
    dir.write("notes.txt", "not a plugin");
    fixture f;
    CHECK(f.runtime.load_plugins(dir.path) == 2);
    CHECK(f.runtime.plugins() == std::vector<std::string>{"local.one", "local.two"});
}

// ---------------------------------------------------------------- packages and development mode

TEST_CASE("development mode: plugin files load only when it is on")
{
    temp_dir dir;
    const auto path = dir.write("one.fake", "v1");
    std::vector<std::string> logged;
    forge::Config config = fixture::quiet();
    config.development_mode = false;
    config.log = [&](forge::log_level, std::string_view line) { logged.emplace_back(line); };
    fixture f(config);
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(path), doctest::Contains("development mode"), forge::plugin_error);
    CHECK(f.runtime.load_plugins(dir.path) == 0);
    CHECK(std::ranges::any_of(logged, [](const std::string& l) { return l.contains("1 plugin file(s)"); }));

    // On: as local.<stem>, which must make an id.
    fixture g;
    g.runtime.load_plugin(path);
    CHECK(g.runtime.has_plugin("local.one"));
    CHECK(g.runtime.plugin_manifest("local.one") == nullptr);
    CHECK(g.j.has("local.one services probe,text"));
    CHECK_THROWS_WITH_AS(g.runtime.load_plugin(dir.write("Two.fake", "v1")), doctest::Contains("not a plugin id"),
                         forge::plugin_error);
}

#if FORGE_MANIFEST_TOML
namespace {

// A package of the fake backend: <dir>/<name>/forge.toml and main.fake.
std::filesystem::path package(const temp_dir& dir, std::string_view name, std::string_view id,
                              std::string_view extra = {}, std::string_view source = "v1")
{
    const auto root = dir.path / name;
    std::filesystem::create_directories(root);
    std::ofstream(root / "forge.toml", std::ios::binary)
        << std::format("manifest_version = 1\n[plugin]\nid = \"{}\"\nversion = \"1.0.0\"\n"
                       "[runtime]\ntype = \"fake\"\nentrypoint = \"main.fake\"\n{}",
                       id, extra);
    std::ofstream(root / "main.fake", std::ios::binary) << source;
    return root;
}

} // namespace

TEST_CASE("packages: id, manifest, imports and limits")
{
    temp_dir dir;
    fixture f;
    f.runtime.load_plugin(
        package(dir, "p", "com.example.p", "memory_limit = \"1MiB\"\n[integration]\nservices = [\"probe\"]\n"));
    REQUIRE(f.runtime.has_plugin("com.example.p"));
    const forge::manifest* m = f.runtime.plugin_manifest("com.example.p");
    REQUIRE(m != nullptr);
    CHECK(m->plugin.version == "1.0.0");
    // Only the services it lists; limits lowered.
    CHECK(f.j.has("com.example.p services probe"));
    CHECK(f.j.has(std::format("com.example.p memory {}", 1 << 20)));
    CHECK(f.runtime.call("com.example.p", "add") == 0);

    // Never raised. No services listed: none.
    f.runtime.load_plugin(package(dir, "q", "com.example.q", "memory_limit = \"1GiB\"\n"));
    CHECK(f.j.has(std::format("com.example.q memory {}", forge::Limits{}.max_memory_bytes)));
    CHECK(f.j.has("com.example.q services "));
    CHECK_THROWS_WITH(f.runtime.call("com.example.q", "add"), "no probe");

    // The same id twice.
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(package(dir, "p2", "com.example.p")),
                         doctest::Contains("already loaded"), forge::plugin_error);
}

TEST_CASE("packages: what is refused")
{
    temp_dir dir;
    fixture f;
    const auto refused = [&](const std::filesystem::path& path, std::string_view why) {
        CAPTURE(why);
        CHECK_THROWS_WITH_AS(f.runtime.load_plugin(path), doctest::Contains(std::string(why).c_str()),
                             forge::plugin_error);
    };
    std::filesystem::create_directories(dir.path / "empty");
    refused(dir.path / "empty", "is not a package");
    refused(package(dir, "bad", "com.example.bad", "nonsense = 1\n"), "unknown key");
    {
        const auto p = package(dir, "type", "com.example.type");
        std::ofstream(p / "forge.toml", std::ios::binary)
            << "manifest_version = 1\n[plugin]\nid = \"com.example.type\"\nversion = \"1.0.0\"\n"
               "[runtime]\ntype = \"cobol\"\nentrypoint = \"main.fake\"\n";
        refused(p, "no cobol backend");
    }
    {
        const auto p = package(dir, "noentry", "com.example.noentry");
        std::filesystem::remove(p / "main.fake");
        refused(p, "not a file in its package");
    }
#ifndef _WIN32
    {
        const auto p = package(dir, "escape", "com.example.escape");
        std::filesystem::remove(p / "main.fake");
        std::filesystem::create_symlink(dir.write("outside.fake", "v1"), p / "main.fake");
        refused(p, "not a file in its package");
    }
#endif
    if (forge::manifest_format_enabled(forge::manifest_format::json)) {
        const auto p = package(dir, "two", "com.example.two");
        std::ofstream(p / "forge.json") << "{}";
        refused(p, "has both forge.toml and forge.json");
    }
    refused(package(dir, "missing", "com.example.missing", "[integration]\nservices = [\"nope\"]\n"),
            "needs service nope");
}

TEST_CASE("packages: compatibility, and the host's policy")
{
    temp_dir dir;
    const auto future = package(dir, "future", "com.example.future", "[compatibility]\nforge = \">=99\"\n");
    const auto api2 = package(dir, "api2", "com.example.api2", "[compatibility]\napi = \"^2.0\"\n");
    const auto api3 = package(dir, "api3", "com.example.api3", "[compatibility]\napi = \"^3\"\n");
    const auto now =
        package(dir, "now", "com.example.now", std::format("[compatibility]\nforge = \"={}\"\n", FORGE_VERSION_STRING));

    fixture f;
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(future), doctest::Contains("needs Forge >=99"), forge::plugin_error);
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(api2), doctest::Contains("declares none"), forge::plugin_error);
    f.runtime.load_plugin(now);

    forge::Config config = fixture::quiet();
    config.api_version = "2.1.0";
    std::vector<std::string> asked;
    config.policy.on_incompatible = [&](const forge::manifest& m, std::string_view why) {
        asked.push_back(std::format("{}: {}", m.plugin.id, why));
        return m.plugin.id == "com.example.future";
    };
    fixture g(config);
    g.runtime.load_plugin(api2);
    CHECK_THROWS_WITH_AS(g.runtime.load_plugin(api3), doctest::Contains("this host's is 2.1.0"), forge::plugin_error);
    g.runtime.load_plugin(future); // the policy says yes
    CHECK(g.runtime.has_plugin("com.example.future"));
    CHECK(asked.size() == 2);

    forge::Config bad = fixture::quiet();
    bad.api_version = "two";
    fixture h(bad);
    CHECK_THROWS_WITH_AS(h.runtime.load_plugin(api2), doctest::Contains("not a semantic version"), forge::plugin_error);
}

TEST_CASE("packages: extensions go to the host, which may refuse the plugin")
{
    temp_dir dir;
    const auto ui = package(dir, "ui", "com.example.ui", "[extensions.ui]\npanels = [\"dash\"]\n");
    fixture f; // no hook: ignored
    f.runtime.load_plugin(ui);

    forge::Config config = fixture::quiet();
    std::string seen;
    bool accept = false;
    config.policy.on_extension = [&](const forge::manifest& m, std::string_view name, std::string_view json) {
        seen = std::format("{} {} {}", m.plugin.id, name, json);
        return accept;
    };
    fixture g(config);
    CHECK_THROWS_WITH_AS(g.runtime.load_plugin(ui), doctest::Contains("refused plugin com.example.ui's extension ui"),
                         forge::plugin_error);
    CHECK(seen == R"(com.example.ui ui {"panels":["dash"]})");
    accept = true;
    g.runtime.load_plugin(ui);
    CHECK(g.runtime.has_plugin("com.example.ui"));
}

TEST_CASE("packages: load_plugins, filters and reloading")
{
    temp_dir dir;
    package(dir, "b", "com.example.b");
    package(dir, "a", "com.example.a", "", "v1");
    package(dir, "broken", "com.example.broken", "", "broken");
    std::filesystem::create_directories(dir.path / "not-a-package");
    dir.write("dev.fake", "v1");
    fixture f;
    CHECK(f.runtime.load_plugins(dir.path, [](std::string_view id) { return id != "com.example.b"; }) == 2);
    CHECK(f.runtime.plugins() == std::vector<std::string>{"com.example.a", "local.dev"});

    // Reloading reads the package again.
    package(dir, "a", "com.example.a", "", "v2");
    f.runtime.reload_plugin("com.example.a");
    CHECK(f.j.has("com.example.a load v2"));
    // A package that became another plugin.
    package(dir, "a", "com.example.renamed");
    CHECK_THROWS_WITH_AS(f.runtime.reload_plugin("com.example.a"),
                         doctest::Contains("is now plugin com.example.renamed"), forge::plugin_error);
    CHECK(f.runtime.plugins() == std::vector<std::string>{"local.dev"});
}

TEST_CASE("lifecycle: discover shows what would load, without running anything")
{
    temp_dir dir;
    package(dir, "a", "com.example.a", "[integration]\nservices = [\"probe\"]\n");
    package(dir, "b", "com.example.b", "[compatibility]\nforge = \">=99\"\n");
    package(dir, "c", "com.example.c", "[integration]\nservices = [\"nope\"]\n");
    package(dir, "d", "com.example.d", "oops");
    std::filesystem::create_directories(dir.path / "assets"); // no manifest: not a package
    dir.write("dev.fake", "v1");
    dir.write("Bad.fake", "v1");

    fixture f;
    const auto found = f.runtime.discover(dir.path);
    REQUIRE(found.size() == 6);
    CHECK(f.j.lines.empty()); // nothing loaded, nothing ran
    const auto state = [&](size_t i) { return forge::to_string(found[i].state); };
    CHECK(found[0].id == "com.example.a");
    CHECK(state(0) == "resolved");
    CHECK(found[0].type == "fake");
    REQUIRE(found[0].manifest != nullptr);
    CHECK(found[0].manifest->integration.services == std::vector<std::string>{"probe"});
    CHECK(state(1) == "rejected");
    CHECK(found[1].problem.contains("needs Forge >=99"));
    CHECK(found[2].problem.contains("needs service nope"));
    CHECK(found[3].id.empty());
    CHECK(found[3].problem.contains("forge.toml"));
    // Files after packages, in name order.
    CHECK(found[4].id == "local.Bad");
    CHECK(found[4].problem.contains("not a plugin id"));
    CHECK(found[5].id == "local.dev");
    CHECK(state(5) == "resolved");
    CHECK(found[5].manifest == nullptr);

    // A package or a file on its own.
    CHECK(f.runtime.discover(dir.path / "a").size() == 1);
    CHECK(f.runtime.discover(dir.path / "dev.fake").front().id == "local.dev");
    CHECK_THROWS_AS((void)f.runtime.discover(dir.path / "nothing"), forge::plugin_error);

    // Then load what the host chose.
    f.runtime.load(found[0]);
    CHECK(f.runtime.has_plugin("com.example.a"));
    CHECK_THROWS_WITH_AS(f.runtime.load(found[1]), doctest::Contains("needs Forge"), forge::plugin_error);
    // Discovered again now: already loaded.
    CHECK(f.runtime.discover(dir.path / "a").front().problem.contains("already loaded"));
    forge::plugin_info forged = found[5];
    forged.state = forge::plugin_state::discovered;
    CHECK_THROWS_WITH_AS(f.runtime.load(forged), doctest::Contains("not resolved"), forge::plugin_error);
}

TEST_CASE("lifecycle: states, and loading into a started runtime")
{
    temp_dir dir;
    fixture f;
    f.runtime.load_plugin(package(dir, "a", "com.example.a"));
    auto info = f.runtime.info("com.example.a");
    REQUIRE(info);
    CHECK(info->state == forge::plugin_state::loaded);
    CHECK(info->path == dir.path / "a");
    CHECK(info->type == "fake");
    REQUIRE(info->manifest != nullptr);
    CHECK(info->manifest->plugin.id == "com.example.a");
    CHECK_FALSE(f.runtime.info("com.example.none"));

    f.runtime.start();
    CHECK(f.runtime.info("com.example.a")->state == forge::plugin_state::started);
    f.runtime.start(); // once
    CHECK(std::ranges::count(f.j.lines, std::string("com.example.a on_load")) == 1);

    // Loaded after start: started at once.
    f.runtime.load_plugin("fake", "late", "v1");
    CHECK(f.j.lines.back() == "late on_load");
    CHECK(f.runtime.info("late")->state == forge::plugin_state::started);
    CHECK(f.runtime.info("late")->path.empty());

    f.runtime.stop();
    CHECK(f.runtime.info("com.example.a")->state == forge::plugin_state::stopped);
    CHECK(f.runtime.info("late")->state == forge::plugin_state::stopped);
    // Not started: a new plugin is only loaded.
    f.runtime.load_plugin("fake", "later", "v1");
    CHECK(f.runtime.info("later")->state == forge::plugin_state::loaded);
    f.runtime.start();
    CHECK(f.runtime.info("later")->state == forge::plugin_state::started);
}

TEST_CASE("packages: from memory, with a manifest")
{
    fixture f;
    forge::manifest m;
    m.plugin = {"com.example.mem", "1.0.0", {}, {}, {}};
    m.runtime.type = "fake";
    m.runtime.entrypoint = "main.fake";
    m.integration.services = {"text"};
    f.runtime.load_plugin(m, "v1");
    CHECK(f.j.has("com.example.mem services text"));
    REQUIRE(f.runtime.plugin_manifest("com.example.mem") != nullptr);
    CHECK(*f.runtime.plugin_manifest("com.example.mem") == m);

    m.plugin.id = "nope";
    CHECK_THROWS_WITH_AS(f.runtime.load_plugin(m, "v1"), doctest::Contains("plugin.id"), forge::plugin_error);
}

#if FORGE_SIGNING
namespace {

// Records the signer of every grant store call.
class recording_store final : public forge::GrantStore {
public:
    std::vector<std::string> calls;
    std::optional<forge::grant_record> load(std::string_view id, std::string_view signer) override
    {
        calls.push_back(std::format("load {} '{}'", id, signer));
        return std::nullopt;
    }
    void save(std::string_view id, std::string_view signer, const forge::grant_record&) override
    {
        calls.push_back(std::format("save {} '{}'", id, signer));
    }
};

struct signing_fixture {
    forge::secret_key key = forge::generate_key("studio");
    std::shared_ptr<recording_store> store = std::make_shared<recording_store>();
    temp_dir dir;

    forge::Config config(bool development = false) const
    {
        forge::Config c = fixture::quiet();
        c.development_mode = development;
        c.trust.add(key.public_part());
        c.grants = store;
        return c;
    }
    std::filesystem::path signed_package(std::string_view name, std::string_view publisher = "studio",
                                         std::string_view extra = {}) const
    {
        const auto p = package(dir, name, std::format("com.studio.{}", name), extra);
        // publisher, under [plugin]: after its id line.
        std::string text;
        {
            std::ifstream in(p / "forge.toml", std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        if (!publisher.empty()) {
            text.insert(text.find("\nversion =") + 1, std::format("publisher = \"{}\"\n", publisher));
        }
        std::ofstream(p / "forge.toml", std::ios::binary | std::ios::trunc) << text;
        forge::sign_package(p, key);
        return p;
    }
};

} // namespace

TEST_CASE("signing: a package signed by a trusted key loads, and shows its signer")
{
    signing_fixture s;
    fixture f(s.config());
    f.runtime.load_plugin(s.signed_package("a"));
    const auto info = f.runtime.info("com.studio.a");
    REQUIRE(info);
    CHECK(info->signature.status == forge::signature_status::trusted);
    CHECK(info->signature.key_id == s.key.id);
    CHECK(info->signature.publisher == "studio");
}

TEST_CASE("signing: what is refused, and what development mode and the policy change")
{
    signing_fixture s;
    const auto refused = [](forge::Runtime& rt, const std::filesystem::path& p, std::string_view why) {
        CAPTURE(why);
        CHECK_THROWS_WITH_AS(rt.load_plugin(p), doctest::Contains(std::string(why).c_str()), forge::plugin_error);
    };

    SUBCASE("unsigned: in development mode only")
    {
        const auto p = package(s.dir, "u", "com.studio.u");
        fixture strict(s.config());
        refused(strict.runtime, p, "is not signed");
        fixture dev(s.config(true));
        dev.runtime.load_plugin(p);
        CHECK(dev.runtime.info("com.studio.u")->signature.status == forge::signature_status::none);
    }
    SUBCASE("an unknown key, even in development mode")
    {
        const auto p = s.signed_package("k");
        forge::Config c = s.config(true);
        c.trust = {};
        fixture f(c);
        refused(f.runtime, p, "not trusted");
    }
    SUBCASE("a trusted key of another publisher, whatever the policy says")
    {
        const auto p = s.signed_package("m", "someone-else");
        forge::Config c = s.config(true);
        int asked = 0;
        c.policy.on_verify = [&](const forge::manifest&, const forge::signature_info&) { return ++asked, true; };
        fixture f(c);
        refused(f.runtime, p, "manifest says publisher 'someone-else'");
        const auto q = s.signed_package("n", "");
        refused(f.runtime, q, "manifest says publisher ''");
        CHECK(asked == 0);
    }
    SUBCASE("a changed file, whatever the policy says")
    {
        const auto p = s.signed_package("t");
        std::ofstream(p / "main.fake", std::ios::binary | std::ios::trunc) << "v2";
        forge::Config c = s.config(true);
        int asked = 0;
        c.policy.on_verify = [&](const forge::manifest&, const forge::signature_info&) { return ++asked, true; };
        fixture f(c);
        refused(f.runtime, p, "main.fake was changed");
        CHECK(asked == 0);
    }
    SUBCASE("the policy decides the rest")
    {
        const auto unsigned_one = package(s.dir, "u", "com.studio.u");
        forge::secret_key other = forge::generate_key("other");
        const auto untrusted = s.signed_package("x");
        forge::sign_package(untrusted, other);
        std::vector<std::string> seen;
        forge::Config c = s.config();
        c.policy.on_verify = [&](const forge::manifest& m, const forge::signature_info& sig) {
            seen.push_back(std::format("{} {}", m.plugin.id, forge::to_string(sig.status)));
            return m.plugin.id != "com.studio.x";
        };
        fixture f(c);
        f.runtime.load_plugin(unsigned_one);
        refused(f.runtime, untrusted, "refused by the host's policy");
        f.runtime.load_plugin(s.signed_package("ok"));
        CHECK(seen
              == std::vector<std::string>{"com.studio.u unsigned", "com.studio.x untrusted", "com.studio.ok trusted"});
    }
}

TEST_CASE("signing: the code that runs is the code that was verified")
{
    signing_fixture s;
    fixture f(s.config());
    const auto p = s.signed_package("race");
    const auto found = f.runtime.discover(p);
    REQUIRE(found.size() == 1);
    REQUIRE(found[0].state == forge::plugin_state::resolved);
    CHECK(found[0].signature.status == forge::signature_status::trusted);
    // Swapped between discover and load.
    std::ofstream(p / "main.fake", std::ios::binary | std::ios::trunc) << "v2";
    CHECK_THROWS_WITH_AS(f.runtime.load(found[0]), doctest::Contains("changed after its signature was verified"),
                         forge::plugin_error);
    CHECK_FALSE(f.runtime.has_plugin("com.studio.race"));
}

#if FORGE_ARCHIVES
TEST_CASE("archives: a signed package loads from one file, checked as its directory is")
{
    signing_fixture s;
    const auto refused = [](forge::Runtime& rt, const std::filesystem::path& p, std::string_view why) {
        CAPTURE(why);
        CHECK_THROWS_WITH_AS(rt.load_plugin(p), doctest::Contains(std::string(why).c_str()), forge::plugin_error);
    };
    const auto archive = s.dir.path / "a.forgepkg";
    const auto write = [&](const std::vector<forge::package_file>& files) {
        const std::vector<uint8_t> bytes = forge::write_archive(files);
        std::ofstream(archive, std::ios::binary | std::ios::trunc)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    const auto read = [&] {
        std::ifstream in(archive, std::ios::binary);
        return forge::read_archive(std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {}), 1U << 20U);
    };
    forge::pack_package(s.signed_package("a"), archive);

    SUBCASE("loads, shows its signer, keeps its grants under it, and reloads")
    {
        fixture f(s.config());
        f.runtime.load_plugin(archive);
        const auto info = f.runtime.info("com.studio.a");
        REQUIRE(info);
        CHECK(info->path == archive);
        CHECK(info->signature.status == forge::signature_status::trusted);
        CHECK(info->signature.key_id == s.key.id);
        f.runtime.reload_plugin("com.studio.a");
        CHECK(f.runtime.has_plugin("com.studio.a"));
    }
    SUBCASE("what was verified is what runs: the file is not read again")
    {
        fixture f(s.config());
        const auto found = f.runtime.discover(archive);
        REQUIRE(found.size() == 1);
        REQUIRE(found[0].state == forge::plugin_state::resolved);
        std::ofstream(archive, std::ios::binary | std::ios::trunc) << "gone";
        f.runtime.load(found[0]);
        CHECK(f.runtime.has_plugin("com.studio.a"));
    }
    SUBCASE("a changed, extra or missing file")
    {
        fixture f(s.config(true));
        auto files = read();
        std::ranges::find(files, std::string_view("main.fake"), &forge::package_file::path)->bytes = {'v', '2'};
        write(files);
        refused(f.runtime, archive, "main.fake was changed");
        forge::pack_package(s.dir.path / "a", archive);
        files = read();
        files.push_back({"extra", {}});
        write(files);
        refused(f.runtime, archive, "extra is not signed");
        files = read();
        std::erase_if(files, [](const auto& file) { return file.path == "extra" || file.path == "main.fake"; });
        write(files);
        refused(f.runtime, archive, "main.fake is signed but missing");
    }
    SUBCASE("unsigned: in development mode only; an unknown key: never")
    {
        auto files = read();
        std::erase_if(files, [](const auto& file) { return file.path == forge::signature_file_name; });
        const auto packed = read();
        write(files);
        fixture strict(s.config());
        refused(strict.runtime, archive, "is not signed");
        fixture dev(s.config(true));
        dev.runtime.load_plugin(archive);
        write(packed);
        forge::Config c = s.config(true);
        c.trust = {};
        fixture stranger(c);
        refused(stranger.runtime, archive, "not trusted");
    }
    SUBCASE("load_plugins: directories and archives; a damaged one is reported, not taken for a plugin file")
    {
        const auto dir = s.dir.path / "plugins";
        std::filesystem::create_directories(dir);
        std::filesystem::rename(archive, dir / "a.forgepkg");
        std::filesystem::rename(s.signed_package("b"), dir / "b");
        std::ofstream(dir / "c.forgepkg", std::ios::binary) << "damaged";
        std::vector<std::string> errors;
        forge::Config c = s.config();
        c.log = [&](forge::log_level level, std::string_view text) {
            if (level == forge::log_level::error) {
                errors.emplace_back(text);
            }
        };
        fixture f(c);
        CHECK(f.runtime.load_plugins(dir) == 2);
        REQUIRE(errors.size() == 1);
        CHECK(errors[0].contains("not a package archive"));
    }
    SUBCASE("the host names the extension, or loads none; and limits the size")
    {
        const auto own = s.dir.path / "a.kiln";
        std::filesystem::copy_file(archive, own);
        forge::Config c = s.config();
        c.archive_extension = ".kiln";
        fixture f(c);
        f.runtime.load_plugin(own);
        refused(f.runtime, archive, "is not a plugin");
        c.archive_extension = "";
        fixture none(c);
        refused(none.runtime, own, "is not a plugin");
        c.archive_extension = ".kiln";
        c.limits.max_archive_bytes = 100;
        fixture small(c);
        refused(small.runtime, own, "more than the limit");
    }
}
#endif

TEST_CASE("signing: grants are kept under the signer's key")
{
    signing_fixture s;
    fixture f(s.config(true));
    f.runtime.registry().add_library("perms", [](forge::registrar& r) { r.permission("net", "The network"); });
    f.runtime.load_plugin(s.signed_package("g", "studio", "[permissions]\nrequired = [\"net\"]\n"));
    const auto u = package(s.dir, "u", "com.studio.u", "[permissions]\nrequired = [\"net\"]\n");
    f.runtime.load_plugin(u);
    CHECK(s.store->calls
          == std::vector<std::string>{std::format("load com.studio.g '{}'", s.key.id),
                                      std::format("save com.studio.g '{}'", s.key.id), "load com.studio.u ''",
                                      "save com.studio.u ''"});
    s.store->calls.clear();
    f.runtime.revoke("com.studio.g", "net");
    CHECK(s.store->calls
          == std::vector<std::string>{std::format("load com.studio.g '{}'", s.key.id),
                                      std::format("save com.studio.g '{}'", s.key.id)});
}

#if FORGE_WITH_SHARED_LIBRARIES
TEST_CASE("signing: libraries, when the host requires them signed")
{
    temp_dir dir;
    const auto lib = dir.write(std::format("fake{}", forge::Registry::shared_library_extension()), "not a library");
    const forge::secret_key key = forge::generate_key("vendor");
    const auto load = [&](forge::Config c) {
        fixture f(std::move(c));
        f.runtime.registry().load_library(lib);
    };
    // Past the signature check: to the loader, which refuses a file that isn't a library.
    const auto past_signature = [&](forge::Config c) {
        try {
            load(std::move(c));
        } catch (const forge::registry_error& e) {
            CAPTURE(e.what());
            CHECK_FALSE(std::string_view(e.what()).contains("sign"));
            return;
        }
        FAIL("loaded");
    };
    forge::Config strict = fixture::quiet();
    strict.development_mode = false;
    CHECK(strict.require_signed_libraries);
    CHECK_THROWS_WITH_AS(load(strict), doctest::Contains("is not signed"), forge::registry_error);
    forge::Config dev = fixture::quiet(); // development mode: unsigned is let through (to dlopen, which fails)
    past_signature(dev);

    forge::sign_file(lib, key);
    CHECK_THROWS_WITH_AS(load(strict), doctest::Contains("not trusted for libraries"), forge::registry_error);
    forge::Config plugins_only = strict;
    plugins_only.trust.add(key.public_part(), forge::trust_scope::plugins);
    CHECK_THROWS_WITH_AS(load(plugins_only), doctest::Contains("not trusted for libraries"), forge::registry_error);
    forge::Config trusted = strict;
    trusted.trust.add(key.public_part(), forge::trust_scope::libraries);
    past_signature(trusted);

    dir.write(lib.filename().string(), "changed");
    CHECK_THROWS_WITH_AS(load(trusted), doctest::Contains("signature is invalid"), forge::registry_error);
    forge::Config off = strict;
    off.require_signed_libraries = false;
    past_signature(off);
}
#endif
#endif // FORGE_SIGNING
#endif
