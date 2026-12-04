// Forge library SDK: write native services usable by WASM plugins.
// Requires C++26 static reflection (P2996) and annotations (P3394),
// e.g. GCC 16 with -std=c++26 -freflection.
//
//     struct FORGE_SERVICE logger_t {            // service "logger" (trailing _t dropped)
//         void log(const forge::args& args);     // variadic method "log"
//         int64_t count() const;                 // typed method "count"
//     };
//
//     FORGE_LIBRARY()                            // once, at the end of the file
//
// Every public non-static member function of a service is exported under its
// own name (no overloads). Parameter / return types: int32_t, int64_t, double,
// bool, std::string_view, std::string (+ void return), or a single
// `const forge::args&` parameter for variadic methods.
//
// FORGE_SERVICE is `[[=forge::service]]`; spelling the annotation directly works
// too, but the macro keeps tools without reflection (clangd) able to parse the
// file: for them, registration is compiled out and the rest of the API remains.
#pragma once

#if defined(__clang__) && !defined(__cpp_impl_reflection)
#define FORGE_TOOLING_ONLY 1
#else
#define FORGE_TOOLING_ONLY 0
#endif

#include "../forge_abi.h"

#include <cstdint>
#include <cstring>
#include <format>
#if !FORGE_TOOLING_ONLY
#include <meta>
#endif
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace forge {

// Alternative i is FORGE_TYPE_* i + 1.
using value = std::variant<int32_t, int64_t, double, bool, std::string_view>;

inline value to_value(const forge_value& v)
{
    switch (v.type) {
    case FORGE_TYPE_I32: return v.as.i32;
    case FORGE_TYPE_I64: return v.as.i64;
    case FORGE_TYPE_F64: return v.as.f64;
    case FORGE_TYPE_BOOL: return v.as.b;
    case FORGE_TYPE_STR: return std::string_view(v.as.str.data, v.as.str.len);
    }
    throw std::runtime_error("invalid value type");
}

inline std::string to_string(const value& v)
{
    return std::visit([](auto x) { return std::format("{}", x); }, v);
}

// Converts only when no information is lost (brace-init rejects narrowing).
template <class T>
std::optional<T> as(const value& v)
{
    return std::visit([](auto x) -> std::optional<T> {
        if constexpr (requires { T{x}; }) return T{x};
        else return std::nullopt;
    }, v);
}

// Arguments of a variadic call, plus who made it.
class args {
public:
    args(std::string_view caller, std::span<const forge_value> raw)
        : caller_(caller), values_(raw | std::views::transform(to_value) | std::ranges::to<std::vector>()) {}

    std::string_view caller() const { return caller_; }
    size_t size() const { return values_.size(); }
    const value& operator[](size_t i) const { return values_.at(i); }
    auto begin() const { return values_.begin(); }
    auto end() const { return values_.end(); }

    template <class T>
    T get(size_t i) const
    {
        if (auto v = as<T>((*this)[i])) return *v;
        throw std::runtime_error(std::format("argument {} has the wrong type", i));
    }

private:
    std::string_view caller_;
    std::vector<value> values_;
};

// Annotation marking a class as a service: `struct FORGE_SERVICE logger_t { ... };`
struct service_tag {};
inline constexpr service_tag service{};

} // namespace forge

#if FORGE_TOOLING_ONLY

#define FORGE_SERVICE
#define FORGE_LIBRARY()

#else

#define FORGE_SERVICE [[=forge::service]]

namespace forge {

namespace detail {

namespace meta = std::meta;

inline constexpr uint8_t invalid_type = 0xFF;

consteval uint8_t type_tag(meta::info type)
{
    type = meta::dealias(meta::remove_cvref(type));
    if (type == ^^void) return FORGE_TYPE_VOID;
    if (type == meta::dealias(^^int32_t)) return FORGE_TYPE_I32;
    if (type == meta::dealias(^^int64_t)) return FORGE_TYPE_I64;
    if (type == ^^double) return FORGE_TYPE_F64;
    if (type == ^^bool) return FORGE_TYPE_BOOL;
    if (type == meta::dealias(^^std::string) || type == meta::dealias(^^std::string_view)) return FORGE_TYPE_STR;
    if (type == ^^forge::args) return FORGE_TYPE_ARGS;
    return invalid_type;
}

consteval std::vector<uint8_t> param_tags(meta::info fn)
{
    std::vector<uint8_t> out;
    for (meta::info p : meta::parameters_of(fn)) out.push_back(type_tag(meta::type_of(p)));
    return out;
}

consteval std::vector<const char*> param_names(meta::info fn)
{
    std::vector<const char*> out;
    for (meta::info p : meta::parameters_of(fn)) {
        std::string name = meta::has_identifier(p) ? std::string(meta::identifier_of(p))
                                                   : "arg" + std::to_string(out.size());
        out.push_back(std::define_static_string(name));
    }
    return out;
}

consteval std::vector<meta::info> param_types(meta::info fn)
{
    std::vector<meta::info> out;
    for (meta::info p : meta::parameters_of(fn)) out.push_back(meta::remove_cvref(meta::type_of(p)));
    return out;
}

// Everything the host and the thunk need to know about method M.
template <meta::info M>
struct method_meta {
    static constexpr auto params = std::define_static_array(param_tags(M));
    static constexpr auto names = std::define_static_array(param_names(M));
    static constexpr auto types = std::define_static_array(param_types(M));
    static constexpr uint8_t result = type_tag(meta::return_type_of(M));
    static constexpr bool variadic = params.size() == 1 && params[0] == FORGE_TYPE_ARGS;

