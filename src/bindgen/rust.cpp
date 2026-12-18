// Rust bindings of a registry's services and events, for the forge-sdk crate.
#include <forge/bindgen.hpp>

#include "bindgen/write.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace forge {

namespace {

// A Rust identifier for `name`: keywords become raw identifiers (r#type), and
// the few that cannot be raw get a trailing underscore.
std::string ident(std::string_view name)
{
    static constexpr std::array<std::string_view, 38> keywords{
        "abstract", "as",   "async", "await",  "become", "box",    "break", "const", "continue", "do",
        "dyn",      "else", "enum",  "extern", "false",  "final",  "fn",    "for",   "gen",      "if",
        "impl",     "in",   "let",   "loop",   "macro",  "match",  "mod",   "move",  "mut",      "override",
        "priv",     "pub",  "ref",   "return", "static", "struct", "trait", "true"};
    static constexpr std::array<std::string_view, 9> more_keywords{"try", "type",    "typeof", "unsafe", "unsized",
                                                                   "use", "virtual", "where",  "while"};
    static constexpr std::array<std::string_view, 5> not_raw{"self", "Self", "super", "crate", "_"};
    if (std::ranges::find(not_raw, name) != not_raw.end()) {
        return std::format("{}_", name);
    }
    if (std::ranges::find(keywords, name) != keywords.end()
        || std::ranges::find(more_keywords, name) != more_keywords.end()) {
        return std::format("r#{}", name);
    }
    return std::string(name);
}

// How one value crosses the boundary on the Rust side.
struct Lowering {
    std::string_view rust; // public parameter / result type
    std::string_view raw; // raw extern type (params) or out type (results)
};

Lowering lowering(type_ref type)
{
    switch (type) {
    case FORGE_TYPE_I32: return {"i32", "i32"};
    case FORGE_TYPE_I64: return {"i64", "i64"};
    case FORGE_TYPE_F64: return {"f64", "f64"};
    case FORGE_TYPE_BOOL: return {"bool", "i32"};
    case FORGE_TYPE_STR: return {"&str", "[u32; 2]"};
    case FORGE_TYPE_ARGS: return {"impl Args", ""};
    default: return {"()", ""};
    }
}

bool encoded(type_ref t)
{
    return t == bytes_type || t >= first_structured;
}

// The Rust name of a record: CamelCase (lua_order -> LuaOrder).
std::string record_name(std::string_view name)
{
    std::string out;
    bool upper = true;
    for (char c : name) {
        if (c == '_') {
            upper = true;
            continue;
        }
        out += upper && c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        upper = false;
    }
    if (out.empty() || (out[0] >= '0' && out[0] <= '9')) {
        out.insert(0, "R");
    }
    return ident(out);
}

// The owned Rust type of a value; records are named with `scope` in front
// ("super::" from a service's module).
std::string rust_type(const type_table& types, type_ref t, std::string_view scope)
{
    switch (t) {
    case FORGE_TYPE_I32: return "i32";
    case FORGE_TYPE_I64: return "i64";
    case FORGE_TYPE_F64: return "f64";
    case FORGE_TYPE_BOOL: return "bool";
    case FORGE_TYPE_STR: return "String";
    case bytes_type: return "crate::codec::Bytes";
    default: break;
    }
    const type_desc& d = types.get(t);
    switch (d.kind) {
    case type_kind::list: return std::format("Vec<{}>", rust_type(types, d.element, scope));
    case type_kind::option: return std::format("Option<{}>", rust_type(types, d.element, scope));
    default: return std::format("{}{}", scope, record_name(d.name));
    }
}

// A record: a struct, and how it is encoded and decoded.
void record_bindings(std::string& out, const type_table& types, const type_desc& d)
{
    auto o = std::back_inserter(out);
    const std::string name = record_name(d.name);
    std::string fields;
    std::string encode;
    std::string decode;
    for (const field& f : d.fields) {
        const std::string n = ident(f.name);
        std::format_to(std::back_inserter(fields), "    pub {}: {},\n", n, rust_type(types, f.type, ""));
        std::format_to(std::back_inserter(encode), "        crate::codec::Encode::encode(&self.{}, out);\n", n);
        std::format_to(std::back_inserter(decode), "            {}: crate::codec::Decode::decode(r)?,\n", n);
    }
    std::format_to(o,
                   "/// Record `{0}`.\n"
                   "#[derive(Debug, Clone, PartialEq, Default)]\n"
                   "#[allow(non_snake_case)]\n"
                   "pub struct {1} {{\n{2}}}\n\n"
                   "impl crate::codec::Encode for {1} {{\n"
                   "    fn encode(&self, out: &mut Vec<u8>) {{\n{3}    }}\n}}\n\n"
                   "impl crate::codec::Decode for {1} {{\n"
                   "    fn decode(r: &mut crate::codec::Reader<'_>) -> crate::Result<Self> {{\n"
                   "        r.enter()?;\n"
                   "        let v = {1} {{\n{4}        }};\n"
                   "        r.leave();\n"
                   "        Ok(v)\n"
                   "    }}\n}}\n\n",
                   d.name, name, fields, encode, decode);
}

void method_bindings(std::string& out, const type_table& types, std::string_view service, const Method& method)
{
    const Signature& sig = method.signature;
    std::string params;
    std::string raw_params;
    std::string prelude;
    std::string call_args;
    auto o = [](std::string& s) { return std::back_inserter(s); };

    for (size_t i = 0; i < sig.params.size(); ++i) {
        const type_ref t = sig.params[i];
        // Parameters are prefixed in the raw declaration so that they never
        // collide with the generated locals (__out).
        const std::string n = ident(sig.names[i]);
        const std::string raw = std::format("p{}", i);
        const auto* sep = raw_params.empty() ? "" : ", ";
        const auto* psep = i != 0 ? ", " : "";
        if (encoded(t)) {
            // Encoded into a buffer, passed as (ptr, len).
            std::string type;
            if (t == bytes_type) {
                type = "&[u8]";
                std::format_to(o(prelude),
                               "        let mut __{0} = Vec::new();\n"
                               "        crate::codec::encode_bytes({1}, &mut __{0});\n",
                               raw, n);
            } else {
                const type_desc& d = types.get(t);
                type = d.kind == type_kind::list ? std::format("&[{}]", rust_type(types, d.element, "super::"))
                                                 : std::format("&{}", rust_type(types, t, "super::"));
                std::format_to(o(prelude), "        let __{} = crate::codec::encode({});\n", raw, n);
            }
            std::format_to(o(params), "{}{}: {}", psep, n, type);
            std::format_to(o(raw_params), "{}{}_ptr: *const u8, {}_len: usize", sep, raw, raw);
            std::format_to(o(call_args), "__{0}.as_ptr(), __{0}.len(), ", raw);
            continue;
        }
        std::format_to(o(params), "{}{}: {}", psep, n, lowering(t).rust);
        switch (t) {
        case FORGE_TYPE_STR:
            std::format_to(o(raw_params), "{}{}_ptr: *const u8, {}_len: usize", sep, raw, raw);
            std::format_to(o(call_args), "{}.as_ptr(), {}.len(), ", n, n);
            break;
        case FORGE_TYPE_ARGS:
            std::format_to(o(raw_params), "{}{}_ptr: *const RawValue, {}_len: usize", sep, raw, raw);
            std::format_to(o(prelude), "        let __args = {}.to_raw_args();\n", n);
            call_args += "__args.as_ptr(), __args.len(), ";
            break;
        case FORGE_TYPE_BOOL:
            std::format_to(o(raw_params), "{}{}: i32", sep, raw);
            std::format_to(o(call_args), "{} as i32, ", n);
            break;
        default:
            std::format_to(o(raw_params), "{}{}: {}", sep, raw, lowering(t).raw);
            std::format_to(o(call_args), "{}, ", n);
            break;
        }
    }

    const std::string name = ident(method.name);
    const std::string raw_name = std::format("raw_{}", method.name);
    const bool has_result = sig.result != FORGE_TYPE_VOID;
    const bool encoded_result = encoded(sig.result);
    const std::string raw_result = encoded_result ? "[u32; 2]" : std::string(lowering(sig.result).raw);
    const std::string rust_result = encoded_result                 ? rust_type(types, sig.result, "super::")
                                    : sig.result == FORGE_TYPE_STR ? "String"
                                                                   : std::string(lowering(sig.result).rust);

    if (has_result) {
        std::format_to(o(raw_params), "{}out: *mut {}", raw_params.empty() ? "" : ", ", raw_result);
        call_args += "&mut __out";
    } else if (call_args.ends_with(", ")) {
        call_args.resize(call_args.size() - 2);
    }

    std::format_to(o(out),
                   "    #[link(wasm_import_module = \"{0}\")]\n"
                   "    unsafe extern \"C\" {{\n"
                   "        #[link_name = \"{1}\"]\n"
                   "        fn {2}({3}) -> u64;\n"
                   "    }}\n\n",
                   service, method.import_name(), raw_name, raw_params);

    std::string body;
    if (!has_result) {
        body = std::format("unsafe {{ check({}({})) }}", raw_name, call_args);
    } else {
        const std::string_view convert = encoded_result                  ? "unsafe { take_decoded(__out) }"
                                         : sig.result == FORGE_TYPE_STR  ? "Ok(unsafe { take_string(__out) })"
                                         : sig.result == FORGE_TYPE_BOOL ? "Ok(__out != 0)"
                                                                         : "Ok(__out)";
        body = std::format("let mut __out: {} = Default::default();\n"
                           "        unsafe {{ check({}({}))? }};\n"
                           "        {}",
                           raw_result, raw_name, call_args, convert);
    }
    std::string signature_doc = std::format("    /// `{}.{}`", service, method.import_name());
    if (method.worker_only()) {
        signature_doc += " (workers only: it blocks, call it from a task)";
    } else if (method.any_thread()) {
        signature_doc += " (callable from workers)";
    }
    if (!method.permissions.empty()) {
        signature_doc += std::format("\n    ///\n    /// Needs permission{} {} (in the manifest, and granted):\n"
                                     "    /// `Error::Denied` otherwise.",
                                     method.permissions.size() == 1 ? "" : "s", detail::join(method.permissions));
    }
    std::format_to(o(out), "{}\n    pub fn {}({}) -> Result<{}> {{\n{}        {}\n    }}\n\n", signature_doc, name,
                   params, rust_result, prelude, body);
}

// The Rust name of an event: CamelCase of its segments (app.player_joined ->
// AppPlayerJoined).
std::string event_name(std::string_view name)
{
    std::string snake(name);
    std::ranges::replace(snake, '.', '_');
    return record_name(snake);
}

// An event: a unit struct implementing forge_sdk::Event, with `emit`.
void event_bindings(std::string& out, const type_table& types, const Event& event)
{
    auto o = [](std::string& s) { return std::back_inserter(s); };
    const Signature& sig = event.signature;
    std::string params;
    std::string args_type;
    std::string encode;
    std::string doc_args;
    for (size_t i = 0; i < sig.params.size(); ++i) {
        const type_ref t = sig.params[i];
        const std::string n = ident(sig.names[i]);
        std::string type;
        switch (t) {
        case FORGE_TYPE_I32:
        case FORGE_TYPE_I64:
        case FORGE_TYPE_F64:
        case FORGE_TYPE_BOOL: type = std::string(lowering(t).rust); break;
        case FORGE_TYPE_STR: type = "&str"; break;
        case bytes_type: type = "&[u8]"; break;
        default: {
            const type_desc& d = types.get(t);
            type = d.kind == type_kind::list ? std::format("&[{}]", rust_type(types, d.element, ""))
                                             : std::format("&{}", rust_type(types, t, ""));
        }
        }
        std::format_to(o(params), "{}{}: {}", i != 0 ? ", " : "", n, type);
        std::format_to(o(args_type), "{}, ", rust_type(types, t, ""));
        if (t == bytes_type) {
            std::format_to(o(encode), "        crate::codec::encode_bytes({}, &mut __args);\n", n);
        } else {
            std::format_to(o(encode), "        crate::codec::Encode::encode(&{}, &mut __args);\n", n);
        }
        std::format_to(o(doc_args), "{}{}: {}", i != 0 ? ", " : "", sig.names[i],
                       t == bytes_type ? "bytes" : types.name_of(t));
    }
    const std::string name = event_name(event.name);
    std::format_to(o(out),
                   "/// Event `{0}({4})` (library `{1}`): `{2}::on(Self::handler)` subscribes a\n"
                   "/// handler, `{2}::emit(...)` emits one.\n"
                   "#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]\n"
                   "pub struct {2};\n\n"
                   "impl crate::Event for {2} {{\n"
                   "    const NAME: &'static str = \"{0}\";\n"
                   "    type Args = ({3});\n"
                   "}}\n\n"
                   "impl {2} {{\n"
                   "    /// Emits it: delivered to its subscribers at the host's next pump.\n"
                   "    #[allow(dead_code, clippy::all)]\n"
                   "    pub fn emit({5}) -> crate::Result<()> {{\n"
                   "        #[allow(unused_mut)]\n"
                   "        let mut __args = Vec::new();\n"
                   "{6}"
                   "        crate::emit_encoded(\"{0}\", &__args)\n"
                   "    }}\n"
                   "}}\n\n",
                   event.name, event.library, name, args_type, doc_args, params, encode);
}

} // namespace

