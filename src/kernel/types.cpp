// Structured types and the validation of encoded values (docs/encoding.md).
#include <forge/codec.hpp>
#include <forge/types.hpp>

#include <algorithm>
#include <cstring>
#include <format>

namespace forge {

namespace {

constexpr std::string_view scalar_names[] = {"void", "i32", "i64", "f64", "bool", "str", "args", "bytes"};

bool valid_identifier(std::string_view name)
{
    if (name.empty() || name.size() > 128) {
        return false;
    }
    auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    return alpha(name.front()) && std::ranges::all_of(name, [&](char c) { return alpha(c) || digit(c); });
}

} // namespace

// ---------------------------------------------------------------- type_table

bool type_table::scalar(type_ref t)
{
    return (t >= FORGE_TYPE_I32 && t <= FORGE_TYPE_STR) || t == bytes_type;
}

bool type_table::valid(type_ref t) const
{
    return scalar(t) || (t >= first_structured && t - first_structured < types_.size());
}

const type_desc& type_table::get(type_ref t) const
{
    if (t < first_structured || t - first_structured >= types_.size()) {
        throw type_error(std::format("{} is not a structured type", t));
    }
    return types_[t - first_structured];
}

const type_desc* type_table::find_record(std::string_view name) const
{
    auto it =
        std::ranges::find_if(types_, [&](const type_desc& d) { return d.kind == type_kind::record && d.name == name; });
    return it == types_.end() ? nullptr : &*it;
}

type_ref type_table::ref_of_record(std::string_view name) const
{
    const type_desc* d = find_record(name);
    return d == nullptr ? 0 : first_structured + static_cast<type_ref>(d - types_.data());
}

type_ref type_table::add(type_desc desc)
{
    if (auto it = std::ranges::find(types_, desc); it != types_.end()) {
        return first_structured + static_cast<type_ref>(it - types_.begin());
    }
    if (types_.size() >= 65536) {
        throw type_error("too many types");
    }
    types_.push_back(std::move(desc));
    return first_structured + static_cast<type_ref>(types_.size() - 1);
}

type_ref type_table::add_list(type_ref element)
{
    if (!valid(element)) {
        throw type_error(std::format("list of an unknown type {}", element));
    }
    return add({type_kind::list, {}, element, {}});
}

type_ref type_table::add_option(type_ref element)
{
    if (!valid(element)) {
        throw type_error(std::format("option of an unknown type {}", element));
    }
    return add({type_kind::option, {}, element, {}});
}

type_ref type_table::add_record(std::string_view name, std::vector<field> fields)
{
    if (!valid_identifier(name)) {
        throw type_error(std::format("invalid record name '{}'", name));
    }
    // At least one field: every encoded element then takes at least one byte,
    // which is what bounds the work a count can ask for (docs/encoding.md).
    if (fields.empty()) {
        throw type_error(std::format("record {} has no field", name));
    }
    for (size_t i = 0; i < fields.size(); ++i) {
        if (!valid_identifier(fields[i].name)) {
            throw type_error(std::format("record {}: invalid field name '{}'", name, fields[i].name));
        }
        if (!valid(fields[i].type)) {
            throw type_error(std::format("record {}: field {} has an unknown type", name, fields[i].name));
        }
        for (size_t j = 0; j < i; ++j) {
            if (fields[j].name == fields[i].name) {
                throw type_error(std::format("record {}: two fields named {}", name, fields[i].name));
            }
        }
    }
    type_desc desc{type_kind::record, std::string(name), 0, std::move(fields)};
    if (const type_desc* existing = find_record(name); existing != nullptr && !(*existing == desc)) {
        throw type_error(std::format("another record is already named {}", name));
    }
    return add(std::move(desc));
}

std::string type_table::name_of(type_ref t) const
{
    if (t < std::size(scalar_names)) { // scalars, and "void" and "args"
        return std::string(scalar_names[t]);
    }
    if (!valid(t)) {
        return std::format("<invalid type {}>", t);
    }
    const type_desc& d = get(t);
    switch (d.kind) {
    case type_kind::list: return std::format("list<{}>", name_of(d.element));
    case type_kind::option: return std::format("option<{}>", name_of(d.element));
    default: return d.name;
    }
}

// ---------------------------------------------------------------- validation

namespace {

class validator {
public:
    validator(const type_table& types, std::span<const std::byte> bytes, const value_limits& limits)
        : types_(types)
        , p_(bytes.data())
        , end_(bytes.data() + bytes.size())
        , limits_(limits)
    {
    }

