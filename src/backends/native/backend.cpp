#include "backends/native/backend.hpp"

#include <forge/native.h>

#include "kernel/log_util.hpp"
#include "kernel/platform/shared_library.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace forge::detail {

namespace {

// ---------------------------------------------------------------- the library

// A plugin's library, loaded from a private copy of its bytes.
class loaded_library {
public:
    // (Not an anonymous memfd opened as /proc/self/fd/N: fd numbers are
    // reused, and the loader takes a path it has seen for the library it
    // already has. Every copy's path is new.)
    loaded_library(std::string_view id, std::span<const uint8_t> bytes)
    {
        dir_ = private_directory();
        const std::filesystem::path file = dir_ / (std::string(id) + std::string(platform::shared_library_extension()));
        {
            std::ofstream out(file, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!out) {
                remove();
                throw plugin_error(std::format("cannot write a copy of it to {}", file.string()));
            }
        }
        try {
            lib_.emplace(file);
        } catch (...) {
            remove();
            throw;
        }
#ifndef _WIN32
        remove(); // mapped: the copy isn't needed any more (Windows keeps it until unloaded)
#endif
    }

    ~loaded_library()
    {
        lib_.reset(); // unloaded before its copy is removed (Windows can't remove a loaded one)
        remove();
    }

    loaded_library(const loaded_library&) = delete;
    loaded_library& operator=(const loaded_library&) = delete;
    loaded_library(loaded_library&&) = delete;
    loaded_library& operator=(loaded_library&&) = delete;

    [[nodiscard]] void* symbol(const char* name) const { return lib_->symbol(name); }

private:
    std::optional<platform::shared_library> lib_;
    std::filesystem::path dir_; // the copy's directory, until it is removed

    // A new directory in the temporary directory, for this user only.
    static std::filesystem::path private_directory()
    {
        std::random_device seed;
        std::mt19937_64 random((static_cast<uint64_t>(seed()) << 32U) ^ seed()
                               ^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
        const std::filesystem::path base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const std::filesystem::path dir = base / std::format("forge-native-{:016x}", random());
            std::error_code ec;
            if (std::filesystem::create_directory(dir, ec)) {
                std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
                                             std::filesystem::perm_options::replace, ec);
                if (ec) {
                    std::filesystem::remove(dir, ec);
                    break;
                }
                return dir;
            }
        }
        throw plugin_error(std::format("cannot make a private directory in {}", base.string()));
    }

    void remove() noexcept
    {
        if (!dir_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir_, ec);
            dir_.clear();
        }
    }
};

// ---------------------------------------------------------------- the plugin

class native_plugin;

// What a forge_plugin_host's ctx points to: the main instance's, or a worker's.
struct host_context {
    native_plugin* plugin = nullptr;
    bool worker = false;
    forge_plugin_host api{};
    call_result last; // the last call's outcome: forge_result points into it
    std::string error; // last_error
    std::string hook_error; // set_error
};

// A method the plugin may call, and its signature in the C ABI's form.
struct linked_method {
    const Service* service = nullptr;
    const Method* method = nullptr;
    std::vector<const char*> names, permissions;
    forge_signature signature{};
};

std::string_view view(const char* data, size_t len)
{
    return data == nullptr ? std::string_view() : std::string_view(data, len);
}

log_level level_of(int32_t level)
{
    switch (level) {
    case FORGE_LOG_TRACE: return log_level::trace;
    case FORGE_LOG_DEBUG: return log_level::debug;
    case FORGE_LOG_INFO: return log_level::info;
    case FORGE_LOG_WARN: return log_level::warn;
    default: return log_level::error;
    }
}

class native_plugin final : public plugin {
public:
    native_plugin(plugin_host& h, plugin_spec spec, std::span<const uint8_t> bytes);
    ~native_plugin() override;
    native_plugin(const native_plugin&) = delete;
    native_plugin& operator=(const native_plugin&) = delete;
    native_plugin(native_plugin&&) = delete;
    native_plugin& operator=(native_plugin&&) = delete;

    [[nodiscard]] std::string_view type() const override { return "native"; }
    std::optional<int32_t> call(std::string_view hook) override;
    [[nodiscard]] const std::string& last_error() const override { return error_; }
    [[nodiscard]] bool has_tasks() const override { return plugin_.run_task != nullptr; }
    std::unique_ptr<plugin_worker> make_worker() override;
    void complete(int64_t task, task_outcome outcome) override;
    void answer(int64_t request, bool granted) override;
    int32_t deliver(int32_t event, std::span<const forge_value> args) override;
    [[nodiscard]] bool busy() const override { return depth_ > 0; }

