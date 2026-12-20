// The schema of annotated services, at compile time: reflection reads the
// services, their methods and types, the events and the permissions a
// library declares, and nothing is constructed or run. This is what
// forge_add_services writes into <name>.forge.json (and <name>.lua):
//
//     #include "services.hpp"                    // FORGE_SERVICE classes and namespaces,
//     #include <forge/describe.hpp>              // FORGE_EVENT and FORGE_PERMISSION variables
//
//     constexpr const char* json = FORGE_ANNOTATED_JSON("app");
//     const forge::schema::document doc = forge::schema::from_json(json);
//
// It lists what FORGE_BIND_ANNOTATED registers, in the same order: the
// FORGE_PERMISSION variables, the FORGE_SERVICE classes and namespaces, the
// FORGE_EVENT variables, all declared before the call. A class with
// constructor arguments is described too, though the host binds it itself
// (forge::bind<T>(r, name, args...)): name it with forge::name if the host
// does. Services registered by hand (registrar::service().method()) aren't
// seen: use schema::of(registry) for them (docs/bindings.md).
//
// Also lua_definitions(document): the LuaLS definitions of a schema's
// services and events.
#pragma once

#include <forge/schema.hpp>
#include <forge/service.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace forge::schema {

namespace text {

constexpr std::string number(uint64_t n)
{
    std::string out;
    do {
        out.insert(out.begin(), static_cast<char>('0' + (n % 10)));
        n /= 10;
    } while (n != 0);
    return out;
}

constexpr void hex4(std::string& out, uint32_t u)
{
    constexpr std::string_view digits = "0123456789abcdef";
    out += "\\u";
    for (uint32_t shift = 16; shift != 0;) {
        shift -= 4;
        out += digits[(u >> shift) & 0xFU];
    }
}

// `s` as a JSON string, in ASCII: control and non-ASCII characters escaped
// (\uXXXX, UTF-16 surrogates past U+FFFF). Throws on invalid UTF-8.
constexpr void json_string(std::string& out, std::string_view s)
{
    out += '"';
    for (size_t i = 0; i < s.size();) {
        const uint32_t c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    hex4(out, c);
                } else {
                    out += static_cast<char>(c);
                }
            }
            ++i;
            continue;
        }
        size_t len = 0; // of the UTF-8 sequence
        if (c >= 0xF0) {
            len = 4;
        } else if (c >= 0xE0) {
            len = 3;
        } else if (c >= 0xC0) {
            len = 2;
        }
        if (len == 0 || i + len > s.size()) {
            throw std::runtime_error("forge: invalid UTF-8 in a schema string");
        }
        uint32_t cp = c & (0x7FU >> len);
        for (size_t k = 1; k < len; ++k) {
            const uint32_t cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0U) != 0x80U) {
                throw std::runtime_error("forge: invalid UTF-8 in a schema string");
            }
            cp = (cp << 6U) | (cc & 0x3FU);
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            hex4(out, 0xD800U + (cp >> 10U));
            hex4(out, 0xDC00U + (cp & 0x3FFU));
        } else {
            hex4(out, cp);
        }
        i += len;
    }
    out += '"';
}

constexpr void json_key(std::string& out, std::string_view key)
{
    json_string(out, key);
    out += ':';
}

constexpr void json_strings(std::string& out, const std::vector<std::string>& v)
{
    out += '[';
    for (size_t i = 0; i < v.size(); ++i) {
        out += i != 0 ? "," : "";
        json_string(out, v[i]);
    }
    out += ']';
}

constexpr void json_params(std::string& out, const std::vector<param>& v)
{
    out += '[';
    for (size_t i = 0; i < v.size(); ++i) {
        out += i != 0 ? ",{" : "{";
        json_key(out, "name");
        json_string(out, v[i].name);
        out += ',';
        json_key(out, "type");
        json_string(out, v[i].type);
        out += '}';
    }
    out += ']';
}

