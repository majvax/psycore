// Forge service SDK: expose C++ objects to WASM plugins as typed services.
//
// A service is an object whose methods plugins call. It can live in a shared
// library loaded by the host, or in the host application itself: the code is
// the same, only the entry point differs.
//
// Two ways to describe a service:
//
// 1. Explicitly, with any C++20 compiler (MSVC, Clang, GCC):
//
//        struct calculator {
//            int64_t add(int64_t a, int64_t b) { return a + b; }
//            std::string greet(std::string_view who) const;
//        };
//
//        void register_math(forge::registrar& r)
//        {
//            r.service<calculator>("calc")
//                .method<&calculator::add>("add", {"a", "b"})
//                .method<&calculator::greet>("greet", {"who"}, forge::any_thread);
//        }
//        FORGE_LIBRARY_ENTRY(register_math)   // in a shared library, or:
//        registry.add_library("math", register_math);  // in the host itself
//
// 2. With C++26 static reflection (P2996, P3394; e.g. GCC 16 -freflection),
//    every public method is found for you:
//
//        struct FORGE_SERVICE logger_t {            // service "logger" (trailing _t dropped)
//            void log(const forge::args& args);     // variadic method "log"
//            FORGE_ANY_THREAD int64_t count() const;// callable from plugin workers too
//        };
//        FORGE_LIBRARY()                            // registers every FORGE_SERVICE above
//
// Parameter and return types: int32_t, int64_t, double, bool, std::string_view,
// std::string (and void results), or a single `const forge::args&` parameter
// for variadic methods. Exceptions thrown by a method become errors returned
// to the plugin (Rust `Err`); they never cross the ABI.
//
// Events call plugins back (see forge_events in <forge/abi.h>):
//
//     static const forge::event saved("notes.saved");
//     saved.post(id);                             // any thread, delivered on the host's next pump
//     if (key.wanted()) handled = key.send(code) != 0; // now, main thread
//
// Without reflection (other compilers, clangd), FORGE_SERVICE, FORGE_ANY_THREAD
// expand to nothing and FORGE_LIBRARY() is unavailable; the rest of the API
// remains, so tooling can still parse reflection-based sources.
#pragma once

#include <forge/abi.h>
#include <forge/value.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__cpp_impl_reflection) && !defined(FORGE_NO_REFLECTION)
#define FORGE_HAS_REFLECTION 1
#include <meta>
#include <ranges>
#else
#define FORGE_HAS_REFLECTION 0
#endif

namespace forge {

// Method flag: safe to call from any thread (plugin workers may call it).
inline constexpr uint32_t any_thread = FORGE_METHOD_ANY_THREAD;

namespace detail {

inline constexpr uint8_t invalid_type = 0xFF;

// FORGE_TYPE_* of a C++ parameter or result type.
template <class T>
consteval uint8_t type_tag()
{
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<U>) {
        return FORGE_TYPE_VOID;
    } else if constexpr (std::is_same_v<U, bool>) {
        return FORGE_TYPE_BOOL;
    } else if constexpr (std::is_same_v<U, int32_t>) {
        return FORGE_TYPE_I32;
    } else if constexpr (std::is_same_v<U, int64_t>) {
        return FORGE_TYPE_I64;
    } else if constexpr (std::is_same_v<U, double>) {
        return FORGE_TYPE_F64;
    } else if constexpr (std::is_same_v<U, std::string> || std::is_same_v<U, std::string_view>) {
        return FORGE_TYPE_STR;
    } else if constexpr (std::is_same_v<U, forge::args>) {
        return FORGE_TYPE_ARGS;
    } else {
        return invalid_type;
    }
}

// What a method looks like, from its pointer: a member function, or a free
// function taking the service object first (`R f(C&, P...)`).
template <class F>
struct fn_traits;

template <class C, class R, class... P>
struct fn_base {
    using cls = C;
    using result = R;
    using params = std::tuple<P...>;
    static constexpr size_t arity = sizeof...(P);
};

template <class R, class C, class... P>
struct fn_traits<R (C::*)(P...)> : fn_base<C, R, P...> { };
template <class R, class C, class... P>
struct fn_traits<R (C::*)(P...) const> : fn_base<const C, R, P...> { };
template <class R, class C, class... P>
struct fn_traits<R (C::*)(P...) noexcept> : fn_base<C, R, P...> { };
template <class R, class C, class... P>
struct fn_traits<R (C::*)(P...) const noexcept> : fn_base<const C, R, P...> { };
template <class R, class C, class... P>
struct fn_traits<R (*)(C&, P...)> : fn_base<C, R, P...> { };
template <class R, class C, class... P>
struct fn_traits<R (*)(C&, P...) noexcept> : fn_base<C, R, P...> { };

template <auto F>
struct method_info {
    using traits = fn_traits<decltype(F)>;
    using cls = std::remove_const_t<typename traits::cls>;

