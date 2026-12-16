#include <forge/runtime.hpp>

#include "log_util.hpp"
#include "plugin.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <ranges>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <utility>

using namespace wasmtime;

namespace forge {

namespace {

constexpr std::chrono::milliseconds epoch_tick{10};

// Plugin names end up in logs, in calls (forge_call::caller) and in cache file
// names: [A-Za-z0-9_.-], at most 128 bytes, not starting with a dot.
bool valid_plugin_name(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '.') {
        return false;
    }
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'
               || c == '.';
    });
}

std::vector<uint8_t> read_file(const std::filesystem::path& path, size_t max_bytes)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        throw plugin_error(std::format("cannot read {}: {}", path.string(), ec.message()));
    }
    if (size > max_bytes) {
        throw plugin_error(std::format("{} is {} bytes, more than the limit ({})", path.string(), size, max_bytes));
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw plugin_error(std::format("cannot open {}", path.string()));
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw plugin_error(std::format("cannot read {}", path.string()));
    }
    return bytes;
}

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

} // namespace

struct Runtime::impl final : detail::host {
    explicit impl(Config c)
        : cfg(std::move(c))
        , log_(cfg.log ? cfg.log : stderr_sink(log_level::warn))
        , events_(log_)
        , registry_(events_.abi(), log_)
        , engine_(make_engine(cfg))
        , worker_event(events_.intern("forge.worker"))
    {
        if (cfg.limits.call_timeout) {
            const auto ticks = (*cfg.limits.call_timeout + epoch_tick - std::chrono::milliseconds(1)) / epoch_tick;
            deadline_ticks = static_cast<uint64_t>(std::max<int64_t>(1, ticks));
            ticker = std::jthread([this](const std::stop_token& stop) {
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

    ~impl() override
    {
        for (auto& w : workers) {
            w.request_stop();
        }
        tasks_ready.notify_all();
        workers.clear(); // joined: no worker uses a plugin any more
        for (auto& plugin : plugins) {
            events_.forget(plugin.get());
        }
        while (!plugins.empty()) {
            plugins.pop_back(); // reverse load order
        }
    }

    // ------------------------------------------------------------ detail::host

    Engine& engine() override { return engine_; }
    const Registry& registry() const override { return registry_; }
    Events& events() override { return events_; }
    const forge::Config& config() const override { return cfg; }
    const log_sink& log() const override { return log_; }

    void arm(Store::Context cx) const override
    {
        if (cfg.limits.fuel_per_call) {
            static_cast<void>(cx.set_fuel(*cfg.limits.fuel_per_call));
        }
        if (cfg.limits.call_timeout) {
            cx.set_epoch_deadline(deadline_ticks);
        }
    }

    void limit(Store& store) const override
    {
        const Limits& l = cfg.limits;
        store.limiter(static_cast<int64_t>(l.max_memory_bytes), static_cast<int64_t>(l.max_table_elements),
                      /*instances*/ 1, /*tables*/ 8, /*memories*/ 1);
    }

    int64_t spawn(detail::Plugin& plugin, std::string job, std::string input) override
    {
        const unsigned threads =
            cfg.worker_threads.value_or(std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1);
        if (threads == 0) {
            throw std::runtime_error("plugin workers are disabled (Config::worker_threads = 0)");
        }
        {
            const std::scoped_lock lock(tasks_mutex);
            if (workers.empty()) {
                // Started on first use: plugins that never spawn cost no thread.
                for (unsigned i = 0; i < threads; ++i) {
                    workers.emplace_back([this](const std::stop_token& stop) { work(stop); });
                }
            }
        }
        const int64_t id = next_task++;
        {
            const std::scoped_lock lock(tasks_mutex);
            tasks.push_back({&plugin, id, std::move(job), std::move(input)});
        }
        tasks_ready.notify_one();
        return id;
    }

    // ------------------------------------------------------------ plugins

    // The plugin compiled to native code: from the cache when it was compiled
    // before (same bytes; a cache from another wasmtime version or machine
    // fails to load and is replaced).
    Module compile(const std::string& name, std::span<const uint8_t> wasm)
    {
        auto bytes = Span<uint8_t>(const_cast<uint8_t*>(wasm.data()), wasm.size());
        if (cfg.code_cache.empty()) {
            auto module = Module::compile(engine_, bytes);
            if (!module) {
                throw plugin_error(module.err().message());
            }
            return module.ok();
        }

        std::error_code ec;
        const std::filesystem::path& dir = cfg.code_cache;
        const std::filesystem::path cached = dir / std::format("{}-{:016x}.cwasm", name, fnv1a(wasm));
        if (std::filesystem::is_regular_file(cached, ec)) {
            if (auto module = Module::deserialize_file(engine_, cached.string())) {
                return module.ok();
            }
            detail::log(log_, log_level::debug, "Plugin {}: cached code unusable, compiling again", name);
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

    void load(std::string_view name, std::span<const uint8_t> wasm)
    {
        if (!valid_plugin_name(name)) {
            throw plugin_error(std::format("invalid plugin name '{}'", name));
        }
        if (find(name) != nullptr) {
            throw plugin_error(std::format("a plugin named {} is already loaded", name));
        }
        if (wasm.size() > cfg.limits.max_module_bytes) {
            throw plugin_error(std::format("plugin {} is {} bytes, more than the limit ({})", name, wasm.size(),
                                           cfg.limits.max_module_bytes));
        }
        registry_.seal();
        const std::string n(name);
        try {
            plugins.push_back(std::make_unique<detail::Plugin>(*this, n, compile(n, wasm)));
        } catch (const plugin_error& e) {
            throw plugin_error(std::format("cannot load plugin {}: {}", name, e.what()));
        } catch (const std::exception& e) {
            throw plugin_error(std::format("cannot load plugin {}: {}", name, e.what()));
        }
        detail::log(log_, log_level::info, "Loaded plugin {}", name);
    }

    [[nodiscard]] detail::Plugin* find(std::string_view name) const
    {
        auto it = std::ranges::find_if(plugins, [&](const auto& p) { return p->name() == name; });
        return it == plugins.end() ? nullptr : it->get();
    }

    // Calls a hook, logging failures; true on success (or no such hook).
    bool invoke(detail::Plugin& plugin, std::string_view hook)
    {
        try {
            if (auto result = plugin.call(hook); result && *result != 0) {
                detail::log(log_, log_level::error, "Plugin {}: forge_{} failed: {}", plugin.name(), hook,
                            plugin.last_error().empty() ? "unknown error" : plugin.last_error());
                return false;
            }
            return true;
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Plugin {}: forge_{}: {}", plugin.name(), hook, e.what());
            return false;
        }
    }

    // ------------------------------------------------------------ workers

    struct task {
        detail::Plugin* plugin = nullptr;
        int64_t id = 0;
        std::string job, input;
    };

    void work(const std::stop_token& stop)
    {
        // This thread's instances, one per plugin, kept for its next tasks.
        std::unordered_map<detail::Plugin*, std::unique_ptr<detail::Plugin::worker_instance>> instances;
        for (;;) {
            task t;
            {
                std::unique_lock lock(tasks_mutex);
                if (!tasks_ready.wait(lock, stop, [&] { return !tasks.empty(); })) {
                    return;
                }
                t = std::move(tasks.front());
                tasks.pop_front();
            }
            bool ok = false;
            std::string output;
            try {
                auto& w = instances[t.plugin];
                if (!w) {
                    w = t.plugin->make_worker();
                }
                w->guest.error.clear();
                w->guest.result.clear();
                arm(w->store.context());
                auto run = [&]() -> std::optional<std::string> {
                    // Two strings: never the scratch block.
                    auto give = [&](std::string_view s) -> std::pair<int32_t, int32_t> {
                        if (s.empty()) {
                            return {0, 0};
                        }
                        auto ptr = w->guest.alloc->call(w->store, {static_cast<int32_t>(s.size())});
                        if (!ptr) {
                            throw plugin_error(ptr.err().message());
                        }
                        auto data = w->guest.memory->data(w->store.context());
                        const auto at = static_cast<uint32_t>(ptr.ok());
                        if (uint64_t{at} + s.size() > data.size()) {
                            throw plugin_error("forge_alloc returned memory out of bounds");
                        }
                        std::copy(s.begin(), s.end(), data.data() + at);
                        return {ptr.ok(), static_cast<int32_t>(s.size())};
                    };
                    if (!w->guest.alloc || !w->guest.memory) {
                        throw plugin_error("plugin exports no memory or forge_alloc");
                    }
                    const auto [job, job_len] = give(t.job);
                    const auto [input, input_len] = give(t.input);
                    auto r = w->run->call(w->store, {job, job_len, input, input_len});
                    if (!r) {
                        return r.err().message();
                    }
                    if (r.ok() != 0) {
                        output = w->guest.error.empty() ? "unknown error" : w->guest.error;
                        return std::nullopt;
                    }
                    ok = true;
                    output = std::move(w->guest.result);
                    return std::nullopt;
                };
                if (auto trap = run()) {
                    output = std::move(*trap);
                    instances.erase(t.plugin); // after a trap, a fresh instance
                }
            } catch (const std::exception& e) {
                output = e.what();
                instances.erase(t.plugin);
            }
            const forge_value values[] = {
                to_abi(t.id),
                to_abi(std::string_view(t.job)),
                to_abi(ok),
                to_abi(std::string_view(output)),
            };
            events_.post_to(t.plugin, worker_event, values);
        }
    }

    // ------------------------------------------------------------ state

    // Destroyed in reverse: workers, ticker, plugins, engine, registry (the
    // libraries' services), events (libraries may post until unloaded).
    forge::Config cfg;
    log_sink log_;
    Events events_;
    Registry registry_;
    Engine engine_;
    int32_t worker_event;
    uint64_t deadline_ticks = 0;
    std::vector<std::unique_ptr<detail::Plugin>> plugins;
    bool started = false;

    std::mutex tasks_mutex;
    std::condition_variable_any tasks_ready;
    std::deque<task> tasks;
    std::atomic<int64_t> next_task{1};
    std::jthread ticker;
    std::vector<std::jthread> workers; // last: stopped first
};

// ---------------------------------------------------------------- Runtime

Runtime::Runtime(Config config) : impl_(std::make_unique<impl>(std::move(config)))
{
}

Runtime::~Runtime() = default;

Registry& Runtime::registry()
{
    return impl_->registry_;
}

Events& Runtime::events()
{
    return impl_->events_;
}

const Config& Runtime::config() const
{
    return impl_->cfg;
}

void Runtime::load_plugin(const std::filesystem::path& path)
{
    const auto bytes = read_file(path, impl_->cfg.limits.max_module_bytes);
    impl_->load(path.stem().string(), bytes);
}

void Runtime::load_plugin(std::string_view name, std::span<const uint8_t> wasm)
{
    impl_->load(name, wasm);
}

size_t Runtime::load_plugins(const std::filesystem::path& dir, const std::function<bool(std::string_view)>& filter)
{
    std::vector<std::filesystem::path> paths;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".wasm") {
            paths.push_back(entry.path());
        }
    }
    if (ec) {
        detail::log(impl_->log_, log_level::error, "Cannot list plugins in {}: {}", dir.string(), ec.message());
        return 0;
    }
    std::ranges::sort(paths); // the same load order (and event order) every run
    size_t loaded = 0;
    for (const auto& path : paths) {
        const std::string name = path.stem().string();
        if (filter && !filter(name)) {
            detail::log(impl_->log_, log_level::info, "Plugin {} is turned off", name);
            continue;
        }
        try {
            load_plugin(path);
            ++loaded;
        } catch (const std::exception& e) {
            detail::log(impl_->log_, log_level::error, "{}", e.what());
        }
    }
    return loaded;
}

void Runtime::start()
{
    for (auto& plugin : impl_->plugins) {
        impl_->invoke(*plugin, "on_load");
        impl_->events_.pump();
    }
    impl_->started = true;
}

void Runtime::stop()
{
    if (!impl_->started) {
        return;
    }
    impl_->started = false;
    for (auto& plugin : std::views::reverse(impl_->plugins)) {
        impl_->invoke(*plugin, "on_unload");
    }
}

size_t Runtime::broadcast(std::string_view hook)
{
    size_t failed = 0;
    for (auto& plugin : impl_->plugins) {
        if (!impl_->invoke(*plugin, hook)) {
            ++failed;
        }
        impl_->events_.pump();
    }
    return failed;
}

std::optional<int32_t> Runtime::call(std::string_view plugin, std::string_view hook)
{
    detail::Plugin* p = impl_->find(plugin);
    if (p == nullptr) {
        throw plugin_error(std::format("no plugin named {}", plugin));
    }
    return p->call(hook);
}

void Runtime::pump()
{
    impl_->events_.pump();
}

std::vector<std::string> Runtime::plugins() const
{
    std::vector<std::string> names;
    names.reserve(impl_->plugins.size());
    for (const auto& p : impl_->plugins) {
        names.push_back(p->name());
    }
    return names;
}

bool Runtime::has_plugin(std::string_view name) const
{
    return impl_->find(name) != nullptr;
}

} // namespace forge