    void init_host(host_context& ctx, bool worker);
    [[nodiscard]] const forge_plugin& api() const { return plugin_; }

private:
    // The C functions the plugin calls: ctx is a host_context. None throws.
    static int32_t c_method(void* ctx, const char* service, const char* method);
    static const forge_signature* c_signature(void* ctx, int32_t method);
    static void c_call(void* ctx, int32_t method, const forge_value* args, size_t count, forge_result* out);
    static void c_log(void* ctx, int32_t level, const char* msg, size_t len);
    static void c_set_error(void* ctx, const char* msg, size_t len);
    static int32_t c_subscribe(void* ctx, const char* event, size_t len);
    static void c_unsubscribe(void* ctx, int32_t subscription);
    static int32_t c_emit(void* ctx, const char* event, size_t len, const forge_value* args, size_t count);
    static int64_t c_spawn(void* ctx, const char* task, size_t task_len, const char* args, size_t args_len);
    static bool c_holds(void* ctx, const char* permission, size_t len);
    static int64_t c_request(void* ctx, const char* permission, size_t len);
    static forge_str c_last_error(void* ctx);

    int32_t subscribe(std::string_view event);
    void unsubscribe(int32_t id);

    struct subscription {
        int32_t id = 0;
        int32_t event = 0;
    };

    plugin_host& host_;
    loaded_library library_; // first: unloaded last
    std::vector<linked_method> methods_;
    host_context main_;
    forge_plugin plugin_{};
    bool initialized_ = false;
    std::string error_; // the last hook's
    std::vector<subscription> subscriptions_;
    int32_t next_subscription_ = 0;
    int depth_ = 0;
};

class native_worker final : public plugin_worker {
public:
    explicit native_worker(native_plugin& p) : plugin_(p) { p.init_host(ctx_, true); }

    task_outcome run(std::string_view task, std::string_view args) override
    {
        struct out_state {
            bool failed = false;
            int32_t code = 0;
            std::string data;
        } state;
        forge_task_out out{
            &state,
            [](void* c, const char* data, size_t len) noexcept {
                auto& s = *static_cast<out_state*>(c);
                try {
                    s.data.assign(view(data, len));
                } catch (...) {
                    s.failed = true;
                    s.code = FORGE_ERROR_FAILED;
                }
            },
            [](void* c, int32_t code, const char* msg, size_t len) noexcept {
                auto& s = *static_cast<out_state*>(c);
                s.failed = true;
                s.code = code != 0 ? code : FORGE_ERROR_FAILED;
                try {
                    s.data.assign(view(msg, len));
                } catch (...) {
                    s.data.clear();
                }
            },
        };
        plugin_.api().run_task(plugin_.api().instance, &ctx_.api, task.data(), task.size(), args.data(), args.size(),
                               &out);
        return {!state.failed, state.code, std::move(state.data), true};
    }

private:
    native_plugin& plugin_;
    host_context ctx_;
};

