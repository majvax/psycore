// C++ view of the values that cross the Forge ABI. Shared by the host and by
// the service SDK; C++20, no dependency but <forge/abi.h>.
#pragma once

#include <forge/abi.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace forge {

// Alternative i is FORGE_TYPE_* i + 1.
using value = std::variant<int32_t, int64_t, double, bool, std::string_view>;

// The value a forge_value holds. Strings are borrowed, not copied.
inline value to_value(const forge_value& v)
{
    switch (v.type) {
    case FORGE_TYPE_I32: return v.as.i32;
    case FORGE_TYPE_I64: return v.as.i64;
    case FORGE_TYPE_F64: return v.as.f64;
    case FORGE_TYPE_BOOL: return v.as.b;
    case FORGE_TYPE_STR: return std::string_view(v.as.str.data, v.as.str.len);
    default: throw std::invalid_argument(std::format("invalid forge value type {}", v.type));
    }
}

// The forge_value for a C++ value. Strings are borrowed: `v` must outlive it.
inline forge_value to_abi(int32_t v)
{
    forge_value x{FORGE_TYPE_I32, {}};
    x.as.i32 = v;
    return x;
}
inline forge_value to_abi(int64_t v)
{
    forge_value x{FORGE_TYPE_I64, {}};
    x.as.i64 = v;
    return x;
}
inline forge_value to_abi(double v)
{
    forge_value x{FORGE_TYPE_F64, {}};
    x.as.f64 = v;
    return x;
}
inline forge_value to_abi(bool v)
{
    forge_value x{FORGE_TYPE_BOOL, {}};
    x.as.b = v;
    return x;
}
inline forge_value to_abi(std::string_view v)
{
    forge_value x{FORGE_TYPE_STR, {}};
    x.as.str = {v.data(), v.size()};
    return x;
}
inline forge_value to_abi(const std::string& v)
{
    return to_abi(std::string_view(v));
}
inline forge_value to_abi(const char* v)
{
    return to_abi(std::string_view(v));
}
inline forge_value to_abi(const value& v)
{
    return std::visit([](auto x) { return to_abi(x); }, v);
}

inline std::string to_string(const value& v)
{
    return std::visit([](auto x) { return std::format("{}", x); }, v);
}

// Converts only when no information is lost (brace-init rejects narrowing).
template <class T>
std::optional<T> as(const value& v)
{
    return std::visit(
        [](auto x) -> std::optional<T> {
            if constexpr (requires { T{x}; }) {
                return T{x};
            } else {
                return std::nullopt;
            }
        },
        v);
}

// Arguments of a variadic call (or of an event), plus who made it.
class args {
public:
    args(std::string_view caller, std::span<const forge_value> raw) : caller_(caller)
    {
        values_.reserve(raw.size());
        for (const forge_value& v : raw) {
            values_.push_back(to_value(v));
        }
    }

    [[nodiscard]] std::string_view caller() const { return caller_; }
    [[nodiscard]] size_t size() const { return values_.size(); }
    [[nodiscard]] bool empty() const { return values_.empty(); }
    const value& operator[](size_t i) const { return values_.at(i); }
    [[nodiscard]] auto begin() const { return values_.begin(); }
    [[nodiscard]] auto end() const { return values_.end(); }

    // Argument i as a T; throws if it is missing or cannot be converted.
    template <class T>
    [[nodiscard]] T get(size_t i) const
    {
        if (i >= values_.size()) {
            throw std::out_of_range(std::format("missing argument {}", i));
        }
        if (auto v = as<T>(values_[i])) {
            return *v;
        }
        throw std::invalid_argument(std::format("argument {} has the wrong type", i));
    }

private:
    std::string_view caller_;
    std::vector<value> values_;
};

} // namespace forge

template <>
struct std::formatter<forge::value> : std::formatter<std::string_view> {
    auto format(const forge::value& v, std::format_context& ctx) const
    {
        return std::formatter<std::string_view>::format(forge::to_string(v), ctx);
    }
};
