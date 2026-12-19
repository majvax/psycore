// The C++ SDK for native plugins (forge/native.h, docs/native.md): a plugin
// is a class deriving from forge::native::plugin, made into a shared library
// by FORGE_NATIVE_PLUGIN. Header-only: a plugin links nothing of Forge.
//
//     class greeter : public forge::native::plugin {
//     public:
//         explicit greeter(const forge_plugin_host* h) : plugin(h)
//         {
//             on("app.tick", [this](double dt) { elapsed_ += dt; });
//             task("sum", [](forge::native::host&, std::string_view args) { return std::string(args); });
//         }
//         void on_load() override
//         {
//             host().call("console", "print", "hello from " + std::string(host().id()));
//             int64_t n = host().call<int64_t>("scores", "count");
//             spawn("sum", "1 2 3", [this](const forge::native::task_result& r) { ... });
//         }
//     private:
//         double elapsed_ = 0;
//     };
//     FORGE_NATIVE_PLUGIN(greeter)
//
// NOT sandboxed: the plugin runs in the host's process. Only its calls
// through host() are checked. Tasks run on worker threads, concurrently with
// the main instance: what they share with it must be thread-safe. Register
// tasks in the constructor.
//
// Arguments are converted to what the method's signature says: integers to
// i32 (range-checked) or i64, numbers to f64, string-likes to str, and other
// types (vectors, optionals, records, std::vector<std::byte>) encoded with
// forge/codec.hpp (records need C++26 reflection). Results likewise.
#pragma once

#include <forge/codec.hpp>
#include <forge/native.h>
#include <forge/service.hpp>

#include <concepts>
#include <cstdint>
#include <deque>
#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace forge::native {

// A call failed: its FORGE_ERROR_* code (or the service's own) and why.
class error : public std::runtime_error {
public:
    error(int32_t code, const std::string& what) : std::runtime_error(what), code_(code) { }
    [[nodiscard]] int32_t code() const { return code_; }

private:
    int32_t code_;
};

// How a task ended.
struct task_result {
    bool ok = false;
    int32_t code = 0; // !ok
    std::string data; // ok: what the task returned; otherwise why it failed
};

