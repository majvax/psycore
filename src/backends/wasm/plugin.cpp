#include "backends/wasm/plugin.hpp"

#include <forge/codec.hpp>
#include <forge/runtime.hpp>

#include "kernel/log_util.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cstring>
#include <format>
#include <stdexcept>
#include <utility>

using namespace wasmtime;

namespace forge::detail {

namespace {

// Like Result::unwrap(), but throws instead of aborting the process.
template <class T, class E>
T expect(Result<T, E> r)
{
    if (!r) {
        throw plugin_error(r.err().message());
    }
    return r.ok();
}

Guest& guest_of(Store::Context cx)
{
    return *std::any_cast<Guest*>(cx.get_data());
}

// Bounds-checked access to a plugin instance's linear memory. Nothing is ever
// read or written outside of it: a bad pointer from the guest is a trap.
class GuestMemory {
public:
    GuestMemory(Store::Context cx, Guest& guest) : cx_(cx), guest_(guest)
    {
        if (!guest.memory) {
            throw Trap("plugin does not export its memory");
        }
    }

    // Fetched again on each access: calling into the guest can grow (move) it.
    std::span<uint8_t> bytes(uint32_t ptr, uint64_t len)
    {
        auto data = guest_.memory->data(cx_);
        if (uint64_t{ptr} + len > data.size()) {
            throw Trap(std::format("out of bounds memory access ({} bytes at {})", len, ptr));
        }
        return {data.data() + ptr, static_cast<size_t>(len)};
    }

    template <class T>
    T read(uint32_t ptr)
    {
        T v;
        std::memcpy(&v, bytes(ptr, sizeof(T)).data(), sizeof(T));
        return v;
    }

    template <class T>
    void write(uint32_t ptr, T v)
    {
        std::memcpy(bytes(ptr, sizeof(T)).data(), &v, sizeof(T));
    }

    // A buffer of `len` bytes allocated by the guest (forge_alloc).
    uint32_t allocate(uint32_t len)
    {
        if (!guest_.alloc) {
            throw Trap("plugin does not export forge_alloc");
        }
        auto r = guest_.alloc->call(cx_, {static_cast<int32_t>(len)});
        if (!r) {
            throw Trap(r.err().message());
        }
        const auto ptr = static_cast<uint32_t>(r.ok());
        bytes(ptr, len); // the guest's allocator must give memory it has
        return ptr;
    }

    // Where the host puts `len` bytes for the guest: its scratch block when
    // they fit (the guest copies them out before anything else uses it), else
    // a buffer from forge_alloc (the guest takes it).
    uint32_t place(uint32_t len) { return len <= guest_.scratch_size ? guest_.scratch : allocate(len); }

    // Copies `s` into a buffer from forge_alloc (never the scratch block: for
    // more than one string at a time); returns {ptr, len}.
    std::pair<uint32_t, uint32_t> give_allocated(std::string_view s)
    {
        if (s.empty()) {
            return {0, 0};
        }
        const auto len = checked_len(s.size());
        const uint32_t ptr = allocate(len);
        std::memcpy(bytes(ptr, len).data(), s.data(), len);
        return {ptr, len};
    }

    // Copies `s` for the guest (place); returns {ptr, len}. One at a time: the
    // next may overwrite it.
    std::pair<uint32_t, uint32_t> give(std::string_view s)
    {
        if (s.empty()) {
            return {0, 0};
        }
        const auto len = checked_len(s.size());
        const uint32_t ptr = place(len);
        std::memcpy(bytes(ptr, len).data(), s.data(), len);
        return {ptr, len};
    }

