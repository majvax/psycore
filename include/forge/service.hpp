// Forge service SDK: expose C++ classes and functions to plugins (WebAssembly
// or Lua) as typed services. Needs C++26 static reflection (GCC 16:
// -std=c++26 -freflection; linking forge::sdk passes them on).
//
// A service is a named set of methods plugins call: the public methods of an
// object, or the functions of a namespace. It lives in the host application, or
// in a shared library the host loads: the code is the same, only the entry
// point differs.
//
// Reflection writes the bindings: every public method (or function), with its
// parameters' names.
//
//     struct FORGE_SERVICE logger_t {            // service "logger" (trailing _t dropped)
//         void log(const forge::args& args);     // variadic method "log"
//         FORGE_ANY_THREAD int64_t count() const;// callable from plugin workers too
//         FORGE_IGNORE void flush(FILE*);        // not exported
//     };
//     namespace FORGE_SERVICE FORGE_ANY_THREAD text {   // service "text": its functions
//         std::string upper(std::string_view s);
//     }
//
//     FORGE_LIBRARY()                            // a shared library: registers every FORGE_SERVICE
//
//     // In the host: a namespace of them, as a library (services made from `state`)...
//     namespace [[= forge::library("app")]] app { struct FORGE_SERVICE logger_t { ... }; ... }
//     registry.add_library<^^app>(state);
//     // ...or one at a time, with a name and constructor arguments...
//     registry.add_library("app", [&](forge::registrar& r) {
//         forge::bind<scores>(r, "scores", app_state);   // every public method, on a scores(app_state)
//         forge::bind<^^text>(r);                        // every function of namespace text
//         FORGE_BIND_ANNOTATED(r);                       // ...or every FORGE_SERVICE declared so far
//     });
//
// For finer control (other names, a subset of the methods), the registrar
// also takes methods one by one:
//
//     r.service<scores>("scores", app_state)
//         .method<&scores::add>("add", {"player", "points"})
//         .method<&scores::leader>("leader", {}, forge::any_thread);
//     r.service("math").function<&square_root>("sqrt", {"x"});  // plain functions: no object
//
// Permissions: what a plugin must be granted to call a method (docs/permissions.md).
// A service's own are scoped under its name (`user.write`); global ones
// (`networking`) are declared by the host (Registry::declare_permission) or
// a library (registrar::permission) first. On a class or a namespace, they
// apply to each of its methods; on a method, they add to those:
//
//     class FORGE_SERVICE [[= forge::perm::scoped("read")]] user_t {    // user.read
//         [[= forge::perm::scoped("write")]] [[= forge::perm::global("networking")]]
//         std::vector<std::string> fetch_and_update();                  // + user.write, networking
//     };
//     r.service<user_t>("user").method<&user_t::fetch_and_update>("fetch_and_update", {},
//                                                                 forge::requires_("user.write", "networking"));
//
// Parameter and return types: int32_t, int64_t, double, bool, std::string_view,
// std::string (and void results), or a single `const forge::args&` parameter
// for variadic methods. Exceptions thrown by a method become errors returned
// to the plugin (Rust `Err`, a Lua error); they never cross the ABI.
//
// Events call plugins back (see forge_events in <forge/abi.h>). They are typed:
// declared once, with the types of their arguments (the same as parameters'),
// then checked at compile time where they are sent:
//
//     inline constexpr forge::event<int64_t> saved{"notes.saved", {"id"}};
//     r.event(saved);                             // declared with the library's services
//     saved.post(id);                             // any thread, delivered on the host's next pump
//     if (key.wanted()) handled = key.send(code) != 0; // now, main thread
//
// Editors whose compiler has no reflection yet (clangd) define
// FORGE_TOOLING_ONLY: the annotations expand to nothing and registration is
// left out, so sources still parse (see the end of this file).
#pragma once

#include <forge/abi.h>
#include <forge/codec.hpp>
#include <forge/error.hpp>
#include <forge/value.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__cpp_impl_reflection)
#define FORGE_HAS_REFLECTION 1
#include <meta>
#include <ranges>
#elif defined(FORGE_TOOLING_ONLY)
#define FORGE_HAS_REFLECTION 0 // editors and analyzers only: see the end of this file
#else
#error "forge needs C++26 static reflection (GCC 16: -std=c++26 -freflection; forge::sdk passes them on)"
#endif

namespace forge {

// Method flag: safe to call from any thread (plugin workers may call it).
inline constexpr uint32_t any_thread = FORGE_METHOD_ANY_THREAD;
// Method flag: it blocks (the network, a disk), so only plugin workers may
// call it, from a task; never the main thread. Implies any_thread.
inline constexpr uint32_t worker_only = FORGE_METHOD_WORKER_ONLY | FORGE_METHOD_ANY_THREAD;

// The permissions a method needs (all of them), by their full names:
// service_ref::method<&user_t::fetch>("fetch", {}, forge::requires_("user.write", "networking")).
struct permission_list {
    std::vector<std::string> names;
};

template <class... S>
    requires(std::constructible_from<std::string, S> && ...)
permission_list requires_(S&&... names)
{
    return {{std::string(std::forward<S>(names))...}};
}

namespace perm {

// Annotations: a permission a service's methods need (on the class or the
// namespace) or a method needs (on it).
#if defined(__cpp_impl_reflection)
// One of the service's own, under its name: scoped("write") on service user is user.write.
struct scoped {
    const char* scope;
    consteval explicit scoped(std::string_view s) : scope(std::define_static_string(s)) { }
};
// One declared by the host or a library: global("networking").
struct global {
    const char* name;
    consteval explicit global(std::string_view s) : name(std::define_static_string(s)) { }
};
#else
struct scoped {
    const char* scope;
    constexpr explicit scoped(const char* s) : scope(s) { }
};
struct name;
struct global {
    const char* name;
    constexpr explicit global(const char* s) : name(s) { }
};
#endif

} // namespace perm

namespace detail {

inline constexpr type_ref invalid_type = 0xFFFFFFFF;
// A structured type (or bytes): its reference comes from the host, at
// registration (forge::codec<T>::add).
inline constexpr type_ref structured_type = 0xFFFFFFFE;

// FORGE_TYPE_* of a C++ parameter or result type, or structured_type.
template <class T>
consteval type_ref type_tag()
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
    } else if constexpr (encodable<U>) {
        return structured_type;
    } else {
        return invalid_type;
    }
}

// Registers structured types with the host, through its forge_registrar
// (forge::codec<T>::add calls these).
class registrar_types {
public:
    explicit registrar_types(const forge_registrar* r) : r_(r) { }