namespace detail {

template <class T>
concept string_like = std::convertible_to<const T&, std::string_view>;

template <class T>
concept integer = std::integral<T> && !std::same_as<T, bool>;

inline forge_value scalar_i32(int64_t v, std::string_view where)
{
    if (v < std::numeric_limits<int32_t>::min() || v > std::numeric_limits<int32_t>::max()) {
        throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {} does not fit an i32", where, v));
    }
    forge_value out{FORGE_TYPE_I32, {}};
    out.as.i32 = static_cast<int32_t>(v);
    return out;
}

inline forge_value str_value(std::string_view s)
{
    forge_value out{FORGE_TYPE_STR, {}};
    out.as.str = {s.data(), s.size()};
    return out;
}

// `v` as a value of type `type` (a type reference; FORGE_TYPE_ARGS: by its
// own type). Encoded values are kept in `storage`.
template <class T>
forge_value to_value(const T& v, uint32_t type, std::deque<std::string>& storage, std::string_view where)
{
    if constexpr (std::same_as<T, bool>) {
        if (type == FORGE_TYPE_BOOL || type == FORGE_TYPE_ARGS) {
            forge_value out{FORGE_TYPE_BOOL, {}};
            out.as.b = v;
            return out;
        }
    } else if constexpr (integer<T>) {
        if (type == FORGE_TYPE_I32 || (type == FORGE_TYPE_ARGS && sizeof(T) <= 4 && std::is_signed_v<T>)) {
            if constexpr (std::is_unsigned_v<T>) {
                if (v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {} does not fit an i32", where, v));
                }
            }
            return scalar_i32(static_cast<int64_t>(v), where);
        }
        if (type == FORGE_TYPE_I64 || type == FORGE_TYPE_ARGS) {
            if constexpr (std::is_unsigned_v<T>) {
                if (v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {} does not fit an i64", where, v));
                }
            }
            forge_value out{FORGE_TYPE_I64, {}};
            out.as.i64 = static_cast<int64_t>(v);
            return out;
        }
        if (type == FORGE_TYPE_F64) {
            forge_value out{FORGE_TYPE_F64, {}};
            out.as.f64 = static_cast<double>(v);
            return out;
        }
    } else if constexpr (std::floating_point<T>) {
        if (type == FORGE_TYPE_F64 || type == FORGE_TYPE_ARGS) {
            forge_value out{FORGE_TYPE_F64, {}};
            out.as.f64 = static_cast<double>(v);
            return out;
        }
    } else if constexpr (string_like<T>) {
        if (type == FORGE_TYPE_STR || type == FORGE_TYPE_ARGS) {
            return str_value(
                std::string_view(v)); // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay): literals
        }
    }
    if constexpr (requires { forge::encode(v); }) {
        if (type == FORGE_TYPE_BYTES || type >= FORGE_TYPE_FIRST_STRUCTURED) {
            const std::string& bytes = storage.emplace_back(forge::encode(v));
            forge_value out{FORGE_TYPE_ENCODED, {}};
            out.as.str = {bytes.data(), bytes.size()};
            return out;
        }
    }
    throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: an argument does not fit the parameter's type", where));
}

// Value `v` as a T.
template <class T>
T from_value(const forge_value& v, std::string_view where)
{
    const auto mismatch = [&] {
        return error(FORGE_ERROR_INVALID_ARGUMENT,
                     std::format("{}: a value does not convert to the type asked for", where));
    };
    if constexpr (std::same_as<T, bool>) {
        if (v.type == FORGE_TYPE_BOOL) {
            return v.as.b;
        }
    } else if constexpr (integer<T>) {
        int64_t n = 0;
        if (v.type == FORGE_TYPE_I32) {
            n = v.as.i32;
        } else if (v.type == FORGE_TYPE_I64) {
            n = v.as.i64;
        } else {
            throw mismatch();
        }
        if (!std::in_range<T>(n)) {
            throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {} is out of range", where, n));
        }
        return static_cast<T>(n);
    } else if constexpr (std::floating_point<T>) {
        if (v.type == FORGE_TYPE_F64) {
            return static_cast<T>(v.as.f64);
        }
        if (v.type == FORGE_TYPE_I32) {
            return static_cast<T>(v.as.i32);
        }
        if (v.type == FORGE_TYPE_I64) {
            return static_cast<T>(v.as.i64);
        }
    } else if constexpr (std::same_as<T, std::string> || std::same_as<T, std::string_view>) {
        if (v.type == FORGE_TYPE_STR) {
            return T(v.as.str.data, v.as.str.len);
        }
    } else if constexpr (std::same_as<T, forge_value>) {
        return v;
    } else if constexpr (requires { forge::decode<T>(std::string_view()); }) {
        if (v.type == FORGE_TYPE_ENCODED) {
            try {
                return forge::decode<T>(std::string_view(v.as.str.data, v.as.str.len));
            } catch (const std::exception& e) {
                throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: {}", where, e.what()));
            }
        }
    }
    throw mismatch();
}

// The parameter types of a callable (a lambda, a function pointer...).
template <class F>
struct callable : callable<decltype(&std::remove_cvref_t<F>::operator())> { };
template <class R, class... A>
struct callable<R (*)(A...)> {
    using result = R;
    using args = std::tuple<std::remove_cvref_t<A>...>;
};
template <class C, class R, class... A>
struct callable<R (C::*)(A...)> : callable<R (*)(A...)> { };
template <class C, class R, class... A>
struct callable<R (C::*)(A...) const> : callable<R (*)(A...)> { };
template <class C, class R, class... A>
struct callable<R (C::*)(A...) noexcept> : callable<R (*)(A...)> { };
template <class C, class R, class... A>
struct callable<R (C::*)(A...) const noexcept> : callable<R (*)(A...)> { };

// Calls `f` with `values` converted to its parameters' types; its result as a
// handler's: non-zero, handled.
template <class F, class... A>
int32_t apply(F& f, std::span<const forge_value> values, std::string_view where, std::type_identity<std::tuple<A...>>)
{
    if (values.size() != sizeof...(A)) {
        throw error(FORGE_ERROR_INVALID_ARGUMENT, std::format("{}: the handler takes {} argument(s), the event has {}",
                                                              where, sizeof...(A), values.size()));
    }
    return [&]<size_t... I>(std::index_sequence<I...>) -> int32_t {
        using R = decltype(f(from_value<A>(values[I], where)...));
        if constexpr (std::is_void_v<R>) {
            f(from_value<A>(values[I], where)...);
            return 0;
        } else if constexpr (std::same_as<R, bool>) {
            return f(from_value<A>(values[I], where)...) ? 1 : 0;
        } else {
            return static_cast<int32_t>(f(from_value<A>(values[I], where)...));
        }
    }(std::index_sequence_for<A...>());
}

inline std::string_view view(forge_str s)
{
    return s.data == nullptr ? std::string_view() : std::string_view(s.data, s.len);
}

} // namespace detail