template <class T, class F>
constexpr void json_list(std::string& out, const std::vector<T>& v, const F& each)
{
    out += '[';
    for (size_t i = 0; i < v.size(); ++i) {
        out += i != 0 ? ",{" : "{";
        each(v[i]);
        out += '}';
    }
    out += ']';
}

} // namespace text

// `doc` as compact JSON, in ASCII: what to_json writes, readable by
// from_json, and usable in constant expressions.
constexpr std::string json_text(const document& doc)
{
    using namespace text;
    std::string out = "{";
    json_key(out, "version");
    out += number(doc.version) + ",";
    json_key(out, "forge");
    json_string(out, doc.forge);
    out += ',';
    json_key(out, "records");
    json_list(out, doc.records, [&](const record& r) {
        json_key(out, "name");
        json_string(out, r.name);
        out += ',';
        json_key(out, "fields");
        json_params(out, r.fields);
    });
    out += ',';
    json_key(out, "services");
    json_list(out, doc.services, [&](const service& s) {
        json_key(out, "name");
        json_string(out, s.name);
        out += ',';
        json_key(out, "library");
        json_string(out, s.library);
        out += ',';
        json_key(out, "methods");
        json_list(out, s.methods, [&](const method& m) {
            json_key(out, "name");
            json_string(out, m.name);
            out += ',';
            json_key(out, "params");
            json_params(out, m.params);
            out += ',';
            json_key(out, "result");
            json_string(out, m.result);
            out += ',';
            json_key(out, "any_thread");
            out += m.any_thread ? "true," : "false,";
            json_key(out, "worker_only");
            out += m.worker_only ? "true," : "false,";
            json_key(out, "permissions");
            json_strings(out, m.permissions);
        });
    });
    out += ',';
    json_key(out, "events");
    json_list(out, doc.events, [&](const event& e) {
        json_key(out, "name");
        json_string(out, e.name);
        out += ',';
        json_key(out, "library");
        json_string(out, e.library);
        out += ',';
        json_key(out, "params");
        json_params(out, e.params);
        out += ',';
        json_key(out, "permissions");
        json_strings(out, e.permissions);
    });
    out += ',';
    json_key(out, "permissions");
    json_list(out, doc.permissions, [&](const permission& p) {
        json_key(out, "name");
        json_string(out, p.name);
        out += ',';
        json_key(out, "description");
        json_string(out, p.description);
        out += ',';
        json_key(out, "library");
        json_string(out, p.library);
    });
    out += '}';
    return out;
}

// ---------------------------------------------------------------- Lua definitions

namespace lua {

constexpr bool keyword(std::string_view name)
{
    constexpr std::string_view keywords[] = {"and",      "break",  "do",   "else", "elseif", "end",  "false", "for",
                                             "function", "goto",   "if",   "in",   "local",  "nil",  "not",   "or",
                                             "repeat",   "return", "then", "true", "until",  "while"};
    return std::ranges::find(keywords, name) != std::end(keywords);
}

constexpr std::string ident(std::string_view name)
{
    return keyword(name) ? std::string(name) + "_" : std::string(name);
}

// The LuaLS type of a schema type: records are classes forge.record.<name>,
// lists T[], optionals T?.
constexpr std::string type(std::string_view t)
{
    for (std::string_view kind : {std::string_view("list<"), std::string_view("option<")}) {
        if (t.starts_with(kind) && t.ends_with('>')) {
            const std::string element = type(t.substr(kind.size(), t.size() - kind.size() - 1));
            if (kind == "list<") {
                return element.ends_with('?') ? "(" + element + ")[]" : element + "[]";
            }
            return element.ends_with('?') ? element : element + "?";
        }
    }
    if (t == "i32" || t == "i64") {
        return "integer";
    }
    if (t == "f64") {
        return "number";
    }
    if (t == "bool") {
        return "boolean";
    }
    if (t == "str" || t == "bytes") {
        return "string";
    }
    if (t == "void") {
        return "nil";
    }
    return "forge.record." + std::string(t);
}

constexpr std::string join(const std::vector<std::string>& v)
{
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        out += (i == 0 ? "`" : ", `") + v[i] + "`";
    }
    return out;
}

} // namespace lua

