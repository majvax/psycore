// A plugin's manifest: who it is, what it needs and what it uses, read from
// the forge.toml (or forge.json, forge.yaml) of its package without running
// any of its code (architecture.md §6).
//
//     manifest_version = 1
//
//     [plugin]
//     id = "com.example.crm"           # reverse DNS: [a-z0-9_-] segments, dots between
//     version = "1.0.0"                # semantic version
//     name = "CRM Integration"
//     publisher = "example"
//
//     [compatibility]
//     forge = "^1.0"                   # Forge's version
//     api = "^2.0"                     # the host's (Config::api_version)
//
//     [runtime]
//     type = "wasm"                    # a backend's type
//     entrypoint = "plugin.wasm"       # a path in the package
//     memory_limit = "64MiB"           # may only lower Config::limits
//     call_timeout = "250ms"
//
//     [permissions]
//     required = ["customers.read"]
//     optional = ["net.http"]
//     [permissions.net.http]          # a permission's arguments, for the service declaring it
//     hosts = ["api.example.com"]
//
//     [integration]
//     services = ["customers"]         # the services it imports; the others are not linked
//     [integration.events]
//     subscribe = ["customer.created"]
//     emit = [{ name = "crm.synced", args = ["count: i64"] }]
//
//     [extensions.ui]                  # anything else, for the host (Policy::on_extension)
//     panels = ["dashboard"]
//
// A manifest is untrusted input. Reading it is strict: unknown keys are an
// error (except in permission arguments and extensions), values have their
// type (a YAML 1.0 is not the string "1.0"), and sizes and depth are bounded
// before anything is parsed.
#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// A manifest could not be read, or does not describe a valid plugin.
class manifest_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class manifest_format : uint8_t { toml, json, yaml };

// Whether this build reads `format` (FORGE_MANIFEST_TOML/JSON/YAML).
[[nodiscard]] bool manifest_format_enabled(manifest_format format);
// "forge.toml", "forge.json", "forge.yaml".
[[nodiscard]] std::string_view manifest_file_name(manifest_format format);

// The largest manifest read (before parsing), and its deepest nesting.
inline constexpr size_t max_manifest_bytes = 64 * 1024;
inline constexpr size_t max_manifest_depth = 16;

// ---------------------------------------------------------------- versions

// A semantic version: major.minor.patch, with an optional pre-release
// ("-beta.1") and build ("+abc", ignored when comparing).
struct semver {
    uint64_t major = 0;
    uint64_t minor = 0;
    uint64_t patch = 0;
    std::string pre;
    std::string build;

    // nullopt if `text` is not one.
    [[nodiscard]] static std::optional<semver> parse(std::string_view text);
    [[nodiscard]] std::string to_string() const;

    // Semantic version precedence: a pre-release comes before its release.
    [[nodiscard]] std::strong_ordering operator<=>(const semver& other) const;
    [[nodiscard]] bool operator==(const semver& other) const { return (*this <=> other) == 0; }
};

// Whether `version` is in `range`: comma-separated comparators, all of which
// it must satisfy. A comparator is "1.2.3" (exactly), "=1.2.3", ">1.2",
// ">=1.2", "<2", "<=2.1", "^1.2" (>=1.2.0 <2.0.0; ^0.3: <0.4.0), "~1.2"
// (>=1.2.0 <1.3.0), or "*". Missing parts are zeros. A pre-release version
// only matches a comparator that names a pre-release of the same version.
// Throws manifest_error if `range` is not a range.
[[nodiscard]] bool version_matches(std::string_view range, const semver& version);
// Why `range` is not a range ("" if it is).
[[nodiscard]] std::string check_version_range(std::string_view range);

// ---------------------------------------------------------------- the manifest

// An argument of an event a plugin declares: a name and a type, as the
// schema writes types ("i64", "list<point>"...).
struct manifest_param {
    std::string name;
    std::string type;

    bool operator==(const manifest_param&) const = default;
};

// An event a plugin emits.
struct manifest_event {
    std::string name;
    std::vector<manifest_param> args;

    bool operator==(const manifest_event&) const = default;
};

struct manifest {
    uint32_t manifest_version = 1;

    struct plugin_section {
        std::string id;
        std::string version; // a semver
        std::string name; // for people; optional
        std::string publisher; // optional; checked against the signing key (phase 7)
        std::string description; // optional

        bool operator==(const plugin_section&) const = default;
    } plugin;

    struct compatibility_section {
        std::string forge; // a version range; empty: any
        std::string api; // a version range of Config::api_version; empty: any

        bool operator==(const compatibility_section&) const = default;
    } compatibility;

    struct runtime_section {
        std::string type; // a backend's type ("wasm", "lua")
        std::string entrypoint; // a relative path in the package, '/' separated
        // Lower limits than the host's (Config::limits): never higher. 0: the host's.
        uint64_t memory_limit = 0; // bytes ("64MiB", "500KB", "1GiB"...)
        uint64_t call_timeout_ms = 0; // ("250ms", "2s", "1m")
        uint64_t fuel_per_call = 0;

        bool operator==(const runtime_section&) const = default;
    } runtime;

    struct permissions_section {
        std::vector<std::string> required; // refused to load if one isn't granted
        std::vector<std::string> optional; // may be granted later, or never
        // Each permission's arguments ([permissions.<name>]), as JSON text.
        std::map<std::string, std::string> arguments;

        bool operator==(const permissions_section&) const = default;
    } permissions;

    struct integration_section {
        std::vector<std::string> services; // imported; empty: none
        std::vector<std::string> subscribe; // events it subscribes to
        std::vector<manifest_event> emit; // events it declares and emits

        bool operator==(const integration_section&) const = default;
    } integration;

    // [extensions.<name>]: for the host, as JSON text.
    std::map<std::string, std::string> extensions;

    bool operator==(const manifest&) const = default;
};

// Reads a manifest written in `format`. `source` names it in error messages
// ("com.example.crm/forge.toml"). Throws manifest_error: not enabled in this
// build, too big or deep, a syntax error, an unknown key, a value of the
// wrong type, or a manifest that doesn't validate (below).
[[nodiscard]] manifest read_manifest(std::string_view text, manifest_format format,
                                     std::string_view source = "forge.toml");

// Why `m` is not a valid manifest ("" if it is): its version, the id's and
// names' syntax, a version or range that doesn't parse, an entrypoint
// outside the package, duplicate or misspelled names, permission arguments
// for a permission it doesn't list...
[[nodiscard]] std::string validate(const manifest& m);

// Whether `id` is a plugin id: reverse DNS, at least two segments of
// [a-z0-9_-] separated by dots, at most 128 bytes.
[[nodiscard]] bool valid_plugin_id(std::string_view id);
// Whether `name` is a permission's name: dotted segments of [a-z0-9_].
[[nodiscard]] bool valid_permission_name(std::string_view name);

} // namespace forge
