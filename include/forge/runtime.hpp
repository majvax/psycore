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
// the services its manifest lists, the methods of those whose permissions it
// was granted (docs/permissions.md), and a few "forge" functions (errors,
// events, tasks, permissions): no files, no network, no clock, unless a
// service provides them.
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

// Where a plugin is on its way (architecture.md §4.1):
//
//     discovered → verified → resolved → loaded → started → stopped
//                         ↘ rejected ↙
enum class plugin_state : uint8_t {
    discovered, // found, its manifest read
    verified, // its signature checked (phase 7)
    resolved, // it can be loaded: a backend, compatibility, services
    rejected, // it can't: plugin_info::problem says why
    loaded, // its backend instantiated it
    started, // its on_load ran (Runtime::start, or loaded into a started runtime)
    stopped, // its on_unload ran (Runtime::stop)
};

[[nodiscard]] std::string_view to_string(plugin_state state);

// A plugin as Runtime::discover found it, or as Runtime::info shows it.
struct plugin_info {
    std::string id; // plugin.id, or local.<file stem>; empty if its manifest couldn't be read
    std::string type; // its backend's type
    std::filesystem::path path; // its package or file; empty if loaded from memory
    std::shared_ptr<const forge::manifest> manifest; // null without one
    plugin_state state = plugin_state::discovered;
    std::string problem; // why it is rejected
    // Its package's signature (docs/signing.md); status none without one.
    // Grants are kept under its key id when the key is trusted.
    signature_info signature;
    // Loaded from an archive: its entrypoint, as it was verified (the file is
    // not read again). Null for a directory or a plugin file, and from info().
    std::shared_ptr<const std::vector<uint8_t>> code;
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
    // Or a package as one file (Config::archive_extension, forge/archive.hpp):
    // the same, read once and never unpacked to disk.
    //
    // In development mode (Config::development_mode), `path` may be a plugin
    // file instead (.wasm: a WebAssembly module; .lua: a Lua script, see
    // docs/lua.md), loaded by the backend of its extension as
    // local.<file stem>, without a manifest.
    //
    // A plugin loaded into a started runtime is started at once (on_load).
    // Throws plugin_error; the runtime is unchanged then.
    void load_plugin(const std::filesystem::path& path);
    // A plugin of type `type` from bytes your application trusts (an embedded
    // resource...): a .wasm module, a Lua source (text only: bytecode is
    // refused)... Its name is its id. It has no manifest, and may import
    // every service, with every permission. Throws plugin_error, also when
    // !supports(type).
    void load_plugin(std::string_view type, std::string_view name, std::span<const uint8_t> bytes);
    // The same from text (a Lua source).
    void load_plugin(std::string_view type, std::string_view name, std::string_view source);
    // A plugin from bytes with its manifest, checked as a package's is.
    void load_plugin(const manifest& m, std::span<const uint8_t> bytes);
    void load_plugin(const manifest& m, std::string_view source);

    // What `path` holds, without running anything: every package in it (its
    // subdirectories with a manifest, and archives) then, in development mode, its plugin
    // files, in name order; or `path` itself if it is a package or a file.
    // Each is resolved (load() will load it) or rejected, with the reason.
    // Asks Config::policy.on_incompatible about those made for another
    // version. Throws plugin_error if `path` can't be read.
    [[nodiscard]] std::vector<plugin_info> discover(const std::filesystem::path& path) const;
    // Loads a plugin discover() resolved (and started, if the runtime is).
    // Throws plugin_error, also when it is not resolved.
    void load(const plugin_info& info);

    // Loads every package in `dir` (subdirectories and archives) in name order, then,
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
    // A loaded plugin's id, type, path, manifest and state (loaded, started,
    // stopped); nullopt if there is no such plugin.
    [[nodiscard]] std::optional<plugin_info> info(std::string_view id) const;

    // Permissions (docs/permissions.md). Grants plugin `id` permission
    // `name`, which its manifest lists (required or optional), and keeps it
    // in the grant store; revoke takes it back (its calls needing it fail
    // with `denied` from then on). Main thread. Throws plugin_error if there
    // is no such plugin, or its manifest doesn't list the permission.
    void grant(std::string_view id, std::string_view permission);
    void revoke(std::string_view id, std::string_view permission);
    // The permissions plugin `id` holds now, in declaration order. Throws
    // plugin_error if there is no such plugin.
    [[nodiscard]] std::vector<std::string> granted(std::string_view id) const;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

} // namespace forge
