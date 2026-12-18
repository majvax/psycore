// The plugin runtime: owns the events, the service registry and the sandboxed
// plugins (WebAssembly and Lua, as this build enabled them, or your own
// backends: see forge/backend.hpp), in the order they must be destroyed.
//
//     constexpr forge::event<int64_t> tick{"app.tick", {"dt"}};
//
//     forge::Runtime runtime(config);
//     runtime.registry().add_library("app", register_app);   // your services and events
//     runtime.load_plugins("plugins");                       // *.wasm and *.lua, sandboxed
//     runtime.start();                                       // on_load hooks
//     while (running) {
//         tick.send(dt);                                     // to its handlers
//         runtime.pump();                                    // posted events, tasks' results
//     }
//     runtime.stop();                                        // on_unload hooks
//
// Each wasm plugin runs in its own wasmtime store: its own memory, which the
// host only touches through bounds-checked copies, with the limits of Config.
// Each Lua plugin runs in its own Lua state, with the safe standard libraries
// only, under the same limits (see docs/lua.md). Either can call nothing but
// the services in the registry (those Config::allow_service grants it) and a
// few "forge" functions (errors, events, tasks): no files, no network, no
// clock, unless a service provides them.
//
// A plugin that traps, runs out of fuel or time, or fails a hook is reported
// through the log and the call's result; it never takes the host down.
#pragma once

#include <forge/backend.hpp>
#include <forge/config.hpp>
#include <forge/events.hpp>
#include <forge/manifest.hpp>
#include <forge/registry.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

class Runtime {
public:
    explicit Runtime(Config config = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] Registry& registry();
    [[nodiscard]] Events& events();
    [[nodiscard]] const Config& config() const;

    // Adds a backend: plugins of its type (and files with its extension) can
    // be loaded from now on. The runtime comes with those of this build
    // (FORGE_BACKEND_WASM, FORGE_BACKEND_LUA). Throws plugin_error if one of
    // that type or extension is already there.
    void add_backend(std::unique_ptr<backend> b);
    // Whether a backend of type `type` ("wasm", "lua"...) is there.
    [[nodiscard]] bool supports(std::string_view type) const;
    // The types of the backends, in the order they were added.
    [[nodiscard]] std::vector<std::string> backend_types() const;

    // Loads a plugin package: a directory with a manifest (forge.toml, or
    // forge.json, forge.yaml: see forge/manifest.hpp) and its entrypoint,
    // loaded by the backend of its runtime.type, as its plugin.id. Its
    // compatibility is checked (Config::policy.on_incompatible), its
    // extensions shown to the host (on_extension), its limits lowered, and it
    // may import only the services it lists. Seals the registry.
    //
    // In development mode (Config::development_mode), `path` may be a plugin
    // file instead (.wasm: a WebAssembly module; .lua: a Lua script, see
    // docs/lua.md), loaded by the backend of its extension as
    // local.<file stem>, without a manifest.
    //
    // Throws plugin_error; the runtime is unchanged then.
    void load_plugin(const std::filesystem::path& path);
    // A plugin of type `type` from bytes your application trusts (an embedded
    // resource...): a .wasm module, a Lua source (text only: bytecode is
    // refused)... Its name is its id. It has no manifest, and may import
    // every service (Config::allow_service). Throws plugin_error, also when
    // !supports(type).
    void load_plugin(std::string_view type, std::string_view name, std::span<const uint8_t> bytes);
    // The same from text (a Lua source).
    void load_plugin(std::string_view type, std::string_view name, std::string_view source);
    // A plugin from bytes with its manifest, checked as a package's is.
    void load_plugin(const manifest& m, std::span<const uint8_t> bytes);
    void load_plugin(const manifest& m, std::string_view source);

    // Loads every package in `dir` (its subdirectories) in name order, then,
    // in development mode, its plugin files (those with a backend's
    // extension), for which `filter(id)` is true (all if null). A plugin that
    // fails is logged and skipped. Returns how many were loaded.
    size_t load_plugins(const std::filesystem::path& dir, const std::function<bool(std::string_view)>& filter = {});

    // Unloads a plugin: its on_unload hook if the runtime was started, then
    // it is gone (its subscriptions, its pending tasks and their
    // results). Throws plugin_error if there is no such plugin or it is
    // running (unloading itself from a hook).
    void unload_plugin(std::string_view name);
    // Unloads a plugin loaded from a package (or file) and loads it again,
    // then calls its on_load if the runtime was started. If the new version
    // fails to load, the plugin is gone and plugin_error is thrown.
    void reload_plugin(std::string_view name);

    // Calls forge_on_load on every plugin, in load order; then forge_on_unload
    // in reverse order. Failures are logged.
    void start();
    void stop();

    // Calls hook `hook` of every plugin that has it: the export
    // `forge_<hook>() -> i32` of a wasm plugin, the function `<hook>` of the
    // table a Lua plugin returns. Failures (non-zero result, trap, Lua error)
    // are logged. Returns how many failed.
    size_t broadcast(std::string_view hook);
    // Calls hook `hook` of one plugin: its result (0: success), or nullopt if
    // it has no such hook. Throws plugin_error if it traps (or raises a Lua
    // error), or the plugin is unknown.
    std::optional<int32_t> call(std::string_view plugin, std::string_view hook);

    // Delivers posted events, and tasks' results to their continuations.
    // Call it from your loop.
    void pump();

    [[nodiscard]] std::vector<std::string> plugins() const;
    [[nodiscard]] bool has_plugin(std::string_view name) const;
    // Its backend's type: "wasm", "lua"... Throws plugin_error if there is no such plugin.
    [[nodiscard]] std::string_view plugin_type(std::string_view name) const;
    // Its manifest, or null if it has none (development mode, or loaded from
    // memory without one). Throws plugin_error if there is no such plugin.
    [[nodiscard]] const manifest* plugin_manifest(std::string_view name) const;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

} // namespace forge