native_plugin::native_plugin(plugin_host& h, plugin_spec spec, std::span<const uint8_t> bytes)
    : plugin(std::move(spec))
    , host_(h)
    , library_(name(), bytes)
{
    // The methods it may call: of the services it may import, those whose
    // permissions its manifest lists.
    for (const Service* service : services()) {
        for (const Method& method : service->methods) {
            if (!declares(method.permission_ids)) {
                continue;
            }
            linked_method& m = methods_.emplace_back();
            m.service = service;
            m.method = &method;
            for (const std::string& n : method.signature.names) {
                m.names.push_back(n.c_str());
            }
            for (const std::string& p : method.permissions) {
                m.permissions.push_back(p.c_str());
            }
        }
    }
    for (linked_method& m : methods_) {
        const Signature& sig = m.method->signature;
        m.signature.params = sig.params.data();
        m.signature.param_names = m.names.size() == sig.params.size() ? m.names.data() : nullptr;
        m.signature.param_count = static_cast<uint32_t>(sig.params.size());
        m.signature.result = sig.result;
        m.signature.flags = m.method->flags;
        m.signature.permissions = m.permissions.data();
        m.signature.permission_count = static_cast<uint32_t>(m.permissions.size());
    }

    auto* init = reinterpret_cast<forge_plugin_init_fn>(library_.symbol(FORGE_PLUGIN_INIT_SYMBOL));
    if (init == nullptr) {
        throw plugin_error(std::format("it doesn't export {} (forge/native.h)", FORGE_PLUGIN_INIT_SYMBOL));
    }
    init_host(main_, false);
    int32_t status = 0;
    try {
        const running run(depth_);
        status = init(&main_.api, &plugin_);
    } catch (...) {
        // It must not throw: nothing it set up can be trusted.
        host_.events().forget(this);
        throw plugin_error(std::format("{} threw an exception", FORGE_PLUGIN_INIT_SYMBOL));
    }
    if (status != 0) {
        host_.events().forget(this); // it may have subscribed before failing
        throw plugin_error(main_.hook_error.empty() ? std::format("{} returned {}", FORGE_PLUGIN_INIT_SYMBOL, status)
                                                    : main_.hook_error);
    }
    if (plugin_.abi_version != FORGE_NATIVE_ABI_VERSION) {
        host_.events().forget(this);
        throw plugin_error(std::format("it was built for native ABI version {}, this host has {}", plugin_.abi_version,
                                       FORGE_NATIVE_ABI_VERSION));
    }
    if (plugin_.destroy == nullptr) {
        host_.events().forget(this);
        throw plugin_error("its forge_plugin has no destroy function");
    }
    initialized_ = true;
}

native_plugin::~native_plugin()
{
    // The runtime made the workers drop their instances, and stopped events
    // to it, before destroying it.
    if (initialized_) {
        plugin_.destroy(plugin_.instance);
    }
}

void native_plugin::init_host(host_context& ctx, bool worker)
{
    ctx.plugin = this;
    ctx.worker = worker;
    ctx.api = forge_plugin_host{
        FORGE_NATIVE_ABI_VERSION,
        &ctx,
        name().c_str(),
        worker,
        c_method,
        c_signature,
        c_call,
        c_log,
        c_set_error,
        c_subscribe,
        c_unsubscribe,
        c_emit,
        c_spawn,
        c_holds,
        c_request,
        c_last_error,
    };
}

std::optional<int32_t> native_plugin::call(std::string_view hook)
{
    if (plugin_.hook == nullptr || !valid_hook(hook)) {
        return std::nullopt;
    }
    const running run(depth_);
    main_.hook_error.clear();
    int32_t result = 0;
    if (plugin_.hook(plugin_.instance, hook.data(), hook.size(), &result) == 0) {
        return std::nullopt;
    }
    if (result != 0) {
        error_ = main_.hook_error.empty() ? std::format("{} returned {}", hook, result) : main_.hook_error;
    } else {
        error_.clear();
    }
    return result;
}

std::unique_ptr<plugin_worker> native_plugin::make_worker()
{
    if (plugin_.run_task == nullptr) {
        throw plugin_error(std::format("plugin {} has no tasks", name()));
    }
    return std::make_unique<native_worker>(*this);
}

void native_plugin::complete(int64_t task, task_outcome outcome)
{
    if (plugin_.complete == nullptr) {
        return;
    }
    const running run(depth_);
    const forge_task_result r{outcome.ok, outcome.code, {outcome.data.data(), outcome.data.size()}};
    plugin_.complete(plugin_.instance, task, &r);
}

void native_plugin::answer(int64_t request, bool granted)
{
    if (plugin_.answer == nullptr) {
        return;
    }
    const running run(depth_);
    plugin_.answer(plugin_.instance, request, granted);
}

int32_t native_plugin::deliver(int32_t event, std::span<const forge_value> args)
{
    if (busy() || plugin_.on_event == nullptr) {
        return 0;
    }
    // A copy: a handler may subscribe or unsubscribe.
    const std::vector<subscription> subs = subscriptions_;
    for (const subscription& sub : subs) {
        if (sub.event != event
            || std::ranges::find(subscriptions_, sub.id, &subscription::id) == subscriptions_.end()) {
            continue;
        }
        const running run(depth_);
        if (const int32_t handled = plugin_.on_event(plugin_.instance, sub.id, args.data(), args.size());
            handled != 0) {
            return handled;
        }
    }
    return 0;
}

