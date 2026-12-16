// The plugin runtime: owns the events, the service registry and the sandboxed
// WASM plugins, in the order they must be destroyed.
//
//     forge::Runtime runtime(config);
//     runtime.registry().add_library("app", register_app);   // your services
//     runtime.load_plugins("plugins");                       // *.wasm, sandboxed
//     runtime.start();                                       // forge_on_load
//     while (running) {
//         runtime.events().send("app.tick", dt);
//         runtime.pump();                                    // posted events, workers' results
//     }
//     runtime.stop();                                        // forge_on_unload
//
// Each plugin runs in its own wasmtime store: its own memory, which the host
// only touches through bounds-checked copies, with the limits of Config. It can
// call nothing but the services in the registry (those Config::allow_service
// grants it) and a few "forge" imports (errors, events, workers): no files, no
// network, no clock, unless a service provides them.
//
// A plugin that traps, runs out of fuel or time, or fails a hook is reported
// through the log and the call's result; it never takes the host down.
#pragma once

#include <forge/config.hpp>
#include <forge/events.hpp>
#include <forge/registry.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// A plugin could not be loaded, or one of its calls failed.
class plugin_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Runtime {
public:
    explicit Runtime(Config config = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] Registry& registry();
    [[nodiscard]] Events& events();
    [[nodiscard]] const Config& config() const;

    // Loads (compiles, links, instantiates) a plugin; its name is the file's
    // stem. Seals the registry. Throws plugin_error; the runtime is unchanged then.
    void load_plugin(const std::filesystem::path& path);
    // The same from bytes (an embedded resource, a download you verified...).
    void load_plugin(std::string_view name, std::span<const uint8_t> wasm);

    // Loads every .wasm in `dir` in name order, for which `filter(name)` is
    // true (all if null). A plugin that fails is logged and skipped. Returns
    // how many were loaded.
    size_t load_plugins(const std::filesystem::path& dir, const std::function<bool(std::string_view)>& filter = {});

    // Calls forge_on_load on every plugin, in load order; then forge_on_unload
    // in reverse order. Failures are logged.
    void start();
    void stop();

    // Calls the export `forge_<hook>() -> i32` of every plugin that has it.
    // Failures (non-zero result, trap) are logged. Returns how many failed.
    size_t broadcast(std::string_view hook);
    // Calls `forge_<hook>() -> i32` of one plugin: its result, or nullopt if it
    // has no such export. Throws plugin_error if it traps or the plugin is unknown.
    std::optional<int32_t> call(std::string_view plugin, std::string_view hook);

    // Delivers posted events and workers' results. Call it from your loop.
    void pump();

    [[nodiscard]] std::vector<std::string> plugins() const;
    [[nodiscard]] bool has_plugin(std::string_view name) const;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

} // namespace forge