    static uint32_t checked_len(size_t len)
    {
        if (len > UINT32_MAX) {
            throw Trap("string too large for a plugin");
        }
        return static_cast<uint32_t>(len);
    }

private:
    Store::Context cx_;
    Guest& guest_;
};

forge_str guest_str(GuestMemory& mem, const Limits& limits, uint32_t ptr, uint32_t len)
{
    if (len > limits.max_string_bytes) {
        throw Trap(std::format("string of {} bytes exceeds the limit ({})", len, limits.max_string_bytes));
    }
    auto b = mem.bytes(ptr, len);
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}

std::string guest_string(GuestMemory& mem, const Limits& limits, int32_t ptr, int32_t len)
{
    const forge_str s = guest_str(mem, limits, static_cast<uint32_t>(ptr), static_cast<uint32_t>(len));
    return {s.data, s.len};
}

// Variadic arguments: `count` records of {u32 type; u32 pad; u64 bits}.
constexpr uint32_t record_size = 16;

void read_variadic(GuestMemory& mem, const Limits& limits, uint32_t ptr, uint32_t count, std::vector<forge_value>& out)
{
    if (count > limits.max_variadic_args) {
        throw Trap(std::format("{} variadic arguments exceed the limit ({})", count, limits.max_variadic_args));
    }
    mem.bytes(ptr, uint64_t{count} * record_size); // bounds check once
    out.reserve(out.size() + count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = ptr + i * record_size;
        const auto type = mem.read<uint32_t>(at);
        const auto bits = mem.read<uint64_t>(at + 8);
        forge_value v{static_cast<uint8_t>(type), {}};
        switch (type) {
        case FORGE_TYPE_I32: v.as.i32 = static_cast<int32_t>(bits); break;
        case FORGE_TYPE_I64: v.as.i64 = static_cast<int64_t>(bits); break;
        case FORGE_TYPE_F64: v.as.f64 = std::bit_cast<double>(bits); break;
        case FORGE_TYPE_BOOL: v.as.b = bits != 0; break;
        case FORGE_TYPE_STR:
            v.as.str = guest_str(mem, limits, static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32));
            break;
        default: throw Trap(std::format("invalid variadic argument type {}", type));
        }
        out.push_back(v);
    }
}

// Whether a value of type `t` crosses encoded (docs/encoding.md).
bool encoded(type_ref t)
{
    return t == bytes_type || t >= first_structured;
}

FuncType lower(const Signature& sig)
{
    std::vector<ValType> params;
    for (type_ref t : sig.params) {
        switch (t) {
        case FORGE_TYPE_I64: params.emplace_back(ValType::i64()); break;
        case FORGE_TYPE_F64: params.emplace_back(ValType::f64()); break;
        case FORGE_TYPE_I32:
        case FORGE_TYPE_BOOL: params.emplace_back(ValType::i32()); break;
        default: // str, args, encoded: (ptr, len)
            params.emplace_back(ValType::i32());
            params.emplace_back(ValType::i32());
            break;
        }
    }
    if (sig.result != FORGE_TYPE_VOID) {
        params.emplace_back(ValType::i32()); // out pointer
    }
    return FuncType::from_iters(params, std::vector{ValType::i64()});
}

// An error the plugin gets back from a method or a forge import (Rust Err),
// not a trap: the status `ptr << 32 | len` of its code (4 bytes,
// little-endian), then its message.
int64_t error_status(GuestMemory& mem, int32_t code, std::string_view message)
{
    std::string buffer(4, 0);
    for (size_t i = 0; i < 4; ++i) {
        buffer[i] = static_cast<char>((static_cast<uint32_t>(code) >> (8 * i)) & 0xFF);
    }
    buffer += message.empty() ? std::string_view("unknown error") : message;
    auto [ptr, len] = mem.give(buffer);
    return static_cast<int64_t>((uint64_t{ptr} << 32) | len);
}

void return_error(GuestMemory& mem, Span<Val> out, int32_t code, std::string_view message)
{
    out[0] = Val(error_status(mem, code, message));
}

// A guest's bytes, as a view (valid until it runs again).
std::string_view guest_bytes(GuestMemory& mem, const Limits& limits, int32_t ptr, int32_t len)
{
    const forge_str s = guest_str(mem, limits, static_cast<uint32_t>(ptr), static_cast<uint32_t>(len));
    return {s.data, s.len};
}

// Host side of one call from a plugin into a library method.
Result<std::monostate, Trap> call_service(Caller caller, const Limits& limits, const Service& service,
                                          const Method& method, Span<const Val> in, Span<Val> out)
try {
    Guest& guest = guest_of(caller.context());
    GuestMemory mem(caller.context(), guest);
    const Signature& sig = method.signature;

    std::vector<forge_value> args;
    size_t i = 0;
    for (type_ref t : sig.params) {
        forge_value v{static_cast<uint8_t>(encoded(t) ? type_ref{FORGE_TYPE_ENCODED} : t), {}};
        switch (v.type) {
        case FORGE_TYPE_I32: v.as.i32 = in[i++].i32(); break;
        case FORGE_TYPE_I64: v.as.i64 = in[i++].i64(); break;
        case FORGE_TYPE_F64: v.as.f64 = in[i++].f64(); break;
        case FORGE_TYPE_BOOL: v.as.b = in[i++].i32() != 0; break;
        case FORGE_TYPE_STR:
        case FORGE_TYPE_ENCODED: // validated by the kernel
            v.as.str =
                guest_str(mem, limits, static_cast<uint32_t>(in[i].i32()), static_cast<uint32_t>(in[i + 1].i32()));
            i += 2;
            break;
        case FORGE_TYPE_ARGS:
            read_variadic(mem, limits, static_cast<uint32_t>(in[i].i32()), static_cast<uint32_t>(in[i + 1].i32()),
                          args);
            i += 2;
            continue;
        default: throw Trap("invalid signature");
        }
        args.push_back(v);
    }

    // The kernel checks and makes the call; this only moves values in and out.
    // A worker_only method blocks: its time isn't the plugin's (call_timeout).
    const auto started = std::chrono::steady_clock::now();
    const call_result r =
        invoke(*guest.plugin, limits, service, method, args, guest.worker ? call_site::worker : call_site::main);
    if (method.worker_only() && guest.worker) {
        guest.plugin->engine().resume(caller.context(), guest, std::chrono::steady_clock::now() - started);
    }
    if (!r.ok()) {
        return_error(mem, out, r.error_code(), r.error());
        return std::monostate();
    }

    if (sig.result != FORGE_TYPE_VOID) {
        const auto result = static_cast<uint32_t>(in[i].i32());
        const forge_value v = r.value();
        switch (v.type) {
        case FORGE_TYPE_I32: mem.write(result, v.as.i32); break;
        case FORGE_TYPE_I64: mem.write(result, v.as.i64); break;
        case FORGE_TYPE_F64: mem.write(result, v.as.f64); break;
        case FORGE_TYPE_BOOL: mem.write<int32_t>(result, v.as.b ? 1 : 0); break;
        case FORGE_TYPE_STR:
        case FORGE_TYPE_ENCODED: {
            mem.bytes(result, 8); // before allocating: a bad pointer must not leak a buffer
            auto [ptr, len] = mem.give(std::string_view(v.as.str.data, v.as.str.len));
            mem.write(result, ptr);
            mem.write(result + 4, len);
            break;
        }
        default: break;
        }
    }
    out[0] = Val(int64_t{0});
    return std::monostate();
} catch (Trap& trap) {
    return std::move(trap);
} catch (const std::exception& e) {
    return Trap(e.what());
}

// The memory and allocator of an instance, looked up once.
void bind_guest(Store::Context cx, Instance& instance, Guest& guest)
{
    if (auto ext = instance.get(cx, "memory")) {
        if (auto* m = std::get_if<Memory>(&*ext)) {
            guest.memory = *m;
        }
    }
    if (auto ext = instance.get(cx, "forge_alloc")) {
        if (auto* f = std::get_if<Func>(&*ext)) {
            guest.alloc.emplace(expect(f->typed<std::tuple<int32_t>, int32_t>(cx)));
        }
    }
    if (auto ext = instance.get(cx, "forge_scratch")) {
        auto* f = std::get_if<Func>(&*ext);
        if (f != nullptr && guest.memory) {
            // ptr << 32 | size, checked to be inside its memory.
            auto r = expect(f->typed<std::tuple<>, int64_t>(cx)).call(cx, {});
            if (!r) {
                throw plugin_error(r.err().message());
            }
            const auto bits = static_cast<uint64_t>(r.ok());
            const auto ptr = static_cast<uint32_t>(bits >> 32);
            const auto size = static_cast<uint32_t>(bits);
            if (ptr != 0 && uint64_t{ptr} + size <= guest.memory->data(cx).size()) {
                guest.scratch = ptr;
                guest.scratch_size = size;
            }
        }
    }
}

} // namespace