int32_t native_plugin::subscribe(std::string_view event)
{
    Events& events = host_.events();
    const int32_t id = events.find(event);
    const Event* decl = events.declaration(id);
    if (decl == nullptr) {
        throw plugin_error(std::format("unknown event '{}'", event));
    }
    if (std::string why = check_subscribe(*this, *decl); !why.empty()) {
        throw plugin_error(why);
    }
    if (next_subscription_ == INT32_MAX) {
        throw plugin_error("too many subscriptions");
    }
    events.subscribe(id, this);
    subscriptions_.push_back({next_subscription_, id});
    return next_subscription_++;
}

void native_plugin::unsubscribe(int32_t id)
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

// ---------------------------------------------------------------- the C side

host_context& context(void* ctx)
{
    return *static_cast<host_context*>(ctx);
}

// Runs `body` (which returns T), turning an exception into `failed` with
// ctx.error saying why: nothing unwinds into the plugin.
template <class T, class F>
T guarded(host_context& ctx, T failed, F&& body) noexcept
{
    try {
        ctx.error.clear();
        return std::forward<F>(body)();
    } catch (const std::exception& e) {
        try {
            ctx.error = e.what();
        } catch (...) {
            ctx.error.clear();
        }
    } catch (...) {
        ctx.error = "unknown error";
    }
    return failed;
}

// A main-instance-only function called from a worker.
void main_only(const host_context& ctx, std::string_view what)
{
    if (ctx.worker) {
        throw plugin_error(std::format("{}: not from a task", what));
    }
}

