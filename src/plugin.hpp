// Internal: a sandboxed plugin, and the guest ABI between the host and WASM.
//
// Every library method is a typed import `<service>` / `<method>(<params>)-><result>`
// (e.g. `logger` / `count()->i64`); wasmtime rejects a plugin whose imports
// don't exist or don't match when it is instantiated.
// Lowering of a method `R name(P...)` to core wasm:
//   params: i32/i64/f64 as is, bool as i32, str as (ptr, len),
//           variadic as (ptr, count) of 16-byte {u32 type; u32 pad; u64 bits},
//           then an i32 out pointer if R is not void
//   result: i64, 0 on success, else (ptr << 32 | len) of an error message
//   out:    i32/bool 4 bytes, i64/f64 8 bytes, str {u32 ptr; u32 len}
// Strings handed to the plugin are allocated with its `forge_alloc(len) -> ptr`
// (or written to its `forge_scratch` block when they fit).
//
// Other imports, module "forge":
//   error(ptr, len)                       why a hook failed
//   result(ptr, len)                      a worker's output
//   subscribe(ptr, len) -> i32            an event's id; the plugin gets it from now on
//   unsubscribe(ptr, len)
//   emit(name ptr, len, args ptr, count)  posts an event to its subscribers (args variadic)
//   spawn(job ptr, len, input ptr, len) -> i64   runs forge_worker on a worker: a task id
// Exports called by the host (all optional):
//   forge_on_load, forge_on_unload, forge_<hook> () -> i32: 0 on success
//   forge_on_event (event, block ptr, block len, count) -> i32: the event's
//     arguments as variadic records followed by their strings, in one block
//     (from forge_alloc, which the plugin frees, or its scratch block). Its
//     result (handled: non-zero), or INT32_MIN when it failed (forge.error says why).
//   forge_worker (job ptr, len, input ptr, len) -> i32, in a worker instance (its
//     own memory): 0 with forge.result set, else an error. Its end is posted
//     to the plugin as "forge.worker" (task i64, job, ok bool, output or error).
//   forge_alloc (len) -> ptr, forge_scratch () -> i64 (ptr << 32 | size)
// Methods not marked FORGE_METHOD_ANY_THREAD fail when a worker calls them.
#pragma once

#include <forge/config.hpp>
#include <forge/events.hpp>
#include <forge/registry.hpp>

#include <wasmtime.hh>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace forge::detail {

class Plugin;

// What plugins need from the runtime.
class host {
public:
    host() = default;
    host(const host&) = delete;
    host& operator=(const host&) = delete;
    virtual ~host() = default;

    virtual wasmtime::Engine& engine() = 0;
    virtual const Registry& registry() const = 0;
    virtual Events& events() = 0;
    virtual const Config& config() const = 0;
    virtual const log_sink& log() const = 0;
    // Gives a store its budget for one call from the host (fuel, deadline).
    virtual void arm(wasmtime::Store::Context cx) const = 0;
    // Limits of a new store (memory, tables...).
    virtual void limit(wasmtime::Store& store) const = 0;
    // A task for `plugin`'s workers; its id. Throws if there are no workers.
    virtual int64_t spawn(Plugin& plugin, std::string job, std::string input) = 0;
};

// One instance of a plugin's module: its main one, or one of its workers'.
// Kept in its store's data, so the imports find it from their Caller.
struct Guest {
    Plugin* plugin = nullptr;
    bool worker = false;
    std::optional<wasmtime::Memory> memory;
    std::optional<wasmtime::TypedFunc<std::tuple<int32_t>, int32_t>> alloc; // forge_alloc
    // forge_scratch: a block of the guest's that the host writes event
    // arguments and string results into when they fit, instead of asking
    // forge_alloc for one (a call into the guest each time). The guest copies
    // them out at once. 0: none.
    uint32_t scratch = 0;
    uint32_t scratch_size = 0;
    std::string error; // forge.error
    std::string result; // forge.result (a worker's)
};

class Plugin final : public subscriber {
public:
    Plugin(host& h, std::string name, const wasmtime::Module& module);
    ~Plugin() override;
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    [[nodiscard]] const std::string& name() const { return name_; }

    // Calls `forge_<hook>` and returns its result, or nothing if the plugin
    // doesn't export it. Throws plugin_error on trap.
    std::optional<int32_t> call(std::string_view hook);

    // Calls forge_on_event; 0 if the plugin has none, or it failed (logged).
    int32_t deliver(int32_t event, std::span<const forge_value> args) override;
    [[nodiscard]] bool busy() const override { return depth_ > 0; }

    [[nodiscard]] const std::string& last_error() const { return guest_.error; }

    struct worker_instance;
    // A new instance for a worker thread. Thread-safe.
    std::unique_ptr<worker_instance> make_worker();
    [[nodiscard]] bool has_worker() const { return has_worker_; }

private:
    void define_imports(wasmtime::Linker& linker, bool worker);

    host& host_;
    std::string name_;
    wasmtime::Module module_;
    wasmtime::Store store_;
    Guest guest_;
    std::optional<wasmtime::Instance> instance_;
    std::vector<const Service*> allowed_; // services it may import
    // Looked up and type-checked once.
    using hook_func = wasmtime::TypedFunc<std::tuple<>, int32_t>;
    using event_func = wasmtime::TypedFunc<std::tuple<int32_t, int32_t, int32_t, int32_t>, int32_t>;
    std::unordered_map<std::string, std::optional<hook_func>> hooks_;
    std::optional<event_func> on_event_;
    bool has_worker_ = false;
    int depth_ = 0;
    std::optional<wasmtime::Linker> worker_linker_; // instantiated on worker threads, one at a time
    std::mutex worker_linker_mutex_;
};

struct Plugin::worker_instance {
    wasmtime::Store store;
    Guest guest;
    std::optional<wasmtime::Instance> instance;
    std::optional<wasmtime::TypedFunc<std::tuple<int32_t, int32_t, int32_t, int32_t>, int32_t>> run;

    explicit worker_instance(wasmtime::Engine& engine) : store(engine) { }
};

} // namespace forge::detail
