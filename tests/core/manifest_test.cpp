// Manifests: reading each format, strictness, validation, versions and
// ranges, and seeded mutations of valid manifests (no crash, no exception
// other than manifest_error, and whatever is accepted validates).
#include <forge/manifest.hpp>
#include <forge/version.hpp>

#include <doctest/doctest.h>

#include <cstdlib>
#include <format>
#include <random>
#include <string>

using namespace std::string_literals;

namespace {

constexpr std::string_view toml_manifest = R"(# A complete manifest.
manifest_version = 1

[plugin]
id = "com.example.crm"
version = "1.2.0-beta.1"
name = "CRM Integration"
publisher = "example"
description = "Syncs customers."

[compatibility]
forge = "^0.1"
api = ">=2.0, <3"

[runtime]
type = "wasm"
entrypoint = "bin/plugin.wasm"
memory_limit = "64MiB"
call_timeout = "250ms"
fuel_per_call = 1000000

[permissions]
required = ["customers.read"]
optional = ["net.http"]

[permissions.net.http]
hosts = ["api.example.com"]
port = 443

[integration]
services = ["customers", "log"]

[integration.events]
subscribe = ["customer.created"]
emit = [{ name = "crm.synced", args = ["count: i64", "list<string>"] }]

[extensions.ui]
panels = ["dashboard"]
)";

constexpr std::string_view json_manifest = R"({
  "manifest_version": 1,
  "plugin": { "id": "com.example.crm", "version": "1.2.0-beta.1", "name": "CRM Integration",
              "publisher": "example", "description": "Syncs customers." },
  "compatibility": { "forge": "^0.1", "api": ">=2.0, <3" },
  "runtime": { "type": "wasm", "entrypoint": "bin/plugin.wasm", "memory_limit": "64MiB",
               "call_timeout": "250ms", "fuel_per_call": 1000000 },
  "permissions": { "required": ["customers.read"], "optional": ["net.http"],
                   "net": { "http": { "hosts": ["api.example.com"], "port": 443 } } },
  "integration": { "services": ["customers", "log"],
                   "events": { "subscribe": ["customer.created"],
                               "emit": [{ "name": "crm.synced", "args": ["count: i64", "list<string>"] }] } },
  "extensions": { "ui": { "panels": ["dashboard"] } }
})";

constexpr std::string_view yaml_manifest = R"(manifest_version: 1
plugin:
  id: com.example.crm
  version: 1.2.0-beta.1
  name: CRM Integration
  publisher: example
  description: Syncs customers.
compatibility:
  forge: "^0.1"
  api: ">=2.0, <3"
runtime:
  type: wasm
  entrypoint: bin/plugin.wasm
  memory_limit: 64MiB
  call_timeout: 250ms
  fuel_per_call: 1000000
permissions:
  required: [customers.read]
  optional: [net.http]
  net:
    http:
      hosts: [api.example.com]
      port: 443
integration:
  services: [customers, log]
  events:
    subscribe: [customer.created]
    emit:
      - name: crm.synced
        args: ["count: i64", "list<string>"]
extensions:
  ui:
    panels: [dashboard]
)";

[[maybe_unused]] void check_complete(const forge::manifest& m)
{
    CHECK(m.manifest_version == 1);
    CHECK(m.plugin.id == "com.example.crm");
    CHECK(m.plugin.version == "1.2.0-beta.1");
    CHECK(m.plugin.name == "CRM Integration");
    CHECK(m.plugin.publisher == "example");
    CHECK(m.compatibility.forge == "^0.1");
    CHECK(m.compatibility.api == ">=2.0, <3");
    CHECK(m.runtime.type == "wasm");
    CHECK(m.runtime.entrypoint == "bin/plugin.wasm");
    CHECK(m.runtime.memory_limit == 64ULL * 1024 * 1024);
    CHECK(m.runtime.call_timeout_ms == 250);
    CHECK(m.runtime.fuel_per_call == 1'000'000);
    CHECK(m.permissions.required == std::vector<std::string>{"customers.read"});
    CHECK(m.permissions.optional == std::vector<std::string>{"net.http"});
    REQUIRE(m.permissions.arguments.size() == 1);
    CHECK(m.permissions.arguments.at("net.http") == R"({"hosts":["api.example.com"],"port":443})");
    CHECK(m.integration.services == std::vector<std::string>{"customers", "log"});
    CHECK(m.integration.subscribe == std::vector<std::string>{"customer.created"});
    REQUIRE(m.integration.emit.size() == 1);
    CHECK(m.integration.emit[0].name == "crm.synced");
    CHECK(m.integration.emit[0].args == std::vector<forge::manifest_param>{{"count", "i64"}, {"arg1", "list<string>"}});
    REQUIRE(m.extensions.size() == 1);
    CHECK(m.extensions.at("ui") == R"({"panels":["dashboard"]})");
}