int32_t native_plugin::c_method(void* ctx, const char* service, const char* method)
{
    host_context& c = context(ctx);
    return guarded(c, -1, [&] {
        if (service == nullptr || method == nullptr) {
            return -1;
        }
        const std::string_view s(service);
        const std::string_view m(method);
        const auto& methods = c.plugin->methods_;
        for (size_t i = 0; i < methods.size(); ++i) {
            if (methods[i].service->name == s && methods[i].method->name == m) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    });
}

const forge_signature* native_plugin::c_signature(void* ctx, int32_t method)
{
    const auto& methods = context(ctx).plugin->methods_;
    if (method < 0 || static_cast<size_t>(method) >= methods.size()) {
        return nullptr;
    }
    return &methods[static_cast<size_t>(method)].signature;
}

void native_plugin::c_call(void* ctx, int32_t method, const forge_value* args, size_t count, forge_result* out)
{
    host_context& c = context(ctx);
    if (out == nullptr) {
        return;
    }
    const auto& methods = c.plugin->methods_;
    *out = forge_result{FORGE_ERROR_NOT_FOUND, {FORGE_TYPE_VOID, {}}, {}};
    if (method < 0 || static_cast<size_t>(method) >= methods.size()) {
        static constexpr std::string_view no_method = "no such method (forge_plugin_host::method)";
        out->error = {no_method.data(), no_method.size()};
        return;
    }
    if (count != 0 && args == nullptr) {
        static constexpr std::string_view no_args = "null arguments";
        *out =
            forge_result{FORGE_ERROR_INVALID_ARGUMENT,
                         {FORGE_TYPE_VOID, {}},
                         {no_args.data(), no_args.size()}}; // NOLINT(bugprone-suspicious-stringview-data-usage): sized
        return;
    }
    const linked_method& m = methods[static_cast<size_t>(method)];
    native_plugin& p = *c.plugin;
    // invoke never throws: every failure is in its result.
    c.last = invoke(p, p.limits(), *m.service, *m.method, std::span(args, count),
                    c.worker ? call_site::worker : call_site::main);
    if (c.last.ok()) {
        *out = forge_result{0, c.last.value(), {}};
    } else {
        *out = forge_result{c.last.error_code() != 0 ? c.last.error_code() : FORGE_ERROR_FAILED,
                            {FORGE_TYPE_VOID, {}},
                            {c.last.error().data(), c.last.error().size()}};
    }
}

void native_plugin::c_log(void* ctx, int32_t level, const char* msg, size_t len)
{
    host_context& c = context(ctx);
    guarded(c, 0, [&] {
        detail::log(c.plugin->host_.log(), level_of(level), "Plugin {}: {}", c.plugin->name(), view(msg, len));
        return 0;
    });
}

void native_plugin::c_set_error(void* ctx, const char* msg, size_t len)
{
    host_context& c = context(ctx);
    guarded(c, 0, [&] {
        c.hook_error.assign(view(msg, len));
        return 0;
    });
}

int32_t native_plugin::c_subscribe(void* ctx, const char* event, size_t len)
{
    host_context& c = context(ctx);
    return guarded(c, -1, [&] {
        main_only(c, "subscribe");
        return c.plugin->subscribe(view(event, len));
    });
}

void native_plugin::c_unsubscribe(void* ctx, int32_t subscription)
{
    host_context& c = context(ctx);
    guarded(c, 0, [&] {
        main_only(c, "unsubscribe");
        c.plugin->unsubscribe(subscription);
        return 0;
    });
}

int32_t native_plugin::c_emit(void* ctx, const char* event, size_t len, const forge_value* args, size_t count)
{
    host_context& c = context(ctx);
    int32_t code = FORGE_ERROR_FAILED;
    const int32_t status = guarded(c, int32_t{-1}, [&] {
        main_only(c, "emit");
        const std::string_view name = view(event, len);
        Events& events = c.plugin->host_.events();
        const int32_t id = events.find(name);
        const Event* decl = events.declaration(id);
        if (decl == nullptr) {
            code = FORGE_ERROR_NOT_FOUND;
            throw plugin_error(std::format("emit: unknown event '{}'", name));
        }
        if (std::string why = check_emit(*c.plugin, *decl); !why.empty()) {
            code = FORGE_ERROR_DENIED;
            throw plugin_error(std::format("emit: {}", why));
        }
        if (count != 0 && args == nullptr) {
            code = FORGE_ERROR_INVALID_ARGUMENT;
            throw plugin_error("emit: null arguments");
        }
        const std::span values(args, count);
        if (std::string why = events.check(id, values); !why.empty()) {
            code = FORGE_ERROR_INVALID_ARGUMENT;
            throw plugin_error(std::format("emit '{}': {}", name, why));
        }
        events.post(id, values);
        return int32_t{0};
    });
    return status == 0 ? 0 : code;
}

int64_t native_plugin::c_spawn(void* ctx, const char* task, size_t task_len, const char* args, size_t args_len)
{
    host_context& c = context(ctx);
    return guarded(c, int64_t{-1}, [&] {
        main_only(c, "spawn");
        const std::string_view name = view(task, task_len);
        if (!valid_hook(name)) {
            throw plugin_error(std::format("spawn: '{}' is not a task name ([A-Za-z0-9_], at most 64)", name));
        }
        if (c.plugin->plugin_.run_task == nullptr) {
            throw plugin_error("spawn: the plugin has no run_task");
        }
        return c.plugin->host_.spawn(*c.plugin, std::string(name), std::string(view(args, args_len)));
    });
}

bool native_plugin::c_holds(void* ctx, const char* permission, size_t len)
{
    host_context& c = context(ctx);
    return guarded(c, false, [&] {
        const int32_t id = c.plugin->host_.registry().permission_id(view(permission, len));
        if (id < 0) {
            return false;
        }
        const auto ids = std::array{static_cast<uint32_t>(id)};
        return c.plugin->holds(ids);
    });
}

int64_t native_plugin::c_request(void* ctx, const char* permission, size_t len)
{
    host_context& c = context(ctx);
    return guarded(c, int64_t{-1}, [&] {
        main_only(c, "request");
        return c.plugin->host_.request_permission(*c.plugin, view(permission, len));
    });
}

forge_str native_plugin::c_last_error(void* ctx)
{
    const host_context& c = context(ctx);
    return {c.error.data(), c.error.size()};
}

// ---------------------------------------------------------------- the backend

class native_backend final : public backend {
public:
    [[nodiscard]] std::string_view type() const override { return "native"; }
    [[nodiscard]] std::string_view extension() const override { return platform::shared_library_extension(); }
    [[nodiscard]] bool sandboxed() const override { return false; }

    std::unique_ptr<plugin> load(plugin_host& host, plugin_spec spec, std::span<const uint8_t> bytes) override
    {
        return std::make_unique<native_plugin>(host, std::move(spec), bytes);
    }
};

} // namespace

std::unique_ptr<backend> make_native_backend()
{
    return std::make_unique<native_backend>();
}

} // namespace forge::detail