// ---------------------------------------------------------------- imports

void wasm_plugin::define_imports(Linker& linker, bool worker)
{
    const Limits& limits = this->limits();

    // Only the services it may import, and of those the methods whose
    // permissions its manifest lists: importing another fails instantiation.
    for (const Service* service : services()) {
        for (const Method& method : service->methods) {
            if (!declares(method.permission_ids)) {
                continue;
            }
            expect(linker.func_new(service->name, method.import_name(), lower(method.signature),
                                   [service, &method, &limits](Caller caller, Span<const Val> in, Span<Val> out) {
                                       return call_service(caller, limits, *service, method, in, out);
                                   }));
        }
    }

    auto trapping = [](auto&& body) -> Result<std::monostate, Trap> {
        try {
            body();
            return std::monostate();
        } catch (Trap& trap) {
            return std::move(trap);
        } catch (const std::exception& e) {
            return Trap(e.what());
        }
    };
    auto text = [&limits](Caller& caller, int32_t ptr, int32_t len) {
        GuestMemory mem(caller.context(), guest_of(caller.context()));
        return guest_string(mem, limits, ptr, len);
    };

    expect(linker.func_wrap("forge", "error", [=](Caller caller, int32_t ptr, int32_t len) {
        return trapping([&] { guest_of(caller.context()).error = text(caller, ptr, len); });
    }));
    // A line for the host's log, tagged with the plugin's name: `level` 0
    // trace, 1 debug, 2 info, 3 warn, 4 error (more: error). Workers too.
    expect(linker.func_wrap("forge", "log", [=, this](Caller caller, int32_t level, int32_t ptr, int32_t len) {
        return trapping([&] {
            const auto l = static_cast<log_level>(std::clamp(level, 0, 4));
            log(host_.log(), l, "Plugin {}: {}", name(), text(caller, ptr, len));
        });
    }));
    expect(linker.func_wrap("forge", "result", [=](Caller caller, int32_t ptr, int32_t len) {
        return trapping([&] { guest_of(caller.context()).result = text(caller, ptr, len); });
    }));
    expect(
        linker.func_wrap("forge", "subscribe",
                         [=, this](Caller caller, int32_t ptr, int32_t len, int32_t handler) -> Result<int32_t, Trap> {
                             int32_t id = -1;
                             auto r = trapping([&] {
                                 if (worker) {
                                     throw Trap("forge.subscribe: not from a worker");
                                 }
                                 id = subscribe(text(caller, ptr, len), handler);
                             });
                             if (!r) {
                                 return std::move(r.err());
                             }
                             return id;
                         }));
    expect(linker.func_wrap("forge", "unsubscribe", [=, this](int32_t id) {
        return trapping([&] {
            if (worker) {
                throw Trap("forge.unsubscribe: not from a worker");
            }
            unsubscribe(id);
        });
    }));
    expect(linker.func_wrap(
        "forge", "emit",
        [=, this](Caller caller, int32_t name, int32_t name_len, int32_t args,
                  int32_t args_len) -> Result<int64_t, Trap> {
            int64_t status = 0;
            auto r = trapping([&] {
                GuestMemory mem(caller.context(), guest_of(caller.context()));
                const std::string event = text(caller, name, name_len);
                Events& events = host_.events();
                const int32_t id = events.find(event);
                const Event* decl = events.declaration(id);
                if (decl == nullptr) {
                    status = error_status(mem, FORGE_ERROR_NOT_FOUND, std::format("unknown event '{}'", event));
                    return;
                }
                if (std::string why = check_emit(*this, *decl); !why.empty()) {
                    status = error_status(mem, FORGE_ERROR_DENIED, why);
                    return;
                }
                // Copied before posting: the guest's memory may move when it runs again.
                const std::string payload(guest_bytes(mem, limits, args, args_len));
                std::vector<forge_value> values;
                std::string why = decode_args(*decl->types, decl->signature.params,
                                              std::as_bytes(std::span(payload.data(), payload.size())),
                                              {limits.max_value_depth, limits.max_string_bytes}, values);
                if (!why.empty()) {
                    status = error_status(mem, FORGE_ERROR_INVALID_ARGUMENT, std::format("event {}: {}", event, why));
                    return;
                }
                events.post(id, values);
            });
            if (!r) {
                return std::move(r.err());
            }
            return status;
        }));
    expect(linker.func_wrap("forge", "spawn",
                            [=, this](Caller caller, int32_t task, int32_t task_len, int32_t args, int32_t args_len,
                                      int32_t handler, int32_t out) -> Result<int64_t, Trap> {
                                int64_t status = 0;
                                auto r = trapping([&] {
                                    GuestMemory mem(caller.context(), guest_of(caller.context()));
                                    mem.bytes(static_cast<uint32_t>(out), 8); // before anything: a bad pointer traps
                                    if (worker) {
                                        status = error_status(mem, FORGE_ERROR_DENIED, "forge.spawn: not from a task");
                                        return;
                                    }
                                    if (!dispatch_) {
                                        throw Trap("forge.spawn: the plugin exports no forge_dispatch");
                                    }
                                    std::string name = text(caller, task, task_len);
                                    if (!task_names_.contains(name)) {
                                        status = error_status(
                                            mem, FORGE_ERROR_NOT_FOUND,
                                            std::format("forge.spawn: no task named '{}' (no export forge_task_{})",
                                                        name, name));
                                        return;
                                    }
                                    std::string bytes(guest_bytes(mem, limits, args, args_len));
                                    int64_t id = 0;
                                    try {
                                        id = host_.spawn(*this, name, std::move(bytes));
                                    } catch (const plugin_error& e) {
                                        status = error_status(mem, FORGE_ERROR_FAILED, e.what());
                                        return;
                                    }
                                    tasks_.emplace(id, handler);
                                    mem.write(static_cast<uint32_t>(out), id);
                                });
                                if (!r) {
                                    return std::move(r.err());
                                }
                                return status;
                            }));
    // 1 if it holds the permission now, 0 if not (or there is no such permission).
    expect(linker.func_wrap("forge", "permission",
                            [=, this](Caller caller, int32_t ptr, int32_t len) -> Result<int32_t, Trap> {
                                int32_t held = 0;
                                auto r = trapping([&] {
                                    const std::string name = text(caller, ptr, len);
                                    const int32_t id = host_.registry().permission_id(name);
                                    const auto ids = std::array{static_cast<uint32_t>(id)};
                                    held = id >= 0 && holds(ids) ? 1 : 0;
                                });
                                if (!r) {
                                    return std::move(r.err());
                                }
                                return held;
                            }));
    // Asks for a permission; the answer goes to forge_dispatch(handler, u8 granted).
    expect(linker.func_wrap(
        "forge", "request",
        [=, this](Caller caller, int32_t ptr, int32_t len, int32_t handler) -> Result<int64_t, Trap> {
            int64_t status = 0;
            auto r = trapping([&] {
                GuestMemory mem(caller.context(), guest_of(caller.context()));
                if (worker) {
                    status = error_status(mem, FORGE_ERROR_DENIED, "forge.request: not from a task");
                    return;
                }
                if (!dispatch_) {
                    throw Trap("forge.request: the plugin exports no forge_dispatch");
                }
                const std::string name = text(caller, ptr, len);
                if (host_.registry().permission_id(name) < 0) {
                    status = error_status(mem, FORGE_ERROR_NOT_FOUND,
                                          std::format("forge.request: unknown permission '{}'", name));
                    return;
                }
                try {
                    requests_.emplace(host_.request_permission(*this, name), handler);
                } catch (const plugin_error& e) {
                    status = error_status(mem, FORGE_ERROR_DENIED, std::format("forge.request: {}", e.what()));
                }
            });
            if (!r) {
                return std::move(r.err());
            }
            return status;
        }));
}