    // Why the value at the cursor is not a `t` ("" if it is); advances past it.
    std::string value(type_ref t, uint32_t depth)
    {
        switch (t) {
        case FORGE_TYPE_I32: return skip(4, "i32");
        case FORGE_TYPE_I64: return skip(8, "i64");
        case FORGE_TYPE_F64: return skip(8, "f64");
        case FORGE_TYPE_BOOL: return tag("bool");
        case FORGE_TYPE_STR: return sized(true);
        case bytes_type: return sized(false);
        default: break;
        }
        if (!types_.valid(t) || type_table::scalar(t)) {
            return std::format("invalid type {}", t);
        }
        if (depth >= limits_.max_depth) {
            return std::format("values nested deeper than {}", limits_.max_depth);
        }
        const type_desc& d = types_.get(t);
        switch (d.kind) {
        case type_kind::option: {
            const bool present = remaining() > 0 && *p_ == std::byte{1};
            if (std::string why = tag("option"); !why.empty()) {
                return why;
            }
            return present ? value(d.element, depth + 1) : std::string();
        }
        case type_kind::list: {
            uint32_t count = 0;
            if (!u32(count)) {
                return "truncated list length";
            }
            // Every element takes at least one byte: a count the remaining
            // bytes cannot hold is refused before any work is done.
            if (count > remaining()) {
                return std::format("list of {} elements in {} bytes", count, remaining());
            }
            for (uint32_t i = 0; i < count; ++i) {
                if (std::string why = value(d.element, depth + 1); !why.empty()) {
                    return std::format("[{}]: {}", i, why);
                }
            }
            return {};
        }
        case type_kind::record:
            for (const field& f : d.fields) {
                if (std::string why = value(f.type, depth + 1); !why.empty()) {
                    return std::format("{}.{}: {}", d.name, f.name, why);
                }
            }
            return {};
        default: return "invalid type";
        }
    }

    [[nodiscard]] size_t remaining() const { return static_cast<size_t>(end_ - p_); }
    [[nodiscard]] const std::byte* position() const { return p_; }

private:
    std::string skip(size_t n, std::string_view what)
    {
        if (remaining() < n) {
            return std::format("truncated {}", what);
        }
        p_ += n;
        return {};
    }

    std::string tag(std::string_view what)
    {
        if (remaining() < 1) {
            return std::format("truncated {}", what);
        }
        if (*p_ != std::byte{0} && *p_ != std::byte{1}) {
            return std::format("invalid {} byte {}", what, std::to_integer<int>(*p_));
        }
        ++p_;
        return {};
    }

    bool u32(uint32_t& out)
    {
        if (remaining() < 4) {
            return false;
        }
        unsigned char b[4];
        std::memcpy(b, p_, 4);
        out = uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
        p_ += 4;
        return true;
    }

    std::string sized(bool text)
    {
        uint32_t len = 0;
        if (!u32(len)) {
            return text ? "truncated string length" : "truncated bytes length";
        }
        if (len > remaining()) {
            return std::format("{} of {} bytes in {}", text ? "string" : "bytes", len, remaining());
        }
        if (text && !valid_utf8({reinterpret_cast<const char*>(p_), len})) {
            return "string is not valid UTF-8";
        }
        p_ += len;
        return {};
    }