    type_ref add_list(type_ref element) { return add({FORGE_KIND_LIST, nullptr, element, nullptr, 0}); }
    type_ref add_option(type_ref element) { return add({FORGE_KIND_OPTION, nullptr, element, nullptr, 0}); }
    type_ref add_record(std::string_view name, const std::vector<field>& fields)
    {
        const std::string record(name);
        std::vector<forge_field> abi;
        abi.reserve(fields.size());
        for (const field& f : fields) {
            abi.push_back({f.name.c_str(), f.type});
        }
        return add({FORGE_KIND_RECORD, record.c_str(), 0, abi.data(), static_cast<uint32_t>(abi.size())});
    }

private:
    type_ref add(const forge_type_desc& desc)
    {
        const type_ref t = r_->add_type(r_->host, &desc);
        if (t == 0) {
            throw std::runtime_error(desc.name != nullptr ? std::format("cannot register type {}", desc.name)
                                                          : std::string("cannot register a type"));
        }
        return t;
    }

    const forge_registrar* r_;
};

// The type reference of T, registering it first if it is structured.
template <class T>
type_ref type_ref_of(const forge_registrar* r)
{
    using U = std::remove_cvref_t<T>;
    if constexpr (type_tag<U>() == structured_type) {
        registrar_types sink(r);
        return register_type<U>(sink);
    } else {
        return type_tag<U>();
    }
}

// std::expected<T, forge::error>: a method that may fail with a code. Its
// signature's result is T's.
template <class R>
struct result_of {
    using type = R;
    static constexpr bool expected = false;
};
template <class T>
struct result_of<std::expected<T, error>> {
    using type = T;
    static constexpr bool expected = true;
};

template <class C, class R, class... P>
struct fn_base {
    using cls = C; // the object it is called on; void for a plain function
    using result = R;
    using params = std::tuple<P...>;
    static constexpr size_t arity = sizeof...(P);
};

// What a method looks like, from its pointer: a member function, or a free
// function taking the service object first (`R f(C&, P...)`).
template <class F>
struct fn_traits;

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

// A plain function: no object (`R f(P...)`).
template <class F>
struct free_fn_traits;

template <class R, class... P>
struct free_fn_traits<R (*)(P...)> : fn_base<void, R, P...> { };
template <class R, class... P>
struct free_fn_traits<R (*)(P...) noexcept> : fn_base<void, R, P...> { };

template <auto F, class Traits>
struct callable_info {
    using traits = Traits;
    using cls = std::remove_const_t<typename traits::cls>;
    static constexpr bool bound = !std::is_void_v<cls>;

    using result_type = typename result_of<std::remove_cvref_t<typename traits::result>>::type;
    static constexpr bool expected = result_of<std::remove_cvref_t<typename traits::result>>::expected;
    static constexpr type_ref result = type_tag<result_type>();
    static constexpr std::array<type_ref, traits::arity> params = []<size_t... I>(std::index_sequence<I...>) {
        return std::array<type_ref, traits::arity>{type_tag<std::tuple_element_t<I, typename traits::params>>()...};
    }(std::make_index_sequence<traits::arity>{});
    static constexpr bool variadic = traits::arity == 1 && params[0] == FORGE_TYPE_ARGS;

    static constexpr bool valid_result = result != invalid_type && result != FORGE_TYPE_ARGS;
    static constexpr bool valid_params = [] {
        for (type_ref p : params) {
            if (p == invalid_type || p == FORGE_TYPE_VOID || (p == FORGE_TYPE_ARGS && !variadic)) {
                return false;
            }
        }
        return true;
    }();
};

// A method called on the service's object.
template <auto F>
using method_info = callable_info<F, fn_traits<decltype(F)>>;
// A plain function (a service without object, or a namespace's).
template <auto F>
using function_info = callable_info<F, free_fn_traits<decltype(F)>>;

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
    } else if constexpr (std::is_same_v<U, std::string>) {
        return std::string(v.as.str.data, v.as.str.len);
    } else {
        // Encoded, and already validated by the host against U's type; the
        // decoder checks again (with a generous depth: the host's limit applied).
        return forge::decode<U>(std::string_view(v.as.str.data, v.as.str.len), 1024);
    }
}

template <class R>
void set_result(forge_call* call, R&& r)
{
    using U = std::remove_cvref_t<R>;
    if constexpr (std::is_same_v<U, std::string> || std::is_same_v<U, std::string_view>) {
        std::string_view s = r;
        call->return_str(call->ctx, s.data(), s.size());
    } else if constexpr (type_tag<U>() == structured_type) {
        const std::string bytes = forge::encode(r);
        call->return_str(call->ctx, bytes.data(), bytes.size());
    } else {
        call->result = to_abi(static_cast<U>(r));
    }
}

inline void fail(forge_call* call, std::string_view msg, int32_t code = FORGE_ERROR_FAILED)
{
    call->fail(call->ctx, code, msg.data(), msg.size());
}

// The call the current thread is in (thunk sets it), or null.
inline const forge_call*& current_call()
{
    thread_local const forge_call* call = nullptr;
    return call;
}

// The C entry point of F: unpacks the arguments, calls F (on the service's
// object, a Self, when it has one), packs its result; exceptions become
// call->fail. Self may derive from the class F belongs to.
template <auto F, class Info = method_info<F>, class Self = typename Info::cls>
void thunk(void* instance, forge_call* call) noexcept
{
    using traits = typename Info::traits;
    struct scope {
        const forge_call* saved;
        explicit scope(const forge_call* c) : saved(std::exchange(current_call(), c)) { }
        ~scope() { current_call() = saved; }
        scope(const scope&) = delete;
        scope& operator=(const scope&) = delete;
    } in_call(call);
    try {
        if (!Info::variadic && call->arg_count != traits::arity) {
            fail(call, "wrong number of arguments", FORGE_ERROR_INVALID_ARGUMENT);
            return;
        }
        auto invoke = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            auto run = [&](auto&&... args) -> decltype(auto) {
                if constexpr (Info::bound) {
                    return std::invoke(F, *static_cast<Self*>(instance), std::forward<decltype(args)>(args)...);
                } else {
                    return std::invoke(F, std::forward<decltype(args)>(args)...);
                }
            };
            if constexpr (Info::variadic) {
                return run(forge::args(call->caller ? call->caller : "", {call->args, call->arg_count}));
            } else {
                return run(from_abi<std::tuple_element_t<I, typename traits::params>>(call->args[I])...);
            }
        };
        constexpr auto seq = std::make_index_sequence<Info::variadic ? 0 : traits::arity>{};
        if constexpr (Info::expected) {
            auto r = invoke(seq);
            if (!r.has_value()) {
                fail(call, r.error().message, r.error().code);
            } else if constexpr (Info::result != FORGE_TYPE_VOID) {
                set_result(call, *std::move(r));
            }
        } else if constexpr (Info::result == FORGE_TYPE_VOID) {
            invoke(seq);
        } else {
            set_result(call, invoke(seq));
        }
    } catch (const error& e) {
        fail(call, e.message, e.code);
    } catch (const std::exception& e) {
        fail(call, e.what());
    } catch (...) {
        fail(call, "unknown exception");
    }
}