namespace detail {
struct access;
} // namespace detail

// What the host gives the plugin: its main instance's (plugin::host()), or a
// task's on a worker (the host& its task function gets).
class host {
public:
    explicit host(const forge_plugin_host* h) : h_(h) { }

    // The plugin's id.
    [[nodiscard]] std::string_view id() const { return h_->id; }
    // A worker's: only any-thread methods, no events, tasks or requests.
    [[nodiscard]] bool worker() const { return h_->worker; }
    [[nodiscard]] const forge_plugin_host* raw() const { return h_; }

    // The id of method `service`.`method`, or -1 if the plugin may not import it.
    [[nodiscard]] int32_t method(const std::string& service, const std::string& method) const
    {
        return h_->method(h_->ctx, service.c_str(), method.c_str());
    }

    // Calls `service`.`method` with `args`: its result as an R (void: none).
    // Throws forge::native::error.
    template <class R = void, class... A>
    R call(const std::string& service, const std::string& method, const A&... args)
    {
        const std::string where = std::format("{}.{}", service, method);
        const int32_t id = this->method(service, method);
        if (id < 0) {
            throw error(FORGE_ERROR_NOT_FOUND, std::format("{}: no such method, or the plugin may not call it "
                                                           "(its manifest lists the service and the method's "
                                                           "permissions)",
                                                           where));
        }
        const forge_signature* sig = h_->signature(h_->ctx, id);
        const bool variadic = sig->param_count == 1 && sig->params[0] == FORGE_TYPE_ARGS;
        if (!variadic && sig->param_count != sizeof...(A)) {
            throw error(FORGE_ERROR_INVALID_ARGUMENT,
                        std::format("{} takes {} argument(s), got {}", where, sig->param_count, sizeof...(A)));
        }
        std::deque<std::string> storage;
        std::vector<forge_value> values;
        values.reserve(sizeof...(A));
        [[maybe_unused]] size_t i = 0;
        (values.push_back(
             detail::to_value(args, variadic ? uint32_t{FORGE_TYPE_ARGS} : sig->params[i++], storage, where)),
         ...);
        forge_result r{};
        h_->call(h_->ctx, id, values.data(), values.size(), &r);
        if (r.code != 0) {
            throw error(r.code, std::format("{}: {}", where, detail::view(r.error)));
        }
        if constexpr (!std::is_void_v<R>) {
            return detail::from_value<R>(r.value, where);
        }
    }

#if FORGE_HAS_REFLECTION // (0 only for editors: FORGE_TOOLING_ONLY)
    // Calls `Method` (^^Service::method, or ^^ns::function), of a service
    // whose header the plugin includes: its service and method names (and
    // forge::name), parameter types and result type come from the
    // declaration, so a wrong name or argument doesn't compile. The host
    // checks the call as any other (its header may be another version).
    //
    //     host().call<^^world::canvas_service::text>("hello");
    //     int64_t f = host().call<^^world::canvas_service::frame>();
    template <std::meta::info Method, class... A>
    auto call(const A&... args)
    {
        static_assert(std::meta::is_function(Method), "host::call<^^...>: give a service's method or function");
        constexpr std::meta::info service = std::meta::parent_of(Method);
        static_assert(forge::detail::annotated(service, ^^forge::service_tag),
                      "host::call<^^...>: its class or namespace isn't a FORGE_SERVICE");
        static constexpr auto params =
            std::define_static_array(std::meta::parameters_of(Method) | std::views::transform([](std::meta::info p) {
                                         return std::meta::remove_cvref(std::meta::type_of(p));
                                     }));
        using R = std::remove_cvref_t<typename[:std::meta::return_type_of(Method):]>;
        using result = std::conditional_t<std::same_as<R, std::string_view>, std::string, R>;
        static const std::string svc = forge::detail::service_name(service);
        static const std::string name = forge::detail::member_name(Method);
        if constexpr (params.size() == 1 && params[0] == ^^forge::args) {
            return call<result>(svc, name, args...); // variadic: each by its own type
        } else {
            static_assert(sizeof...(A) == params.size(), "host::call<^^...>: wrong number of arguments");
            return [&]<size_t... I>(std::index_sequence<I...>) -> result {
                return call<result>(svc, name, parameter<typename[:params[I]:]>(args)...);
            }(std::index_sequence_for<A...>());
        }
    }
#endif

