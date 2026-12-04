#include "plugin_host.hpp"

#include <bit>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <print>
#include <stdexcept>

using namespace wasmtime;

namespace forge {

namespace {

std::vector<uint8_t> read_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open " + path.string());
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Like Result::unwrap(), but throws instead of aborting the process.
template <class T, class E>
T expect(Result<T, E> r)
{
    if (!r) throw std::runtime_error(r.err().message());
    return r.ok();
}

// Bounds-checked access to the calling plugin's linear memory.
class GuestMemory {
public:
    explicit GuestMemory(Caller& caller) : caller_(caller)
    {
        auto ext = caller.get_export("memory");
        auto* memory = ext ? std::get_if<Memory>(&*ext) : nullptr;
        if (!memory) throw Trap("plugin does not export its memory");
        memory_ = *memory;
    }

    // Re-fetch after anything that can grow memory (calling into the guest).
    std::span<uint8_t> bytes(uint32_t ptr, uint64_t len)
    {
        auto data = memory_->data(caller_.context());
        if (ptr + len > data.size()) throw Trap("out of bounds memory access");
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

    // Copies `s` into a buffer allocated by the guest; returns {ptr, len}.
    std::pair<uint32_t, uint32_t> give(std::string_view s)
    {
        if (s.empty()) return {0, 0};
        auto ext = caller_.get_export("forge_alloc");
        auto* alloc = ext ? std::get_if<Func>(&*ext) : nullptr;
        if (!alloc) throw Trap("plugin does not export forge_alloc");
        auto len = static_cast<uint32_t>(s.size());
        auto r = alloc->call(caller_.context(), {Val(static_cast<int32_t>(len))});
        if (!r) throw Trap(r.err().message());
        auto ptr = static_cast<uint32_t>(r.ok()[0].i32());
        std::memcpy(bytes(ptr, len).data(), s.data(), len);
        return {ptr, len};
    }

private:
    Caller& caller_;
    std::optional<Memory> memory_;
};

forge_str guest_str(GuestMemory& mem, uint32_t ptr, uint32_t len)
{
    auto b = mem.bytes(ptr, len);
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}

// Variadic arguments: `count` records of {u32 type; u32 pad; u64 bits}.
void read_variadic(GuestMemory& mem, uint32_t ptr, uint32_t count, std::vector<forge_value>& out)
{
    constexpr uint32_t record = 16;
    mem.bytes(ptr, uint64_t{count} * record); // bounds check once
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = ptr + i * record;
        auto type = mem.read<uint32_t>(at);
        auto bits = mem.read<uint64_t>(at + 8);
        forge_value v{static_cast<uint8_t>(type), {}};
        switch (type) {
        case FORGE_TYPE_I32: v.as.i32 = static_cast<int32_t>(bits); break;
        case FORGE_TYPE_I64: v.as.i64 = static_cast<int64_t>(bits); break;
        case FORGE_TYPE_F64: v.as.f64 = std::bit_cast<double>(bits); break;
        case FORGE_TYPE_BOOL: v.as.b = bits != 0; break;
        case FORGE_TYPE_STR: v.as.str = guest_str(mem, static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)); break;
        default: throw Trap(std::format("invalid variadic argument type {}", type));
        }
        out.push_back(v);
    }
}

FuncType lower(const Signature& sig)
{
    std::vector<ValType> params;
    for (uint8_t t : sig.params) {
        switch (t) {
        case FORGE_TYPE_I64: params.push_back(ValType::i64()); break;
        case FORGE_TYPE_F64: params.push_back(ValType::f64()); break;
        case FORGE_TYPE_STR:
        case FORGE_TYPE_ARGS: params.push_back(ValType::i32()); [[fallthrough]];
        default: params.push_back(ValType::i32()); break; // i32, bool
        }
    }
    if (sig.result != FORGE_TYPE_VOID) params.push_back(ValType::i32()); // out pointer
    return FuncType::from_iters(params, std::vector{ValType::i64()});
}

// Host side of one call from a plugin into a library method.
Result<std::monostate, Trap> dispatch(Caller caller, const std::string& plugin, const Service& service,
                                      const Method& method, Span<const Val> in, Span<Val> out) try {
    GuestMemory mem(caller);
    const Signature& sig = method.signature;

    std::vector<forge_value> args;
    size_t i = 0;
    for (uint8_t t : sig.params) {
        forge_value v{t, {}};
        switch (t) {
        case FORGE_TYPE_I32: v.as.i32 = in[i++].i32(); break;
        case FORGE_TYPE_I64: v.as.i64 = in[i++].i64(); break;
        case FORGE_TYPE_F64: v.as.f64 = in[i++].f64(); break;
        case FORGE_TYPE_BOOL: v.as.b = in[i++].i32() != 0; break;
        case FORGE_TYPE_STR: v.as.str = guest_str(mem, in[i].i32(), in[i + 1].i32()); i += 2; break;
        case FORGE_TYPE_ARGS: read_variadic(mem, in[i].i32(), in[i + 1].i32(), args); i += 2; continue;
        }
        args.push_back(v);
    }

    struct State {
        std::string str, error;
        bool failed = false;
    } state;

    forge_call call{
        plugin.c_str(), args.data(), args.size(), {}, &state,
        [](void* ctx, const char* data, size_t len) { static_cast<State*>(ctx)->str.assign(data, len); },
        [](void* ctx, const char* msg, size_t len) {
            auto& s = *static_cast<State*>(ctx);
            s.failed = true;
            s.error.assign(msg, len);
        },
    };
    method.fn(service.instance.get(), &call);

    if (state.failed) {
        if (state.error.empty()) state.error = "unknown error";
        auto [ptr, len] = mem.give(state.error);
        out[0] = Val(static_cast<int64_t>((uint64_t{ptr} << 32) | len));
        return std::monostate();
    }

    if (sig.result != FORGE_TYPE_VOID) {
        auto result = static_cast<uint32_t>(in[i].i32());
        switch (sig.result) {
        case FORGE_TYPE_I32: mem.write(result, call.result.as.i32); break;
        case FORGE_TYPE_I64: mem.write(result, call.result.as.i64); break;
        case FORGE_TYPE_F64: mem.write(result, call.result.as.f64); break;
        case FORGE_TYPE_BOOL: mem.write<int32_t>(result, call.result.as.b); break;
        case FORGE_TYPE_STR: {
            auto [ptr, len] = mem.give(state.str);
            mem.write(result, ptr);
            mem.write(result + 4, len);
            break;
        }
        }
    }
    out[0] = Val(int64_t{0});
    return std::monostate();
} catch (Trap& trap) {
    return std::move(trap);
} catch (const std::exception& e) {
    return Trap(e.what());
}

} // namespace

