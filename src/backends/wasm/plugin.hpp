// Internal: a sandboxed WebAssembly plugin, and the guest ABI between the host
// and WASM (the plugins of backend.cpp; the Rust SDK is sdk/rust/forge-sdk).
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
//   error(ptr, len)                        why a hook (or a task) failed
//   result(ptr, len)                       a task's result
//   subscribe(name ptr, len, handler) -> i32   a subscription to a declared
//                                          event, delivered to forge_dispatch(handler);
//                                          -1: no such event
//   unsubscribe(subscription)
//   emit(name ptr, len, args ptr, len) -> i64  posts a declared event, its
//                                          arguments encoded; status as a method's
//   spawn(task ptr, len, args ptr, len, handler, out) -> i64   runs forge_task_<task>
//                                          on a worker; status as a method's, the task id
//                                          (i64) at `out`. Its end goes to forge_dispatch(handler)
// Exports called by the host (all optional):
//   forge_on_load, forge_on_unload, forge_<hook> () -> i32: 0 on success
//   forge_dispatch (handler, ptr, len) -> i32: a subscribed event (its
//     arguments encoded, as a record's fields) or a task's end (1, then its
//     result; or 0, an i32 code and a str message), in a block from
//     forge_alloc (the plugin frees it) or its scratch block. Its result: an
//     event's (handled: non-zero), or INT32_MIN when it failed (forge.error says why).
//   forge_task_<name> (args ptr, len) -> i32: task <name>, in a worker
//     instance (its own memory): 0 with forge.result set, else an error code
//     (forge.error). Its arguments are in a block from forge_alloc or scratch.
//   forge_alloc (len) -> ptr, forge_scratch () -> i64 (ptr << 32 | size)
// The guest ABI before typed events (forge_on_event, forge_worker) is refused.
// Methods not marked FORGE_METHOD_ANY_THREAD fail when a worker calls them.
#pragma once

#include <forge/backend.hpp>

#include <wasmtime.hh>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace forge::detail {

class wasm_plugin;
struct Guest;

// What wasm plugins need from the runtime besides the common host.
// What the stores of wasm plugins need from their backend (backend.cpp): the
// engine, and the limits and budgets it gives them.
class wasm_engine {
public:
    wasm_engine() = default;
    wasm_engine(const wasm_engine&) = delete;
    wasm_engine& operator=(const wasm_engine&) = delete;
    virtual ~wasm_engine() = default;

    virtual wasmtime::Engine& engine() = 0;
    // Gives a store its budget for one call from the host (fuel, deadline),
    // by its plugin's limits; the deadline is kept in `guest` too.
    virtual void arm(wasmtime::Store::Context cx, const Limits& limits, Guest& guest) const = 0;
    // The store spent `paused` in a call that doesn't count against its
    // deadline (a worker_only method): its deadline moves by as much.
    virtual void resume(wasmtime::Store::Context cx, Guest& guest,
                        std::chrono::steady_clock::duration paused) const = 0;
    // Limits of a new store (memory, tables...).
    virtual void limit(wasmtime::Store& store, const Limits& limits) const = 0;
};

// One instance of a plugin's module: its main one, or one of its workers'.
// Kept in its store's data, so the imports find it from their Caller.
struct Guest {
    wasm_plugin* plugin = nullptr;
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
    std::string result; // forge.result (a task's)
    // When the current call from the host runs out of time (call_timeout), if it can.
    std::optional<std::chrono::steady_clock::time_point> deadline;
};

class wasm_plugin final : public plugin {
public:
    wasm_plugin(plugin_host& h, wasm_engine& engine, plugin_spec spec, const wasmtime::Module& module);
    ~wasm_plugin() override;
    wasm_plugin(const wasm_plugin&) = delete;
    wasm_plugin& operator=(const wasm_plugin&) = delete;

    [[nodiscard]] std::string_view type() const override { return "wasm"; }
    std::optional<int32_t> call(std::string_view hook) override;
    [[nodiscard]] const std::string& last_error() const override { return guest_.error; }

    // Calls forge_dispatch for each of its handlers of the event, until one
    // handles it; 0 if none did (or they failed: logged).
    int32_t deliver(int32_t event, std::span<const forge_value> args) override;
    [[nodiscard]] bool busy() const override { return depth_ > 0; }
    [[nodiscard]] const wasm_engine& engine() const { return engine_; }

    [[nodiscard]] bool has_tasks() const override { return !task_names_.empty(); }
    std::unique_ptr<plugin_worker> make_worker() override;
    void complete(int64_t task, task_outcome outcome) override;
    void answer(int64_t request, bool granted) override;

private:
    class worker_instance;

    struct subscription {
        int32_t id;
        int32_t event;
        int32_t handler;
    };

    void define_imports(wasmtime::Linker& linker, bool worker);
    // forge.subscribe / unsubscribe: the subscription's id, -1 (no such
    // event) or -2 (not in its manifest).
    int32_t subscribe(std::string_view name, int32_t handler);
    void unsubscribe(int32_t id);
    // Calls forge_dispatch(handler) with `payload`: its result, or INT32_MIN
    // if it failed (logged, with `what`).
    int32_t dispatch(int32_t handler, std::string_view payload, std::string_view what);

    plugin_host& host_;
    wasm_engine& engine_;
    wasmtime::Module module_;
    wasmtime::Store store_;
    Guest guest_;
    std::optional<wasmtime::Instance> instance_;
    // Looked up and type-checked once.
    using hook_func = wasmtime::TypedFunc<std::tuple<>, int32_t>;
    using dispatch_func = wasmtime::TypedFunc<std::tuple<int32_t, int32_t, int32_t>, int32_t>;
    std::unordered_map<std::string, std::optional<hook_func>> hooks_;
    std::optional<dispatch_func> dispatch_;
    std::unordered_set<std::string> task_names_; // its forge_task_<name> exports
    int depth_ = 0;
    std::vector<subscription> subscriptions_; // in subscription order
    int32_t next_subscription_ = 0;
    std::unordered_map<int64_t, int32_t> tasks_; // its tasks running, and their handlers
    std::unordered_map<int64_t, int32_t> requests_; // its permission requests, and their handlers
    std::optional<wasmtime::Linker> worker_linker_; // instantiated on worker threads, one at a time
    std::mutex worker_linker_mutex_;
};

} // namespace forge::detail