    const type_table& types_;
    const std::byte* p_;
    const std::byte* end_;
    const value_limits& limits_;
};

} // namespace

std::string validate_value(const type_table& types, type_ref t, std::span<const std::byte> bytes,
                           const value_limits& limits)
{
    if (bytes.size() > limits.max_bytes) {
        return std::format("value of {} bytes exceeds the limit ({})", bytes.size(), limits.max_bytes);
    }
    validator v(types, bytes, limits);
    if (std::string why = v.value(t, 0); !why.empty()) {
        return why;
    }
    if (v.remaining() != 0) {
        return std::format("{} bytes after the value", v.remaining());
    }
    return {};
}

// ---------------------------------------------------------------- argument lists

namespace {

bool encoded_type(type_ref t)
{
    return t == bytes_type || t >= first_structured;
}

} // namespace

std::string encode_args(std::span<const type_ref> params, std::span<const forge_value> args)
{
    if (params.size() != args.size()) {
        throw codec_error(std::format("{} values for {} parameters", args.size(), params.size()));
    }
    std::string out;
    wire::writer w(out);
    for (size_t i = 0; i < params.size(); ++i) {
        const type_ref t = params[i];
        const forge_value& v = args[i];
        const uint8_t expected = encoded_type(t) ? uint8_t{FORGE_TYPE_ENCODED} : static_cast<uint8_t>(t);
        if (v.type != expected) {
            throw codec_error(std::format("argument {} has type {}, expected {}", i + 1, v.type, expected));
        }
        switch (v.type) {
        case FORGE_TYPE_I32: w.le(v.as.i32); break;
        case FORGE_TYPE_I64: w.le(v.as.i64); break;
        case FORGE_TYPE_F64: w.le(v.as.f64); break;
        case FORGE_TYPE_BOOL: w.u8(v.as.b ? 1 : 0); break;
        case FORGE_TYPE_STR:
            w.length(v.as.str.len);
            w.raw(v.as.str.data, v.as.str.len);
            break;
        case FORGE_TYPE_ENCODED: w.raw(v.as.str.data, v.as.str.len); break; // already its encoding
        default: throw codec_error(std::format("argument {}: invalid type {}", i + 1, v.type));
        }
    }
    return out;
}

std::string decode_args(const type_table& types, std::span<const type_ref> params, std::span<const std::byte> bytes,
                        const value_limits& limits, std::vector<forge_value>& out)
{
    if (bytes.size() > limits.max_bytes) {
        return std::format("arguments of {} bytes exceed the limit ({})", bytes.size(), limits.max_bytes);
    }
    validator v(types, bytes, limits);
    out.reserve(out.size() + params.size());
    for (size_t i = 0; i < params.size(); ++i) {
        const type_ref t = params[i];
        const std::byte* start = v.position();
        if (std::string why = v.value(t, 0); !why.empty()) {
            return std::format("argument {}: {}", i + 1, why);
        }
        const auto size = static_cast<size_t>(v.position() - start);
        const char* data = reinterpret_cast<const char*>(start);
        wire::reader r(std::string_view(data, size));
        forge_value value{static_cast<uint8_t>(encoded_type(t) ? type_ref{FORGE_TYPE_ENCODED} : t), {}};
        switch (value.type) {
        case FORGE_TYPE_I32: value.as.i32 = r.le<int32_t>(); break;
        case FORGE_TYPE_I64: value.as.i64 = r.le<int64_t>(); break;
        case FORGE_TYPE_F64: value.as.f64 = r.le<double>(); break;
        case FORGE_TYPE_BOOL: value.as.b = r.flag(); break;
        case FORGE_TYPE_STR: value.as.str = {data + 4, size - 4}; break; // after its length
        case FORGE_TYPE_ENCODED: value.as.str = {data, size}; break;
        default: return std::format("argument {}: invalid type", i + 1);
        }
        out.push_back(value);
    }
    if (v.remaining() != 0) {
        return std::format("{} bytes after the arguments", v.remaining());
    }
    return {};
}

} // namespace forge