    // Writes to the host's log, as the plugin's.
    void log(int32_t level, std::string_view message) const { h_->log(h_->ctx, level, message.data(), message.size()); }
    template <class... A>
    void info(std::format_string<A...> fmt, A&&... args) const
    {
        log(FORGE_LOG_INFO, std::format(fmt, std::forward<A>(args)...));
    }
    template <class... A>
    void warn(std::format_string<A...> fmt, A&&... args) const
    {
        log(FORGE_LOG_WARN, std::format(fmt, std::forward<A>(args)...));
    }
    template <class... A>
    void error_log(std::format_string<A...> fmt, A&&... args) const
    {
        log(FORGE_LOG_ERROR, std::format(fmt, std::forward<A>(args)...));
    }

    // Posts declared event `event` with `args`, as its declaration says.
    // Throws forge::native::error.
    template <class... A>
    void emit(std::string_view event, const A&... args)
    {
        std::deque<std::string> storage;
        const std::string where = std::format("emit '{}'", event);
        // The declaration's types are the kernel's to check: each argument
        // by its own C++ type, structured ones encoded.
        std::vector<forge_value> values;
        (values.push_back(argument(args, storage, where)), ...);
        if (const int32_t code = h_->emit(h_->ctx, event.data(), event.size(), values.data(), values.size());
            code != 0) {
            throw error(code, std::string(detail::view(h_->last_error(h_->ctx))));
        }
    }

    // Whether the plugin holds `permission` now.
    [[nodiscard]] bool holds(std::string_view permission) const
    {
        return h_->holds(h_->ctx, permission.data(), permission.size());
    }

private:
    // `arg` as parameter type P: a narrowing conversion doesn't compile.
    template <class P, class A>
    static decltype(auto) parameter(const A& arg)
    {
        if constexpr (std::same_as<A, P>) {
            return arg; // a const A&: decltype(auto) keeps the reference
        } else {
            static_assert(
                requires { P{arg}; },
                "host::call<^^...>: an argument doesn't convert to its parameter's type (without narrowing)");
            return P{arg};
        }
    }

    template <class T>
    static forge_value argument(const T& v, std::deque<std::string>& storage, std::string_view where)
    {
        if constexpr (std::same_as<T, bool> || detail::integer<T> || std::floating_point<T> || detail::string_like<T>) {
            return detail::to_value(v, FORGE_TYPE_ARGS, storage, where);
        } else {
            return detail::to_value(v, FORGE_TYPE_FIRST_STRUCTURED, storage, where);
        }
    }

    const forge_plugin_host* h_;
};

// A native plugin: derive from it, and make it the library's with
// FORGE_NATIVE_PLUGIN. Its constructor runs when the plugin loads (before
// on_load), its destructor when it unloads (after on_unload). Throwing from
// a hook (or the constructor) fails it, with the exception's message.
class plugin {
public:
    explicit plugin(const forge_plugin_host* h) : host_(h) { }
    plugin(const plugin&) = delete;
    plugin& operator=(const plugin&) = delete;
    plugin(plugin&&) = delete;
    plugin& operator=(plugin&&) = delete;
    virtual ~plugin() = default;

    // The main instance's host: on the main thread only.
    native::host& host() { return host_; }

    virtual void on_load() { }
    virtual void on_unload() { }
    // Hook `name`: true if the plugin has it. By default on_load and
    // on_unload; override it for others (calling this one for those two).
    virtual bool hook(std::string_view name)
    {
        if (name == "on_load") {
            on_load();
            return true;
        }
        if (name == "on_unload") {
            on_unload();
            return true;
        }
        return false;
    }

protected:
    // Subscribes `handler` to declared event `event`: its parameters are the
    // event's (as C++ types); it returns nothing, a bool or an int (non-zero:
    // handled). Its id, for off(). Throws forge::native::error.
    template <class F>
    int32_t on(std::string_view event, F handler)
    {
        const forge_plugin_host* h = host_.raw();
        const int32_t id = h->subscribe(h->ctx, event.data(), event.size());
        if (id < 0) {
            throw error(FORGE_ERROR_DENIED, std::string(detail::view(h->last_error(h->ctx))));
        }
        handlers_[id] = [handler = std::move(handler),
                         name = std::string(event)](std::span<const forge_value> values) mutable {
            using args = detail::callable<F>::args;
            return detail::apply(handler, values, name, std::type_identity<args>());
        };
        return id;
    }
    void off(int32_t subscription)
    {
        const forge_plugin_host* h = host_.raw();
        h->unsubscribe(h->ctx, subscription);
        handlers_.erase(subscription);
    }

