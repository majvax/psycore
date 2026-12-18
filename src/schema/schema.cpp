// The schema (forge/schema.hpp), read and written as JSON by glaze: the
// structs are plain aggregates, which glaze reflects over, so the JSON keys
// are the field names.
#include <forge/manifest.hpp>
#include <forge/schema.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <glaze/glaze.hpp>
#include <unordered_set>

namespace forge::schema {

namespace {

constexpr std::array<std::string_view, 8> type_names{"void", "i32", "i64", "f64", "bool", "str", "args", "bytes"};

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

// parse_type, at most `depth` lists and options deep.
type_ref parse(type_table& types, std::string_view text, int depth)
{
    for (std::string_view kind : {"list<", "option<"}) {
        if (text.starts_with(kind) && text.ends_with('>')) {
            if (depth == 0) {
                return 0;
            }
            const type_ref inner = parse(types, text.substr(kind.size(), text.size() - kind.size() - 1), depth - 1);
            if (inner == 0) {
                return 0;
            }
            return kind == "list<" ? types.add_list(inner) : types.add_option(inner);
        }
    }
    const uint8_t scalar = type_of(text);
    if (scalar != 0xFF) {
        return type_table::scalar(scalar) ? scalar : 0;
    }
    return types.ref_of_record(text);
}

} // namespace

type_ref parse_type(type_table& types, std::string_view text)
{
    return parse(types, text, 32);
}

type_table types_of(const document& doc)
{
    type_table types;
    for (const record& r : doc.records) {
        std::vector<field> fields;
        for (const param& f : r.fields) {
            const type_ref t = parse_type(types, f.type);
            if (t == 0) {
                throw schema_error(std::format("record {}: field {} has an invalid type '{}'", r.name, f.name, f.type));
            }
            fields.push_back({f.name, t});
        }
        if (types.find_record(r.name) != nullptr) {
            throw schema_error(std::format("record {} is described twice", r.name));
        }
        try {
            static_cast<void>(types.add_record(r.name, std::move(fields)));
        } catch (const type_error& e) {
            throw schema_error(e.what());
        }
    }
    return types;
}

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
    const type_table& types = registry.types();
    const auto name = [&](type_ref t) {
        return t == FORGE_TYPE_VOID || t == FORGE_TYPE_ARGS ? std::string(type_name(static_cast<uint8_t>(t)))
                                                            : types.name_of(t);
    };
    // In table order: a record's fields' types were added before it.
    for (const type_desc& d : types.types()) {
        if (d.kind == type_kind::record) {
            record r{d.name, {}};
            for (const field& f : d.fields) {
                r.fields.push_back({f.name, name(f.type)});
            }
            doc.records.push_back(std::move(r));
        }
    }
    for (const Service& s : registry.services()) {
        service out{s.name, s.library, {}};
        for (const Method& m : s.methods) {
            method mo{m.name, {}, name(m.signature.result), m.any_thread(), m.worker_only(), m.permissions};
            for (size_t i = 0; i < m.signature.params.size(); ++i) {
                mo.params.push_back({i < m.signature.names.size() ? m.signature.names[i] : std::format("arg{}", i),
                                     name(m.signature.params[i])});
            }
            out.methods.push_back(std::move(mo));
        }
        doc.services.push_back(std::move(out));
    }
    for (const Event& e : registry.events()) {
        event out{e.name, e.library, {}, e.permissions};
        for (size_t i = 0; i < e.signature.params.size(); ++i) {
            out.params.push_back({i < e.signature.names.size() ? e.signature.names[i] : std::format("arg{}", i),
                                  name(e.signature.params[i])});
        }
        doc.events.push_back(std::move(out));
    }
    for (const Permission& p : registry.permissions()) {
        doc.permissions.push_back({p.name, p.description, p.library});
    }
    return doc;
}

std::string validate(const document& doc)
{
    if (doc.version == 0 || doc.version > current_version) {
        return std::format("schema version {} is not supported (this Forge reads 1 to {})", doc.version,
                           current_version);
    }
    if (doc.version < 2 && !doc.records.empty()) {
        return "records need schema version 2";
    }
    if (doc.version < 3 && !doc.events.empty()) {
        return "events need schema version 3";
    }
    if (doc.version < 4 && !doc.permissions.empty()) {
        return "permissions need schema version 4";
    }
    std::unordered_set<std::string_view> permissions;
    for (const permission& p : doc.permissions) {
        if (!valid_permission_name(p.name)) {
            return std::format("invalid permission name '{}'", p.name);
        }
        if (!permissions.insert(p.name).second) {
            return std::format("permission {} is described twice", p.name);
        }
    }
    // Why `list` (of `where`) names a permission the document doesn't list.
    const auto unlisted = [&](std::string_view where, const std::vector<std::string>& list) -> std::string {
        for (const std::string& name : list) {
            if (!permissions.contains(name)) {
                return std::format("{}: permission {} is not listed in permissions", where, name);
            }
        }
        return {};
    };
    type_table types;
    try {
        types = types_of(doc);
    } catch (const schema_error& e) {
        return e.what();
    }
    // A method's type: "void" (results), "args" (a lone parameter), or a type.
    const auto type_ref_of = [&](std::string_view text) -> type_ref {
        const uint8_t special = type_of(text);
        if (special == FORGE_TYPE_VOID || special == FORGE_TYPE_ARGS) {
            return special;
        }
        return parse_type(types, text);
    };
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
            if (std::string why = unlisted(where, m.permissions); !why.empty()) {
                return why;
            }
            if (m.worker_only && doc.version < 5) {
                return std::format("{}: worker_only needs schema version 5", where);
            }
            if (m.worker_only && !m.any_thread) {
                return std::format("{}: a worker_only method is any_thread too", where);
            }
            const type_ref result = m.result == "void" ? type_ref{FORGE_TYPE_VOID} : type_ref_of(m.result);
            if ((result == 0 && m.result != "void") || result == FORGE_TYPE_ARGS) {
                return std::format("{}: invalid result type '{}'", where, m.result);
            }
            std::unordered_set<std::string_view> params;
            for (const param& p : m.params) {
                const type_ref t = type_ref_of(p.type);
                if (t == FORGE_TYPE_VOID) {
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
    std::unordered_set<std::string_view> events;
    for (const event& e : doc.events) {
        if (!valid_event_name(e.name)) {
            return std::format("invalid event name '{}'", e.name);
        }
        if (!events.insert(e.name).second) {
            return std::format("event {} is described twice", e.name);
        }
        if (std::string why = unlisted(std::format("event {}", e.name), e.permissions); !why.empty()) {
            return why;
        }
        std::unordered_set<std::string_view> params;
        for (const param& p : e.params) {
            const type_ref t = parse_type(types, p.type);
            if (t == 0) {
                return std::format("event {}: argument {} has an invalid type '{}'", e.name, p.name, p.type);
            }
            if (!valid_identifier(p.name) || !params.insert(p.name).second) {
                return std::format("event {}: invalid or repeated argument name '{}'", e.name, p.name);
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