// Registers one method of service `id` with the host. Throws on refusal.
template <class Info>
void add_method(const forge_registrar* r, int32_t id, std::string_view service, std::string_view name,
                std::span<const char* const> param_names, uint32_t flags, forge_method_fn fn,
                std::span<const std::string> permissions = {})
{
    using traits = typename Info::traits;
    const std::string method_name(name);
    // Structured types are registered first: their references come from the host.
    const auto params = [&]<size_t... I>(std::index_sequence<I...>) {
        return std::array<type_ref, traits::arity>{type_ref_of<std::tuple_element_t<I, typename traits::params>>(r)...};
    }(std::make_index_sequence<traits::arity>{});
    const type_ref result = type_ref_of<typename Info::result_type>(r);
    std::vector<const char*> perms;
    perms.reserve(permissions.size());
    for (const std::string& p : permissions) {
        perms.push_back(p.c_str());
    }
    const forge_signature sig{params.data(), param_names.data(), static_cast<uint32_t>(params.size()), result,
                              flags,         perms.data(),       static_cast<uint32_t>(perms.size())};
    if (r->add_method(r->host, id, method_name.c_str(), &sig, fn) != 0) {
        throw std::runtime_error(std::format("cannot register method {}.{}", service, name));
    }
}

// `count` parameter names: `given`, then argN for the missing ones.
inline std::vector<std::string> param_names_or_default(size_t count, std::initializer_list<std::string_view> given)
{
    std::vector<std::string> names;
    names.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        names.push_back(i < given.size() ? std::string(*(given.begin() + i)) : std::format("arg{}", i));
    }
    return names;
}

// Registers F (described by Info) with the names in `param_names`.
template <auto F, class Info, class Self>
void add_described(const forge_registrar* r, int32_t id, std::string_view service, std::string_view name,
                   std::initializer_list<std::string_view> param_names, uint32_t flags,
                   const permission_list& permissions = {})
{
    static_assert(Info::valid_result, "unsupported forge result type: use void, int32_t, int64_t, double, "
                                      "bool, std::string, std::string_view, or an encodable type "
                                      "(std::vector, std::optional, a record struct: see forge/codec.hpp)");
    static_assert(Info::valid_params, "unsupported forge parameter type: use int32_t, int64_t, double, bool, "
                                      "std::string_view, std::string, an encodable type (std::vector, "
                                      "std::optional, a record struct: see forge/codec.hpp), or a single "
                                      "const forge::args&");
    const std::vector<std::string> names = param_names_or_default(Info::params.size(), param_names);
    std::vector<const char*> ptrs;
    ptrs.reserve(names.size());
    for (const std::string& n : names) {
        ptrs.push_back(n.c_str());
    }
    add_method<Info>(r, id, service, name, ptrs, flags, &thunk<F, Info, Self>, permissions.names);
}

// The host's events, set when the library is initialized. One per binary: each
// shared library has its own copy, and so does the host application.
inline const forge_events*& events()
{
    static const forge_events* e = nullptr;
    return e;
}

} // namespace detail

template <class... A>
class event;

// A service being registered: add its methods. T is the service's object, or
// void for a service made of plain functions.
template <class T>
class service_ref {
public:
    service_ref(const forge_registrar* r, int32_t id, std::string_view name) : r_(r), id_(id), name_(name) { }

    // Exports method F (a member function pointer of T or of a base of T, or
    // `R f(T&, P...)`) as `name`. `param_names` name its parameters in
    // generated bindings (missing ones are argN). `flags`: forge::any_thread, or 0.
    template <auto F>
    service_ref& method(std::string_view name, std::initializer_list<std::string_view> param_names = {},
                        uint32_t flags = 0)
    {
        static_assert(!std::is_void_v<T>, "this service has no object: export plain functions with function<&f>()");
        using info = detail::method_info<F>;
        static_assert(std::is_same_v<typename info::cls, T> || std::is_base_of_v<typename info::cls, T>,
                      "the method belongs to another class");
        detail::add_described<F, info, T>(r_, id_, name_, name, param_names, flags);
        return *this;
    }

    // The same, for a method needing `permissions` (forge::requires_(...)).
    template <auto F>
    service_ref& method(std::string_view name, std::initializer_list<std::string_view> param_names,
                        const permission_list& permissions, uint32_t flags = 0)
    {
        static_assert(!std::is_void_v<T>, "this service has no object: export plain functions with function<&f>()");
        using info = detail::method_info<F>;
        static_assert(std::is_same_v<typename info::cls, T> || std::is_base_of_v<typename info::cls, T>,
                      "the method belongs to another class");
        detail::add_described<F, info, T>(r_, id_, name_, name, param_names, flags, permissions);
        return *this;
    }

    // Exports plain function F (`R f(P...)`, no object) as `name`.
    template <auto F>
    service_ref& function(std::string_view name, std::initializer_list<std::string_view> param_names = {},
                          uint32_t flags = 0)
    {
        detail::add_described<F, detail::function_info<F>, void>(r_, id_, name_, name, param_names, flags);
        return *this;
    }

    // The same, for a function needing `permissions` (forge::requires_(...)).
    template <auto F>
    service_ref& function(std::string_view name, std::initializer_list<std::string_view> param_names,
                          const permission_list& permissions, uint32_t flags = 0)
    {
        detail::add_described<F, detail::function_info<F>, void>(r_, id_, name_, name, param_names, flags, permissions);
        return *this;
    }

    [[nodiscard]] int32_t id() const { return id_; }
    [[nodiscard]] const std::string& name() const { return name_; }

private:
    const forge_registrar* r_;
    int32_t id_;
    std::string name_;
};

// During a call to one of your methods, from a plugin (on the thread that
// runs it): the caller's id, "" outside a call.
inline std::string_view caller()
{
    const forge_call* c = detail::current_call();
    return c != nullptr && c->caller != nullptr ? std::string_view(c->caller) : std::string_view();
}