void wasm_plugin::answer(int64_t request, bool granted)
{
    auto it = requests_.find(request);
    if (it == requests_.end()) {
        return;
    }
    const int32_t handler = it->second;
    requests_.erase(it);
    const std::string payload(1, granted ? '\1' : '\0');
    static_cast<void>(dispatch(handler, payload, std::format("permission request {}", request)));
}

int32_t wasm_plugin::subscribe(std::string_view name, int32_t handler)
{
    if (!dispatch_) {
        throw Trap("forge.subscribe: the plugin exports no forge_dispatch");
    }
    Events& events = host_.events();
    const int32_t event = events.find(name);
    if (event < 0) {
        return -1;
    }
    if (!check_subscribe(*this, *events.declaration(event)).empty()) {
        return -2;
    }
    if (next_subscription_ == INT32_MAX) {
        throw Trap("forge.subscribe: too many subscriptions");
    }
    events.subscribe(event, this);
    const int32_t id = next_subscription_++;
    subscriptions_.push_back({id, event, handler});
    return id;
}

void wasm_plugin::unsubscribe(int32_t id)
{
    auto it = std::ranges::find(subscriptions_, id, &subscription::id);
    if (it == subscriptions_.end()) {
        return;
    }
    const int32_t event = it->event;
    subscriptions_.erase(it);
    if (std::ranges::find(subscriptions_, event, &subscription::event) == subscriptions_.end()) {
        host_.events().unsubscribe(event, this);
    }
}

