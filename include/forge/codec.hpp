// The Forge encoding (docs/encoding.md) for C++ types: what services use to
// read and write structured values. Header-only, no dependency on the runtime.
//
//     struct point { double x, y; };                  // a record, by reflection
//     std::string bytes = forge::encode(std::vector<point>{{1, 2}});
//     auto back = forge::decode<std::vector<point>>(bytes);   // throws codec_error
//
// Supported: int32_t, int64_t, double, bool, std::string (and std::string_view
// to encode), std::vector<std::byte> (bytes), std::vector<T>, std::optional<T>,
// and records: aggregate structs with at least one field, no base class, whose
// fields are supported types (found by C++26 reflection).
//
// register_type<T>(sink) describes T to a type table (forge::type_table, or the
// registrar of a library): anything with add_list(type_ref), add_option(type_ref)
// and add_record(std::string_view, std::vector<forge::field>).
#pragma once

#include <forge/abi.h>
#include <forge/types.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(__cpp_impl_reflection)
#include <meta>
#endif

namespace forge {

// An encoded value could not be read (or a value could not be written).
class codec_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

namespace wire {

// Appends encoded values to a buffer.
class writer {
public:
    explicit writer(std::string& out) : out_(out) { }

    void raw(const void* data, size_t n) { out_.append(static_cast<const char*>(data), n); }

    template <class T>
        requires std::is_arithmetic_v<T>
    void le(T v)
    {
        if constexpr (std::endian::native == std::endian::big && sizeof(T) > 1) {
            auto bits = std::bit_cast<std::array<std::byte, sizeof(T)>>(v);
            std::ranges::reverse(bits);
            raw(bits.data(), sizeof(T));
        } else {
            raw(&v, sizeof(T));
        }
    }

    void u8(uint8_t v) { le(v); }
    void u32(uint32_t v) { le(v); }
    void length(size_t n)
    {
        if (n > UINT32_MAX) {
            throw codec_error("value too large to encode");
        }
        u32(static_cast<uint32_t>(n));
    }

private:
    std::string& out_;
};

// Reads encoded values from a buffer, checking every bound.
class reader {
public:
    explicit reader(std::string_view in, uint32_t max_depth = 32)
        : p_(in.data())
        , end_(in.data() + in.size())
        , max_depth_(max_depth)
    {
    }

    [[nodiscard]] size_t remaining() const { return static_cast<size_t>(end_ - p_); }

    std::string_view take(size_t n)
    {
        if (n > remaining()) {
            throw codec_error("truncated value");
        }
        std::string_view out(p_, n);
        p_ += n;
        return out;
    }

    template <class T>
        requires std::is_arithmetic_v<T>
    T le()
    {
        std::array<std::byte, sizeof(T)> bits;
        std::memcpy(bits.data(), take(sizeof(T)).data(), sizeof(T));
        if constexpr (std::endian::native == std::endian::big && sizeof(T) > 1) {
            std::ranges::reverse(bits);
        }
        return std::bit_cast<T>(bits);
    }

    uint32_t u32() { return le<uint32_t>(); }
    // A byte that must be 0 or 1 (bool, option).
    bool flag()
    {
        const auto b = le<uint8_t>();
        if (b > 1) {
            throw codec_error(std::format("invalid flag byte {}", b));
        }
        return b == 1;
    }
    // A list's count: refused if the remaining bytes cannot hold that many
    // elements (each takes at least one), before anything is allocated.
    size_t count()
    {
        const uint32_t n = u32();
        if (n > remaining()) {
            throw codec_error(std::format("list of {} elements in {} bytes", n, remaining()));
        }
        return n;
    }

    void enter()
    {
        if (++depth_ > max_depth_) {
            throw codec_error(std::format("values nested deeper than {}", max_depth_));
        }
    }
    void leave() { --depth_; }

