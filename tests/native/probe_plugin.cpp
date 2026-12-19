// A native plugin for tests/native/native_test.cpp: each hook exercises a
// part of the SDK and reports through the test's probe service.
#include <forge/native.hpp>

#include "typed_probe.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

// Instances made by this copy of the library: each load has its own.
int instances = 0; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): what the test looks at

struct spot {
    int32_t x = 0;
    int32_t y = 0;
};

class probe final : public forge::native::plugin {
public:
    explicit probe(const forge_plugin_host* h) : plugin(h)
    {
        if (host().id() == "throws") {
            throw std::runtime_error("the constructor refused");
        }
        ++instances;
        on("t.ping", [this](int64_t n, std::string_view text) {
            host().call("probe", "record", n);
            host().call("probe", "take", text);
            return n == 7; // handled
        });
        task("double", [](forge::native::host& w, std::string_view args) {
            const int32_t x = std::stoi(std::string(args));
            return std::to_string(w.call<int32_t>("probe", "twice", x) + (w.worker() ? 0 : 1000));
        });
        task("main_only", [](forge::native::host& w, std::string_view) {
            w.call<int64_t>("probe", "add", 1, 2); // not any_thread: refused on a worker
            return std::string("called");
        });
        task("throws", [](forge::native::host&, std::string_view) -> std::string {
            throw forge::native::error(1234, "the task failed");
        });
    }

    void on_load() override { host().call("probe", "record", int64_t{1}); }
    void on_unload() override { host().call("probe", "record", int64_t{-1}); }

    bool hook(std::string_view name) override
    {
        auto& h = host();
        if (name == "calls") {
            h.call("probe", "record", h.call<int64_t>("probe", "add", 20, 22));
            h.call("probe", "record", h.call<int32_t>("probe", "twice", 21));
            h.call("probe", "record", h.call<int32_t>("probe", "count", 1, "a", 2.5, true));
            h.call("probe", "take", h.call<std::string>("probe", "echo", std::string_view("hi")));
            return true;
        }
        if (name == "typed") {
            using native_typed::typed_probe;
            h.call("probe", "record", h.call<^^typed_probe::add>(40, 2)); // int -> int64_t
            h.call("probe", "take", h.call<^^typed_probe::echo>("why")); // std::string result
            h.call("probe", "record", int64_t{h.call<^^typed_probe::count>(1, "two", 3.0)});
            const native_typed::point p = h.call<^^typed_probe::sum>(std::vector<native_typed::point>{{1, 2}, {3, 4}});
            h.call("probe", "record", int64_t{(p.x * 100) + p.y});
            h.call("probe", "record", static_cast<int64_t>(h.call<^^typed_probe::half>(9.0) * 10)); // forge::name
            return true;
        }
        if (name == "structured") {
            const spot s = h.call<spot>("probe", "total", std::vector<spot>{{1, 2}, {3, 4}});
            h.call("probe", "record", int64_t{(s.x * 100) + s.y});
            return true;
        }
        if (name == "failing_call") {
            try {
                h.call<int64_t>("probe", "fail");
            } catch (const forge::native::error& e) {
                h.call("probe", "record", int64_t{e.code()});
                h.call("probe", "take", std::string_view(e.what()));
            }
            return true;
        }
        if (name == "unknown_method") {
            try {
                h.call("probe", "nope");
            } catch (const forge::native::error& e) {
                h.call("probe", "record", int64_t{e.code()});
            }
            return true;
        }
        if (name == "spawn") {
            spawn("double", "21", [this](const forge::native::task_result& r) {
                host().call("probe", "take", r.ok ? r.data : "failed: " + r.data);
            });
            return true;
        }
        if (name == "spawn_main_only") {
            spawn("main_only", "", [this](const forge::native::task_result& r) {
                host().call("probe", "take", r.ok ? r.data : "failed: " + r.data);
            });
            return true;
        }
        if (name == "spawn_throws") {
            spawn("throws", "", [this](const forge::native::task_result& r) {
                host().call("probe", "record", int64_t{r.code});
                host().call("probe", "take", r.data);
            });
            return true;
        }
        if (name == "emit") {
            h.emit("t.ping", int64_t{5}, std::string_view("from the plugin"));
            return true;
        }
        if (name == "emit_bad") {
            try {
                h.emit("t.ping", std::string_view("wrong"));
            } catch (const forge::native::error& e) {
                h.call("probe", "record", int64_t{e.code()});
            }
            return true;
        }
        if (name == "instances") {
            h.call("probe", "record", int64_t{instances});
            return true;
        }
        if (name == "holds") {
            h.call("probe", "record", int64_t{h.holds("probe.secret") ? 1 : 0});
            return true;
        }
        if (name == "fails") {
            throw forge::native::error(4321, "the hook failed");
        }
        return plugin::hook(name);
    }
};

} // namespace

FORGE_NATIVE_PLUGIN(probe)