// ---------------------------------------------------------------- plugin

wasm_plugin::wasm_plugin(plugin_host& h, wasm_engine& engine, plugin_spec spec, const Module& module)
    : plugin(std::move(spec))
    , host_(h)
    , engine_(engine)
    , module_(module)
    , store_(engine.engine())
{
    guest_.plugin = this;
    store_.context().set_data(&guest_);
    engine_.limit(store_, limits());

    try {
        // A method left out for its permissions: say so, rather than "unknown import".
        for (const auto& import : module_.imports()) {
            for (const Service* service : services()) {
                if (service->name != import.module()) {
                    continue;
                }
                for (const Method& method : service->methods) {
                    if (method.import_name() == import.name() && !declares(method.permission_ids)) {
                        throw plugin_error(std::format("it imports {}.{}, which needs {}: list it in its "
                                                       "manifest's [permissions]",
                                                       service->name, method.name,
                                                       unlisted_permissions(*this, method)));
                    }
                }
            }
        }
        Linker linker(engine_.engine());
        define_imports(linker, false);
        // Fails here if an import is missing, denied or has the wrong signature.
        engine_.arm(store_.context(), limits(), guest_); // its start function runs now
        const running run(depth_);
        instance_ = expect(linker.instantiate(store_, module_));
        bind_guest(store_.context(), *instance_, guest_);
        // Built for the guest ABI before typed events: it would never hear anything.
        for (const char* old : {"forge_on_event", "forge_worker"}) {
            if (instance_->get(store_, old)) {
                throw plugin_error(std::format("it exports {}, which Forge no longer calls: rebuild it with a "
                                               "current SDK (events go to forge_dispatch, tasks to forge_task_<name>)",
                                               old));
            }
        }
        if (auto ext = instance_->get(store_, "forge_dispatch")) {
            auto* f = std::get_if<Func>(&*ext);
            if (f == nullptr) {
                throw plugin_error("forge_dispatch is not a function");
            }
            auto typed = f->typed<std::tuple<int32_t, int32_t, int32_t>, int32_t>(store_);
            if (!typed) {
                throw plugin_error("forge_dispatch must be (i32, i32, i32) -> i32");
            }
            dispatch_.emplace(typed.ok());
        }
        // Its tasks: one export each, forge_task_<name>.
        for (const auto& e : module_.exports()) {
            const std::string_view export_name = e.name();
            constexpr std::string_view prefix = "forge_task_";
            if (export_name.starts_with(prefix) && valid_hook(export_name.substr(prefix.size()))) {
                task_names_.emplace(export_name.substr(prefix.size()));
            }
        }
    } catch (...) {
        host_.events().forget(this); // its start function may have subscribed before it failed
        throw;
    }
}