    static constexpr uint8_t result = type_tag<typename traits::result>();
    static constexpr std::array<uint8_t, traits::arity> params = []<size_t... I>(std::index_sequence<I...>) {
        return std::array<uint8_t, traits::arity>{type_tag<std::tuple_element_t<I, typename traits::params>>()...};
    }(std::make_index_sequence<traits::arity>{});
    static constexpr bool variadic = traits::arity == 1 && params[0] == FORGE_TYPE_ARGS;

    static constexpr bool valid_result = result != invalid_type && result != FORGE_TYPE_ARGS;
    static constexpr bool valid_params = [] {
        for (uint8_t p : params) {
            if (p == invalid_type || p == FORGE_TYPE_VOID || (p == FORGE_TYPE_ARGS && !variadic)) {
                return false;
            }
        }
        return true;
    }();
};

// Argument `v` (already checked by the host to be of P's type) as a P.
template <class P>
decltype(auto) from_abi(const forge_value& v)
{
    using U = std::remove_cvref_t<P>;
    if constexpr (std::is_same_v<U, bool>) {
        return v.as.b;
    } else if constexpr (std::is_same_v<U, int32_t>) {
        return v.as.i32;
    } else if constexpr (std::is_same_v<U, int64_t>) {
        return v.as.i64;
    } else if constexpr (std::is_same_v<U, double>) {
        return v.as.f64;
    } else if constexpr (std::is_same_v<U, std::string_view>) {
        return std::string_view(v.as.str.data, v.as.str.len);
    } else {
        static_assert(std::is_same_v<U, std::string>);
        return std::string(v.as.str.data, v.as.str.len);
    }
}

template <class R>
void set_result(forge_call* call, R&& r)
{
    using U = std::remove_cvref_t<R>;
    if constexpr (std::is_same_v<U, std::string> || std::is_same_v<U, std::string_view>) {
        std::string_view s = r;
        call->return_str(call->ctx, s.data(), s.size());
    } else {
        call->result = to_abi(static_cast<U>(r));
    }
}

inline void fail(forge_call* call, std::string_view msg)
{
    call->fail(call->ctx, msg.data(), msg.size());
}

// The C entry point of method F: unpacks the arguments, calls F, packs its
// result; exceptions become call->fail.
template <auto F>
void thunk(void* instance, forge_call* call) noexcept
{
    using info = method_info<F>;
    using traits = typename info::traits;
    try {
        auto& self = *static_cast<typename traits::cls*>(instance);
        if (!info::variadic && call->arg_count != traits::arity) {
            fail(call, "wrong number of arguments");
            return;
        }
        auto invoke = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            if constexpr (info::variadic) {
                return std::invoke(F, self,
                                   forge::args(call->caller ? call->caller : "", {call->args, call->arg_count}));
            } else {
                return std::invoke(F, self,
                                   from_abi<std::tuple_element_t<I, typename traits::params>>(call->args[I])...);
            }
        };
        constexpr auto seq = std::make_index_sequence<info::variadic ? 0 : traits::arity>{};
        if constexpr (info::result == FORGE_TYPE_VOID) {
            invoke(seq);
        } else {
            set_result(call, invoke(seq));
        }
    } catch (const std::exception& e) {
        fail(call, e.what());
    } catch (...) {
        fail(call, "unknown exception");
    }
}

// The host's events, set when the library is initialized. One per binary: each
// shared library has its own copy, and so does the host application.
inline const forge_events*& events()
{
    static const forge_events* e = nullptr;
    return e;
}

} // namespace detail

// A service being registered: add its methods.
template <class T>
class service_ref {
public:
    service_ref(const forge_registrar* r, int32_t id, std::string_view name) : r_(r), id_(id), name_(name) { }

    // Exports method F (a member function pointer, or `R f(T&, P...)`) as
    // `name`. `param_names` name its parameters in generated bindings
    // (missing ones are argN). `flags`: forge::any_thread, or 0.
    template <auto F>
    service_ref& method(std::string_view name, std::initializer_list<std::string_view> param_names = {},
                        uint32_t flags = 0)
    {
        using info = detail::method_info<F>;
        static_assert(std::is_same_v<typename info::cls, T>, "the method belongs to another class");
        static_assert(info::valid_result, "unsupported forge result type: use void, int32_t, int64_t, double, "
                                          "bool, std::string or std::string_view");
        static_assert(info::valid_params, "unsupported forge parameter type: use int32_t, int64_t, double, bool, "
                                          "std::string_view, std::string, or a single const forge::args&");

        std::vector<std::string> names;
        for (size_t i = 0; i < info::params.size(); ++i) {
            names.push_back(i < param_names.size() ? std::string(*(param_names.begin() + i)) : std::format("arg{}", i));
        }
        std::vector<const char*> name_ptrs;
        for (const std::string& n : names) {
            name_ptrs.push_back(n.c_str());
        }
        const std::string method_name(name);
        const forge_signature sig{info::params.data(), name_ptrs.data(), static_cast<uint32_t>(info::params.size()),
                                  info::result, flags};
        if (r_->add_method(r_->host, id_, method_name.c_str(), &sig, &detail::thunk<F>) != 0) {
            throw std::runtime_error(std::format("cannot register method {}.{}", name_, name));
        }
        return *this;
    }