// During a call to one of your methods: the arguments the caller's manifest
// gives permission `permission` ([permissions.<name>]), as JSON text; "" if
// it gives none (or outside a call). What your service makes of them is up
// to it: the hosts a networking permission allows, a quota...
inline std::string_view permission_arguments(std::string_view permission)
{
    const forge_call* c = detail::current_call();
    if (c == nullptr || c->permission_arguments == nullptr) {
        return {};
    }
    const char* json = nullptr;
    const size_t len = c->permission_arguments(c->ctx, permission.data(), permission.size(), &json);
    return json != nullptr ? std::string_view(json, len) : std::string_view();
}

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
    // from now on and destroys it when the library is unloaded. Without T
    // (`service("math")`), a service of plain functions, with no object.
    template <class T = void, class... A>
    service_ref<T> service(std::string_view name, A&&... ctor_args)
    {
        const std::string service_name(name);
        int32_t id = -1;
        if constexpr (std::is_void_v<T>) {
            static_assert(sizeof...(A) == 0, "a service without an object has no constructor arguments");
            id = r_->add_service(r_->host, service_name.c_str(), nullptr, [](void*) { });
        } else {
            auto instance = std::make_unique<T>(std::forward<A>(ctor_args)...);
            id = r_->add_service(r_->host, service_name.c_str(), instance.get(),
                                 [](void* p) { delete static_cast<T*>(p); });
            if (id >= 0) {
                static_cast<void>(instance.release()); // owned by the host now
            }
        }
        if (id < 0) {
            throw std::runtime_error(std::format("cannot register service {} (name taken or invalid)", name));
        }
        return service_ref<T>(r_, id, name);
    }

    // Registers `object`, which stays the caller's, as service `name` (or
    // named after its class: "editor_t" -> "editor"), with every public
    // method of T, as forge::bind<T> does. The host calls into this object,
    // never a copy, and never destroys it: it must outlive the library (for
    // the host's own, the runtime). For objects the application makes and
    // uses itself.
    template <class T>
    service_ref<T> bind(T& object);
    template <class T>
    service_ref<T> bind(std::string_view name, T& object);

    // Declares event `e` (its name and the types of its arguments): plugins
    // and the host can subscribe to it, and it can be sent. Throws if it is
    // invalid, or was declared with other types.
    template <class... A>
    void event(const forge::event<A...>& e);

    // Declares permission `name` ([a-z0-9_] segments joined by dots, at most
    // 128 bytes), with what it gives, for the user. Declaring it again
    // changes nothing. Throws if the name is invalid.
    void permission(std::string_view name, std::string_view description = {})
    {
        const std::string n(name);
        const std::string d(description);
        if (r_->declare_permission == nullptr || r_->declare_permission(r_->host, n.c_str(), d.c_str()) != 0) {
            throw std::runtime_error(std::format("cannot declare permission '{}'", name));
        }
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

namespace detail {

// What an event's argument of type A is as a forge_value: strings borrowed
// from `arg`, structured values encoded into `storage`.
template <class A, class B>
forge_value event_value(const B& arg, std::string& storage)
{
    constexpr type_ref t = type_tag<A>();
    if constexpr (t == structured_type) {
        if constexpr (std::is_same_v<std::remove_cvref_t<B>, A>) {
            storage = forge::encode(arg);
        } else {
            storage = forge::encode(A(arg));
        }
        forge_value v{FORGE_TYPE_ENCODED, {}};
        v.as.str = {storage.data(), storage.size()};
        return v;
    } else if constexpr (t == FORGE_TYPE_STR) {
        return to_abi(std::string_view(arg));
    } else {
        return to_abi(static_cast<A>(arg));
    }
}

// The values of an event's arguments; `storage` holds the encoded ones.
template <class... A, class... B>
std::array<forge_value, sizeof...(A) + 1> event_values(std::array<std::string, sizeof...(A) + 1>& storage,
                                                       const B&... args)
{
    static_assert(sizeof...(A) == sizeof...(B), "wrong number of event arguments");
    return [&]<size_t... I>(std::index_sequence<I...>) {
        return std::array<forge_value, sizeof...(A) + 1>{event_value<A>(args, storage[I])..., forge_value{}};
    }(std::index_sequence_for<A...>{});
}

} // namespace detail

// A typed event: its name, and the types of its arguments (int32_t, int64_t,
// double, bool, std::string_view (or std::string), or an encodable type:
// std::vector, std::optional, a record struct). Declare it with
// registrar::event; plugins subscribe to it by name, and get its arguments
// with these types. A constant expression:
//
//     inline constexpr forge::event<std::string_view, int64_t> joined{"app.joined", {"player", "level"}};
//
// send and post go to the host this binary registered with (detail::events():
// a library, or the host application itself); Events::send(e, ...) to a
// given runtime. Without a host (a bindings generator loading a library),
// nothing is delivered.
// Who sends an event: the host and libraries only (host), or plugins too
// (plugins: forge::plugins_emit).
enum class event_emit : uint8_t {
    host,
    plugins,
};
inline constexpr event_emit plugins_emit = event_emit::plugins;

template <class... A>
class event {
public:
    // (Editors without reflection cannot tell records apart: not checked there.)
    static_assert(!FORGE_HAS_REFLECTION
                      || ((detail::type_tag<A>() != detail::invalid_type && detail::type_tag<A>() != FORGE_TYPE_VOID
                           && detail::type_tag<A>() != FORGE_TYPE_ARGS)
                          && ...),
                  "unsupported event argument type: use int32_t, int64_t, double, bool, std::string_view, "
                  "std::string, or an encodable type (std::vector, std::optional, a record struct)");

    using names_type = std::array<std::string_view, sizeof...(A)>;
    static constexpr size_t arity = sizeof...(A);

    // `names` name the arguments in generated bindings (argN if empty).
    // `permission`: what a plugin must be granted to get it ("" for none);
    // declared, or one of a service of the same library's ("user.observe"
    // for event user.changed). `emit`: forge::plugins_emit lets plugins send
    // it too (those listing it in integration.events.emit, and holding
    // `permission`); by default only the host and libraries do.
    constexpr explicit event(std::string_view name, names_type names = {}, std::string_view permission = {},
                             event_emit emit = event_emit::host)
        : name_(name)
        , names_(names)
        , permission_(permission)
        , emit_(emit)
    {
    }

    [[nodiscard]] constexpr std::string_view name() const { return name_; }
    [[nodiscard]] constexpr const names_type& names() const { return names_; }
    [[nodiscard]] constexpr std::string_view permission() const { return permission_; }
    [[nodiscard]] constexpr event_emit emit() const { return emit_; }

    // Whether anyone subscribed to it: skip building costly arguments.
    [[nodiscard]] bool wanted() const
    {
        const forge_events* e = detail::events();
        return e != nullptr && e->wanted(e->host, id(e));
    }

    // Now, to the subscribers until one handles it: its result, or 0. Main
    // thread only; elsewhere it is posted.
    template <class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    int32_t send(const B&... args) const
    {
        const forge_events* e = detail::events();
        if (e == nullptr) {
            return 0;
        }
        std::array<std::string, sizeof...(A) + 1> storage;
        const auto values = detail::event_values<A...>(storage, args...);
        return e->send(e->host, id(e), values.data(), sizeof...(A));
    }

    // Queued for every subscriber, delivered on the host's next pump. Any thread.
    template <class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    void post(const B&... args) const
    {
        const forge_events* e = detail::events();
        if (e == nullptr) {
            return;
        }
        std::array<std::string, sizeof...(A) + 1> storage;
        const auto values = detail::event_values<A...>(storage, args...);
        e->post(e->host, id(e), values.data(), sizeof...(A));
    }

private:
    int32_t id(const forge_events* e) const { return e->intern(e->host, name_.data(), name_.size()); }

    std::string_view name_;
    names_type names_;
    std::string_view permission_;
    event_emit emit_;
};

template <class... A>
void registrar::event(const forge::event<A...>& e)
{
    if (r_->add_event == nullptr) {
        throw std::runtime_error("this host cannot declare events");
    }
    const std::string name(e.name());
    const std::array<type_ref, sizeof...(A) + 1> params{detail::type_ref_of<A>(r_)..., 0};
    const std::vector<std::string> names = [&] {
        std::vector<std::string> out;
        for (size_t i = 0; i < sizeof...(A); ++i) {
            out.push_back(e.names()[i].empty() ? std::format("arg{}", i) : std::string(e.names()[i]));
        }
        return out;
    }();
    std::array<const char*, sizeof...(A) + 1> ptrs{};
    for (size_t i = 0; i < names.size(); ++i) {
        ptrs[i] = names[i].c_str();
    }
    const std::string permission(e.permission());
    const char* perm = permission.c_str();
    const forge_signature sig{params.data(),
                              ptrs.data(),
                              static_cast<uint32_t>(sizeof...(A)),
                              FORGE_TYPE_VOID,
                              e.emit() == event_emit::plugins ? uint32_t{FORGE_EVENT_PLUGINS_EMIT} : 0u,
                              &perm,
                              permission.empty() ? 0u : 1u};
    if (r_->add_event(r_->host, name.c_str(), &sig) != 0) {
        throw std::runtime_error(
            std::format("cannot declare event {} (invalid, or declared with other types, permissions or emitters)", name));
    }
}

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

// Annotation marking a class or a namespace as a service:
// `struct FORGE_SERVICE logger_t { ... };`, `namespace FORGE_SERVICE text { ... }`.
struct service_tag { };
inline constexpr service_tag service_annotation{};
// Annotation marking a method safe to call from any thread; on a class or a
// namespace, all of its methods.
struct any_thread_tag { };
inline constexpr any_thread_tag any_thread_annotation{};
// Annotation marking a method callable from workers only (forge::worker_only);
// on a class or a namespace, all of its methods.
struct worker_only_tag { };
inline constexpr worker_only_tag worker_only_annotation{};
// Annotation keeping a public method (or a namespace's function) out of the service.
struct ignore_tag { };
inline constexpr ignore_tag ignore_annotation{};
// Annotations marking a namespace-scope `forge::event<...>` variable as an
// event of the library, and a `forge::permission_info` one as a permission it
// declares: FORGE_BIND_ANNOTATED declares them, and the library's schema
// lists them (forge_add_services).
struct event_tag { };
inline constexpr event_tag event_annotation{};
struct permission_tag { };
inline constexpr permission_tag permission_annotation{};

// A permission a library declares, with what it gives, for the user:
//     FORGE_PERMISSION inline constexpr forge::permission_info networking{"networking", "Reach the network"};
struct permission_info {
    std::string_view name;
    std::string_view description;
};

// Forge's own modules (forge/modules/*.hpp): libraries the host may bind.
namespace modules {
}

#if FORGE_HAS_REFLECTION
// Annotation naming a service (on its class or namespace) or a method other
// than its C++ name: `class [[= forge::name("scores")]] FORGE_SERVICE scores_service`.
struct name {
    const char* value;
    consteval explicit name(std::string_view s) : value(std::define_static_string(s)) { }
};
// Annotation naming a library (a namespace: Registry::add_library<^^ns>)
// other than the namespace's name: `namespace [[= forge::library("world")]] world { ... }`.
struct library {
    const char* value;
    consteval explicit library(std::string_view s) : value(std::define_static_string(s)) { }
};
#endif

} // namespace forge