[[maybe_unused]] std::string minimal_toml(std::string_view extra = {}, std::string_view plugin_extra = {})
{
    return std::format("manifest_version = 1\n{}\n[plugin]\nid = \"com.example.min\"\nversion = \"0.1.0\"\n{}\n"
                       "[runtime]\ntype = \"lua\"\nentrypoint = \"main.lua\"\n",
                       "", plugin_extra)
           + std::string(extra);
}

// The message read_manifest throws for `text` ("" if it reads).
std::string error_of(std::string_view text, forge::manifest_format format = forge::manifest_format::toml)
{
    try {
        (void)forge::read_manifest(text, format, "test");
        return {};
    } catch (const forge::manifest_error& e) {
        return e.what();
    }
}

bool contains(std::string_view s, std::string_view part)
{
    return s.find(part) != std::string_view::npos;
}

} // namespace

// ---------------------------------------------------------------- formats

#if FORGE_MANIFEST_TOML
TEST_CASE("manifest: TOML")
{
    check_complete(forge::read_manifest(toml_manifest, forge::manifest_format::toml));
}
#endif

#if FORGE_MANIFEST_JSON
TEST_CASE("manifest: JSON")
{
    check_complete(forge::read_manifest(json_manifest, forge::manifest_format::json));
}
#endif

#if FORGE_MANIFEST_YAML
TEST_CASE("manifest: YAML")
{
    check_complete(forge::read_manifest(yaml_manifest, forge::manifest_format::yaml));
}
#endif

TEST_CASE("manifest: a format the build doesn't read")
{
    for (auto f : {forge::manifest_format::toml, forge::manifest_format::json, forge::manifest_format::yaml}) {
        if (!forge::manifest_format_enabled(f)) {
            CHECK(contains(error_of("{}", f), "not read by this build"));
        }
    }
    CHECK(forge::manifest_file_name(forge::manifest_format::yaml) == "forge.yaml");
}

#if FORGE_MANIFEST_TOML
// ---------------------------------------------------------------- strictness

TEST_CASE("manifest: unknown keys, wrong types, missing sections")
{
    CHECK(error_of(minimal_toml()).empty());
    CHECK(contains(error_of(minimal_toml("[runtime2]\nx = 1\n")), "unknown key"));
    CHECK(contains(error_of(minimal_toml({}, "nmae = \"x\"")), "unknown key"));
    CHECK(contains(error_of(minimal_toml("[integration]\nservicse = []\n")), "unknown key"));
    // A version is a string: 1.0 is a number.
    CHECK(contains(error_of("manifest_version = 1\n[plugin]\nid = \"a.b\"\nversion = 1.0\n"), "expected a string"));
    CHECK(contains(error_of(minimal_toml("[integration]\nservices = \"customers\"\n")), "expected a list"));
    CHECK(contains(error_of("[plugin]\nid = \"a.b\"\nversion = \"1.0.0\"\n"), "manifest_version 0"));
    CHECK(contains(error_of("manifest_version = 2\n"), "manifest_version 2"));
    CHECK(contains(error_of("manifest_version = 1\n"), "plugin.id"));
    CHECK(contains(error_of("manifest_version = 1\n[plugin]\nid = \"a.b\"\nversion = \"1.0.0\"\n"), "runtime.type"));
    CHECK(contains(error_of(minimal_toml("when = 1979-05-27\n")), "dates and times"));
    CHECK(contains(error_of("[plugin\nid ="), "test:"));
    CHECK(contains(error_of("[\\runtime]\n"), "test:")); // toml++ 3.4.0 asserted here
    CHECK(contains(error_of("manifest_version = 1\nmanifest_version = 1\n"), "test:"));
}

TEST_CASE("manifest: sizes and depth")
{
    std::string big = minimal_toml();
    big += "# " + std::string(forge::max_manifest_bytes, 'x') + "\n";
    CHECK(contains(error_of(big), "more than a manifest may have"));

    std::string deep = minimal_toml("[extensions.ui]\nx = ");
    for (int i = 0; i < 40; ++i) {
        deep += "[";
    }
    for (int i = 0; i < 40; ++i) {
        deep += "]";
    }
    deep += "\n";
    CHECK(contains(error_of(deep), "test:"));
    CHECK(contains(error_of("manifest_version = 1\n\xff = 1\n"), "UTF-8"));
}