wasm_plugin::~wasm_plugin() = default;

// ---------------------------------------------------------------- workers

class wasm_plugin::worker_instance final : public plugin_worker {
public:
    worker_instance(wasm_engine& e, wasm_plugin& p) : engine_(e), store_(e.engine())
    {
        guest_.plugin = &p;
        guest_.worker = true;
        store_.context().set_data(&guest_);
        engine_.limit(store_, p.limits());
    }

    void instantiate(Linker& linker, const Module& module)
    {
        engine_.arm(store_.context(), guest_.plugin->limits(), guest_);
        instance_ = expect(linker.instantiate(store_, module));
    }

    void bind() { bind_guest(store_.context(), *instance_, guest_); }

    task_outcome run(std::string_view task, std::string_view args) override
    {
        guest_.error.clear();
        guest_.result.clear();
        engine_.arm(store_.context(), guest_.plugin->limits(), guest_);
        if (!guest_.alloc || !guest_.memory) {
            return {false, FORGE_ERROR_FAILED, "plugin exports no memory or forge_alloc", false};
        }
        auto [it, fresh] = tasks_.try_emplace(std::string(task));
        if (fresh) {
            auto ext = instance_->get(store_, std::format("forge_task_{}", task));
            if (auto* f = ext ? std::get_if<Func>(&*ext) : nullptr) {
                if (auto typed = f->typed<std::tuple<int32_t, int32_t>, int32_t>(store_)) {
                    it->second.emplace(typed.ok());
                }
            }
        }
        if (!it->second) {
            return {false, FORGE_ERROR_NOT_FOUND,
                    std::format("forge_task_{} is missing, or not (i32, i32) -> i32", task), true};
        }
        GuestMemory mem(store_.context(), guest_);
        try {
            const auto [args_ptr, args_len] = mem.give(args);
            auto r = it->second->call(store_, {static_cast<int32_t>(args_ptr), static_cast<int32_t>(args_len)});
            if (!r) {
                // Trapped: a fresh instance next time.
                return {false, FORGE_ERROR_FAILED, r.err().message(), false};
            }
            if (r.ok() != 0) {
                const int32_t code = r.ok() == INT32_MIN ? FORGE_ERROR_FAILED : r.ok();
                return {false, code, guest_.error.empty() ? "unknown error" : guest_.error, true};
            }
            return {true, 0, std::move(guest_.result), true};
        } catch (Trap& trap) {
            return {false, FORGE_ERROR_FAILED, trap.message(), false};
        }
    }

private:
    wasm_engine& engine_;
    Store store_;
    Guest guest_;
    std::optional<Instance> instance_;
    // Its tasks, looked up and type-checked once (nullopt: not a valid task).
    std::unordered_map<std::string, std::optional<TypedFunc<std::tuple<int32_t, int32_t>, int32_t>>> tasks_;
};