Plugin::Plugin(Engine& engine, const Registry& registry, const std::filesystem::path& path)
    : name_(path.stem().string()), store_(engine)
{
    auto bytes = read_file(path);
    auto module = expect(Module::compile(engine, Span<uint8_t>(bytes.data(), bytes.size())));

    Linker linker(engine);
    for (const Service& service : registry.services()) {
        for (const Method& method : service.methods) {
            expect(linker.func_new(service.name, method.import_name(), lower(method.signature),
                [this, &service, &method](Caller caller, Span<const Val> in, Span<Val> out) {
                    return dispatch(caller, name_, service, method, in, out);
                }));
        }
    }

    expect(linker.func_wrap("forge", "error", [this](Caller caller, int32_t ptr, int32_t len) -> Result<std::monostate, Trap> {
        try {
            GuestMemory mem(caller);
            error_ = std::string_view(guest_str(mem, ptr, len).data, len);
            return std::monostate();
        } catch (Trap& trap) {
            return std::move(trap);
        }
    }));

    // Fails here if an import is missing or has the wrong signature.
    instance_ = expect(linker.instantiate(store_, module));
}

void Plugin::invoke(std::string_view hook)
{
    std::string symbol = std::format("forge_{}", hook);
    auto ext = instance_->get(store_, symbol);
    if (!ext) return; // hook not implemented
    auto* func = std::get_if<Func>(&*ext);
    if (!func) {
        throw std::runtime_error(symbol + " is not a function");
    }

    error_.clear();
    auto results = expect(func->call(store_, {}));
    if (!results.empty() && results[0].i32() != 0) {
        throw std::runtime_error(std::format("{} failed: {}", symbol, error_.empty() ? "unknown error" : error_));
    }
}

void PluginHost::load_directory(const std::filesystem::path& dir)
{
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".wasm") continue;
        try {
            plugins_.push_back(std::make_unique<Plugin>(engine_, registry_, entry.path()));
            std::println("[Forge] Loaded plugin {}", plugins_.back()->name());
        } catch (const std::exception& e) {
            std::println(stderr, "[Forge] Cannot load plugin {}: {}", entry.path().filename().string(), e.what());
        }
    }
}

void PluginHost::broadcast(std::string_view hook)
{
    for (auto& plugin : plugins_) {
        try {
            plugin->invoke(hook);
        } catch (const std::exception& e) {
            std::println(stderr, "[Forge] Plugin {}: {}", plugin->name(), e.what());
        }
    }
}

} // namespace forge