// Definitions of `doc`'s services and events for lua-language-server
// (LuaLS): editors complete and type-check service calls. Add the file, with
// sdk/lua/forge.lua, to the workspace's library (Lua.workspace.library).
constexpr std::string lua_definitions(const document& doc)
{
    std::string out = "---@meta\n"
                      "-- Generated by forge. Do not edit.\n"
                      "-- Definitions of the services Lua plugins can call and of the events they\n"
                      "-- can handle and emit, for lua-language-server\n"
                      "-- (LuaLS); the forge module itself is described in sdk/lua/forge.lua.\n\n";
    for (const record& r : doc.records) {
        out +=
            "---Record `" + r.name + "`: a table with exactly these fields.\n---@class forge.record." + r.name + "\n";
        for (const param& f : r.fields) {
            out += "---@field " + f.name + " " + lua::type(f.type) + "\n";
        }
        out += "\n";
    }
    // Each service: a class, described on a local table (plugins reach it as
    // forge.service.<name>, never as a global).
    std::string fields;
    for (const service& s : doc.services) {
        const std::string cls = "forge.service." + s.name;
        const std::string table = "forge_service_" + s.name;
        out += "---Service `" + s.name + "` (library `" + s.library + "`): `forge.service." + s.name + "`.\n---@class "
               + cls + "\nlocal " + table + " = {}\n\n";
        for (const method& m : s.methods) {
            out += "---`" + s.name + "." + m.name + "`"
                   + (m.worker_only  ? " (workers only: it blocks, call it from a task)"
                      : m.any_thread ? " (callable from workers)"
                                     : "")
                   + "\n";
            if (!m.permissions.empty()) {
                out += std::string("---Needs permission") + (m.permissions.size() == 1 ? "" : "s") + " "
                       + lua::join(m.permissions) + " (in the manifest, and granted).\n";
            }
            std::string params;
            if (m.params.size() == 1 && m.params[0].type == "args") {
                out += "---@param ... integer|number|boolean|string\n";
                params = "...";
            } else {
                for (size_t i = 0; i < m.params.size(); ++i) {
                    const std::string n = lua::ident(m.params[i].name);
                    out += "---@param " + n + " " + lua::type(m.params[i].type) + "\n";
                    params += (i != 0 ? ", " : "") + n;
                }
            }
            if (m.result != "void") {
                out += "---@return " + lua::type(m.result) + "\n";
            }
            // Methods named like Lua keywords can only be reached with brackets.
            if (lua::keyword(m.name)) {
                out += table + "[\"" + m.name + "\"] = function(" + params + ") end\n\n";
            } else {
                out += "function " + table + "." + m.name + "(" + params + ") end\n\n";
            }
        }
        // Services named like Lua keywords are reached with brackets.
        fields += "---@field " + (lua::keyword(s.name) ? "[\"" + s.name + "\"]" : s.name) + " " + cls + "\n";
    }
    if (!fields.empty()) {
        out += "---@class forge.service\n" + fields;
    }
    // Events: the name of each (forge.event_name), and overloads of
    // forge.events.on and forge.events.emit typed by it.
    if (!doc.events.empty()) {
        out += "\n---@alias forge.event_name\n";
        for (const event& e : doc.events) {
            out += "---| \"" + e.name + "\"\n";
        }
        out += "\n";
        for (const event& e : doc.events) {
            std::string handler;
            for (size_t i = 0; i < e.params.size(); ++i) {
                handler += (i != 0 ? ", " : "") + lua::ident(e.params[i].name) + ": " + lua::type(e.params[i].type);
            }
            out += "---@overload fun(name: \"" + e.name + "\", handler: fun(" + handler
                   + "): boolean|integer|nil): forge.subscription\n";
        }
        out += "function forge.events.on(name, handler) end\n\n";
        for (const event& e : doc.events) {
            std::string emit;
            for (const param& p : e.params) {
                emit += ", " + lua::ident(p.name) + ": " + lua::type(p.type);
            }
            out += "---@overload fun(name: \"" + e.name + "\"" + emit + ")\n";
        }
        out += "function forge.events.emit(name, ...) end\n";
    }
    return out;
}