std::unique_ptr<plugin_worker> wasm_plugin::make_worker()
{
    auto w = std::make_unique<worker_instance>(engine_, *this);
    {
        const std::scoped_lock lock(worker_linker_mutex_);
        if (!worker_linker_) {
            worker_linker_.emplace(engine_.engine());
            define_imports(*worker_linker_, true);
        }
        w->instantiate(*worker_linker_, module_);
    }
    w->bind();
    return w;
}

std::optional<int32_t> wasm_plugin::call(std::string_view hook)
{
    if (!valid_hook(hook)) {
        throw plugin_error(std::format("invalid hook name '{}'", hook));
    }
    if (busy()) {
        throw plugin_error(std::format("{}: re-entrant call to forge_{}", name(), hook));
    }
    auto [it, fresh] = hooks_.try_emplace(std::string(hook));
    if (fresh) {
        if (auto ext = instance_->get(store_, std::format("forge_{}", hook))) {
            auto* func = std::get_if<Func>(&*ext);
            if (func == nullptr) {
                throw plugin_error(std::format("forge_{} is not a function", hook));
            }
            auto typed = func->typed<std::tuple<>, int32_t>(store_);
            if (!typed) {
                throw plugin_error(std::format("forge_{} must be () -> i32", hook));
            }
            it->second.emplace(typed.ok());
        }
    }
    if (!it->second) {
        return std::nullopt; // hook not implemented
    }

    guest_.error.clear();
    engine_.arm(store_.context(), limits(), guest_);
    const running run(depth_);
    auto result = it->second->call(store_, {});
    if (!result) {
        throw plugin_error(result.err().message());
    }
    return result.ok();
}