#if FORGE_HAS_REFLECTION

// Any annotation, for headers editors without reflection read too:
// FORGE_ANNOTATE(forge::name("scores")) is [[= forge::name("scores")]].
#define FORGE_ANNOTATE(...) [[= __VA_ARGS__]]
#define FORGE_SERVICE [[= ::forge::service_annotation]]
#define FORGE_ANY_THREAD [[= ::forge::any_thread_annotation]]
#define FORGE_WORKER_ONLY [[= ::forge::worker_only_annotation]]
#define FORGE_IGNORE [[= ::forge::ignore_annotation]]
#define FORGE_EVENT [[= ::forge::event_annotation]]
#define FORGE_PERMISSION [[= ::forge::permission_annotation]]

namespace forge {

namespace detail {

namespace meta = std::meta;

consteval bool annotated(meta::info entity, meta::info tag)
{
    return !meta::annotations_of_with_type(entity, tag).empty();
}

// Whether `entity` has a forge::name annotation, and its value. (Not a
// pointer compared with nullptr: GCC's sanitizers make that non-constant.)
consteval bool has_annotated_name(meta::info entity)
{
    return !meta::annotations_of_with_type(entity, ^^::forge::name).empty();
}
consteval const char* annotated_name(meta::info entity)
{
    return meta::extract<::forge::name>(meta::annotations_of_with_type(entity, ^^::forge::name).front()).value;
}

// Its forge::name, or "logger_t" -> "logger"; a namespace keeps its name.
consteval const char* service_name(meta::info entity)
{
    if (has_annotated_name(entity)) {
        return annotated_name(entity);
    }
    std::string_view name = meta::identifier_of(entity);
    if (!meta::is_namespace(entity) && name.ends_with("_t")) {
        name.remove_suffix(2);
    }
    return std::define_static_string(name);
}

// Library `ns`'s name: its forge::library, or the namespace's.
consteval const char* library_name(meta::info ns)
{
    if (!meta::annotations_of_with_type(ns, ^^::forge::library).empty()) {
        return meta::extract<::forge::library>(meta::annotations_of_with_type(ns, ^^::forge::library).front()).value;
    }
    return std::define_static_string(meta::identifier_of(ns));
}

// What member `m` is exported as: its forge::name, or its own.
consteval const char* member_name(meta::info m)
{
    return has_annotated_name(m) ? annotated_name(m) : std::define_static_string(meta::identifier_of(m));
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

// What a reflected service can export: functions with a name, not deleted,
// not marked FORGE_IGNORE.
consteval bool exportable(meta::info m)
{
    return meta::is_function(m) && !meta::is_deleted(m) && !meta::is_operator_function(m)
           && !meta::is_conversion_function(m) && !meta::is_literal_operator(m) && meta::has_identifier(m)
           && !annotated(m, ^^ignore_tag);
}

// The public, non-static, non-special member functions of `type`, then those
// of its public bases that none of its own members hides (as C++ name lookup).
consteval void collect_methods(meta::info type, std::vector<meta::info>& out, std::vector<std::string_view>& hidden)
{
    const auto ctx = meta::access_context::unchecked();
    std::vector<std::string_view> own;
    for (meta::info m : meta::members_of(type, ctx)) {
        if (!meta::is_function(m) || !meta::has_identifier(m) || meta::is_special_member_function(m)) {
            continue;
        }
        const std::string_view name = meta::identifier_of(m);
        own.push_back(name);
        if (std::ranges::find(hidden, name) == hidden.end() && meta::is_public(m) && !meta::is_static_member(m)
            && exportable(m)) {
            out.push_back(m);
        }
    }
    hidden.insert(hidden.end(), own.begin(), own.end());
    for (meta::info base : meta::bases_of(type, ctx)) {
        if (meta::is_public(base)) {
            collect_methods(meta::type_of(base), out, hidden);
        }
    }
}

consteval std::vector<meta::info> exported_methods(meta::info type)
{
    std::vector<meta::info> out;
    std::vector<std::string_view> hidden;
    collect_methods(type, out, hidden);
    return out;
}

// The functions of namespace `ns` (not those of nested namespaces).
consteval std::vector<meta::info> exported_functions(meta::info ns)
{
    std::vector<meta::info> out;
    for (meta::info m : meta::members_of(ns, meta::access_context::unchecked())) {
        if (exportable(m)) {
            out.push_back(m);
        }
    }
    return out;
}

consteval std::vector<meta::info> exported(meta::info entity)
{
    return meta::is_namespace(entity) ? exported_functions(entity) : exported_methods(entity);
}

// Why `members` cannot all be exported under their names: overloads (every
// method needs its own name), or "" if they can.
consteval std::string_view name_clash(meta::info entity, std::span<const meta::info> members)
{
    for (size_t i = 0; i < members.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (std::string_view(member_name(members[i])) == member_name(members[j])) {
                return std::define_static_string(std::string("forge: ") + std::string(meta::display_string_of(entity))
                                                 + " has two methods named '" + std::string(member_name(members[i]))
                                                 + "': overloads cannot be exported, rename one or mark it "
                                                   "FORGE_IGNORE");
            }
        }
    }
    return "";
}

consteval std::string_view unsupported_message(meta::info m)
{
    return std::define_static_string(
        std::string("forge: ") + std::string(meta::display_string_of(m))
        + " has a parameter or result type plugins cannot use (int32_t, int64_t, double, bool, std::string, "
          "std::string_view, void results, or a single const forge::args&); mark it FORGE_IGNORE to leave it out");
}

// The scopes of the perm::scoped annotations on `entity`.
consteval std::vector<const char*> scoped_permissions(meta::info entity)
{
    std::vector<const char*> out;
    for (meta::info a : meta::annotations_of_with_type(entity, ^^perm::scoped)) {
        out.push_back(meta::extract<perm::scoped>(a).scope);
    }
    return out;
}

// The names of the perm::global annotations on `entity`.
consteval std::vector<const char*> global_permissions(meta::info entity)
{
    std::vector<const char*> out;
    for (meta::info a : meta::annotations_of_with_type(entity, ^^perm::global)) {
        out.push_back(meta::extract<perm::global>(a).name);
    }
    return out;
}

// The permissions a member of service `service` annotated so needs.
template <meta::info Entity>
std::vector<std::string> annotated_permissions(std::string_view service)
{
    static constexpr auto scoped = std::define_static_array(scoped_permissions(Entity));
    static constexpr auto global = std::define_static_array(global_permissions(Entity));
    std::vector<std::string> out;
    for (const char* scope : scoped) {
        out.push_back(std::format("{}.{}", service, scope));
    }
    for (const char* name : global) {
        out.emplace_back(name);
    }
    return out;
}

// Registers member M (a method of Self, or a namespace's function) of
// Entity: with Entity's permissions and its own.
template <meta::info Entity, meta::info M, class Self>
void add_reflected_member(const forge_registrar* r, int32_t id, std::string_view service, uint32_t inherited)
{
    using info = std::conditional_t<std::is_void_v<Self>, function_info<&[:M:]>, method_info<&[:M:]>>;
    static_assert(info::valid_result && info::valid_params, unsupported_message(M));
    static constexpr auto names = std::define_static_array(param_names(M));
    constexpr uint32_t flags =
        (annotated(M, ^^any_thread_tag) ? any_thread : 0u) | (annotated(M, ^^worker_only_tag) ? worker_only : 0u);
    static constexpr const char* name = member_name(M);
    std::vector<std::string> permissions = annotated_permissions<Entity>(service);
    std::ranges::move(annotated_permissions<M>(service), std::back_inserter(permissions));
    add_method<info>(r, id, service, name, names, flags | inherited, &thunk<&[:M:], info, Self>, permissions);
}

// Registers the methods of Entity (class Self, or a namespace with Self void)
// as those of service `id`.
template <meta::info Entity, class Self>
void add_reflected(const forge_registrar* r, int32_t id, std::string_view service)
{
    static constexpr auto members = std::define_static_array(exported(Entity));
    static_assert(name_clash(Entity, members).empty(), name_clash(Entity, members));
    constexpr uint32_t inherited = (annotated(Entity, ^^any_thread_tag) ? any_thread : 0u)
                                   | (annotated(Entity, ^^worker_only_tag) ? worker_only : 0u);
    template for (constexpr meta::info m : members)
    {
        add_reflected_member<Entity, m, Self>(r, id, service, inherited);
    }
}

// Namespaces never searched for annotated services: the standard library's,
// forge's and implementation-reserved ones. Unnamed namespaces are searched.
consteval bool searched(meta::info ns)
{
    if (!meta::has_identifier(ns)) {
        return true;
    }
    const std::string_view name = meta::identifier_of(ns);
    return name != "std" && name != "forge" && !name.starts_with("__");
}

consteval void collect_annotated(meta::info scope, std::vector<meta::info>& out)
{
    for (meta::info m : meta::members_of(scope, meta::access_context::unchecked())) {
        if (meta::is_namespace(m) && !meta::is_namespace_alias(m)) {
            if (searched(m)) {
                if (annotated(m, ^^service_tag)) {
                    out.push_back(m);
                }
                collect_annotated(m, out);
            }
        } else if (meta::is_type(m) && !meta::is_type_alias(m) && meta::is_class_type(m)
                   && annotated(m, ^^service_tag)) {
            out.push_back(m);
        }
    }
}

// Every class and namespace annotated FORGE_SERVICE, at any depth, declared
// before the point this is evaluated at.
consteval std::vector<meta::info> annotated_services()
{
    std::vector<meta::info> out;
    collect_annotated(^^::, out);
    return out;
}

consteval void collect_annotated_variables(meta::info scope, meta::info tag, meta::info type,
                                           std::vector<meta::info>& out)
{
    for (meta::info m : meta::members_of(scope, meta::access_context::unchecked())) {
        if (meta::is_namespace(m) && !meta::is_namespace_alias(m)) {
            if (searched(m)) {
                collect_annotated_variables(m, tag, type, out);
            }
        } else if (meta::is_variable(m) && annotated(m, tag)) {
            const meta::info t = meta::remove_cvref(meta::type_of(m));
            if (type != meta::info{} ? t != type
                                     : !(meta::has_template_arguments(t) && meta::template_of(t) == ^^::forge::event)) {
                throw std::meta::exception(std::string(meta::display_string_of(m))
                                               + (type != meta::info{}
                                                      ? ": FORGE_PERMISSION is for forge::permission_info variables"
                                                      : ": FORGE_EVENT is for forge::event<...> variables"),
                                           m);
            }
            out.push_back(m);
        }
    }
}

// Every namespace-scope variable annotated FORGE_EVENT (forge::event<...>),
// or FORGE_PERMISSION (forge::permission_info), declared before this point.
consteval std::vector<meta::info> annotated_events()
{
    std::vector<meta::info> out;
    collect_annotated_variables(^^::, ^^event_tag, meta::info{}, out);
    return out;
}
consteval std::vector<meta::info> annotated_permissions()
{
    std::vector<meta::info> out;
    collect_annotated_variables(^^::, ^^permission_tag, ^^permission_info, out);
    return out;
}

// The namespace annotated forge::library(name), in the global namespace or
// in forge::modules (Forge's own modules are libraries too), or {} if none.
consteval meta::info find_library_namespace(meta::info scope, std::string_view name)
{
    for (meta::info m : meta::members_of(scope, meta::access_context::unchecked())) {
        if (!meta::is_namespace(m) || meta::is_namespace_alias(m)) {
            continue;
        }
        if (!meta::annotations_of_with_type(m, ^^::forge::library).empty()
            && std::string_view(library_name(m)) == name) {
            return m;
        }
        if (searched(m)) {
            if (const meta::info found = find_library_namespace(m, name); found != meta::info{}) {
                return found;
            }
        }
    }
    return {};
}
consteval meta::info library_namespace(std::string_view name)
{
    if (const meta::info found = find_library_namespace(^^::, name); found != meta::info{}) {
        return found;
    }
    return find_library_namespace(^^::forge::modules, name);
}

// The same, in library `ns` only (and itself, if it is a FORGE_SERVICE).
consteval std::vector<meta::info> library_services(meta::info ns)
{
    std::vector<meta::info> out;
    if (annotated(ns, ^^service_tag)) {
        out.push_back(ns);
    }
    collect_annotated(ns, out);
    return out;
}
consteval std::vector<meta::info> library_events(meta::info ns)
{
    std::vector<meta::info> out;
    collect_annotated_variables(ns, ^^event_tag, meta::info{}, out);
    return out;
}
consteval std::vector<meta::info> library_permissions(meta::info ns)
{
    std::vector<meta::info> out;
    collect_annotated_variables(ns, ^^permission_tag, ^^permission_info, out);
    return out;
}

// The index of the first of A... a T can be made from, or sizeof...(A).
template <class T, class... A>
consteval size_t constructor_argument()
{
    size_t i = 0;
    size_t found = sizeof...(A);
    ((found == sizeof...(A) && std::is_constructible_v<T, A&> ? found = i : 0, ++i), ...);
    return found;
}

// The index of the first of A... that is a T (not const): the service's own
// object, bound as it is. sizeof...(A) if none.
template <class T, class... A>
consteval size_t object_argument()
{
    size_t i = 0;
    size_t found = sizeof...(A);
    ((found == sizeof...(A) && std::is_same_v<A, T> ? found = i : 0, ++i), ...);
    return found;
}

} // namespace detail

template <class T>
service_ref<T> registrar::bind(std::string_view name, T& object)
{
    static_assert(std::is_class_v<T> && !std::is_const_v<T>, "registrar::bind(object): a non-const object of a class");
    const std::string service_name(name);
    // No deleter: the object is the caller's.
    const int32_t id = r_->add_service(r_->host, service_name.c_str(), &object, [](void*) { });
    if (id < 0) {
        throw std::runtime_error(std::format("cannot register service {} (name taken or invalid)", name));
    }
    service_ref<T> svc(r_, id, name);
    detail::add_reflected<^^T, T>(r_, id, svc.name());
    return svc;
}

template <class T>
service_ref<T> registrar::bind(T& object)
{
    return bind(detail::service_name(^^T), object);
}

// Registers service `name`, made of every public method of T (those declared
// in T and those it inherits publicly, except FORGE_IGNORE ones), on a T made
// from `ctor_args`. Methods annotated FORGE_ANY_THREAD, or all of them if T
// is, can be called from plugin workers.
template <class T, class... A>
service_ref<T> bind(registrar& r, std::string_view name, A&&... ctor_args)
{
    static_assert(std::is_class_v<T>, "forge::bind<T>: T must be a class");
    auto svc = r.service<T>(name, std::forward<A>(ctor_args)...);
    detail::add_reflected<^^T, T>(r.abi(), svc.id(), svc.name());
    return svc;
}

// The same, on a default-constructed T, named after the class ("logger_t" -> "logger").
template <class T>
service_ref<T> bind(registrar& r)
{
    static_assert(std::is_default_constructible_v<T>,
                  "forge::bind<T>(r): T is not default constructible; pass its name and constructor arguments");
    return bind<T>(r, detail::service_name(^^T));
}

// Registers a namespace (^^ns: every function in it, as a service without an
// object) or a class (^^T: as bind<T>(r, name)), named `name` or after it.
template <std::meta::info Entity>
void bind(registrar& r, std::string_view name = detail::service_name(Entity))
{
    if constexpr (std::meta::is_namespace(Entity)) {
        static_assert(!std::meta::is_namespace_alias(Entity), "forge::bind: give the namespace, not an alias of it");
        static_assert(!detail::exported_functions(Entity).empty(), "forge::bind: the namespace has no function");
        auto svc = r.service(name);
        detail::add_reflected<Entity, void>(r.abi(), svc.id(), svc.name());
    } else {
        static_assert(std::meta::is_type(Entity) && std::meta::is_class_type(Entity),
                      "forge::bind: give a namespace (^^ns) or a class (^^T)");
        using T = typename[:Entity:];
        static_assert(std::is_default_constructible_v<T>,
                      "forge::bind<^^T>: T is not default constructible; use forge::bind<T>(r, name, args...)");
        bind<T>(r, name);
    }
}

namespace detail {

// Binds annotated service `Entity` of a library: the first of `args` that is
// a T itself (bound as it is, still the caller's), else a T made from all of
// `args` if it can be, else from the first it can be made from, else by
// default.
template <std::meta::info Entity, class... A>
void bind_library_service(registrar& r, A&... args)
{
    if constexpr (std::meta::is_namespace(Entity)) {
        bind<Entity>(r);
    } else {
        using T = typename[:Entity:];
        constexpr std::string_view name = service_name(Entity);
        constexpr size_t own = object_argument<T, A...>();
        constexpr size_t one = constructor_argument<T, A...>();
        if constexpr (own < sizeof...(A)) {
            r.bind(name, std::get<own>(std::tie(args...))); // the caller's object itself
        } else if constexpr (sizeof...(A) > 1 && std::is_constructible_v<T, A&...>) {
            bind<T>(r, name, args...);
        } else if constexpr (one < sizeof...(A)) {
            bind<T>(r, name, std::get<one>(std::tie(args...)));
        } else {
            static_assert(std::is_default_constructible_v<T>,
                          "forge: an annotated service is not among the arguments given, can't be made from them, "
                          "nor by default");
            bind<T>(r, name);
        }
    }
}

} // namespace detail

// Registers library `Library` (^^ns, a namespace): its FORGE_PERMISSIONs,
// then its FORGE_SERVICE classes and namespaces, at any depth (and ns itself
// if it is one), then its FORGE_EVENTs. A class T is, in this order: the
// first of `args` that is a T (that object itself, which stays yours: see
// registrar::bind), a T made from all of `args`, a T made from the first one
// it can be (as an lvalue: a T(state&) refers to yours), or a default T.
// Registry::add_library<^^ns>(args...) calls it.
template <std::meta::info Library, class... A>
void bind_library(registrar& r, A&... args)
{
    static_assert(std::meta::is_namespace(Library) && !std::meta::is_namespace_alias(Library),
                  "forge::bind_library<^^ns>: ns is a namespace");
    static constexpr auto permissions = std::define_static_array(detail::library_permissions(Library));
    static constexpr auto services = std::define_static_array(detail::library_services(Library));
    static constexpr auto events = std::define_static_array(detail::library_events(Library));
    static_assert(!services.empty() || !events.empty(),
                  "forge::bind_library<^^ns>: ns has no FORGE_SERVICE and no FORGE_EVENT");
    // (GCC 16 -Wshadow sees an expansion statement's variable as shadowing itself.)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
    template for (constexpr std::meta::info p : permissions)
    {
        r.permission([:p:].name, [:p:].description);
    }
    template for (constexpr std::meta::info s : services)
    {
        detail::bind_library_service<s>(r, args...);
    }
    template for (constexpr std::meta::info e : events)
    {
        r.event([:e:]);
    }
#pragma GCC diagnostic pop
}

// Registers T as a service with every public method (see bind).
template <class T>
void register_service(registrar& r, std::string_view name = detail::service_name(^^T))
{
    bind<T>(r, name);
}

// Registers each of T... (see register_service).
template <class... T>
void register_services(registrar& r)
{
    (register_service<T>(r), ...);
}

} // namespace forge