    static constexpr bool valid = [] {
        if (result == invalid_type || result == FORGE_TYPE_ARGS) return false;
        for (uint8_t p : params) {
            if (p == invalid_type || p == FORGE_TYPE_VOID || (p == FORGE_TYPE_ARGS && !variadic)) return false;
        }
        return true;
    }();
};

template <class R>
void set_result(forge_call* call, R&& r)
{
    if constexpr (std::is_convertible_v<R, std::string_view>) {
        std::string_view s = r;
        call->return_str(call->ctx, s.data(), s.size());
    } else {
        value v = r;
        call->result.type = static_cast<uint8_t>(v.index() + 1);
        std::visit([&](auto x) {
            if constexpr (std::is_same_v<decltype(x), int32_t>) call->result.as.i32 = x;
            else if constexpr (std::is_same_v<decltype(x), int64_t>) call->result.as.i64 = x;
            else if constexpr (std::is_same_v<decltype(x), double>) call->result.as.f64 = x;
            else if constexpr (std::is_same_v<decltype(x), bool>) call->result.as.b = x;
        }, v);
    }
}

template <meta::info M>
void thunk(void* instance, forge_call* call) noexcept
{
    using info = method_meta<M>;
    using C = [:meta::parent_of(M):];
    try {
        auto& self = *static_cast<C*>(instance);
        auto invoke = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            if constexpr (info::variadic) {
                return self.[:M:](args(call->caller, {call->args, call->arg_count}));
            } else {
                // The host already checked the types against the signature.
                return self.[:M:](*as<typename[:info::types[I]:]>(to_value(call->args[I]))...);
            }
        };
        constexpr auto seq = std::make_index_sequence<info::variadic ? 0 : info::types.size()>{};
        if constexpr (info::result == FORGE_TYPE_VOID) {
            invoke(seq);
        } else {
            set_result(call, invoke(seq));
        }
    } catch (const std::exception& e) {
        call->fail(call->ctx, e.what(), std::strlen(e.what()));
    } catch (...) {
        call->fail(call->ctx, "unknown exception", 17);
    }
}

// "logger_t" -> "logger"
consteval const char* service_name(meta::info type)
{
    std::string_view name = meta::identifier_of(type);
    if (name.ends_with("_t")) name.remove_suffix(2);
    return std::define_static_string(name);
}

// Every public, non-static, non-special member function is exported.
consteval std::vector<meta::info> exported_methods(meta::info type)
{
    return meta::members_of(type, meta::access_context::unchecked())
         | std::views::filter([](meta::info m) {
               return meta::is_function(m) && meta::is_public(m) && !meta::is_static_member(m)
                   && !meta::is_special_member_function(m) && !meta::is_operator_function(m)
                   && !meta::is_conversion_function(m) && !meta::is_deleted(m);
           })
         | std::ranges::to<std::vector>();
}

// Every class in the global namespace annotated with forge::service.
consteval std::vector<meta::info> annotated_services()
{
    return meta::members_of(^^::, meta::access_context::unchecked())
         | std::views::filter([](meta::info m) {
               return meta::is_type(m) && !meta::is_type_alias(m) && meta::is_class_type(m)
                   && !meta::annotations_of_with_type(m, ^^service_tag).empty();
           })
         | std::ranges::to<std::vector>();
}

template <class T>
void register_service(const forge_registrar* r)
{
    static_assert(std::is_default_constructible_v<T>, "forge services must be default constructible");
    static constexpr const char* name = service_name(^^T);
    static constexpr auto methods = std::define_static_array(exported_methods(^^T));

    auto* instance = new T();
    int32_t id = r->add_service(r->host, name, instance, [](void* p) { delete static_cast<T*>(p); });
    if (id < 0) {
        delete instance;
        throw std::runtime_error(std::format("cannot register service {}", name));
    }

    template for (constexpr meta::info m : methods) {
        using info = method_meta<m>;
        static_assert(info::valid, "unsupported parameter or return type in a forge method");
        constexpr const char* method = std::define_static_string(meta::identifier_of(m));
        forge_signature sig{info::params.data(), info::names.data(),
                            static_cast<uint32_t>(info::params.size()), info::result};
        if (r->add_method(r->host, id, method, &sig, &thunk<m>) != 0) {
            throw std::runtime_error(std::format("cannot register method {}.{}", name, method));
        }
    }
}

} // namespace detail

} // namespace forge

// Defines the library entry point, registering every FORGE_SERVICE class
// declared (in the global namespace) before this line. Put it at the end of the file.
#define FORGE_LIBRARY()                                                                 \
    extern "C" FORGE_EXPORT int32_t forge_library_init(const forge_registrar* r)        \
    {                                                                                   \
        if (r == nullptr || r->abi_version != FORGE_ABI_VERSION) return 1;             \
        try {                                                                           \
            static constexpr auto services =                                            \
                std::define_static_array(forge::detail::annotated_services());          \
            template for (constexpr std::meta::info s : services) {                     \
                forge::detail::register_service<typename[:s:]>(r);                      \
            }                                                                           \
            return 0;                                                                   \
        } catch (...) {                                                                 \
            return 1;                                                                   \
        }                                                                               \
    }

#endif // FORGE_TOOLING_ONLY
