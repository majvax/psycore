// Rust bindings of a registry's services: modules for the forge-sdk crate.
#include <forge/bindgen.hpp>

#include "bindgen/write.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string_view>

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

void method_bindings(std::string& out, std::string_view service, const Method& method)
{
    const Signature& sig = method.signature;
    const auto structured = [](type_ref t) { return t == bytes_type || t >= first_structured; };
    if (structured(sig.result) || std::ranges::any_of(sig.params, structured)) {
        // TODO(phase 2, layer 4): generated encoders and decoders.
        std::format_to(std::back_inserter(out), "    // {}.{}: structured types are not supported in Rust yet\n\n",
                       service, method.import_name());
        return;
    }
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
        std::format_to(o(params), "{}{}: {}", i != 0 ? ", " : "", n, lowering(t).rust);
        const auto* sep = raw_params.empty() ? "" : ", ";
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
    const auto result = lowering(sig.result);
    const std::string rust_result = sig.result == FORGE_TYPE_STR ? "String" : std::string(result.rust);

    if (has_result) {
        std::format_to(o(raw_params), "{}out: *mut {}", raw_params.empty() ? "" : ", ", result.raw);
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
        const std::string_view convert = sig.result == FORGE_TYPE_STR    ? "unsafe { take_string(__out) }"
                                         : sig.result == FORGE_TYPE_BOOL ? "__out != 0"
                                                                         : "__out";
        body = std::format("let mut __out: {} = Default::default();\n"
                           "        unsafe {{ check({}({}))? }};\n"
                           "        Ok({})",
                           result.raw, raw_name, call_args, convert);
    }
    std::string signature_doc = std::format("    /// `{}.{}`", service, method.import_name());
    if (method.any_thread()) {
        signature_doc += " (callable from workers)";
    }
    std::format_to(o(out), "{}\n    pub fn {}({}) -> Result<{}> {{\n{}        {}\n    }}\n\n", signature_doc, name,
                   params, rust_result, prelude, body);
}

} // namespace

std::string rust_bindings(const Registry& registry)
{
    std::string out = "// Generated by forge-bindgen. Do not edit.\n\n";
    for (const Service& service : registry.services()) {
        std::string methods;
        for (const Method& method : service.methods) {
            method_bindings(methods, service.name, method);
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
