// Backends: how Forge runs plugins written in a given language. The runtime
// comes with the backends this build enabled (FORGE_BACKEND_WASM,
// FORGE_BACKEND_LUA, and FORGE_BACKEND_NATIVE if Config::native_plugins);
// Runtime::add_backend adds your own.
//
// A backend loads plugins. A plugin is code (sandboxed, except native) that calls the
// registry's services, subscribes to declared events, exposes hooks (on_load,
// on_unload, anything the host calls) and may run tasks on workers. Backends
// never decide
// whether a service call is allowed: they turn their language's values into
// forge_values and back, and hand every call to forge::invoke, which applies
// the rules (threads, types, limits) the same way for every language.
#pragma once

#include <forge/config.hpp>
#include <forge/events.hpp>
#include <forge/manifest.hpp>
#include <forge/registry.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// Bumped on any incompatible change to the classes below.
inline constexpr uint32_t backend_api_version = 5;

// A plugin could not be loaded, or one of its calls failed.
class plugin_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class plugin;

// How a task ended: its result, or why it failed.
struct task_outcome {
    bool ok = false;
    // When !ok: a FORGE_ERROR_* code, or the plugin's own.
    int32_t code = 0;
    // ok: the task's result, in whatever form its plugin's language wrote it
    // (the kernel passes it on untouched, to the same plugin). Otherwise:
    // what went wrong.
    std::string data;
    // false: the worker's instance is spent (it trapped, ran out of its
    // budget): the next task needs a fresh one.
    bool reusable = true;
};

// What plugins get from the runtime.
class plugin_host {
public:
    plugin_host() = default;
    plugin_host(const plugin_host&) = delete;
    plugin_host& operator=(const plugin_host&) = delete;
    virtual ~plugin_host() = default;

    [[nodiscard]] virtual const Registry& registry() const = 0;
    virtual Events& events() = 0;
    [[nodiscard]] virtual const Config& config() const = 0;
    [[nodiscard]] virtual const log_sink& log() const = 0;
    // Runs task `task` of plugin `p` (a name, as valid_hook) on a worker,
    // with `args` (in whatever form p's language wrote them: the kernel passes
    // them on, at most Limits::max_string_bytes); its id (> 0). Its outcome
    // comes back to p.complete() on the main thread, from Runtime::pump.
    // Throws plugin_error if there are no workers, or too many tasks wait.
    virtual int64_t spawn(plugin& p, std::string task, std::string args) = 0;
    // Plugin `p` asks for `permission` (forge.permissions.request), which its
    // manifest lists: the request's id (> 0, never a task's). The answer
    // comes back to p.answer() on the main thread, from Runtime::pump: true
    // at once if it holds it already, else what Policy::on_permission_request
    // says. Throws plugin_error if there is no such permission, or its
    // manifest doesn't list it.
    virtual int64_t request_permission(plugin& p, std::string_view permission) = 0;
};

// What the runtime decided about a plugin before its backend loads it.
struct plugin_spec {
    // Its id: the manifest's plugin.id, local.<stem> for a development-mode
    // file, or the name the host gave load_plugin.
    std::string id;
    // Config::limits, lowered by its manifest's [runtime].
    Limits limits;
    // The services it may import, in the registry's order: those its
    // manifest lists (all of them, without a manifest). Importing another
    // fails to load.
    std::vector<const Service*> services;
    // Its manifest; null for a development-mode file or a plugin loaded
    // from memory without one.
    std::shared_ptr<const forge::manifest> manifest;
    // By permission id (Registry::permissions()): those it may ever hold,
    // which its manifest lists (required or optional; all of them without a
    // manifest). A method needing another is not linked: importing it fails
    // to load. An event needing another cannot be subscribed to.
    std::vector<bool> declared;
    // By permission id: those granted to it when it loads (all of them
    // without a manifest). Runtime::grant and revoke change them.
    std::vector<bool> granted;
};

// One worker's instance of a plugin, made and used on one worker thread.
class plugin_worker {
public:
    plugin_worker() = default;
    plugin_worker(const plugin_worker&) = delete;
    plugin_worker& operator=(const plugin_worker&) = delete;
    virtual ~plugin_worker() = default;

    // Runs task `task` with `args` (as plugin_host::spawn got them).
    virtual task_outcome run(std::string_view task, std::string_view args) = 0;
};

class plugin : public detail::subscriber {
public:
    explicit plugin(plugin_spec spec)
        : spec_(std::move(spec))
        , granted_(std::make_shared<const std::vector<bool>>(std::move(spec_.granted)))
    {
    }

    // Its id (plugin_spec::id).
    [[nodiscard]] const std::string& name() const { return spec_.id; }
    [[nodiscard]] const Limits& limits() const { return spec_.limits; }
    // The services it may import.
    [[nodiscard]] const std::vector<const Service*>& services() const { return spec_.services; }
    // Null if it has none.
    [[nodiscard]] const forge::manifest* manifest() const { return spec_.manifest.get(); }

    // Whether it may hold every permission of `ids` (its manifest lists
    // them): whether a method or event needing them is linked.
    [[nodiscard]] bool declares(std::span<const uint32_t> ids) const;
    // Whether it holds every permission of `ids` now. Any thread.
    [[nodiscard]] bool holds(std::span<const uint32_t> ids) const override;
    // The index in `ids` of the first permission it doesn't hold now, or -1.
    [[nodiscard]] int32_t lacking(std::span<const uint32_t> ids) const;
    // Those it holds now, by permission id. Any thread.
    [[nodiscard]] std::shared_ptr<const std::vector<bool>> granted() const { return granted_.load(); }
    // Grants (or revokes) permission `id`. On the main thread: Runtime::grant
    // and revoke, Runtime::pump for requests. Calls on workers see it from
    // their next call on.
    void set_granted(uint32_t id, bool granted);
    // Its backend's type: "wasm", "lua".
    [[nodiscard]] virtual std::string_view type() const = 0;

