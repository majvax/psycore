// The schema: a description of the services a registry offers plugins,
// independent of any language. Bindings for plugin authors (Rust, Lua...) are
// generated from it, and it is what a host or a library ships for them
// (<name>.forge.json), so that nobody needs to load native code to know what
// a service looks like.
//
//     const forge::schema::document doc = forge::schema::of(runtime.registry());
//     // or, at compile time, of the annotated services (forge/describe.hpp):
//     constexpr const char* json = FORGE_ANNOTATED_JSON("app");
//     std::string json = forge::schema::to_json(doc);
//     forge::schema::document back = forge::schema::from_json(json);   // throws schema_error
//
// Versioned: `version` is bumped on any change a reader must know about.
// Unknown fields are refused when reading, so a newer schema is never
// half-understood. Version 2 added records and structured types, version 3
// events, version 4 permissions, version 5 worker_only methods.
//
// Types are written as text: the scalars "i32" "i64" "f64" "bool" "str"
// "bytes", "list<T>", "option<T>", or the name of a record of `records`.
#pragma once

#include <forge/registry.hpp>
#include <forge/types.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge::schema {

inline constexpr uint32_t current_version = 5;

// The names of the scalars, by FORGE_TYPE_* (void and args included).
inline constexpr std::string_view scalar_names[] = {"void", "i32", "i64", "f64", "bool", "str", "args", "bytes"};

// A schema could not be read, or does not describe a valid set of services.
class schema_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct param {
    std::string name;
    std::string type; // a type (see above), or "args" (variadic, alone)

    bool operator==(const param&) const = default;
};

// A record: named fields (at least one), each of a type. A record only uses
// the records listed before it.
struct record {
    std::string name;
    std::vector<param> fields;

    bool operator==(const record&) const = default;
};

struct method {
    std::string name;
    std::vector<param> params;
    std::string result = "void"; // a param type but "args", or "void"
    bool any_thread = false; // callable from plugin workers
    bool worker_only = false; // callable from plugin workers only (it blocks)
    std::vector<std::string> permissions; // needed to call it (all of them)

    bool operator==(const method&) const = default;
};

struct service {
    std::string name;
    std::string library; // the library that registered it
    std::vector<method> methods;

    bool operator==(const service&) const = default;
};

// A declared event: a dotted name ("app.tick") and its arguments (types, not
// "args").
struct event {
    std::string name;
    std::string library; // the library that declared it first
    std::vector<param> params;
    std::vector<std::string> permissions; // needed to get it (all of them)

    bool operator==(const event&) const = default;
};

// A permission plugins may be granted (Registry::permissions).
struct permission {
    std::string name;
    std::string description;
    std::string library; // "" for the host

    bool operator==(const permission&) const = default;
};

struct document {
    uint32_t version = current_version;
    std::string forge; // the Forge version that wrote it
    std::vector<record> records;
    std::vector<service> services;
    std::vector<event> events;
    std::vector<permission> permissions; // those methods and events use are listed

    bool operator==(const document&) const = default;
};

// The services and events of `registry`, in registration order.
[[nodiscard]] document of(const Registry& registry);

// JSON, indented when `pretty`. Throws schema_error if it cannot be written.
[[nodiscard]] std::string to_json(const document& doc, bool pretty = true);
// Reads and checks a document: its version, its names and types. Throws
// schema_error, with the position of the problem.
[[nodiscard]] document from_json(std::string_view json);

// Why `doc` is not a valid set of services and events ("" if it is):
// unknown types, "args" not alone, duplicate or invalid names.
[[nodiscard]] std::string validate(const document& doc);

// The records of `doc` as a type table (they must be valid: see validate).
[[nodiscard]] type_table types_of(const document& doc);
// The type a text names ("list<point>"...) in `types`, adding the lists and
// options it needs; 0 if it names no type. "void" and "args" are not types.
[[nodiscard]] type_ref parse_type(type_table& types, std::string_view text);

// "i64" for FORGE_TYPE_I64... (scalars, "void" and "args"), and back.
// type_of returns 0xFF for an unknown name.
[[nodiscard]] std::string_view type_name(uint8_t type);
[[nodiscard]] uint8_t type_of(std::string_view name);

} // namespace forge::schema
