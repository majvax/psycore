// Manifests (forge/manifest.hpp). Each format is parsed into one schema-less
// tree (TOML by toml++, JSON and YAML by glaze), whose free-form parts
// (permission arguments, extensions) are taken out as JSON text; the rest is
// written as JSON and read by glaze's strict reader into a struct of the
// manifest's fields. So the formats can only differ in syntax, never in what
// a field means or which fields exist.
#include <forge/manifest.hpp>
#include <forge/registry.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <glaze/glaze.hpp>
#include <limits>
#include <set>
#include <utility>

#if FORGE_MANIFEST_YAML
#include <glaze/yaml.hpp>
#endif
#if FORGE_MANIFEST_TOML
#include <toml++/toml.hpp>
#endif

namespace forge {

namespace {

using tree = glz::generic_i64;
using object = tree::object_t;
using array = tree::array_t;

// ---------------------------------------------------------------- small parsers

bool alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool digit(char c)
{
    return c >= '0' && c <= '9';
}

bool lower_segment_char(char c)
{
    return (c >= 'a' && c <= 'z') || digit(c) || c == '_' || c == '-';
}

// [A-Za-z_][A-Za-z0-9_]{0,127}: a service's or an argument's name.
bool identifier(std::string_view s)
{
    return !s.empty() && s.size() <= 128 && alpha(s.front())
           && std::ranges::all_of(s, [](char c) { return alpha(c) || digit(c); });
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

// A non-negative integer without sign or leading zeros (but "0").
std::optional<uint64_t> number(std::string_view s)
{
    if (s.empty() || (s.size() > 1 && s.front() == '0') || !std::ranges::all_of(s, digit)) {
        return std::nullopt;
    }
    uint64_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

// "64MiB", "500KB", "1GiB", "4096" (bytes).
std::optional<uint64_t> parse_size(std::string_view s)
{
    static constexpr std::array<std::pair<std::string_view, uint64_t>, 7> units{{
        {"KiB", uint64_t{1} << 10U},
        {"MiB", uint64_t{1} << 20U},
        {"GiB", uint64_t{1} << 30U},
        {"KB", 1000ULL},
        {"MB", 1000ULL * 1000},
        {"GB", 1000ULL * 1000 * 1000},
        {"B", 1},
    }};
    uint64_t unit = 1;
    for (const auto& [suffix, factor] : units) {
        if (s.ends_with(suffix)) {
            s.remove_suffix(suffix.size());
            unit = factor;
            break;
        }
    }
    const auto n = number(trim(s));
    if (!n || *n > std::numeric_limits<uint64_t>::max() / unit) {
        return std::nullopt;
    }
    return *n * unit;
}

// "250ms", "2s", "1m": milliseconds.
std::optional<uint64_t> parse_duration(std::string_view s)
{
    uint64_t unit = 0;
    if (s.ends_with("ms")) {
        s.remove_suffix(2);
        unit = 1;
    } else if (s.ends_with('s')) {
        s.remove_suffix(1);
        unit = 1000;
    } else if (s.ends_with('m')) {
        s.remove_suffix(1);
        unit = 60'000;
    } else {
        return std::nullopt;
    }
    const auto n = number(trim(s));
    if (!n || *n > std::numeric_limits<uint64_t>::max() / unit) {
        return std::nullopt;
    }
    return *n * unit;
}

// A type as the schema writes it: a name, list<T> or option<T>.
bool type_syntax(std::string_view t, int depth = 0)
{
    if (depth > 32) {
        return false;
    }
    for (std::string_view kind : {"list<", "option<"}) {
        if (t.starts_with(kind) && t.ends_with('>')) {
            return type_syntax(t.substr(kind.size(), t.size() - kind.size() - 1), depth + 1);
        }
    }
    return identifier(t) && t != "void" && t != "args";
}

// A path in the package: relative, '/'-separated, no "." or ".." segment.
bool package_path(std::string_view p)
{
    if (p.empty() || p.size() > 255 || p.front() == '/') {
        return false;
    }
    size_t start = 0;
    while (start <= p.size()) {
        const size_t end = std::min(p.find('/', start), p.size());
        const std::string_view seg = p.substr(start, end - start);
        if (seg.empty() || seg == "." || seg == ".." || !std::ranges::all_of(seg, [](char c) {
                return alpha(c) || digit(c) || c == '-' || c == '.' || c == ' ' || c == '+' || c == '@';
            })) {
            return false;
        }
        start = end + 1;
    }
    return true;
}

// ---------------------------------------------------------------- semantic versions

// Dot-separated identifiers of [0-9A-Za-z-]; numeric ones without leading
// zeros if `numeric_rule`.
bool dotted_ids(std::string_view s, bool numeric_rule)
{
    if (s.empty()) {
        return false;
    }
    size_t start = 0;
    while (start <= s.size()) {
        const size_t end = std::min(s.find('.', start), s.size());
        const std::string_view id = s.substr(start, end - start);
        if (id.empty() || !std::ranges::all_of(id, [](char c) { return alpha(c) || digit(c) || c == '-'; })
            || std::ranges::find(id, '_') != id.end()) {
            return false;
        }
        if (numeric_rule && std::ranges::all_of(id, digit) && id.size() > 1 && id.front() == '0') {
            return false;
        }
        start = end + 1;
    }
    return true;
}

// A partial version ("1", "1.2", "1.2.3", "1.2.3-rc.1"): the version, with
// missing parts as zeros, and how many parts it had.
std::optional<std::pair<semver, int>> partial(std::string_view s)
{
    semver v;
    std::string_view core = s;
    if (const size_t plus = core.find('+'); plus != std::string_view::npos) {
        v.build = core.substr(plus + 1);
        core = core.substr(0, plus);
        if (!dotted_ids(v.build, false)) {
            return std::nullopt;
        }
    }
    if (const size_t dash = core.find('-'); dash != std::string_view::npos) {
        v.pre = core.substr(dash + 1);
        core = core.substr(0, dash);
        if (!dotted_ids(v.pre, true)) {
            return std::nullopt;
        }
    }
    std::array<uint64_t*, 3> parts{&v.major, &v.minor, &v.patch};
    int count = 0;
    size_t start = 0;
    while (start <= core.size()) {
        const size_t end = std::min(core.find('.', start), core.size());
        if (count == 3) {
            return std::nullopt;
        }
        const auto n = number(core.substr(start, end - start));
        if (!n) {
            return std::nullopt;
        }
        *parts.at(static_cast<size_t>(count++)) = *n;
        start = end + 1;
    }
    if ((!v.pre.empty() || !v.build.empty()) && count != 3) {
        return std::nullopt;
    }
    return std::pair{v, count};
}

// One comparator of a range: [lower, upper) bounds, inclusive or not.
struct comparator {
    std::optional<semver> lower;
    bool lower_inclusive = true;
    std::optional<semver> upper;
    bool upper_inclusive = false;
    bool names_pre = false; // its version is a pre-release
    semver named; // that version

    [[nodiscard]] bool matches(const semver& v) const
    {
        if (lower && (lower_inclusive ? v < *lower : v <= *lower)) {
            return false;
        }
        if (upper && (upper_inclusive ? v > *upper : v >= *upper)) {
            return false;
        }
        return true;
    }
};

semver next_major(const semver& v)
{
    return {v.major + 1, 0, 0, {}, {}};
}

semver next_minor(const semver& v)
{
    return {v.major, v.minor + 1, 0, {}, {}};
}

semver next_patch(const semver& v)
{
    return {v.major, v.minor, v.patch + 1, {}, {}};
}

// Bounds of a pre-release-free upper limit: "<2.0.0" also excludes 2.0.0-rc.1.
semver upper_bound(semver v)
{
    v.pre = "0";
    return v;
}

std::optional<comparator> parse_comparator(std::string_view text)
{
    text = trim(text);
    comparator c;
    if (text == "*" || text == "x") {
        return c;
    }
    std::string_view op;
    for (std::string_view o : {">=", "<=", ">", "<", "=", "^", "~"}) {
        if (text.starts_with(o)) {
            op = o;
            text = trim(text.substr(o.size()));
            break;
        }
    }
    const auto p = partial(text);
    if (!p) {
        return std::nullopt;
    }
    const auto& [v, parts] = *p;
    c.names_pre = !v.pre.empty();
    c.named = v;
    if (op == ">=") {
        c.lower = v;
    } else if (op == ">") {
        c.lower = v;
        c.lower_inclusive = false;
    } else if (op == "<") {
        c.upper = v.pre.empty() ? upper_bound(v) : v;
    } else if (op == "<=") {
        c.upper = v;
        c.upper_inclusive = true;
    } else if (op == "^") {
        c.lower = v;
        // The first non-zero part (or the last one written) may not change.
        if (v.major > 0 || parts == 1) {
            c.upper = upper_bound(next_major(v));
        } else if (v.minor > 0 || parts == 2) {
            c.upper = upper_bound(next_minor(v));
        } else {
            c.upper = upper_bound(next_patch(v));
        }
    } else if (op == "~") {
        c.lower = v;
        c.upper = upper_bound(parts == 1 ? next_major(v) : next_minor(v));
    } else { // exact, or a partial version: "1.2" is 1.2.x
        c.lower = v;
        if (parts == 3) {
            c.upper = v;
            c.upper_inclusive = true;
        } else {
            c.upper = upper_bound(parts == 1 ? next_major(v) : next_minor(v));
        }
    }
    return c;
}

std::optional<std::vector<comparator>> parse_range(std::string_view range)
{
    if (trim(range).empty() || range.size() > 256) {
        return std::nullopt;
    }
    std::vector<comparator> out;
    size_t start = 0;
    while (start <= range.size()) {
        const size_t end = std::min(range.find(',', start), range.size());
        auto c = parse_comparator(range.substr(start, end - start));
        if (!c) {
            return std::nullopt;
        }
        out.push_back(std::move(*c));
        start = end + 1;
    }
    return out;
}

// ---------------------------------------------------------------- formats to a tree

[[noreturn]] void fail(std::string_view source, std::string_view why)
{
    throw manifest_error(std::format("{}: {}", source, why));
}

[[maybe_unused]] tree make(tree::val_t v)
{
    tree t;
    t.data = std::move(v);
    return t;
}

#if FORGE_MANIFEST_TOML
tree from_toml_node(const toml::node& node, std::string_view source, const std::string& path)
{
    if (const auto* t = node.as_table()) {
        object out;
        for (const auto& [key, value] : *t) {
            const std::string k(key.str());
            out[k] = from_toml_node(value, source, path.empty() ? k : std::format("{}.{}", path, k));
        }
        return make(std::move(out));
    }
    if (const auto* a = node.as_array()) {
        array out;
        out.reserve(a->size());
        for (size_t i = 0; i < a->size(); ++i) {
            out.push_back(from_toml_node(*a->get(i), source, std::format("{}[{}]", path, i)));
        }
        return make(std::move(out));
    }
    if (const auto* s = node.as_string()) {
        return make(std::string(s->get()));
    }
    if (const auto* i = node.as_integer()) {
        return make(static_cast<int64_t>(i->get()));
    }
    if (const auto* f = node.as_floating_point()) {
        return make(f->get());
    }
    if (const auto* b = node.as_boolean()) {
        return make(b->get());
    }
    fail(source, std::format("{}: dates and times are not manifest values", path));
}
#endif

tree parse_tree([[maybe_unused]] std::string_view text, manifest_format format, std::string_view source)
{
    switch (format) {
    case manifest_format::toml: {
#if FORGE_MANIFEST_TOML
        toml::parse_result result = toml::parse(text, source);
        if (!result) {
            const toml::parse_error& e = result.error();
            fail(source, std::format("{}:{}: {}", e.source().begin.line, e.source().begin.column, e.description()));
        }
        return from_toml_node(result.table(), source, "");
#else
        break;
#endif
    }
    case manifest_format::json: {
#if FORGE_MANIFEST_JSON
        tree t;
        if (const auto ec = glz::read<glz::opts{}>(t, text)) {
            fail(source, glz::format_error(ec, text));
        }
        return t;
#else
        break;
#endif
    }
    case manifest_format::yaml: {
#if FORGE_MANIFEST_YAML
        tree t;
        if (const auto ec = glz::read<glz::opts{.format = glz::YAML}>(t, text)) {
            fail(source, glz::format_error(ec, text));
        }
        return t;
#else
        break;
#endif
    }
    }
    fail(source, std::format("{} manifests are not read by this build", manifest_file_name(format)));
}

size_t depth_of(const tree& t)
{
    if (const auto* o = std::get_if<object>(&t.data)) {
        size_t d = 0;
        for (const auto& [k, child] : *o) {
            d = std::max(d, depth_of(child));
        }
        return d + 1;
    }
    if (const auto* a = std::get_if<array>(&t.data)) {
        size_t d = 0;
        for (const auto& child : *a) {
            d = std::max(d, depth_of(child));
        }
        return d + 1;
    }
    return 0;
}

std::string to_json(const tree& t)
{
    std::string out;
    if (const auto ec = glz::write_json(t, out)) {
        throw manifest_error("cannot write a manifest value as JSON");
    }
    return out;
}

// The names listed in permissions.required and .optional (strings only: the
// strict reader refuses anything else).
std::set<std::string, std::less<>> listed_permissions(const object& permissions)
{
    std::set<std::string, std::less<>> names;
    for (const char* list : {"required", "optional"}) {
        const auto* const it = permissions.find(list);
        if (it == permissions.end()) {
            continue;
        }
        if (const auto* a = std::get_if<array>(&it->second.data)) {
            for (const tree& item : *a) {
                if (const auto* s = std::get_if<std::string>(&item.data)) {
                    names.insert(*s);
                }
            }
        }
    }
    return names;
}

// The arguments in `table` (at permission-name prefix `prefix`): a key that
// completes a listed permission's name is its arguments; another table is
// part of a dotted name ([permissions.net.http]).
void take_arguments(const object& table, const std::string& prefix, const std::set<std::string, std::less<>>& listed,
                    std::map<std::string, std::string>& out, std::string_view source)
{
    for (const auto& [key, entry] : table) {
        const std::string name = prefix.empty() ? key : std::format("{}.{}", prefix, key);
        if (listed.contains(name)) {
            if (!std::holds_alternative<object>(entry.data)) {
                fail(source, std::format("permissions.{}: a permission's arguments are a table", name));
            }
            out[name] = to_json(entry);
        } else if (const auto* sub = std::get_if<object>(&entry.data)) {
            take_arguments(*sub, name, listed, out, source);
        } else {
            fail(source, std::format("permissions.{}: not a permission listed in required or optional", name));
        }
    }
}

// ---------------------------------------------------------------- the strict reader

struct wire_plugin {
    std::string id;
    std::string version;
    std::string name;
    std::string publisher;
    std::string description;
};

struct wire_compatibility {
    std::string forge;
    std::string api;
};

struct wire_runtime {
    std::string type;
    std::string entrypoint;
    std::string memory_limit;
    std::string call_timeout;
    uint64_t fuel_per_call = 0;
};

struct wire_permissions {
    std::vector<std::string> required;
    std::vector<std::string> optional;
};

struct wire_event {
    std::string name;
    std::vector<std::string> args;
};

struct wire_events {
    std::vector<std::string> subscribe;
    std::vector<wire_event> emit;
};

struct wire_integration {
    std::vector<std::string> services;
    wire_events events;
};

struct wire_manifest {
    uint32_t manifest_version = 0;
    wire_plugin plugin;
    wire_compatibility compatibility;
    wire_runtime runtime;
    wire_permissions permissions;
    wire_integration integration;
};

// A glaze error in the JSON the tree was written as: what, and the line.
std::string describe(const glz::error_ctx& ec, std::string_view json)
{
    const std::string full = glz::format_error(ec, json);
    // "line:column: code\n   <the line>\n   ^"
    std::string_view first = full;
    first = first.substr(0, first.find('\n'));
    std::string_view code = first.substr(first.rfind(' ') + 1);
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 7> names{{
        {"unknown_key", "unknown key"},
        {"expected_quote", "expected a string"},
        {"expected_bracket", "expected a list"},
        {"expected_brace", "expected a table"},
        {"parse_number_failure", "expected a number"},
        {"expected_true_or_false", "expected true or false"},
        {"exceeded_max_recursive_depth", "nested too deep"},
    }};
    for (const auto& [from, to] : names) {
        if (code == from) {
            code = to;
        }
    }
    std::string_view line = full;
    if (const size_t nl = line.find('\n'); nl != std::string_view::npos) {
        line = line.substr(nl + 1);
        line = trim(line.substr(0, line.find('\n')));
    }
    return line.empty() ? std::string(code) : std::format("{}, at {}", code, line);
}

std::vector<manifest_param> event_args(const std::vector<std::string>& args)
{
    std::vector<manifest_param> out;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const size_t colon = a.find(':');
        if (colon == std::string_view::npos) {
            out.push_back({std::format("arg{}", i), std::string(trim(a))});
        } else {
            out.push_back({std::string(trim(a.substr(0, colon))), std::string(trim(a.substr(colon + 1)))});
        }
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------- versions

std::optional<semver> semver::parse(std::string_view text)
{
    auto p = partial(text);
    if (!p || p->second != 3) {
        return std::nullopt;
    }
    return std::move(p->first);
}

std::string semver::to_string() const
{
    std::string out = std::format("{}.{}.{}", major, minor, patch);
    if (!pre.empty()) {
        out += "-" + pre;
    }
    if (!build.empty()) {
        out += "+" + build;
    }
    return out;
}

std::strong_ordering semver::operator<=>(const semver& other) const
{
    if (auto c = std::tie(major, minor, patch) <=> std::tie(other.major, other.minor, other.patch); std::is_neq(c)) {
        return c;
    }
    if (pre.empty() || other.pre.empty()) {
        // A release comes after its pre-releases.
        if (pre.empty() == other.pre.empty()) {
            return std::strong_ordering::equal;
        }
        return pre.empty() ? std::strong_ordering::greater : std::strong_ordering::less;
    }
    // Identifier by identifier: numbers numerically, below text; fewer first.
    std::string_view a = pre;
    std::string_view b = other.pre;
    while (true) {
        if (a.empty() || b.empty()) {
            return a.size() <=> b.size(); // the one with more identifiers comes after
        }
        const std::string_view x = a.substr(0, a.find('.'));
        const std::string_view y = b.substr(0, b.find('.'));
        a = x.size() < a.size() ? a.substr(x.size() + 1) : std::string_view{};
        b = y.size() < b.size() ? b.substr(y.size() + 1) : std::string_view{};
        const auto nx = number(x);
        const auto ny = number(y);
        std::strong_ordering c = std::strong_ordering::equal;
        if (nx && ny) {
            c = *nx <=> *ny;
        } else if (nx || ny) {
            c = nx ? std::strong_ordering::less : std::strong_ordering::greater;
        } else {
            c = x.compare(y) <=> 0;
        }
        if (std::is_neq(c)) {
            return c;
        }
    }
}

std::string check_version_range(std::string_view range)
{
    return parse_range(range) ? std::string{} : std::format("'{}' is not a version range", range);
}

bool version_matches(std::string_view range, const semver& version)
{
    const auto comparators = parse_range(range);
    if (!comparators) {
        throw manifest_error(check_version_range(range));
    }
    if (!std::ranges::all_of(*comparators, [&](const comparator& c) { return c.matches(version); })) {
        return false;
    }
    // A pre-release only matches a range that names a pre-release of its version.
    return version.pre.empty() || std::ranges::any_of(*comparators, [&](const comparator& c) {
               return c.names_pre && c.named.major == version.major && c.named.minor == version.minor
                      && c.named.patch == version.patch;
           });
}

// ---------------------------------------------------------------- manifests

bool manifest_format_enabled(manifest_format format)
{
    switch (format) {
    case manifest_format::toml: return FORGE_MANIFEST_TOML != 0; // NOLINT(bugprone-branch-clone): build options
    case manifest_format::json: return FORGE_MANIFEST_JSON != 0;
    case manifest_format::yaml: return FORGE_MANIFEST_YAML != 0;
    }
    return false;
}

std::string_view manifest_file_name(manifest_format format)
{
    switch (format) {
    case manifest_format::toml: return "forge.toml";
    case manifest_format::json: return "forge.json";
    case manifest_format::yaml: return "forge.yaml";
    }
    return "forge.toml";
}

bool valid_plugin_id(std::string_view id)
{
    if (id.empty() || id.size() > 128 || id.front() == '.' || id.back() == '.' || id.contains("..")
        || !id.contains('.')) {
        return false;
    }
    return std::ranges::all_of(id, [](char c) { return lower_segment_char(c) || c == '.'; });
}

bool valid_permission_name(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '.' || name.back() == '.' || name.contains("..")) {
        return false;
    }
    return std::ranges::all_of(name, [](char c) { return (c >= 'a' && c <= 'z') || digit(c) || c == '_' || c == '.'; });
}

manifest read_manifest(std::string_view text, manifest_format format, std::string_view source)
{
    if (!manifest_format_enabled(format)) {
        fail(source, std::format("{} manifests are not read by this build", manifest_file_name(format)));
    }
    if (text.size() > max_manifest_bytes) {
        fail(source, std::format("{} bytes, more than a manifest may have ({})", text.size(), max_manifest_bytes));
    }
    if (!valid_utf8(text)) {
        fail(source, "not valid UTF-8");
    }
    tree t = parse_tree(text, format, source);
    if (depth_of(t) > max_manifest_depth) {
        fail(source, std::format("nested deeper than a manifest may be ({})", max_manifest_depth));
    }
    auto* root = std::get_if<object>(&t.data);
    if (root == nullptr) {
        fail(source, "a manifest is a table of sections");
    }

    manifest m;
    // The free-form parts, out of the tree.
    if (auto* it = root->find("extensions"); it != root->end()) {
        const auto* ext = std::get_if<object>(&it->second.data);
        if (ext == nullptr) {
            fail(source, "extensions: a table of extensions");
        }
        for (const auto& [name, table] : *ext) {
            if (!std::holds_alternative<object>(table.data)) {
                fail(source, std::format("extensions.{}: an extension is a table", name));
            }
            m.extensions[name] = to_json(table);
        }
        root->erase(it);
    }
    if (auto* it = root->find("permissions"); it != root->end()) {
        if (auto* permissions = std::get_if<object>(&it->second.data)) {
            const auto listed = listed_permissions(*permissions);
            object rest;
            object kept;
            for (auto& [key, entry] : *permissions) {
                (key == "required" || key == "optional" ? kept : rest)[key] = std::move(entry);
            }
            take_arguments(rest, "", listed, m.permissions.arguments, source);
            *permissions = std::move(kept);
        }
    }

    // The rest, strictly.
    std::string json;
    if (const auto ec = glz::write<glz::opts{.prettify = true}>(t, json)) {
        fail(source, "cannot read it");
    }
    wire_manifest w{};
    if (const auto ec = glz::read<glz::opts{.error_on_unknown_keys = true}>(w, json)) {
        fail(source, describe(ec, json));
    }

    m.manifest_version = w.manifest_version;
    m.plugin = {w.plugin.id, w.plugin.version, w.plugin.name, w.plugin.publisher, w.plugin.description};
    m.compatibility = {w.compatibility.forge, w.compatibility.api};
    m.runtime.type = w.runtime.type;
    m.runtime.entrypoint = w.runtime.entrypoint;
    m.runtime.fuel_per_call = w.runtime.fuel_per_call;
    if (!w.runtime.memory_limit.empty()) {
        const auto bytes = parse_size(w.runtime.memory_limit);
        if (!bytes || *bytes == 0) {
            fail(source,
                 std::format("runtime.memory_limit: '{}' is not a size ('64MiB', '500KB')", w.runtime.memory_limit));
        }
        m.runtime.memory_limit = *bytes;
    }
    if (!w.runtime.call_timeout.empty()) {
        const auto ms = parse_duration(w.runtime.call_timeout);
        if (!ms || *ms == 0) {
            fail(source, std::format("runtime.call_timeout: '{}' is not a duration ('250ms', '2s', '1m')",
                                     w.runtime.call_timeout));
        }
        m.runtime.call_timeout_ms = *ms;
    }
    m.permissions.required = std::move(w.permissions.required);
    m.permissions.optional = std::move(w.permissions.optional);
    m.integration.services = std::move(w.integration.services);
    m.integration.subscribe = std::move(w.integration.events.subscribe);
    for (wire_event& e : w.integration.events.emit) {
        m.integration.emit.push_back({std::move(e.name), event_args(e.args)});
    }

    if (std::string why = validate(m); !why.empty()) {
        fail(source, why);
    }
    return m;
}

std::string validate(const manifest& m)
{
    if (m.manifest_version != 1) {
        return std::format("manifest_version {} is not supported (this Forge reads 1)", m.manifest_version);
    }
    const auto& p = m.plugin;
    if (!valid_plugin_id(p.id)) {
        return std::format("plugin.id: '{}' is not a plugin id (reverse DNS: com.example.name)", p.id);
    }
    if (p.id.starts_with("local.")) {
        return "plugin.id: ids starting with 'local.' are for plugins without a manifest";
    }
    if (!semver::parse(p.version)) {
        return std::format("plugin.version: '{}' is not a semantic version (1.0.0)", p.version);
    }
    if (p.name.size() > 128 || p.description.size() > 4096) {
        return "plugin.name or plugin.description: too long (128 and 4096 bytes)";
    }
    if (!p.publisher.empty() && (p.publisher.size() > 64 || !std::ranges::all_of(p.publisher, lower_segment_char))) {
        return std::format("plugin.publisher: '{}' is not a publisher name ([a-z0-9_-])", p.publisher);
    }
    for (const auto& [field, range] :
         {std::pair{"forge", &m.compatibility.forge}, std::pair{"api", &m.compatibility.api}}) {
        if (!range->empty()) {
            if (std::string why = check_version_range(*range); !why.empty()) {
                return std::format("compatibility.{}: {}", field, why);
            }
        }
    }
    const auto& r = m.runtime;
    if (r.type.empty() || r.type.size() > 32
        || !std::ranges::all_of(r.type, [](char c) { return (c >= 'a' && c <= 'z') || digit(c) || c == '_'; })) {
        return std::format("runtime.type: '{}' is not a plugin type (wasm, lua...)", r.type);
    }
    if (!package_path(r.entrypoint)) {
        return std::format("runtime.entrypoint: '{}' is not a path in the package", r.entrypoint);
    }

    std::set<std::string_view> permissions;
    for (const auto* list : {&m.permissions.required, &m.permissions.optional}) {
        for (const std::string& name : *list) {
            if (!valid_permission_name(name)) {
                return std::format("permissions: '{}' is not a permission name", name);
            }
            if (!permissions.insert(name).second) {
                return std::format("permissions: '{}' is listed twice", name);
            }
        }
    }
    for (const auto& [name, args] : m.permissions.arguments) {
        if (!permissions.contains(name)) {
            return std::format("permissions.{}: not a permission listed in required or optional", name);
        }
    }

    std::set<std::string_view> names;
    for (const std::string& s : m.integration.services) {
        if (!identifier(s) || !names.insert(s).second) {
            return std::format("integration.services: '{}' is not a service name, or is listed twice", s);
        }
    }
    names.clear();
    for (const std::string& e : m.integration.subscribe) {
        if (!valid_event_name(e) || !names.insert(e).second) {
            return std::format("integration.events.subscribe: '{}' is not an event name, or is listed twice", e);
        }
    }
    names.clear();
    for (const manifest_event& e : m.integration.emit) {
        if (!valid_event_name(e.name) || !names.insert(e.name).second) {
            return std::format("integration.events.emit: '{}' is not an event name, or is listed twice", e.name);
        }
        std::set<std::string_view> args;
        for (const manifest_param& a : e.args) {
            if (!identifier(a.name) || !args.insert(a.name).second) {
                return std::format("event {}: '{}' is not an argument name, or is used twice", e.name, a.name);
            }
            if (!type_syntax(a.type)) {
                return std::format("event {}: argument {} has an invalid type '{}'", e.name, a.name, a.type);
            }
        }
    }
    for (const auto& [name, json] : m.extensions) {
        if (name.empty() || name.size() > 64 || !std::ranges::all_of(name, lower_segment_char)) {
            return std::format("extensions: '{}' is not an extension name ([a-z0-9_-])", name);
        }
    }
    return {};
}

} // namespace forge