int32_t wasm_plugin::dispatch(int32_t handler, std::string_view payload, std::string_view what)
{
    guest_.error.clear();
    engine_.arm(store_.context(), limits(), guest_);
    const running run(depth_);
    try {
        GuestMemory mem(store_.context(), guest_);
        const auto [ptr, len] = mem.give(payload);
        auto result = dispatch_->call(store_, {handler, static_cast<int32_t>(ptr), static_cast<int32_t>(len)});
        if (!result) {
            throw plugin_error(result.err().message());
        }
        if (result.ok() == INT32_MIN) {
            log(host_.log(), log_level::error, "Plugin {}: {} failed: {}", name(), what,
                guest_.error.empty() ? "unknown error" : guest_.error);
        }
        return result.ok();
    } catch (Trap& trap) {
        log(host_.log(), log_level::error, "Plugin {}: {}: {}", name(), what, trap.message());
    } catch (const std::exception& e) {
        log(host_.log(), log_level::error, "Plugin {}: {}: {}", name(), what, e.what());
    }
    return INT32_MIN;
}

int32_t wasm_plugin::deliver(int32_t event, std::span<const forge_value> args)
{
    if (!dispatch_ || busy()) {
        return 0;
    }
    const Event* decl = host_.events().declaration(event);
    if (decl == nullptr) {
        return 0;
    }
    std::string payload;
    try {
        payload = encode_args(decl->signature.params, args);
    } catch (const std::exception& e) {
        log(host_.log(), log_level::error, "Plugin {}: event {}: {}", name(), decl->name, e.what());
        return 0;
    }
    const std::string what = std::format("event {}", decl->name);
    // A copy: a handler may subscribe or unsubscribe.
    const std::vector<subscription> subs = subscriptions_;
    for (const subscription& sub : subs) {
        if (sub.event != event
            || std::ranges::find(subscriptions_, sub.id, &subscription::id) == subscriptions_.end()) {
            continue;
        }
        const int32_t r = dispatch(sub.handler, payload, what);
        if (r != 0 && r != INT32_MIN) {
            return r;
        }
    }
    return 0;
}

void wasm_plugin::complete(int64_t task, task_outcome outcome)
{
    auto it = tasks_.find(task);
    if (it == tasks_.end()) {
        return;
    }
    const int32_t handler = it->second;
    tasks_.erase(it);
    // 1 then the result, or 0, the code and the message.
    std::string payload;
    wire::writer w(payload);
    w.u8(outcome.ok ? 1 : 0);
    if (outcome.ok) {
        w.raw(outcome.data.data(), outcome.data.size());
    } else {
        w.le(outcome.code);
        w.length(outcome.data.size());
        w.raw(outcome.data.data(), outcome.data.size());
    }
    static_cast<void>(dispatch(handler, payload, std::format("task {}", task)));
}

} // namespace forge::detail