#if FORGE_HAS_REFLECTION

namespace build {

namespace meta = std::meta;

// What codec<T>::add describes types to: the schema's names of them, and its
// records, in the order the runtime's type table would get them.
struct sink {
    document* doc;
    std::vector<std::string> names; // structured types, from first_structured

    [[nodiscard]] constexpr std::string name(type_ref t) const
    {
        if (t < first_structured) {
            return std::string(t < std::size(scalar_names) ? scalar_names[t] : "invalid");
        }
        return names[t - first_structured];
    }
    constexpr type_ref add(const std::string& n)
    {
        const auto it = std::ranges::find(names, n);
        if (it != names.end()) {
            return first_structured + static_cast<type_ref>(it - names.begin());
        }
        names.push_back(n);
        return first_structured + static_cast<type_ref>(names.size() - 1);
    }
    constexpr type_ref add_list(type_ref element) { return add("list<" + name(element) + ">"); }
    constexpr type_ref add_option(type_ref element) { return add("option<" + name(element) + ">"); }
    constexpr type_ref add_record(std::string_view record_name, const std::vector<field>& fields)
    {
        if (std::ranges::none_of(doc->records, [&](const record& r) { return r.name == record_name; })) {
            record r{std::string(record_name), {}};
            for (const field& f : fields) {
                r.fields.push_back({f.name, name(f.type)});
            }
            doc->records.push_back(std::move(r));
        }
        return add(std::string(record_name));
    }
};

// A std::string of a constant's characters, copied one by one: std::string's
// constructors compare the pointer with 0, which GCC's sanitizers make
// non-constant for a string literal's.
consteval std::string str(const char* s)
{
    std::string out;
    for (; *s != '\0'; ++s) {
        out += *s;
    }
    return out;
}

struct state {
    document doc;
    sink types{&doc, {}};
    std::string library;