    void finish() const
    {
        if (remaining() != 0) {
            throw codec_error(std::format("{} bytes after the value", remaining()));
        }
    }

private:
    const char* p_;
    const char* end_;
    uint32_t depth_ = 0;
    uint32_t max_depth_;
};

} // namespace wire

// codec<T>::encode(writer&, const T&), decode(reader&) -> T, and
// add(sink) -> type_ref. Specialized below.
template <class T>
struct codec;

template <class T>
concept encodable = requires { sizeof(codec<std::remove_cvref_t<T>>); };

namespace detail {

template <class T, uint8_t Type>
struct scalar_codec {
    static void encode(wire::writer& w, T v) { w.le(v); }
    static T decode(wire::reader& r) { return r.le<T>(); }
    template <class Sink>
    static constexpr type_ref add(Sink&)
    {
        return Type;
    }
};

template <class T>
struct is_std_array : std::false_type { };
template <class T, size_t N>
struct is_std_array<std::array<T, N>> : std::true_type { };

} // namespace detail

template <>
struct codec<int32_t> : detail::scalar_codec<int32_t, FORGE_TYPE_I32> { };
template <>
struct codec<int64_t> : detail::scalar_codec<int64_t, FORGE_TYPE_I64> { };
template <>
struct codec<double> : detail::scalar_codec<double, FORGE_TYPE_F64> { };

template <>
struct codec<bool> {
    static void encode(wire::writer& w, bool v) { w.u8(v ? 1 : 0); }
    static bool decode(wire::reader& r) { return r.flag(); }
    template <class Sink>
    static constexpr type_ref add(Sink&)
    {
        return FORGE_TYPE_BOOL;
    }
};

template <>
struct codec<std::string> {
    static void encode(wire::writer& w, std::string_view v)
    {
        w.length(v.size());
        w.raw(v.data(), v.size());
    }
    static std::string decode(wire::reader& r)
    {
        const std::string_view s = r.take(r.u32());
        if (!valid_utf8(s)) {
            throw codec_error("string is not valid UTF-8");
        }
        return std::string(s);
    }
    template <class Sink>
    static constexpr type_ref add(Sink&)
    {
        return FORGE_TYPE_STR;
    }
};

// Encoding only: decoded strings are owned (std::string).
template <>
struct codec<std::string_view> {
    static void encode(wire::writer& w, std::string_view v) { codec<std::string>::encode(w, v); }
    template <class Sink>
    static constexpr type_ref add(Sink&)
    {
        return FORGE_TYPE_STR;
    }
};

template <>
struct codec<std::vector<std::byte>> {
    static void encode(wire::writer& w, std::span<const std::byte> v)
    {
        w.length(v.size());
        w.raw(v.data(), v.size());
    }
    static std::vector<std::byte> decode(wire::reader& r)
    {
        const std::string_view s = r.take(r.u32());
        const auto* b = reinterpret_cast<const std::byte*>(s.data());
        return {b, b + s.size()};
    }
    template <class Sink>
    static constexpr type_ref add(Sink&)
    {
        return bytes_type;
    }
};

template <class T>
    requires encodable<T> && (!std::is_same_v<T, std::byte>)
struct codec<std::vector<T>> {
    static void encode(wire::writer& w, const std::vector<T>& v)
    {
        w.length(v.size());
        for (const T& x : v) {
            codec<T>::encode(w, x);
        }
    }
    static std::vector<T> decode(wire::reader& r)
    {
        r.enter();
        const size_t n = r.count();
        std::vector<T> out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            out.push_back(codec<T>::decode(r));
        }
        r.leave();
        return out;
    }
    template <class Sink>
    static constexpr type_ref add(Sink& sink)
    {
        return sink.add_list(codec<T>::add(sink));
    }
};

template <class T>
    requires encodable<T>
struct codec<std::optional<T>> {
    static void encode(wire::writer& w, const std::optional<T>& v)
    {
        w.u8(v ? 1 : 0);
        if (v) {
            codec<T>::encode(w, *v);
        }
    }
    static std::optional<T> decode(wire::reader& r)
    {
        if (!r.flag()) {
            return std::nullopt;
        }
        r.enter();
        std::optional<T> out(codec<T>::decode(r));
        r.leave();
        return out;
    }
    template <class Sink>
    static constexpr type_ref add(Sink& sink)
    {
        return sink.add_option(codec<T>::add(sink));
    }
};

#if defined(__cpp_impl_reflection)

namespace detail {

// A record: an aggregate class (not std::array), without base classes.
template <class T>
concept record_type = std::is_class_v<T> && std::is_aggregate_v<T> && !is_std_array<T>::value;

template <class T>
consteval auto record_fields()
{
    return std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()));
}

template <class T>
consteval bool plain_record()
{
    return std::meta::bases_of(^^T, std::meta::access_context::unchecked()).empty() && !record_fields<T>().empty();
}

} // namespace detail

template <class T>
    requires detail::record_type<T>
struct codec<T> {
    static_assert(detail::plain_record<T>(), "forge: a record must have at least one field and no base class");

    static constexpr auto fields = detail::record_fields<T>();

    static void encode(wire::writer& w, const T& v)
    {
        template for (constexpr std::meta::info f : fields)
        {
            using F = typename[:std::meta::remove_cvref(std::meta::type_of(f)):];
            static_assert(encodable<F>, "forge: a record field has a type that cannot be encoded");
            codec<F>::encode(w, v.[:f:]);
        }
    }

    static T decode(wire::reader& r)
    {
        r.enter();
        T v{};
        template for (constexpr std::meta::info f : fields)
        {
            using F = typename[:std::meta::remove_cvref(std::meta::type_of(f)):];
            v.[:f:] = codec<F>::decode(r);
        }
        r.leave();
        return v;
    }

    template <class Sink>
    static constexpr type_ref add(Sink& sink)
    {
        std::vector<field> out;
        template for (constexpr std::meta::info f : fields)
        {
            using F = typename[:std::meta::remove_cvref(std::meta::type_of(f)):];
            out.push_back({std::string(std::meta::identifier_of(f)), codec<F>::add(sink)});
        }
        return sink.add_record(std::meta::identifier_of(^^T), std::move(out));
    }
};

#endif // __cpp_impl_reflection

// ---------------------------------------------------------------- helpers

// The encoding of `v`.
template <class T>
    requires encodable<T>
std::string encode(const T& v)
{
    std::string out;
    wire::writer w(out);
    codec<std::remove_cvref_t<T>>::encode(w, v);
    return out;
}

// The T encoded in `bytes`, all of them. Throws codec_error.
template <class T>
    requires encodable<T>
T decode(std::string_view bytes, uint32_t max_depth = 32)
{
    wire::reader r(bytes, max_depth);
    T out = codec<T>::decode(r);
    r.finish();
    return out;
}

// Describes T to `sink` (a type_table...): its type_ref.
template <class T, class Sink>
    requires encodable<T>
type_ref register_type(Sink& sink)
{
    return codec<std::remove_cvref_t<T>>::add(sink);
}

} // namespace forge