    // Calls hook `hook` and returns its result (0: success), or nothing if
    // the plugin has no such hook. Throws plugin_error if it traps (or raises
    // an error in its language).
    virtual std::optional<int32_t> call(std::string_view hook) = 0;
    // Why the last hook failed (a non-zero result).
    [[nodiscard]] virtual const std::string& last_error() const = 0;

    // Whether it has tasks to run on workers.
    [[nodiscard]] virtual bool has_tasks() const = 0;
    // A new instance for the calling worker thread. Thread-safe.
    virtual std::unique_ptr<plugin_worker> make_worker() = 0;
    // How task `task` (an id plugin_host::spawn returned for it) ended. On
    // the main thread, from Runtime::pump, never while it is running (busy()).
    virtual void complete(int64_t task, task_outcome outcome) = 0;
    // The answer to its request `request` (an id plugin_host::request_permission
    // returned): whether it holds the permission now. On the main thread,
    // from Runtime::pump. Ignore ids you don't know.
    virtual void answer(int64_t /*request*/, bool /*granted*/) { }

private:
    plugin_spec spec_;
    std::atomic<std::shared_ptr<const std::vector<bool>>> granted_;
};

// A language: loads the plugins written in it. The runtime owns its
// backends, and destroys them after their plugins.
class backend {
public:
    backend() = default;
    backend(const backend&) = delete;
    backend& operator=(const backend&) = delete;
    virtual ~backend() = default;

    // "wasm", "lua": plugin::type() of its plugins. [a-z0-9_]+, unique in a runtime.
    [[nodiscard]] virtual std::string_view type() const = 0;
    // The extension of its plugin files: ".wasm", ".lua".
    [[nodiscard]] virtual std::string_view extension() const = 0;
    // Whether its plugins are confined to what the runtime gives them. One
    // that isn't (native code) loads only packages signed by a trusted key,
    // unless Policy::on_verify accepts others, and never bare files.
    [[nodiscard]] virtual bool sandboxed() const { return true; }
    // The plugin `spec` describes, from its bytes (size already checked),
    // for `host`. Throws (plugin_error or another exception) if it cannot be
    // loaded.
    virtual std::unique_ptr<plugin> load(plugin_host& host, plugin_spec spec, std::span<const uint8_t> bytes) = 0;
};

// ---------------------------------------------------------------- the call path

// Where a call comes from.
enum class call_site : uint8_t {
    main, // the plugin's main instance, on the main thread: no worker_only method
    worker, // one of its workers: only any_thread methods may be called
};

// The outcome of a service call.
class call_result {
public:
    [[nodiscard]] bool ok() const { return ok_; }
    // Why it failed (when !ok()).
    [[nodiscard]] const std::string& error() const { return error_; }
    // Its FORGE_ERROR_* code (or the service's own; when !ok()).
    [[nodiscard]] int32_t error_code() const { return code_; }
    // The result (when ok()): of the method's result type, FORGE_TYPE_VOID for
    // none. A string or an encoded value (FORGE_TYPE_ENCODED, for structured
    // results) points into this call_result.
    [[nodiscard]] forge_value value() const;

private:
    friend call_result invoke(const plugin&, const Limits&, const Service&, const Method&, std::span<const forge_value>,
                              call_site);
    bool ok_ = false;
    int32_t code_ = 0;
    forge_value value_{FORGE_TYPE_VOID, {}};
    std::string str_, error_;
};

// Calls `method` of `service` for plugin `caller`: checks the call site,
// the arguments against the method's signature and `limits`, calls it, and
// checks its result. Never throws: every failure is in the result.
[[nodiscard]] call_result invoke(const plugin& caller, const Limits& limits, const Service& service,
                                 const Method& method, std::span<const forge_value> args, call_site site);

// ---------------------------------------------------------------- helpers

// Hooks are identifiers: [A-Za-z0-9_]{1,64}.
[[nodiscard]] bool valid_hook(std::string_view hook);

// Why plugin `p` may not emit `event`, a declared event ("" if it may). A
// plugin with a manifest emits only the events it lists there
// (integration.events.emit): its own, and the host's declared with
// forge::plugins_emit, if it holds their permissions. One without a manifest
// (development mode, from memory) emits any declared event. Backends check
// this before Events::post.
[[nodiscard]] std::string check_emit(const plugin& p, const Event& event);
// The same by name only: whether the manifest lists it (not its permissions).
[[nodiscard]] std::string check_emit(const plugin& p, std::string_view event);
// Why plugin `p` may not subscribe to `event` ("" if it may): with a
// manifest, only to the events it lists (integration.events.subscribe) or
// declares, and whose permissions it lists. (Delivery needs them granted.)
[[nodiscard]] std::string check_subscribe(const plugin& p, const Event& event);

// "permission money" or "permissions a, b": those `method` needs that plugin
// `p`'s manifest doesn't list, for messages.
[[nodiscard]] std::string unlisted_permissions(const plugin& p, const Method& method);

// Calls into a plugin count as running for busy(): events sent meanwhile skip it.
struct running {
    int& depth;
    explicit running(int& d) : depth(d) { ++depth; }
    ~running() { --depth; }
    running(const running&) = delete;
    running& operator=(const running&) = delete;
};

} // namespace forge