    [[nodiscard]] int32_t id() const { return id_; }

private:
    const forge_registrar* r_;
    int32_t id_;
    std::string name_;
};

// What a library's init function gets: registers services with the host.
class registrar {
public:
    explicit registrar(const forge_registrar* r) : r_(r)
    {
        if (r_ == nullptr || r_->abi_version != FORGE_ABI_VERSION) {
            throw std::runtime_error("incompatible forge ABI version");
        }
        detail::events() = r_->events;
    }

    // Registers a T made from `ctor_args` as service `name`; the host owns it
    // from now on and destroys it when the library is unloaded.
    template <class T, class... A>
    service_ref<T> service(std::string_view name, A&&... ctor_args)
    {
        auto instance = std::make_unique<T>(std::forward<A>(ctor_args)...);
        const std::string service_name(name);
        const int32_t id =
            r_->add_service(r_->host, service_name.c_str(), instance.get(), [](void* p) { delete static_cast<T*>(p); });
        if (id < 0) {
            throw std::runtime_error(std::format("cannot register service {} (name taken or invalid)", name));
        }
        static_cast<void>(instance.release()); // owned by the host now
        return service_ref<T>(r_, id, name);
    }

    [[nodiscard]] const forge_registrar* abi() const { return r_; }

private:
    const forge_registrar* r_;
};

// Runs `init(registrar&)` for a C entry point: 0 on success, 1 on failure.
template <class F>
int32_t run_library_init(const forge_registrar* r, F&& init) noexcept
{
    try {
        registrar reg(r);
        std::forward<F>(init)(reg);
        return 0;
    } catch (...) {
        return 1;
    }
}

// An event this library (or host) sends to plugins; its name is interned on
// first use. Arguments: int32_t, int64_t, double, bool, strings. Without a host
// (tools loading the library), nothing is delivered.
class event {
public:
    explicit constexpr event(std::string_view name) : name_(name) { }

    [[nodiscard]] bool wanted() const
    {
        const forge_events* e = detail::events();
        return e && e->wanted(e->host, id(e));
    }

    // Now, to the subscribers until one handles it: its result, or 0. Main
    // thread only; elsewhere it is posted.
    template <class... A>
    int32_t send(const A&... args) const
    {
        const forge_events* e = detail::events();
        if (!e) {
            return 0;
        }
        const forge_value values[sizeof...(A) + 1] = {to_abi(args)..., {}};
        return e->send(e->host, id(e), values, sizeof...(A));
    }

    // Queued for every subscriber, delivered on the host's next pump. Any thread.
    template <class... A>
    void post(const A&... args) const
    {
        const forge_events* e = detail::events();
        if (!e) {
            return;
        }
        const forge_value values[sizeof...(A) + 1] = {to_abi(args)..., {}};
        e->post(e->host, id(e), values, sizeof...(A));
    }

private:
    int32_t id(const forge_events* e) const
    {
        int32_t id = id_.load(std::memory_order_relaxed);
        if (id < 0) {
            id = e->intern(e->host, name_.data(), name_.size());
            id_.store(id, std::memory_order_relaxed);
        }
        return id;
    }

    std::string_view name_;
    mutable std::atomic<int32_t> id_{-1};
};

// Called from the posting thread after each post: lets an event loop that
// sleeps wake up and pump.
inline void set_event_waker(void (*wake)(void*), void* ctx)
{
    if (const forge_events* e = detail::events()) {
        e->set_waker(e->host, wake, ctx);
    }
}

} // namespace forge

// Defines the exported entry point of a shared library: `init` is a function
// `void(forge::registrar&)` that registers its services.
#define FORGE_LIBRARY_ENTRY(init)                                                                                      \
    extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar* forge_registrar_)                        \
    {                                                                                                                  \
        return ::forge::run_library_init(forge_registrar_, init);                                                      \
    }

// ---------------------------------------------------------------- reflection

namespace forge {

// Annotation marking a class as a service: `struct FORGE_SERVICE logger_t { ... };`
struct service_tag { };
inline constexpr service_tag service_annotation{};
// Annotation marking a method safe to call from any thread.
struct any_thread_tag { };
inline constexpr any_thread_tag any_thread_annotation{};

} // namespace forge