// Registers, with `registrar` (a forge::registrar&), every class and namespace
// annotated FORGE_SERVICE declared before this point, in any namespace (but
// std and forge), after declaring the FORGE_PERMISSION ones, and before the
// FORGE_EVENT ones (the order their schema lists them in). Each class is
// bound as forge::bind_library does, from the objects given after the
// registrar: one that is the service's class is bound itself, and stays
// yours. For the host itself, on objects it owns:
//
//     registry.add_library("app", [&](forge::registrar& r) { FORGE_BIND_ANNOTATED(r, editor, settings); });
// (GCC 16 -Wshadow sees an expansion statement's variable as shadowing itself.)
#define FORGE_BIND_ANNOTATED(registrar, ...)                                                                           \
    do {                                                                                                               \
        _Pragma("GCC diagnostic push")                                                                                 \
            _Pragma("GCC diagnostic ignored \"-Wshadow\"") static constexpr auto forge_permissions_ =                  \
                std::define_static_array(::forge::detail::annotated_permissions());                                    \
        static constexpr auto forge_annotated_ = std::define_static_array(::forge::detail::annotated_services());      \
        static constexpr auto forge_events_ = std::define_static_array(::forge::detail::annotated_events());           \
        template for (constexpr std::meta::info forge_permission_ : forge_permissions_)                                \
        {                                                                                                              \
            (registrar).permission([:forge_permission_:].name, [:forge_permission_:].description);                     \
        }                                                                                                              \
        template for (constexpr std::meta::info forge_service_ : forge_annotated_)                                     \
        {                                                                                                              \
            ::forge::detail::bind_library_service<forge_service_>(registrar __VA_OPT__(, ) __VA_ARGS__);               \
        }                                                                                                              \
        template for (constexpr std::meta::info forge_event_ : forge_events_)                                          \
        {                                                                                                              \
            (registrar).event([:forge_event_:]);                                                                       \
        }                                                                                                              \
        _Pragma("GCC diagnostic pop")                                                                                  \
    } while (false)