std::string rust_bindings(const Registry& registry)
{
    std::string out = "// Generated by forge. Do not edit.\n\n";
    const type_table& types = registry.types();

    // Records first, at the top (forge_sdk::services::<Name>), in table order.
    std::vector<std::pair<std::string, std::string>> names; // Rust name, record name
    for (const type_desc& d : types.types()) {
        if (d.kind != type_kind::record) {
            continue;
        }
        const std::string name = record_name(d.name);
        if (auto it = std::ranges::find(names, name, &std::pair<std::string, std::string>::first); it != names.end()) {
            throw std::runtime_error(
                std::format("{} and record {} would both be the Rust type {}", it->second, d.name, name));
        }
        names.emplace_back(name, std::format("record {}", d.name));
        record_bindings(out, types, d);
    }

    // Events next, at the top too (forge_sdk::services::AppTick).
    for (const Event& event : registry.events()) {
        const std::string name = event_name(event.name);
        if (auto it = std::ranges::find(names, name, &std::pair<std::string, std::string>::first); it != names.end()) {
            throw std::runtime_error(
                std::format("{} and event {} would both be the Rust type {}", it->second, event.name, name));
        }
        names.emplace_back(name, std::format("event {}", event.name));
        event_bindings(out, types, event);
    }

    for (const Service& service : registry.services()) {
        std::string methods;
        for (const Method& method : service.methods) {
            method_bindings(methods, types, service.name, method);
        }
        std::format_to(
            std::back_inserter(out),
            "/// Service `{}` (library `{}`).\n"
            "pub mod {} {{\n    #![allow(unused_imports, clippy::all)]\n    use crate::__private::*;\n\n{}}}\n\n",
            service.name, service.library, ident(service.name), methods);
    }
    return out;
}

void write_rust_bindings(const Registry& registry, const std::filesystem::path& path)
{
    detail::write_if_changed(rust_bindings(registry), path);
}

} // namespace forge
