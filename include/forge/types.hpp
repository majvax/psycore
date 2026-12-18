// Structured types: lists, optionals and records, as a table that type
// references point into. Values of these types cross the ABI encoded (see
// docs/encoding.md); this is what the kernel checks them against.
//
// A type reference (type_ref) is either a scalar, FORGE_TYPE_I32...
// FORGE_TYPE_STR or FORGE_TYPE_BYTES, or a structured type: an index into a
// type_table, offset by first_structured.
//
//     forge::type_table types;
//     const auto point = types.add_record("point", {{"x", FORGE_TYPE_F64}, {"y", FORGE_TYPE_F64}});
//     const auto path = types.add_list(point);
//     std::string why = forge::validate_value(types, path, bytes, limits);   // "" if valid
#pragma once

#include <forge/abi.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

using type_ref = uint32_t;

// Scalars, inside structured values (and, for the first five, as parameters
// and results).
inline constexpr type_ref bytes_type = FORGE_TYPE_BYTES;
// The first reference to a structured type.
inline constexpr type_ref first_structured = FORGE_TYPE_FIRST_STRUCTURED;

enum class type_kind : uint8_t {
    scalar,
    list, // of `element`
    option, // of `element`
    record, // `fields`, at least one
};

struct field {
    std::string name;
    type_ref type = 0;

    bool operator==(const field&) const = default;
};

struct type_desc {
    type_kind kind = type_kind::scalar;
    std::string name; // records: their name, unique in the table
    type_ref element = 0; // list, option
    std::vector<field> fields; // record

    bool operator==(const type_desc&) const = default;
};

// A type could not be added (invalid, or a record name taken).
class type_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class type_table {
public:
    // Adds a structured type and returns its reference. The same list or
    // option type added twice gets the same reference; records are found by
    // name, and adding one again with the same fields returns it (another
    // definition under the same name throws). Element and field types must
    // already be in the table. Throws type_error.
    type_ref add_list(type_ref element);
    type_ref add_option(type_ref element);
    type_ref add_record(std::string_view name, std::vector<field> fields);

    [[nodiscard]] bool valid(type_ref t) const;
    [[nodiscard]] static bool scalar(type_ref t);
    // The description of a structured type. Throws type_error if it is not one.
    [[nodiscard]] const type_desc& get(type_ref t) const;
    // A record by name, or nullptr.
    [[nodiscard]] const type_desc* find_record(std::string_view name) const;
    [[nodiscard]] type_ref ref_of_record(std::string_view name) const; // 0 if none

    // "i64", "list<point>", "option<str>", "point".
    [[nodiscard]] std::string name_of(type_ref t) const;

    [[nodiscard]] const std::vector<type_desc>& types() const { return types_; }
    // Removes the types added after the first `count` (a registration that failed).
    void truncate(size_t count)
    {
        if (count < types_.size()) {
            types_.resize(count);
        }
    }

private:
    type_ref add(type_desc desc);

    std::vector<type_desc> types_;
};

struct value_limits {
    uint32_t max_depth = 32; // nesting of lists, options and records
    uint64_t max_bytes = uint64_t{16} << 20; // the whole encoded value
};

// Why `bytes` is not one valid encoded value of type `t` ("" if it is): see
// docs/encoding.md. Never throws for bad input; bounded by the input's size.
[[nodiscard]] std::string validate_value(const type_table& types, type_ref t, std::span<const std::byte> bytes,
                                         const value_limits& limits = {});

// Argument lists (an event's, a task's) as one encoded value: the encoding of
// each argument in turn, like the fields of a record (docs/encoding.md).
//
// encode_args writes `args`, whose types are `params` (scalars as such,
// strings as FORGE_TYPE_STR, structured types and bytes as
// FORGE_TYPE_ENCODED, copied as they are). Throws codec_error if a value
// doesn't have its parameter's type.
[[nodiscard]] std::string encode_args(std::span<const type_ref> params, std::span<const forge_value> args);
// The opposite, for untrusted bytes: validates `bytes` as values of `params`
// and appends them to `out`, strings and encoded values pointing into
// `bytes`. Returns why they are not valid ("" if they are); `out` is
// unspecified then.
[[nodiscard]] std::string decode_args(const type_table& types, std::span<const type_ref> params,
                                      std::span<const std::byte> bytes, const value_limits& limits,
                                      std::vector<forge_value>& out);

// Whether `s` is valid UTF-8 (no overlong forms, no surrogates, at most U+10FFFF).
// Inline: the header-only SDK uses it too.
[[nodiscard]] inline bool valid_utf8(std::string_view s)
{
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const unsigned char* const end = p + s.size();
    while (p < end) {
        const unsigned char c = *p;
        if (c < 0x80) {
            ++p;
            continue;
        }
        size_t n = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            n = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            n = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            n = 3;
            cp = c & 0x07u;
        } else {
            return false;
        }
        if (static_cast<size_t>(end - p) <= n) {
            return false;
        }
        for (size_t i = 1; i <= n; ++i) {
            if ((p[i] & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (p[i] & 0x3Fu);
        }
        constexpr uint32_t min_for[] = {0, 0x80, 0x800, 0x10000};
        if (cp < min_for[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        p += n + 1;
    }
    return true;
}

} // namespace forge
