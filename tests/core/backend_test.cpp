// The backend interface, with a backend written here: what a user's own
// language plugs into. Also the kernel's call path (forge::invoke) and the
// plugin lifecycle (unload, reload), whatever the language.

#include <forge/runtime.hpp>

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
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
    fake_plugin(forge::plugin_host& h, std::string name, std::string source, journal& j)
        : plugin(std::move(name))
        , host_(h)
        , j_(j)
    {
        j_.write(std::format("{} load {}", this->name(), source));
        for (const forge::Service* s : h.allowed_services(this->name())) {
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
        return forge::invoke(*this, host_.config().limits, *probe_, probe_->methods.at(0), args, site);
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
    std::unique_ptr<forge::plugin> load(forge::plugin_host& h, std::string name,
                                        std::span<const uint8_t> bytes) override
    {
        std::string source(bytes.begin(), bytes.end());
        if (source == "broken") {
            throw forge::plugin_error("this plugin is broken");
        }
        return std::make_unique<fake_plugin>(h, std::move(name), std::move(source), j_);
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
    } h;
    const auto caller = b.load(h, "caller", {});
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
    CHECK(f.j.has("p load v1"));

    dir.write("p.fake", "v2");
    f.runtime.reload_plugin("p");
    CHECK(f.j.has("p on_unload"));
    CHECK(f.j.has("p load v2"));
    CHECK(f.j.lines.back() == "p on_load");
    CHECK(f.runtime.has_plugin("p"));

    // A plugin loaded from memory has no file to reload.
    f.runtime.load_plugin("fake", "mem", "v1");
    CHECK_THROWS_AS(f.runtime.reload_plugin("mem"), forge::plugin_error);
    CHECK(f.runtime.has_plugin("mem"));

    // A new version that fails: the plugin is gone.
    dir.write("p.fake", "broken");
    CHECK_THROWS_AS(f.runtime.reload_plugin("p"), forge::plugin_error);
    CHECK_FALSE(f.runtime.has_plugin("p"));
}

TEST_CASE("lifecycle: load_plugins finds every backend's files")
{
    temp_dir dir;
    dir.write("one.fake", "v1");
    dir.write("two.fake", "v1");
    dir.write("notes.txt", "not a plugin");
    fixture f;
    CHECK(f.runtime.load_plugins(dir.path) == 2);
    CHECK(f.runtime.plugins() == std::vector<std::string>{"one", "two"});
}
