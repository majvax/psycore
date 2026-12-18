#include <forge/runtime.hpp>
#include <forge/version.hpp>

#include "kernel/log_util.hpp"

#if FORGE_WITH_WASM
#include "backends/wasm/backend.hpp"
#endif
#if FORGE_WITH_LUA
#include "backends/lua/backend.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <ranges>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <utility>

namespace forge {

namespace {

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

// Backend types: [a-z0-9_]{1,32}.
bool valid_backend_type(std::string_view type)
{
    return !type.empty() && type.size() <= 32 && std::ranges::all_of(type, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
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

std::span<const uint8_t> as_bytes(std::string_view text)
{
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

} // namespace

// The runtime, whatever the plugins' languages: the plugins, their workers,
// and the backends that load them.
struct Runtime::impl final : plugin_host {
    explicit impl(Config c)
        : cfg(std::move(c))
        , log_(cfg.log ? cfg.log : stderr_sink(log_level::warn))
        , events_(log_, cfg.limits)
        , registry_(events_, log_)
    {
#if FORGE_WITH_WASM
        add(detail::make_wasm_backend(cfg));
#endif
#if FORGE_WITH_LUA
        add(detail::make_lua_backend());
#endif
    }

    ~impl() override
    {
        stop_workers();
        for (auto& p : plugins) {
            events_.forget(p.instance.get());
        }
        while (!plugins.empty()) {
            plugins.pop_back(); // reverse load order
        }
    }

    // ------------------------------------------------------------ plugin_host

    const Registry& registry() const override { return registry_; }
    Events& events() override { return events_; }
    const forge::Config& config() const override { return cfg; }
    const log_sink& log() const override { return log_; }

    int64_t spawn(plugin& p, std::string task_name, std::string args) override
    {
        if (worker_count() == 0) {
            throw plugin_error("plugin workers are disabled (Config::worker_threads = 0)");
        }
        if (!valid_hook(task_name)) {
            throw plugin_error(std::format("invalid task name '{}'", task_name));
        }
        if (args.size() > cfg.limits.max_string_bytes) {
            throw plugin_error(std::format("task {}: arguments of {} bytes exceed the limit ({})", task_name,
                                           args.size(), cfg.limits.max_string_bytes));
        }
        const int64_t id = next_task++;
        {
            const std::scoped_lock lock(tasks_mutex);
            if (tasks.size() >= max_pending_tasks) {
                throw plugin_error(std::format("task {}: {} tasks are waiting already", task_name, tasks.size()));
            }
            tasks.push_back({&p, id, std::move(task_name), std::move(args)});
        }
        start_workers(); // on first use: plugins that never spawn cost no thread
        tasks_ready.notify_one();
        return id;
    }

    // ------------------------------------------------------------ backends

    void add(std::unique_ptr<backend> b)
    {
        if (!b) {
            throw plugin_error("add_backend: no backend");
        }
        if (!valid_backend_type(b->type())) {
            throw plugin_error(std::format("add_backend: invalid backend type '{}'", b->type()));
        }
        for (const auto& other : backends) {
            if (other->type() == b->type()) {
                throw plugin_error(std::format("add_backend: there is already a {} backend", b->type()));
            }
            if (!b->extension().empty() && other->extension() == b->extension()) {
                throw plugin_error(std::format("add_backend: {} files are already loaded by the {} backend",
                                               b->extension(), other->type()));
            }
        }
        backends.push_back(std::move(b));
    }

    [[nodiscard]] backend* backend_of_type(std::string_view type) const
    {
        auto it = std::ranges::find_if(backends, [&](const auto& b) { return b->type() == type; });
        return it == backends.end() ? nullptr : it->get();
    }

    [[nodiscard]] backend* backend_of_extension(std::string_view extension) const
    {
        auto it = std::ranges::find_if(backends, [&](const auto& b) { return b->extension() == extension; });
        return it == backends.end() ? nullptr : it->get();
    }

    [[nodiscard]] std::string extensions() const
    {
        std::string out;
        for (const auto& b : backends) {
            out += std::format("{}{}", out.empty() ? "" : " or ", b->extension());
        }
        return out;
    }

    // ------------------------------------------------------------ plugins

    struct entry {
        std::unique_ptr<plugin> instance;
        std::filesystem::path source; // the file it was loaded from, if any
    };

    // Checks shared by every kind of plugin, then the backend's load (which may throw).
    void load(backend& b, std::string_view name, std::span<const uint8_t> bytes, std::filesystem::path source = {})
    {
        if (!valid_plugin_name(name)) {
            throw plugin_error(std::format("invalid plugin name '{}'", name));
        }
        if (find(name) != nullptr) {
            throw plugin_error(std::format("a plugin named {} is already loaded", name));
        }
        if (bytes.size() > cfg.limits.max_module_bytes) {
            throw plugin_error(std::format("plugin {} is {} bytes, more than the limit ({})", name, bytes.size(),
                                           cfg.limits.max_module_bytes));
        }
        registry_.seal();
        try {
            plugins.push_back({b.load(*this, std::string(name), bytes), std::move(source)});
        } catch (const std::exception& e) {
            throw plugin_error(std::format("cannot load plugin {}: {}", name, e.what()));
        }
        detail::log(log_, log_level::info, "Loaded plugin {} ({})", name, b.type());
    }

    void load(std::string_view type, std::string_view name, std::span<const uint8_t> bytes)
    {
        backend* b = backend_of_type(type);
        if (b == nullptr) {
            throw plugin_error(std::format("cannot load plugin {}: this runtime has no {} backend", name, type));
        }
        load(*b, name, bytes);
    }

    void load_file(const std::filesystem::path& path)
    {
        backend* b = backend_of_extension(path.extension().string());
        if (b == nullptr) {
            throw plugin_error(std::format("cannot load {}: plugins are {} files", path.string(), extensions()));
        }
        const auto bytes = read_file(path, cfg.limits.max_module_bytes);
        load(*b, path.stem().string(), bytes, path);
    }

    [[nodiscard]] auto find_entry(std::string_view name)
    {
        return std::ranges::find_if(plugins, [&](const entry& e) { return e.instance->name() == name; });
    }

    [[nodiscard]] plugin* find(std::string_view name)
    {
        auto it = find_entry(name);
        return it == plugins.end() ? nullptr : it->instance.get();
    }

    [[nodiscard]] plugin& get(std::string_view name)
    {
        plugin* p = find(name);
        if (p == nullptr) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        return *p;
    }

    // Calls a hook, logging failures; true on success (or no such hook).
    bool invoke(plugin& p, std::string_view hook)
    {
        try {
            if (auto result = p.call(hook); result && *result != 0) {
                detail::log(log_, log_level::error, "Plugin {}: {} failed: {}", p.name(), hook,
                            p.last_error().empty() ? "unknown error" : p.last_error());
                return false;
            }
            return true;
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Plugin {}: {}: {}", p.name(), hook, e.what());
            return false;
        }
    }

    // Removes plugin `name`, calling on_unload first if started. Returns the
    // file it came from, if any.
    std::filesystem::path unload(std::string_view name)
    {
        auto it = find_entry(name);
        if (it == plugins.end()) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        plugin* p = it->instance.get();
        if (p->busy()) {
            throw plugin_error(std::format("cannot unload plugin {} while it is running", name));
        }
        if (started) {
            invoke(*p, "on_unload");
        }
        // Workers may hold an instance of it, or be running one of its tasks:
        // stop them (they finish their current task), drop its pending tasks,
        // and start them again for the other plugins'.
        stop_workers();
        {
            const std::scoped_lock lock(tasks_mutex);
            std::erase_if(tasks, [&](const task& t) { return t.owner == p; });
        }
        events_.forget(p);
        {
            const std::scoped_lock lock(done_mutex);
            std::erase_if(done, [&](const finished& f) { return f.owner == p; });
        }
        std::filesystem::path source = std::move(it->source);
        plugins.erase(it);
        if (!tasks.empty()) {
            start_workers();
        }
        detail::log(log_, log_level::info, "Unloaded plugin {}", name);
        return source;
    }

    // ------------------------------------------------------------ workers

    // Most tasks waiting for a worker: beyond, spawn fails (a plugin spawning
    // in a loop cannot exhaust the host's memory).
    static constexpr size_t max_pending_tasks = size_t{64} * 1024;

    struct task {
        plugin* owner = nullptr;
        int64_t id = 0;
        std::string name, args;
    };

    // A task's outcome, waiting for the main thread.
    struct finished {
        plugin* owner = nullptr;
        int64_t id = 0;
        task_outcome outcome;
    };

    [[nodiscard]] unsigned worker_count() const
    {
        return cfg.worker_threads.value_or(std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1);
    }

    void start_workers()
    {
        const std::scoped_lock lock(workers_mutex);
        if (!workers.empty()) {
            return;
        }
        for (unsigned i = 0; i < worker_count(); ++i) {
            workers.emplace_back([this](const std::stop_token& stop) { work(stop); });
        }
    }

    // Joins the workers: they finish their current task, and drop the
    // plugin instances they hold.
    void stop_workers()
    {
        std::vector<std::jthread> stopping;
        {
            const std::scoped_lock lock(workers_mutex);
            stopping.swap(workers);
        }
        for (auto& w : stopping) {
            w.request_stop();
        }
        tasks_ready.notify_all();
        stopping.clear();
    }

    void work(const std::stop_token& stop)
    {
        // This thread's instances, one per plugin, kept for its next tasks.
        std::unordered_map<plugin*, std::unique_ptr<plugin_worker>> instances;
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
            task_outcome outcome;
            try {
                auto& w = instances[t.owner];
                if (!w) {
                    w = t.owner->make_worker();
                }
                outcome = w->run(t.name, t.args);
                if (!outcome.reusable) {
                    instances.erase(t.owner); // after a trap, a fresh instance
                }
            } catch (const std::exception& e) {
                outcome = {false, FORGE_ERROR_FAILED, e.what(), false};
                instances.erase(t.owner);
            }
            if (!outcome.ok && outcome.code == 0) {
                outcome.code = FORGE_ERROR_FAILED;
            }
            {
                const std::scoped_lock lock(done_mutex);
                done.push_back({t.owner, t.id, std::move(outcome)});
            }
            events_.wake();
        }
    }

    // Hands finished tasks to their plugins: those running now (a service
    // they called pumps) get theirs at the next pump.
    void complete_tasks()
    {
        std::vector<finished> ready;
        {
            const std::scoped_lock lock(done_mutex);
            ready.swap(done);
        }
        std::vector<finished> later;
        for (finished& f : ready) {
            // A plugin unloaded meanwhile (by a hook of another) is gone.
            if (std::ranges::find_if(plugins, [&](const entry& e) { return e.instance.get() == f.owner; })
                == plugins.end()) {
                continue;
            }
            if (f.owner->busy()) {
                later.push_back(std::move(f));
                continue;
            }
            try {
                f.owner->complete(f.id, std::move(f.outcome));
            } catch (const std::exception& e) {
                detail::log(log_, log_level::error, "Plugin {}: task {}: {}", f.owner->name(), f.id, e.what());
            }
        }
        if (!later.empty()) {
            const std::scoped_lock lock(done_mutex);
            done.insert(done.begin(), std::make_move_iterator(later.begin()), std::make_move_iterator(later.end()));
        }
    }

    // Posted events, then finished tasks. Main thread.
    void pump()
    {
        events_.pump();
        complete_tasks();
    }

    // ------------------------------------------------------------ state

    // Destroyed in reverse: workers, plugins, the backends that made them,
    // the registry (the libraries' services), events (libraries may post
    // until unloaded).
    forge::Config cfg;
    log_sink log_;
    Events events_;
    Registry registry_;
    std::vector<std::unique_ptr<backend>> backends;
    std::vector<entry> plugins;
    bool started = false;

    std::mutex tasks_mutex;
    std::condition_variable_any tasks_ready;
    std::deque<task> tasks;
    std::atomic<int64_t> next_task{1};
    std::mutex done_mutex;
    std::vector<finished> done;
    std::mutex workers_mutex;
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

void Runtime::add_backend(std::unique_ptr<backend> b)
{
    impl_->add(std::move(b));
}

bool Runtime::supports(std::string_view type) const
{
    return impl_->backend_of_type(type) != nullptr;
}

std::vector<std::string> Runtime::backend_types() const
{
    std::vector<std::string> out;
    out.reserve(impl_->backends.size());
    for (const auto& b : impl_->backends) {
        out.emplace_back(b->type());
    }
    return out;
}

void Runtime::load_plugin(const std::filesystem::path& path)
{
    impl_->load_file(path);
}

void Runtime::load_plugin(std::string_view type, std::string_view name, std::span<const uint8_t> bytes)
{
    impl_->load(type, name, bytes);
}

void Runtime::load_plugin(std::string_view type, std::string_view name, std::string_view source)
{
    impl_->load(type, name, as_bytes(source));
}

size_t Runtime::load_plugins(const std::filesystem::path& dir, const std::function<bool(std::string_view)>& filter)
{
    std::vector<std::filesystem::path> paths;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && impl_->backend_of_extension(entry.path().extension().string()) != nullptr) {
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
            impl_->load_file(path);
            ++loaded;
        } catch (const std::exception& e) {
            detail::log(impl_->log_, log_level::error, "{}", e.what());
        }
    }
    return loaded;
}

void Runtime::unload_plugin(std::string_view name)
{
    impl_->unload(name);
}

void Runtime::reload_plugin(std::string_view name)
{
    {
        auto it = impl_->find_entry(name);
        if (it == impl_->plugins.end()) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        if (it->source.empty()) {
            throw plugin_error(std::format("cannot reload plugin {}: it was not loaded from a file", name));
        }
    }
    const std::filesystem::path source = impl_->unload(name);
    impl_->load_file(source);
    if (impl_->started) {
        impl_->invoke(impl_->get(name), "on_load");
        impl_->pump();
    }
}

void Runtime::start()
{
    for (auto& p : impl_->plugins) {
        impl_->invoke(*p.instance, "on_load");
        impl_->pump();
    }
    impl_->started = true;
}

void Runtime::stop()
{
    if (!impl_->started) {
        return;
    }
    impl_->started = false;
    for (auto& p : std::views::reverse(impl_->plugins)) {
        impl_->invoke(*p.instance, "on_unload");
    }
}

size_t Runtime::broadcast(std::string_view hook)
{
    size_t failed = 0;
    // By index: a hook may not unload plugins (they are running), but keep
    // this robust to the vector changing anyway.
    for (size_t i = 0; i < impl_->plugins.size(); ++i) {
        if (!impl_->invoke(*impl_->plugins[i].instance, hook)) {
            ++failed;
        }
        impl_->pump();
    }
    return failed;
}

std::optional<int32_t> Runtime::call(std::string_view plugin, std::string_view hook)
{
    return impl_->get(plugin).call(hook);
}

void Runtime::pump()
{
    impl_->pump();
}

std::vector<std::string> Runtime::plugins() const
{
    std::vector<std::string> names;
    names.reserve(impl_->plugins.size());
    for (const auto& p : impl_->plugins) {
        names.push_back(p.instance->name());
    }
    return names;
}

bool Runtime::has_plugin(std::string_view name) const
{
    return impl_->find(name) != nullptr;
}

std::string_view Runtime::plugin_type(std::string_view name) const
{
    return impl_->get(name).type();
}

} // namespace forge