#if FORGE_HAS_REFLECTION

#define FORGE_SERVICE [[= ::forge::service_annotation]]
#define FORGE_ANY_THREAD [[= ::forge::any_thread_annotation]]

namespace forge {

namespace detail {

namespace meta = std::meta;

// "logger_t" -> "logger"
consteval const char* service_name(meta::info type)
{
    std::string_view name = meta::identifier_of(type);
    if (name.ends_with("_t")) {
        name.remove_suffix(2);
    }
    return std::define_static_string(name);
}

consteval std::vector<const char*> param_names(meta::info fn)
{
    std::vector<const char*> out;
    for (meta::info p : meta::parameters_of(fn)) {
        std::string name =
            meta::has_identifier(p) ? std::string(meta::identifier_of(p)) : "arg" + std::to_string(out.size());
        out.push_back(std::define_static_string(name));
    }
    return out;
}

// Every public, non-static, non-special member function is exported.
consteval std::vector<meta::info> exported_methods(meta::info type)
{
    std::vector<meta::info> out;
    for (meta::info m : meta::members_of(type, meta::access_context::unchecked())) {
        if (meta::is_function(m) && meta::is_public(m) && !meta::is_static_member(m)
            && !meta::is_special_member_function(m) && !meta::is_operator_function(m)
            && !meta::is_conversion_function(m) && !meta::is_deleted(m)) {
            out.push_back(m);
        }
    }
    return out;
}

// Every class in the global namespace annotated with forge::service.
consteval std::vector<meta::info> annotated_services()
{
    std::vector<meta::info> out;
    for (meta::info m : meta::members_of(^^::, meta::access_context::unchecked())) {
        if (meta::is_type(m) && !meta::is_type_alias(m) && meta::is_class_type(m)
            && !meta::annotations_of_with_type(m, ^^service_tag).empty()) {
            out.push_back(m);
        }
    }
    return out;
}

} // namespace detail

// Registers T, with every public method, as a service: named `name`, or after
// the class ("logger_t" -> "logger").
template <class T>
void register_service(registrar& r, std::string_view name = detail::service_name(^^T))
{
    static_assert(std::is_default_constructible_v<T>, "forge services must be default constructible");
    namespace meta = std::meta;
    static constexpr auto methods = std::define_static_array(detail::exported_methods(^^T));

    auto svc = r.service<T>(name);
    template for (constexpr meta::info m : methods)
    {
        static constexpr auto names = std::define_static_array(detail::param_names(m));
        constexpr uint32_t flags = meta::annotations_of_with_type(m, ^^any_thread_tag).empty() ? 0u : any_thread;
        const forge_registrar* abi = r.abi();
        using info = detail::method_info<&[:m:]>;
        static_assert(info::valid_result && info::valid_params,
                      "unsupported parameter or result type in a forge method");
        std::vector<const char*> name_ptrs(names.begin(), names.end());
        const forge_signature sig{info::params.data(), name_ptrs.data(), static_cast<uint32_t>(info::params.size()),
                                  info::result, flags};
        constexpr const char* method = std::define_static_string(meta::identifier_of(m));
        if (abi->add_method(abi->host, svc.id(), method, &sig, &detail::thunk<&[:m:]>) != 0) {
            throw std::runtime_error(std::format("cannot register method {}.{}", name, method));
        }
    }
}

// Registers each of T... (see register_service).
template <class... T>
void register_services(registrar& r)
{
    (register_service<T>(r), ...);
}

} // namespace forge

// Defines the exported entry point of a shared library, registering every
// FORGE_SERVICE class declared (in the global namespace) before this line.
// Put it at the end of a source file that includes the services' headers.
#define FORGE_LIBRARY()                                                                                                \
    extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar* forge_registrar_)                        \
    {                                                                                                                  \
        return ::forge::run_library_init(forge_registrar_, [](::forge::registrar& r) {                                 \
            static constexpr auto services = std::define_static_array(::forge::detail::annotated_services());          \
            template for (constexpr std::meta::info s : services)                                                      \
            {                                                                                                          \
                ::forge::register_service<typename[:s:]>(r);                                                           \
            }                                                                                                          \
        });                                                                                                            \
    }

#else

#define FORGE_SERVICE
#define FORGE_ANY_THREAD

#if defined(FORGE_TOOLING_ONLY)
// Editors and analyzers without reflection (clangd, see .clangd): the file
// still parses, only the registration is left out.
#define FORGE_LIBRARY() extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar*);
#else
#define FORGE_LIBRARY()                                                                                                \
    static_assert(false, "FORGE_LIBRARY() needs C++26 reflection (GCC 16: -std=c++26 -freflection); "                  \
                         "register services with FORGE_LIBRARY_ENTRY and forge::registrar instead");
#endif

#endif // FORGE_HAS_REFLECTION
