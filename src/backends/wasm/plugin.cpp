#include "backends/wasm/plugin.hpp"

#include <forge/runtime.hpp>

#include "kernel/log_util.hpp"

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

// Writes `args` into one guest block: the records, then the strings they point
// to. Returns {ptr, len}.
std::pair<uint32_t, uint32_t> give_values(GuestMemory& mem, std::span<const forge_value> args)
{
    uint64_t len = args.size() * uint64_t{record_size};
    for (const forge_value& v : args) {
        if (v.type == FORGE_TYPE_STR) {
            len += v.as.str.len;
        }
    }
    if (len == 0) {
        return {0, 0};
    }
    if (len > UINT32_MAX) {
        throw Trap("event arguments too large");
    }
    const uint32_t ptr = mem.place(static_cast<uint32_t>(len));
    auto block = mem.bytes(ptr, len);
    auto text = static_cast<uint32_t>(args.size() * record_size);
    for (size_t i = 0; i < args.size(); ++i) {
        const forge_value& v = args[i];
        uint64_t bits = 0;
        switch (v.type) {
        case FORGE_TYPE_I32: bits = static_cast<uint32_t>(v.as.i32); break;
        case FORGE_TYPE_I64: bits = static_cast<uint64_t>(v.as.i64); break;
        case FORGE_TYPE_F64: bits = std::bit_cast<uint64_t>(v.as.f64); break;
        case FORGE_TYPE_BOOL: bits = v.as.b ? 1 : 0; break;
        case FORGE_TYPE_STR:
            if (v.as.str.len > 0) {
                std::memcpy(block.data() + text, v.as.str.data, v.as.str.len);
            }
            bits = (ptr + text) | (uint64_t{v.as.str.len} << 32);
            text += static_cast<uint32_t>(v.as.str.len);
            break;
        default: throw Trap(std::format("invalid event argument type {}", v.type));
        }
        const uint32_t type = v.type;
        std::memcpy(block.data() + i * record_size, &type, 4);
        std::memset(block.data() + i * record_size + 4, 0, 4);
        std::memcpy(block.data() + i * record_size + 8, &bits, 8);
    }
    return {ptr, static_cast<uint32_t>(len)};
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

// An error the plugin gets back from a method (Rust Err), not a trap: its
// code (4 bytes, little-endian), then its message.
void return_error(GuestMemory& mem, Span<Val> out, int32_t code, std::string_view message)
{
    std::string buffer(4, 0);
    for (size_t i = 0; i < 4; ++i) {
        buffer[i] = static_cast<char>((static_cast<uint32_t>(code) >> (8 * i)) & 0xFF);
    }
    buffer += message.empty() ? std::string_view("unknown error") : message;
    auto [ptr, len] = mem.give(buffer);
    out[0] = Val(static_cast<int64_t>((uint64_t{ptr} << 32) | len));
}

// Host side of one call from a plugin into a library method.
Result<std::monostate, Trap> dispatch(Caller caller, const Limits& limits, const Service& service, const Method& method,
                                      Span<const Val> in, Span<Val> out)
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
    const call_result r =
        invoke(*guest.plugin, limits, service, method, args, guest.worker ? call_site::worker : call_site::main);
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
    const Limits& limits = host_.config().limits;

    // Only the services it is allowed: importing another fails instantiation.
    for (const Service* service : allowed_) {
        for (const Method& method : service->methods) {
            expect(linker.func_new(service->name, method.import_name(), lower(method.signature),
                                   [service, &method, &limits](Caller caller, Span<const Val> in, Span<Val> out) {
                                       return dispatch(caller, limits, *service, method, in, out);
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
    expect(linker.func_wrap("forge", "result", [=](Caller caller, int32_t ptr, int32_t len) {
        return trapping([&] { guest_of(caller.context()).result = text(caller, ptr, len); });
    }));
    expect(linker.func_wrap("forge", "subscribe",
                            [=, this](Caller caller, int32_t ptr, int32_t len) -> Result<int32_t, Trap> {
                                int32_t id = -1;
                                auto r = trapping([&] {
                                    if (worker) {
                                        throw Trap("forge.subscribe: not from a worker");
                                    }
                                    id = host_.events().intern(text(caller, ptr, len));
                                    host_.events().subscribe(id, this);
                                });
                                if (!r) {
                                    return std::move(r.err());
                                }
                                return id;
                            }));
    expect(linker.func_wrap("forge", "unsubscribe", [=, this](Caller caller, int32_t ptr, int32_t len) {
        return trapping([&] {
            if (worker) {
                throw Trap("forge.unsubscribe: not from a worker");
            }
            host_.events().unsubscribe(host_.events().intern(text(caller, ptr, len)), this);
        });
    }));
    expect(linker.func_wrap(
        "forge", "emit", [=, this](Caller caller, int32_t name, int32_t name_len, int32_t args, int32_t count) {
            return trapping([&] {
                GuestMemory mem(caller.context(), guest_of(caller.context()));
                const std::string event = text(caller, name, name_len);
                std::vector<forge_value> values;
                read_variadic(mem, limits, static_cast<uint32_t>(args), static_cast<uint32_t>(count), values);
                host_.events().post(host_.events().intern(event), values);
            });
        }));
    expect(linker.func_wrap("forge", "spawn",
                            [=, this](Caller caller, int32_t job, int32_t job_len, int32_t input,
                                      int32_t input_len) -> Result<int64_t, Trap> {
                                int64_t id = -1;
                                auto r = trapping([&] {
                                    if (worker) {
                                        throw Trap("forge.spawn: not from a worker");
                                    }
                                    if (!has_worker_) {
                                        throw Trap("forge.spawn: the plugin exports no forge_worker");
                                    }
                                    id = host_.spawn(*this, text(caller, job, job_len), text(caller, input, input_len));
                                });
                                if (!r) {
                                    return std::move(r.err());
                                }
                                return id;
                            }));
}

// ---------------------------------------------------------------- plugin

wasm_plugin::wasm_plugin(plugin_host& h, wasm_engine& engine, std::string name, const Module& module)
    : plugin(std::move(name))
    , host_(h)
    , engine_(engine)
    , module_(module)
    , store_(engine.engine())
    , allowed_(h.allowed_services(this->name()))
{
    guest_.plugin = this;
    store_.context().set_data(&guest_);
    engine_.limit(store_);

    try {
        Linker linker(engine_.engine());
        define_imports(linker, false);
        // Fails here if an import is missing, denied or has the wrong signature.
        engine_.arm(store_.context()); // its start function runs now
        const running run(depth_);
        instance_ = expect(linker.instantiate(store_, module_));
        bind_guest(store_.context(), *instance_, guest_);
        if (auto ext = instance_->get(store_, "forge_on_event")) {
            if (auto* f = std::get_if<Func>(&*ext)) {
                on_event_.emplace(expect(f->typed<std::tuple<int32_t, int32_t, int32_t, int32_t>, int32_t>(store_)));
            }
        }
        if (auto ext = instance_->get(store_, "forge_worker")) {
            has_worker_ = std::holds_alternative<Func>(*ext);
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
        engine_.limit(store_);
    }

    void instantiate(Linker& linker, const Module& module)
    {
        engine_.arm(store_.context());
        instance_ = expect(linker.instantiate(store_, module));
    }

    void bind()
    {
        bind_guest(store_.context(), *instance_, guest_);
        auto ext = instance_->get(store_, "forge_worker");
        auto* f = ext ? std::get_if<Func>(&*ext) : nullptr;
        if (f == nullptr) {
            throw plugin_error("no forge_worker");
        }
        run_ = expect(f->typed<std::tuple<int32_t, int32_t, int32_t, int32_t>, int32_t>(store_));
    }

    outcome run(const std::string& job, const std::string& input) override
    {
        guest_.error.clear();
        guest_.result.clear();
        engine_.arm(store_.context());
        if (!guest_.alloc || !guest_.memory) {
            return {false, "plugin exports no memory or forge_alloc", false};
        }
        GuestMemory mem(store_.context(), guest_);
        try {
            // Two strings at once: never the scratch block.
            const auto [job_ptr, job_len] = mem.give_allocated(job);
            const auto [input_ptr, input_len] = mem.give_allocated(input);
            auto r = run_->call(store_, {static_cast<int32_t>(job_ptr), static_cast<int32_t>(job_len),
                                         static_cast<int32_t>(input_ptr), static_cast<int32_t>(input_len)});
            if (!r) {
                return {false, r.err().message(), false}; // trapped: a fresh instance next time
            }
            if (r.ok() != 0) {
                return {false, guest_.error.empty() ? "unknown error" : guest_.error, true};
            }
            return {true, std::move(guest_.result), true};
        } catch (Trap& trap) {
            return {false, trap.message(), false};
        }
    }

private:
    wasm_engine& engine_;
    Store store_;
    Guest guest_;
    std::optional<Instance> instance_;
    std::optional<TypedFunc<std::tuple<int32_t, int32_t, int32_t, int32_t>, int32_t>> run_;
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
    engine_.arm(store_.context());
    const running run(depth_);
    auto result = it->second->call(store_, {});
    if (!result) {
        throw plugin_error(result.err().message());
    }
    return result.ok();
}

int32_t wasm_plugin::deliver(int32_t event, std::span<const forge_value> args)
{
    if (!on_event_ || busy()) {
        return 0;
    }
    guest_.error.clear();
    engine_.arm(store_.context());
    const running run(depth_);
    try {
        GuestMemory mem(store_.context(), guest_);
        const auto [ptr, len] = give_values(mem, args);
        auto result = on_event_->call(
            store_, {event, static_cast<int32_t>(ptr), static_cast<int32_t>(len), static_cast<int32_t>(args.size())});
        if (!result) {
            throw plugin_error(result.err().message());
        }
        if (result.ok() == INT32_MIN) {
            log(host_.log(), log_level::error, "Plugin {}: event failed: {}", name(),
                guest_.error.empty() ? "unknown error" : guest_.error);
            return 0;
        }
        return result.ok();
    } catch (Trap& trap) {
        log(host_.log(), log_level::error, "Plugin {}: event: {}", name(), trap.message());
    } catch (const std::exception& e) {
        log(host_.log(), log_level::error, "Plugin {}: event: {}", name(), e.what());
    }
    return 0;
}

} // namespace forge::detail
