// The schema (forge/schema.hpp), read and written as JSON by glaze: the
// structs are plain aggregates, which glaze reflects over, so the JSON keys
// are the field names.
#include <forge/schema.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <glaze/glaze.hpp>
#include <unordered_set>

namespace forge::schema {

namespace {

constexpr std::array<std::string_view, 7> type_names{"void", "i32", "i64", "f64", "bool", "str", "args"};

// The same identifiers as the registry accepts: [A-Za-z_][A-Za-z0-9_]{0,127}.
bool valid_identifier(std::string_view name)
{
    if (name.empty() || name.size() > 128) {
        return false;
    }
    auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    return alpha(name.front()) && std::ranges::all_of(name, [&](char c) { return alpha(c) || digit(c); });
}

// Schemas are untrusted input (a file a plugin author downloaded): refuse
// unknown keys rather than ignoring them.
constexpr glz::opts read_opts{.error_on_unknown_keys = true};

} // namespace

std::string_view type_name(uint8_t type)
{
    return type < type_names.size() ? type_names[type] : "invalid";
}

uint8_t type_of(std::string_view name)
{
    const auto it = std::ranges::find(type_names, name);
    return it == type_names.end() ? uint8_t{0xFF} : static_cast<uint8_t>(it - type_names.begin());
}

document of(const Registry& registry)
{
    document doc;
    doc.forge = FORGE_VERSION_STRING;
    for (const Service& s : registry.services()) {
        service out{s.name, s.library, {}};
        for (const Method& m : s.methods) {
            method mo{m.name, {}, std::string(type_name(m.signature.result)), m.any_thread()};
            for (size_t i = 0; i < m.signature.params.size(); ++i) {
                mo.params.push_back({i < m.signature.names.size() ? m.signature.names[i] : std::format("arg{}", i),
                                     std::string(type_name(m.signature.params[i]))});
            }
            out.methods.push_back(std::move(mo));
        }
        doc.services.push_back(std::move(out));
    }
    return doc;
}

std::string validate(const document& doc)
{
    if (doc.version == 0 || doc.version > current_version) {
        return std::format("schema version {} is not supported (this Forge reads 1 to {})", doc.version,
                           current_version);
    }
    std::unordered_set<std::string_view> services;
    for (const service& s : doc.services) {
        if (!valid_identifier(s.name)) {
            return std::format("invalid service name '{}'", s.name);
        }
        if (!services.insert(s.name).second) {
            return std::format("service {} is described twice", s.name);
        }
        std::unordered_set<std::string_view> methods;
        for (const method& m : s.methods) {
            const std::string where = std::format("{}.{}", s.name, m.name);
            if (!valid_identifier(m.name)) {
                return std::format("invalid method name '{}' in service {}", m.name, s.name);
            }
            if (!methods.insert(m.name).second) {
                return std::format("{} is described twice", where);
            }
            const uint8_t result = type_of(m.result);
            if (result == 0xFF || result == FORGE_TYPE_ARGS) {
                return std::format("{}: invalid result type '{}'", where, m.result);
            }
            std::unordered_set<std::string_view> params;
            for (const param& p : m.params) {
                const uint8_t t = type_of(p.type);
                if (t == 0xFF || t == FORGE_TYPE_VOID) {
                    return std::format("{}: parameter {} has an invalid type '{}'", where, p.name, p.type);
                }
                if (t == FORGE_TYPE_ARGS && m.params.size() != 1) {
                    return std::format("{}: an 'args' parameter must be the only one", where);
                }
                if (!valid_identifier(p.name) || !params.insert(p.name).second) {
                    return std::format("{}: invalid or repeated parameter name '{}'", where, p.name);
                }
            }
        }
    }
    return {};
}

std::string to_json(const document& doc, bool pretty)
{
    std::string out;
    const auto ec = pretty ? glz::write<glz::opts{.prettify = true}>(doc, out) : glz::write_json(doc, out);
    if (ec) {
        throw schema_error(std::format("cannot write the schema: {}", glz::format_error(ec, out)));
    }
    return out;
}

document from_json(std::string_view json)
{
    document doc{};
    doc.version = 0; // must be in the document
    if (const auto ec = glz::read<read_opts>(doc, json)) {
        throw schema_error(std::format("invalid schema: {}", glz::format_error(ec, json)));
    }
    if (std::string why = validate(doc); !why.empty()) {
        throw schema_error(std::format("invalid schema: {}", why));
    }
    return doc;
}

} // namespace forge::schema