    // Task `name`: runs on a worker with the worker's host and spawn's
    // `args`; returns the task's data (a std::string), or throws to fail.
    // Register tasks in the constructor.
    void task(std::string name, std::function<std::string(native::host&, std::string_view)> fn)
    {
        tasks_[std::move(name)] = std::move(fn);
    }
    // Runs task `name` on a worker; `then` gets its result on the main
    // thread. Its id. Throws forge::native::error.
    int64_t spawn(std::string_view name, std::string_view args, std::function<void(const task_result&)> then = {})
    {
        const forge_plugin_host* h = host_.raw();
        const int64_t id = h->spawn(h->ctx, name.data(), name.size(), args.data(), args.size());
        if (id < 0) {
            throw error(FORGE_ERROR_FAILED, std::string(detail::view(h->last_error(h->ctx))));
        }
        if (then) {
            continuations_[id] = std::move(then);
        }
        return id;
    }

    // Asks for `permission` (its manifest lists it); `then` gets the answer
    // on the main thread. Throws forge::native::error.
    void request(std::string_view permission, std::function<void(bool granted)> then)
    {
        const forge_plugin_host* h = host_.raw();
        const int64_t id = h->request(h->ctx, permission.data(), permission.size());
        if (id < 0) {
            throw error(FORGE_ERROR_FAILED, std::string(detail::view(h->last_error(h->ctx))));
        }
        requests_[id] = std::move(then);
    }

private:
    friend struct detail::access;

    int32_t deliver(int32_t subscription, std::span<const forge_value> values)
    {
        const auto it = handlers_.find(subscription);
        if (it == handlers_.end()) {
            return 0;
        }
        auto handler = it->second; // a copy: it may unsubscribe itself
        return handler(values);
    }

    [[nodiscard]] bool has_tasks() const { return !tasks_.empty(); }
    std::string run(native::host& worker, std::string_view name, std::string_view args) const
    {
        const auto it = tasks_.find(name);
        if (it == tasks_.end()) {
            throw error(FORGE_ERROR_NOT_FOUND, std::format("no task named {}", name));
        }
        return it->second(worker, args);
    }
    void complete(int64_t id, const forge_task_result& r)
    {
        const auto it = continuations_.find(id);
        if (it == continuations_.end()) {
            return;
        }
        auto then = std::move(it->second);
        continuations_.erase(it);
        then(task_result{r.ok, r.code, std::string(detail::view(r.data))});
    }
    void answer(int64_t id, bool granted)
    {
        const auto it = requests_.find(id);
        if (it == requests_.end()) {
            return;
        }
        auto then = std::move(it->second);
        requests_.erase(it);
        then(granted);
    }

    native::host host_;
    std::map<int32_t, std::function<int32_t(std::span<const forge_value>)>> handlers_;
    std::map<std::string, std::function<std::string(native::host&, std::string_view)>, std::less<>> tasks_;
    std::map<int64_t, std::function<void(const task_result&)>> continuations_;
    std::map<int64_t, std::function<void(bool)>> requests_;
};