    explicit constexpr state(std::string_view lib) : library(lib) { doc.forge = FORGE_VERSION_STRING; }
    state(const state&) = delete;
    state& operator=(const state&) = delete;
};

// The schema name of parameter or result type T (registering what it uses).
template <class T>
constexpr std::string type_text(sink& s)
{
    using U = std::remove_cvref_t<T>;
    constexpr type_ref tag = forge::detail::type_tag<U>();
    if constexpr (tag == forge::detail::structured_type) {
        return s.name(codec<U>::add(s));
    } else {
        return s.name(tag);
    }
}

// The index of permission `name` in the document: declared (a
// FORGE_PERMISSION), or one of `owner`'s own (owner.<scope>), declared by
// using it.
consteval size_t permission_index(state& st, std::string_view name, std::string_view owner, meta::info where)
{
    const auto& ps = st.doc.permissions;
    if (const auto it = std::ranges::find(ps, name, &permission::name); it != ps.end()) {
        return static_cast<size_t>(it - ps.begin());
    }
    if (owner.empty() || !name.starts_with(owner) || name.size() <= owner.size() + 1 || name[owner.size()] != '.') {
        throw meta::exception("forge: " + std::string(meta::display_string_of(where)) + " needs permission "
                                  + std::string(name)
                                  + ", which is not declared: declare it with a FORGE_PERMISSION variable "
                                    "(forge::permission_info) before it",
                              where);
    }
    st.doc.permissions.push_back({std::string(name), "", st.library});
    return ps.size() - 1;
}

// The permissions, by name, of indices `ids` (sorted, without repeats: as the
// registry lists them).
consteval std::vector<std::string> permission_names(const state& st, std::vector<size_t> ids)
{
    std::ranges::sort(ids);
    const auto [first, last] = std::ranges::unique(ids);
    ids.erase(first, last);
    std::vector<std::string> out;
    for (size_t id : ids) {
        out.push_back(st.doc.permissions[id].name);
    }
    return out;
}

consteval void annotated_permission_ids(state& st, meta::info entity, std::string_view service,
                                        std::vector<size_t>& ids)
{
    for (const char* scope : forge::detail::scoped_permissions(entity)) {
        ids.push_back(permission_index(st, std::string(service) + "." + str(scope), service, entity));
    }
    for (const char* name : forge::detail::global_permissions(entity)) {
        ids.push_back(permission_index(st, std::string_view(name), service, entity));
    }
}

template <meta::info Entity, meta::info M>
consteval void describe_member(state& st, service& svc, bool any_thread, bool worker_only)
{
    using info = std::conditional_t<meta::is_namespace(Entity), forge::detail::function_info<&[:M:]>,
                                    forge::detail::method_info<&[:M:]>>;
    static_assert(info::valid_result && info::valid_params, forge::detail::unsupported_message(M));
    using traits = typename info::traits;
    const std::vector<const char*> names = forge::detail::param_names(M);
    worker_only = worker_only || forge::detail::annotated(M, ^^worker_only_tag);
    any_thread = any_thread || worker_only || forge::detail::annotated(M, ^^any_thread_tag);
    method m{str(forge::detail::member_name(M)), {}, "void", any_thread, worker_only, {}};
    // Parameters, then the result: the order the registrar adds their types in.
    [&]<size_t... I>(std::index_sequence<I...>) {
        (m.params.push_back({str(names[I]), type_text<std::tuple_element_t<I, typename traits::params>>(st.types)}),
         ...);
    }(std::make_index_sequence<traits::arity>{});
    m.result = type_text<typename info::result_type>(st.types);
    std::vector<size_t> ids;
    annotated_permission_ids(st, Entity, svc.name, ids);
    annotated_permission_ids(st, M, svc.name, ids);
    m.permissions = permission_names(st, std::move(ids));
    svc.methods.push_back(std::move(m));
}

template <meta::info Entity>
consteval void describe_service(state& st)
{
    static constexpr auto members = std::define_static_array(forge::detail::exported(Entity));
    static_assert(forge::detail::name_clash(Entity, members).empty(), forge::detail::name_clash(Entity, members));
    if constexpr (meta::is_namespace(Entity)) {
        static_assert(!members.empty(), "forge: a FORGE_SERVICE namespace has no function");
    }
    const bool worker_only = forge::detail::annotated(Entity, ^^worker_only_tag);
    const bool any_thread = worker_only || forge::detail::annotated(Entity, ^^any_thread_tag);
    service svc{str(forge::detail::service_name(Entity)), st.library, {}};
    template for (constexpr meta::info m : members)
    {
        describe_member<Entity, m>(st, svc, any_thread, worker_only);
    }
    st.doc.services.push_back(std::move(svc));
}

template <class... A>
consteval void describe_event_params(state& st, event& out, const forge::event<A...>& e)
{
    size_t i = 0;
    ((out.params.push_back(
          {e.names()[i].empty() ? "arg" + text::number(i) : std::string(e.names()[i]), type_text<A>(st.types)}),
      ++i),
     ...);
}

template <meta::info V>
consteval void describe_event(state& st)
{
    constexpr const auto& e = [:V:];
    event out{std::string(e.name()), st.library, {}, {}};
    describe_event_params(st, out, e);
    if (!e.permission().empty()) {
        // Its owner: a service of the library its name starts with.
        std::string_view owner;
        for (const service& s : st.doc.services) {
            if (out.name.starts_with(s.name) && out.name.size() > s.name.size() && out.name[s.name.size()] == '.') {
                owner = s.name;
            }
        }
        out.permissions = permission_names(st, {permission_index(st, e.permission(), owner, V)});
    }
    if (std::ranges::none_of(st.doc.events, [&](const event& x) { return x.name == out.name; })) {
        st.doc.events.push_back(std::move(out));
    }
}

template <meta::info V>
consteval void describe_permission(state& st)
{
    constexpr const permission_info& p = [:V:];
    if (std::ranges::none_of(st.doc.permissions, [&](const permission& x) { return x.name == p.name; })) {
        st.doc.permissions.push_back({std::string(p.name), std::string(p.description), st.library});
    }
}

consteval void call(meta::info tmpl, meta::info entity, state& st)
{
    meta::extract<void (*)(state&)>(meta::substitute(tmpl, {meta::reflect_constant(entity)}))(st);
}

// The schema of `library`: these permissions, services and events (what
// forge::detail::annotated_* find where FORGE_ANNOTATED_SCHEMA is used: they
// see what is declared before the point they are evaluated at).
consteval document annotated(std::string_view library, const std::vector<meta::info>& permissions,
                             const std::vector<meta::info>& services, const std::vector<meta::info>& events)
{
    state st(library);
    for (meta::info p : permissions) {
        call(^^describe_permission, p, st);
    }
    for (meta::info s : services) {
        call(^^describe_service, s, st);
    }
    for (meta::info e : events) {
        call(^^describe_event, e, st);
    }
    return std::move(st.doc);
}

// What an object file carries for forge_add_services to find: printable
// ASCII between markers, with %, ;, @ and line breaks written %XX (CMake
// reads it with file(STRINGS), which splits on those).
consteval const char* payload(std::string_view kind, std::string_view content)
{
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string out = "@forge-" + std::string(kind) + "@";
    for (char c : content) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '%' || c == ';' || c == '@' || c == '\n' || c == '\t') {
            out += '%';
            out += digits[u >> 4];
            out += digits[u & 0xF];
        } else if (u < 0x20 || u >= 0x7F) {
            throw std::runtime_error("forge: a schema payload must be ASCII");
        } else {
            out += c;
        }
    }
    out += "@end@";
    return std::define_static_string(out);
}

