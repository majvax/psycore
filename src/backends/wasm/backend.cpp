#include "backends/wasm/backend.hpp"

#include <forge/runtime.hpp>

#include "backends/wasm/plugin.hpp"
#include "kernel/log_util.hpp"

#include <wasmtime.hh>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <thread>

using namespace wasmtime; // NOLINT(google-build-using-namespace)

namespace forge::detail {

namespace {

// How often the epoch advances: the resolution of Limits::call_timeout.
constexpr std::chrono::milliseconds epoch_tick{10};

uint64_t fnv1a(std::span<const uint8_t> bytes)
{
    uint64_t h = 14695981039346656037ull;
    for (uint8_t c : bytes) {
        h = (h ^ c) * 1099511628211ull;
    }
    return h;
}

Engine make_engine(const forge::Config& config)
{
    wasmtime::Config wc;
    wc.max_wasm_stack(config.limits.max_stack_bytes);
    wc.consume_fuel(config.limits.fuel_per_call.has_value());
    wc.epoch_interruption(config.limits.call_timeout.has_value());
    // Only the core proposals plugins need: less code reachable from a plugin.
#ifdef WASMTIME_FEATURE_THREADS
    wc.wasm_threads(false); // shared memory across plugin instances: never
#endif
#ifdef WASMTIME_FEATURE_GC
    wc.wasm_gc(false);
    wc.wasm_function_references(false);
#endif
    wc.wasm_memory64(false);
    wc.wasm_multi_memory(false);
    return Engine(std::move(wc));
}

class wasm_backend final
    : public backend
    , public wasm_engine {
public:
    explicit wasm_backend(const forge::Config& config) : cfg_(config), engine_(make_engine(config))
    {
        if (cfg_.limits.call_timeout) {
            ticker_ = std::jthread([this](const std::stop_token& stop) {
                std::mutex m;
                std::condition_variable_any cv;
                std::unique_lock lock(m);
                while (!cv.wait_for(lock, stop, epoch_tick, [] { return false; })) {
                    if (stop.stop_requested()) {
                        return;
                    }
                    engine_.increment_epoch();
                }
            });
        }
    }

    // ------------------------------------------------------------ backend

    [[nodiscard]] std::string_view type() const override { return "wasm"; }
    [[nodiscard]] std::string_view extension() const override { return ".wasm"; }

    std::unique_ptr<plugin> load(plugin_host& h, plugin_spec spec, std::span<const uint8_t> bytes) override
    {
        const Module module = compile(h, spec.id, bytes);
        return std::make_unique<wasm_plugin>(h, *this, std::move(spec), module);
    }

    // ------------------------------------------------------------ wasm_engine

    Engine& engine() override { return engine_; }

    // Fuel and timeouts are on in the engine only if the host's limits have
    // them: a plugin's (lower) limits never turn them on.
    void arm(Store::Context cx, const Limits& limits, Guest& guest) const override
    {
        if (cfg_.limits.fuel_per_call && limits.fuel_per_call) {
            static_cast<void>(cx.set_fuel(*limits.fuel_per_call));
        }
        guest.deadline.reset();
        if (cfg_.limits.call_timeout && limits.call_timeout) {
            cx.set_epoch_deadline(ticks(*limits.call_timeout));
            guest.deadline = std::chrono::steady_clock::now() + *limits.call_timeout;
        }
    }

    void resume(Store::Context cx, Guest& guest, std::chrono::steady_clock::duration paused) const override
    {
        if (!guest.deadline) {
            return;
        }
        *guest.deadline += paused;
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(*guest.deadline - std::chrono::steady_clock::now());
        cx.set_epoch_deadline(ticks(std::max(left, std::chrono::milliseconds(1))));
    }

    void limit(Store& store, const Limits& l) const override
    {
        store.limiter(static_cast<int64_t>(l.max_memory_bytes), static_cast<int64_t>(l.max_table_elements),
                      /*instances*/ 1, /*tables*/ 8, /*memories*/ 1);
    }

private:
    // The plugin compiled to native code: from the cache when it was compiled
    // before (same bytes; a cache from another wasmtime version or machine
    // fails to load and is replaced).
    Module compile(const plugin_host& h, const std::string& name, std::span<const uint8_t> wasm)
    {
        auto bytes = Span<uint8_t>(const_cast<uint8_t*>(wasm.data()), wasm.size());
        if (cfg_.code_cache.empty()) {
            auto module = Module::compile(engine_, bytes);
            if (!module) {
                throw plugin_error(module.err().message());
            }
            return module.ok();
        }

        std::error_code ec;
        const std::filesystem::path& dir = cfg_.code_cache;
        const std::filesystem::path cached = dir / std::format("{}-{:016x}.cwasm", name, fnv1a(wasm));
        if (std::filesystem::is_regular_file(cached, ec)) {
            if (auto module = Module::deserialize_file(engine_, cached.string())) {
                return module.ok();
            }
            log(h.log(), log_level::debug, "Plugin {}: cached code unusable, compiling again", name);
        }
        auto compiled = Module::compile(engine_, bytes);
        if (!compiled) {
            throw plugin_error(compiled.err().message());
        }
        Module module = compiled.ok();
        if (auto serialized = module.serialize()) {
            std::filesystem::create_directories(dir, ec);
            // The previous builds of this plugin go.
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                const std::string file = entry.path().filename().string();
                if (file.starts_with(name + "-") && file.size() == name.size() + 1 + 16 + 6) {
                    std::filesystem::remove(entry.path(), ec);
                }
            }
            const std::filesystem::path partial = cached.string() + ".partial";
            if (std::ofstream out(partial, std::ios::binary); out) {
                const auto& b = serialized.ok();
                out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
            }
            std::filesystem::rename(partial, cached, ec);
        }
        return module;
    }

    // Epoch ticks in `timeout`, rounded up.
    static uint64_t ticks(std::chrono::milliseconds timeout)
    {
        const auto n = (timeout + epoch_tick - std::chrono::milliseconds(1)) / epoch_tick;
        return static_cast<uint64_t>(std::max<int64_t>(1, n));
    }

    const forge::Config& cfg_;
    Engine engine_;
    std::jthread ticker_; // last: stopped first
};

} // namespace

std::unique_ptr<backend> make_wasm_backend(const Config& config)
{
    return std::make_unique<wasm_backend>(config);
}

} // namespace forge::detail