namespace detail {

// plugin's side of the C ABI, for init.
struct access {
    static int32_t deliver(plugin& p, int32_t subscription, std::span<const forge_value> values)
    {
        return p.deliver(subscription, values);
    }
    static bool has_tasks(const plugin& p) { return p.has_tasks(); }
    static std::string run(const plugin& p, native::host& worker, std::string_view name, std::string_view args)
    {
        return p.run(worker, name, args);
    }
    static void complete(plugin& p, int64_t id, const forge_task_result& r) { p.complete(id, r); }
    static void answer(plugin& p, int64_t id, bool granted) { p.answer(id, granted); }
};

inline void set_error(const forge_plugin_host* h, std::string_view message)
{
    h->set_error(h->ctx, message.data(), message.size());
}

// What FORGE_NATIVE_PLUGIN exports: `make` makes the plugin.
template <class P>
int32_t init(const forge_plugin_host* h, forge_plugin* out) noexcept
{
    if (h == nullptr || out == nullptr) {
        return 1;
    }
    if (h->abi_version != FORGE_NATIVE_ABI_VERSION) {
        return 2; // its host's layout is unknown: nothing to call
    }
    static_assert(std::derived_from<P, plugin>,
                  "FORGE_NATIVE_PLUGIN: the class must derive from forge::native::plugin");
    plugin* p = nullptr;
    try {
        p = new P(h); // NOLINT(cppcoreguidelines-owning-memory): owned by the host, freed by destroy
    } catch (const std::exception& e) {
        set_error(h, e.what());
        return 3;
    } catch (...) {
        set_error(h, "the plugin's constructor threw");
        return 3;
    }
    out->abi_version = FORGE_NATIVE_ABI_VERSION;
    out->instance = p;
    out->hook = [](void* instance, const char* name, size_t len, int32_t* result) noexcept -> int32_t {
        auto* self = static_cast<plugin*>(instance);
        try {
            if (!self->hook(std::string_view(name, len))) {
                return 0;
            }
            *result = 0;
        } catch (const error& e) {
            set_error(self->host().raw(), e.what());
            *result = e.code() != 0 ? e.code() : FORGE_ERROR_FAILED;
        } catch (const std::exception& e) {
            set_error(self->host().raw(), e.what());
            *result = FORGE_ERROR_FAILED;
        } catch (...) {
            set_error(self->host().raw(), "unknown exception");
            *result = FORGE_ERROR_FAILED;
        }
        return 1;
    };
    out->on_event = [](void* instance, int32_t subscription, const forge_value* args,
                       size_t count) noexcept -> int32_t {
        auto* self = static_cast<plugin*>(instance);
        try {
            return access::deliver(*self, subscription, std::span(args, count));
        } catch (const std::exception& e) {
            self->host().log(FORGE_LOG_ERROR, std::format("event handler: {}", e.what()));
        } catch (...) {
            self->host().log(FORGE_LOG_ERROR, "event handler: unknown exception");
        }
        return 0;
    };
    if (access::has_tasks(*p)) {
        out->run_task = [](void* instance, const forge_plugin_host* worker, const char* task, size_t task_len,
                           const char* args, size_t args_len, forge_task_out* result) noexcept {
            const auto* self = static_cast<const plugin*>(instance);
            try {
                native::host w(worker);
                const std::string data =
                    access::run(*self, w, std::string_view(task, task_len), std::string_view(args, args_len));
                result->set(result->ctx, data.data(), data.size());
            } catch (const error& e) {
                const std::string_view what = e.what();
                result->fail(result->ctx, e.code(), what.data(), what.size());
            } catch (const std::exception& e) {
                const std::string_view what = e.what();
                result->fail(result->ctx, FORGE_ERROR_FAILED, what.data(), what.size());
            } catch (...) {
                result->fail(result->ctx, FORGE_ERROR_FAILED, "unknown exception", 17);
            }
        };
    }
    out->complete = [](void* instance, int64_t task, const forge_task_result* r) noexcept {
        auto* self = static_cast<plugin*>(instance);
        try {
            access::complete(*self, task, *r);
        } catch (const std::exception& e) {
            self->host().log(FORGE_LOG_ERROR, std::format("task continuation: {}", e.what()));
        } catch (...) {
            self->host().log(FORGE_LOG_ERROR, "task continuation: unknown exception");
        }
    };
    out->answer = [](void* instance, int64_t request, bool granted) noexcept {
        auto* self = static_cast<plugin*>(instance);
        try {
            access::answer(*self, request, granted);
        } catch (const std::exception& e) {
            self->host().log(FORGE_LOG_ERROR, std::format("permission answer: {}", e.what()));
        } catch (...) {
            self->host().log(FORGE_LOG_ERROR, "permission answer: unknown exception");
        }
    };
    out->destroy = [](void* instance) noexcept {
        delete static_cast<plugin*>(instance); // NOLINT(cppcoreguidelines-owning-memory)
    };
    return 0;
}

} // namespace detail

} // namespace forge::native

// Makes class `type` (deriving from forge::native::plugin, constructible from
// a const forge_plugin_host*) the library's plugin. Once per library.
#define FORGE_NATIVE_PLUGIN(type)                                                                                      \
    extern "C" FORGE_EXPORT int32_t forge_plugin_init(const forge_plugin_host* host, forge_plugin* plugin)             \
    {                                                                                                                  \
        return ::forge::native::detail::init<type>(host, plugin);                                                      \
    }