// Defines the exported entry point of a shared library, registering every
// class and namespace annotated FORGE_SERVICE declared before this line (see
// FORGE_BIND_ANNOTATED). Put it at the end of a source file that includes the
// services' headers.
#define FORGE_LIBRARY()                                                                                                \
    extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar* forge_registrar_)                        \
    {                                                                                                                  \
        return ::forge::run_library_init(forge_registrar_, [](::forge::registrar& r) { FORGE_BIND_ANNOTATED(r); });    \
    }

#else // FORGE_TOOLING_ONLY

// Editors and analyzers whose compiler has no reflection yet (clangd, see
// .clangd): the file still parses, only the registration is left out.
#define FORGE_ANNOTATE(...)
#define FORGE_SERVICE
#define FORGE_ANY_THREAD
#define FORGE_WORKER_ONLY
#define FORGE_IGNORE
#define FORGE_EVENT
#define FORGE_PERMISSION
#define FORGE_LIBRARY() extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar*);
#define FORGE_BIND_ANNOTATED(registrar, ...) static_cast<void>(registrar)

namespace forge {
// Declared only, so that calls still type-check (^^ns cannot be parsed).
template <class T, class... A>
service_ref<T> bind(registrar& r, std::string_view name, A&&... ctor_args);
template <class T>
service_ref<T> bind(registrar& r);
template <class T>
void register_service(registrar& r, std::string_view name = {});
template <class... T>
void register_services(registrar& r);
} // namespace forge

#endif // FORGE_HAS_REFLECTION