TEST_CASE("manifest: validation")
{
    const auto plugin = [](std::string_view lines) {
        return std::format("manifest_version = 1\n[plugin]\n{}\n[runtime]\ntype = \"lua\"\nentrypoint = \"main.lua\"\n",
                           lines);
    };
    CHECK(error_of(plugin("id = \"com.example.x\"\nversion = \"1.0.0\"")).empty());
    for (std::string_view id : {"crm", "Com.example.x", "com..x", ".com.x", "com.x.", "com.ex ample", "local.x"}) {
        CAPTURE(id);
        CHECK(contains(error_of(plugin(std::format("id = \"{}\"\nversion = \"1.0.0\"", id))), "plugin.id"));
    }
    CHECK(contains(error_of(plugin(std::format("id = \"com.{}\"\nversion = \"1.0.0\"", std::string(130, 'a')))),
                   "plugin.id"));
    for (std::string_view v : {"1.0", "1", "01.0.0", "1.0.0-", "1.0.0-01", "v1.0.0", "1.0.0.0"}) {
        CAPTURE(v);
        CHECK(contains(error_of(plugin(std::format("id = \"a.b\"\nversion = \"{}\"", v))), "plugin.version"));
    }
    CHECK(
        contains(error_of(plugin("id = \"a.b\"\nversion = \"1.0.0\"\npublisher = \"Ex Ample\"")), "plugin.publisher"));

    const auto with = [](std::string_view extra) { return minimal_toml(extra); };
    CHECK(contains(error_of(with("[compatibility]\nforge = \"^x\"\n")), "compatibility.forge"));
    CHECK(contains(error_of(with("[compatibility]\napi = \">=1, \"\n")), "compatibility.api"));

    const auto runtime = [](std::string_view lines) {
        return std::format("manifest_version = 1\n[plugin]\nid = \"a.b\"\nversion = \"1.0.0\"\n[runtime]\n{}\n", lines);
    };
    for (std::string_view entry : {"../main.lua", "/main.lua", "a//b.lua", "./main.lua", "a\\\\b.lua", ""}) {
        CAPTURE(entry);
        CHECK(contains(error_of(runtime(std::format("type = \"lua\"\nentrypoint = \"{}\"", entry))),
                       "runtime.entrypoint"));
    }
    CHECK(contains(error_of(runtime("type = \"Lua\"\nentrypoint = \"m.lua\"")), "runtime.type"));
    for (std::string_view size : {"64 Mi", "1TiB", "-1MB", "0", "MB", "99999999999999999999GB"}) {
        CAPTURE(size);
        CHECK(contains(
            error_of(runtime(std::format("type = \"lua\"\nentrypoint = \"m.lua\"\nmemory_limit = \"{}\"", size))),
            "memory_limit"));
    }
    CHECK(forge::read_manifest(runtime("type = \"lua\"\nentrypoint = \"m.lua\"\nmemory_limit = \"500KB\""),
                               forge::manifest_format::toml)
              .runtime.memory_limit
          == 500'000);
    for (std::string_view d : {"1h", "250", "0s", "2.5s"}) {
        CAPTURE(d);
        CHECK(
            contains(error_of(runtime(std::format("type = \"lua\"\nentrypoint = \"m.lua\"\ncall_timeout = \"{}\"", d))),
                     "call_timeout"));
    }
    CHECK(forge::read_manifest(runtime("type = \"lua\"\nentrypoint = \"m.lua\"\ncall_timeout = \"1m\""),
                               forge::manifest_format::toml)
              .runtime.call_timeout_ms
          == 60'000);

    // Permissions.
    CHECK(contains(error_of(with("[permissions]\nrequired = [\"Net\"]\n")), "permission name"));
    CHECK(contains(error_of(with("[permissions]\nrequired = [\"a\"]\noptional = [\"a\"]\n")), "listed twice"));
    CHECK(contains(error_of(with("[permissions]\nrequired = [\"a\"]\n[permissions.b]\nx = 1\n")),
                   "not a permission listed"));
    CHECK(contains(error_of(with("[permissions]\nrequired = [\"a\"]\na = 1\n")), "arguments are a table"));
    CHECK(forge::read_manifest(with("[permissions]\nrequired = [\"a.b.c\"]\n[permissions.a.b.c]\nx = 1\n"),
                               forge::manifest_format::toml)
              .permissions.arguments.at("a.b.c")
          == R"({"x":1})");

    // Integration.
    CHECK(contains(error_of(with("[integration]\nservices = [\"a\", \"a\"]\n")), "integration.services"));
    CHECK(contains(error_of(with("[integration]\nservices = [\"a-b\"]\n")), "integration.services"));
    CHECK(contains(error_of(with("[integration.events]\nsubscribe = [\"bad name\"]\n")), "subscribe"));
    CHECK(contains(error_of(with("[integration.events]\nemit = [{ name = \"a.b\" }, { name = \"a.b\" }]\n")),
                   "listed twice"));
    CHECK(
        contains(error_of(with("[integration.events]\nemit = [{ name = \"a.b\", args = [\"x: i64\", \"x: f64\"] }]\n")),
                 "used twice"));
    CHECK(contains(error_of(with("[integration.events]\nemit = [{ name = \"a.b\", args = [\"list<i64\"] }]\n")),
                   "invalid type"));
    CHECK(contains(error_of(with("[integration.events]\nemit = [{ name = \"a.b\", agrs = [] }]\n")), "unknown key"));
    CHECK(error_of(with("[[integration.events.emit]]\nname = \"a.b\"\nargs = [\"option<list<point>>\"]\n")).empty());

    // Extensions.
    CHECK(contains(error_of(with("[extensions]\nui = 1\n")), "an extension is a table"));
    CHECK(contains(error_of(with("[extensions.UI]\nx = 1\n")), "extension name"));
}
#endif

#if FORGE_MANIFEST_YAML
TEST_CASE("manifest: YAML scalars are typed")
{
    const auto yaml = [](std::string_view version) {
        return std::format("manifest_version: 1\nplugin:\n  id: a.b\n  version: {}\nruntime:\n  type: lua\n"
                           "  entrypoint: m.lua\n",
                           version);
    };
    CHECK(error_of(yaml("\"1.0.0\""), forge::manifest_format::yaml).empty());
    CHECK(error_of(yaml("1.0.0"), forge::manifest_format::yaml).empty());
    CHECK(contains(error_of(yaml("1.0"), forge::manifest_format::yaml), "expected a string"));
    CHECK(contains(error_of(yaml("1"), forge::manifest_format::yaml), "expected a string"));
}
#endif

// ---------------------------------------------------------------- versions

TEST_CASE("manifest: semantic versions")
{
    using forge::semver;
    CHECK(semver::parse("1.2.3") == semver{1, 2, 3, {}, {}});
    CHECK(semver::parse("1.2.3-rc.1+build.5")->to_string() == "1.2.3-rc.1+build.5");
    CHECK_FALSE(semver::parse("1.2"));
    CHECK_FALSE(semver::parse("1.2.3-"));
    CHECK_FALSE(semver::parse("1.2.3-a..b"));
    CHECK_FALSE(semver::parse("99999999999999999999.0.0"));

    // Precedence, from semver.org.
    const char* order[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
                           "1.0.0-beta",  "1.0.0-beta.2",  "1.0.0-beta.11",
                           "1.0.0-rc.1",  "1.0.0",         "1.0.1",
                           "1.1.0",       "2.0.0"};
    for (size_t i = 0; i + 1 < std::size(order); ++i) {
        CAPTURE(order[i]);
        CHECK(*semver::parse(order[i]) < *semver::parse(order[i + 1]));
    }
    CHECK(*semver::parse("1.0.0+a") == *semver::parse("1.0.0+b"));
}

TEST_CASE("manifest: version ranges")
{
    const auto matches = [](std::string_view range, std::string_view version) {
        return forge::version_matches(range, *forge::semver::parse(version));
    };
    CHECK(matches("^1.2", "1.2.0"));
    CHECK(matches("^1.2", "1.9.9"));
    CHECK_FALSE(matches("^1.2", "2.0.0"));
    CHECK_FALSE(matches("^1.2", "1.1.9"));
    CHECK(matches("^0.3", "0.3.7"));
    CHECK_FALSE(matches("^0.3", "0.4.0"));
    CHECK(matches("^0.0.3", "0.0.3"));
    CHECK_FALSE(matches("^0.0.3", "0.0.4"));
    CHECK(matches("^0", "0.9.0"));
    CHECK(matches("~1.2", "1.2.9"));
    CHECK_FALSE(matches("~1.2", "1.3.0"));
    CHECK(matches(">=1.0, <2", "1.5.0"));
    CHECK_FALSE(matches(">=1.0, <2", "2.0.0"));
    CHECK(matches("<=2.1", "2.1.0"));
    CHECK_FALSE(matches(">1.0", "1.0.0"));
    CHECK(matches("1.2", "1.2.5"));
    CHECK(matches("=1.2.3", "1.2.3"));
    CHECK_FALSE(matches("1.2.3", "1.2.4"));
    CHECK(matches("*", "7.0.0"));
    // Pre-releases only match a range naming one of the same version.
    CHECK_FALSE(matches("<2", "2.0.0-rc.1"));
    CHECK_FALSE(matches("^1.0", "1.5.0-beta"));
    CHECK(matches(">=1.5.0-alpha, <2", "1.5.0-beta"));
    CHECK_FALSE(matches(">=1.5.0-alpha, <2", "1.6.0-beta"));

    for (std::string_view bad : {"", " ", "^", ">=x", "1.2.3.4", "1.2,", ">> 1", "^1.2.3-", "1 2"}) {
        CAPTURE(bad);
        CHECK_FALSE(forge::check_version_range(bad).empty());
        CHECK_THROWS_AS((void)forge::version_matches(bad, {}), forge::manifest_error);
    }
    // Forge's own version is a semver.
    CHECK(forge::semver::parse(FORGE_VERSION_STRING));
}

// ---------------------------------------------------------------- mutations

namespace {

// Mutates `text` a few times: flips, deletions, insertions of bytes and of
// manifest-like tokens, duplicated and swapped chunks.
std::string mutate(std::string text, std::mt19937& rng)
{
    static constexpr std::string_view tokens[] = {
        "[",   "]",  "{",  "}",   "\"",    "'",      "=",          ":",    ",",     "\n",   "-",    "#",
        "\\",  "[[", "]]", "\t",  "  ",    "true",   "1.0",        "-1",   "1e999", "null", "\x80", "\xff",
        "nan", "&a", "*a", "---", "!!str", "\"\"\"", "1979-05-27", "0x10", "inf",   "{}",   "[]",   "..",
    };
    const int rounds = 1 + static_cast<int>(rng() % 4);
    for (int r = 0; r < rounds; ++r) {
        if (text.empty()) {
            text = "x";
        }
        const size_t at = rng() % text.size();
        switch (rng() % 6) {
        case 0: text[at] = static_cast<char>(rng() % 256); break;
        case 1: text.erase(at, 1 + rng() % 8); break;
        case 2: text.insert(at, 1, static_cast<char>(rng() % 128)); break;
        case 3: text.insert(at, tokens[rng() % std::size(tokens)]); break;
        case 4: {
            const size_t len = std::min<size_t>(1 + rng() % 64, text.size() - at);
            text.insert(rng() % text.size(), text.substr(at, len));
            break;
        }
        default: {
            const size_t len = std::min<size_t>(1 + rng() % 32, text.size() - at);
            const std::string chunk = text.substr(at, len);
            text.erase(at, len);
            text.insert(text.empty() ? 0 : rng() % text.size(), chunk);
            break;
        }
        }
    }
    return text;
}

// FORGE_FUZZ_ITERATIONS=<n> runs longer (and FORGE_FUZZ_SEED=<n> elsewhere).
int env_int(const char* name, int fallback)
{
    const char* v = std::getenv(name); // NOLINT(concurrency-mt-unsafe): tests are single-threaded here
    return v != nullptr ? std::atoi(v) : fallback;
}

[[maybe_unused]] void fuzz(std::string_view seed_text, forge::manifest_format format, uint32_t seed)
{
    std::mt19937 rng(static_cast<uint32_t>(env_int("FORGE_FUZZ_SEED", 0)) + seed); // deterministic
    const int iterations = env_int("FORGE_FUZZ_ITERATIONS", 4000);
    int accepted = 0;
    for (int i = 0; i < iterations; ++i) {
        const std::string text = mutate(std::string(seed_text), rng);
        try {
            const forge::manifest m = forge::read_manifest(text, format, "fuzz");
            REQUIRE_MESSAGE(forge::validate(m).empty(), "mutation ", i, " was accepted without validating");
            ++accepted;
        } catch (const forge::manifest_error&) {
            // refused: fine
        } catch (const std::exception& e) {
            FAIL_CHECK("mutation ", i, " threw ", e.what(), ":\n", text);
        }
    }
    MESSAGE(manifest_file_name(format), ": ", accepted, " of ", iterations, " mutations still read");
}

} // namespace

#if FORGE_MANIFEST_TOML
TEST_CASE("manifest: TOML mutations")
{
    fuzz(toml_manifest, forge::manifest_format::toml, 1234);
}
#endif

#if FORGE_MANIFEST_JSON
TEST_CASE("manifest: JSON mutations")
{
    fuzz(json_manifest, forge::manifest_format::json, 5678);
}
#endif

#if FORGE_MANIFEST_YAML
TEST_CASE("manifest: YAML mutations")
{
    fuzz(yaml_manifest, forge::manifest_format::yaml, 9012);
}
#endif