// Library `library`'s schema: the namespace annotated forge::library(library)
// if there is one (Registry::add_library<^^ns>), else every annotated
// declaration of the translation unit (FORGE_LIBRARY()).
consteval document annotated_library(std::string_view library)
{
    if (const meta::info ns = forge::detail::library_namespace(library); ns != meta::info{}) {
        return annotated(library, forge::detail::library_permissions(ns), forge::detail::library_services(ns),
                         forge::detail::library_events(ns));
    }
    return annotated(library, forge::detail::annotated_permissions(), forge::detail::annotated_services(),
                     forge::detail::annotated_events());
}

} // namespace build

#endif // FORGE_HAS_REFLECTION

} // namespace forge::schema

#if FORGE_HAS_REFLECTION
// The schema (a forge::schema::document, in a constant expression) of the
// annotated permissions, services and events declared before this point.
#define FORGE_ANNOTATED_SCHEMA(library) ::forge::schema::build::annotated_library(library)

// It as JSON, and its Lua definitions (lua_definitions): const char*
// constants.
#define FORGE_ANNOTATED_JSON(library)                                                                                  \
    std::define_static_string(::forge::schema::json_text(FORGE_ANNOTATED_SCHEMA(library)))
#define FORGE_ANNOTATED_LUA(library)                                                                                   \
    std::define_static_string(::forge::schema::lua_definitions(FORGE_ANNOTATED_SCHEMA(library)))

// The schema of `library` (a string literal) and its Lua definitions, in the
// object file of the translation unit that ends with this, for
// forge_add_services to read: nothing in it runs, so it works cross-compiling.
#define FORGE_SCHEMA_PAYLOAD(library)                                                                                  \
    extern "C" [[gnu::used]] const char* const forge_schema_json_payload =                                             \
        ::forge::schema::build::payload("schema", ::forge::schema::json_text(FORGE_ANNOTATED_SCHEMA(library)));        \
    extern "C" [[gnu::used]] const char* const forge_schema_lua_payload =                                              \
        ::forge::schema::build::payload("lua", ::forge::schema::lua_definitions(FORGE_ANNOTATED_SCHEMA(library)))
#endif

#if !FORGE_HAS_REFLECTION
// Editors and analyzers without reflection (FORGE_TOOLING_ONLY): sources
// still parse.
#define FORGE_ANNOTATED_JSON(library) ""
#define FORGE_ANNOTATED_LUA(library) ""
#define FORGE_SCHEMA_PAYLOAD(library) static_assert(true)
#endif
