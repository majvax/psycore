#include <forge/manifest.hpp>
#include <forge/runtime.hpp>
#include <forge/schema.hpp>
#include <forge/version.hpp>

#include "kernel/log_util.hpp"

#if FORGE_WITH_WASM
#include "backends/wasm/backend.hpp"
#endif
#if FORGE_WITH_LUA
#include "backends/lua/backend.hpp"
#endif
#if FORGE_WITH_NATIVE
#include "backends/native/backend.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <ranges>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <utility>

namespace forge {

namespace {

// Plugin names end up in logs, in calls (forge_call::caller) and in cache file
// names: [A-Za-z0-9_.-], at most 128 bytes, not starting with a dot.
bool valid_plugin_name(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '.') {
        return false;
    }
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'
               || c == '.';
    });
}

// Backend types: [a-z0-9_]{1,32}.
bool valid_backend_type(std::string_view type)
{
    return !type.empty() && type.size() <= 32 && std::ranges::all_of(type, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::vector<uint8_t> read_file(const std::filesystem::path& path, size_t max_bytes)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        throw plugin_error(std::format("cannot read {}: {}", path.string(), ec.message()));
    }
    if (size > max_bytes) {
        throw plugin_error(std::format("{} is {} bytes, more than the limit ({})", path.string(), size, max_bytes));
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw plugin_error(std::format("cannot open {}", path.string()));
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw plugin_error(std::format("cannot read {}", path.string()));
    }
    return bytes;
}

std::span<const uint8_t> as_bytes(std::string_view text)
{
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

// Whether `path` names a regular file that is not a symbolic link.
bool plain_file(const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::regular;
}

// A package's manifest, and which file it was read from.
struct package_manifest {
    manifest m;
    std::string file; // forge.toml...
    std::string sha512; // of its bytes, if this build hashes (FORGE_SIGNING)
};

// The manifest `bytes` of the package at `package`.
package_manifest parse_package_manifest(std::span<const uint8_t> bytes, manifest_format format,
                                        const std::filesystem::path& package)
{
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const std::string source = (package.filename() / manifest_file_name(format)).generic_string();
    try {
        return {read_manifest(text, format, source), std::string(manifest_file_name(format)),
                signing_supported() ? sha512_hex(bytes) : std::string()};
    } catch (const manifest_error& e) {
        throw plugin_error(e.what());
    }
}

// The manifest of package `dir`: exactly one of forge.toml, forge.json, forge.yaml.
package_manifest read_package_manifest(const std::filesystem::path& dir)
{
    std::optional<manifest_format> found;
    for (auto format : {manifest_format::toml, manifest_format::json, manifest_format::yaml}) {
        std::error_code ec;
        const auto path = dir / manifest_file_name(format);
        if (!std::filesystem::exists(std::filesystem::symlink_status(path, ec))) {
            continue;
        }
        if (found) {
            throw plugin_error(std::format("package {} has both {} and {}: a package has one manifest", dir.string(),
                                           manifest_file_name(*found), manifest_file_name(format)));
        }
        found = format;
    }
    if (!found) {
        throw plugin_error(
            std::format("{} is not a package: it has no forge.toml (or forge.json, forge.yaml)", dir.string()));
    }
    const auto path = dir / manifest_file_name(*found);
    if (!plain_file(path)) {
        throw plugin_error(std::format("{} is not a regular file", path.string()));
    }
    const auto bytes = read_file(path, max_manifest_bytes);
    return parse_package_manifest(bytes, *found, dir);
}

// The file `path` of an archive's `files` (null if none).
const package_file* find_file(const std::vector<package_file>& files, std::string_view path)
{
    const auto it = std::ranges::find(files, path, &package_file::path);
    return it == files.end() ? nullptr : &*it;
}

// The manifest of the package whose files these are, from the archive `path`.
package_manifest read_package_manifest(const std::vector<package_file>& files, const std::filesystem::path& path)
{
    const package_file* found = nullptr;
    manifest_format found_format{};
    for (auto format : {manifest_format::toml, manifest_format::json, manifest_format::yaml}) {
        const package_file* f = find_file(files, manifest_file_name(format));
        if (f == nullptr) {
            continue;
        }
        if (found != nullptr) {
            throw plugin_error(std::format("package {} has both {} and {}: a package has one manifest", path.string(),
                                           found->path, f->path));
        }
        found = f;
        found_format = format;
    }
    if (found == nullptr) {
        throw plugin_error(
            std::format("{} is not a package: it has no forge.toml (or forge.json, forge.yaml)", path.string()));
    }
    if (found->bytes.size() > max_manifest_bytes) {
        throw plugin_error(std::format("{}: {} is {} bytes, more than the limit ({})", path.string(), found->path,
                                       found->bytes.size(), max_manifest_bytes));
    }
    return parse_package_manifest(found->bytes, found_format, path);
}

// Why `m` is not for this Forge or host API ("" if it is).
std::string incompatibility(const manifest& m, const Config& cfg)
{
    if (!m.compatibility.forge.empty()) {
        const auto forge_version = semver::parse(FORGE_VERSION_STRING);
        if (forge_version && !version_matches(m.compatibility.forge, *forge_version)) {
            return std::format("it needs Forge {}, this is {}", m.compatibility.forge, FORGE_VERSION_STRING);
        }
    }
    if (!m.compatibility.api.empty()) {
        if (cfg.api_version.empty()) {
            return std::format("it needs API {}, and this host declares none (Config::api_version)",
                               m.compatibility.api);
        }
        const auto api = semver::parse(cfg.api_version);
        if (!api) {
            throw plugin_error(std::format("Config::api_version '{}' is not a semantic version", cfg.api_version));
        }
        if (!version_matches(m.compatibility.api, *api)) {
            return std::format("it needs API {}, this host's is {}", m.compatibility.api, cfg.api_version);
        }
    }
    return {};
}

// `limit` lowered to `wanted` (0: not lowered).
template <class T>
void lower(T& limit, uint64_t wanted)
{
    if (wanted != 0 && wanted < limit) {
        limit = static_cast<T>(wanted);
    }
}

} // namespace

// The runtime, whatever the plugins' languages: the plugins, their workers,
// and the backends that load them.
struct Runtime::impl final : plugin_host {
    explicit impl(Config c)
        : cfg(std::move(c))
        , log_(cfg.log ? cfg.log : stderr_sink(log_level::warn))
        , events_(log_, cfg.limits)
        , registry_(events_, log_)
        , grants(cfg.grants ? cfg.grants : memory_grant_store())
    {
        if (cfg.require_signed_libraries) {
            registry_.require_signed_libraries(cfg.trust, cfg.development_mode);
        }
#if FORGE_WITH_WASM
        add(detail::make_wasm_backend(cfg));
#endif
#if FORGE_WITH_LUA
        add(detail::make_lua_backend());
#endif
#if FORGE_WITH_NATIVE
        if (cfg.native_plugins) {
            add(detail::make_native_backend());
        }
#endif
    }

    ~impl() override
    {
        stop_workers();
        for (auto& p : plugins) {
            events_.forget(p.instance.get());
        }
        while (!plugins.empty()) {
            plugins.pop_back(); // reverse load order
        }
    }

    // ------------------------------------------------------------ plugin_host

    const Registry& registry() const override { return registry_; }
    Events& events() override { return events_; }
    const forge::Config& config() const override { return cfg; }
    const log_sink& log() const override { return log_; }

    int64_t spawn(plugin& p, std::string task_name, std::string args) override
    {
        if (worker_count() == 0) {
            throw plugin_error("plugin workers are disabled (Config::worker_threads = 0)");
        }
        if (!valid_hook(task_name)) {
            throw plugin_error(std::format("invalid task name '{}'", task_name));
        }
        if (args.size() > p.limits().max_string_bytes) {
            throw plugin_error(std::format("task {}: arguments of {} bytes exceed the limit ({})", task_name,
                                           args.size(), p.limits().max_string_bytes));
        }
        const int64_t id = next_task++;
        {
            const std::scoped_lock lock(tasks_mutex);
            if (tasks.size() >= max_pending_tasks) {
                throw plugin_error(std::format("task {}: {} tasks are waiting already", task_name, tasks.size()));
            }
            tasks.push_back({&p, id, std::move(task_name), std::move(args)});
        }
        start_workers(); // on first use: plugins that never spawn cost no thread
        tasks_ready.notify_one();
        return id;
    }

    int64_t request_permission(plugin& p, std::string_view permission) override
    {
        const int32_t perm = registry_.permission_id(permission);
        if (perm < 0) {
            throw plugin_error(std::format("there is no permission {}", permission));
        }
        const auto ids = std::array{static_cast<uint32_t>(perm)};
        if (!p.declares(ids)) {
            throw plugin_error(std::format("plugin {}'s manifest doesn't list permission {}", p.name(), permission));
        }
        const int64_t id = next_task++;
        // Answered once, from any thread, even after the runtime is gone.
        auto reply = [queue = std::weak_ptr(answers), plugin = p.name(), id, perm = static_cast<uint32_t>(perm),
                      once = std::make_shared<std::atomic<bool>>(false)](bool granted) {
            if (once->exchange(true)) {
                return;
            }
            if (auto q = queue.lock()) {
                const std::scoped_lock lock(q->mutex);
                q->list.push_back({plugin, id, perm, granted});
            }
        };
        const manifest* m = p.manifest();
        if (m == nullptr || p.holds(ids)) {
            reply(true);
        } else if (!cfg.policy.on_permission_request) {
            reply(false);
        } else {
            try {
                cfg.policy.on_permission_request(*m, permission, reply);
            } catch (const std::exception& e) {
                detail::log(log_, log_level::error, "Policy::on_permission_request failed for plugin {}: {}", p.name(),
                            e.what());
                reply(false);
            }
        }
        return id;
    }

    // Delivers the answers to permission requests: granting first.
    void answer_requests()
    {
        std::vector<answer> list;
        {
            const std::scoped_lock lock(answers->mutex);
            list.swap(answers->list);
        }
        std::vector<answer> later;
        for (answer& a : list) {
            plugin* p = find(a.plugin);
            if (p == nullptr) {
                continue; // unloaded meanwhile
            }
            if (p->busy()) {
                later.push_back(std::move(a));
                continue;
            }
            const auto ids = std::array{a.permission};
            if (p->declares(ids) && !p->holds(ids)) {
                set_grant(*p, a.permission, a.granted);
                if (a.granted) {
                    detail::log(log_, log_level::info, "Plugin {} was granted permission {}", a.plugin,
                                registry_.permissions()[a.permission].name);
                }
            }
            try {
                p->answer(a.request, p->holds(ids));
            } catch (const std::exception& e) {
                detail::log(log_, log_level::error, "Plugin {}: answer to request {}: {}", a.plugin, a.request,
                            e.what());
            }
        }
        if (!later.empty()) {
            const std::scoped_lock lock(answers->mutex);
            answers->list.insert(answers->list.begin(), std::make_move_iterator(later.begin()),
                                 std::make_move_iterator(later.end()));
        }
    }

    // ------------------------------------------------------------ backends

    void add(std::unique_ptr<backend> b)
    {
        if (!b) {
            throw plugin_error("add_backend: no backend");
        }
        if (!valid_backend_type(b->type())) {
            throw plugin_error(std::format("add_backend: invalid backend type '{}'", b->type()));
        }
        for (const auto& other : backends) {
            if (other->type() == b->type()) {
                throw plugin_error(std::format("add_backend: there is already a {} backend", b->type()));
            }
            if (!b->extension().empty() && other->extension() == b->extension()) {
                throw plugin_error(std::format("add_backend: {} files are already loaded by the {} backend",
                                               b->extension(), other->type()));
            }
        }
        backends.push_back(std::move(b));
    }

    [[nodiscard]] backend* backend_of_type(std::string_view type) const
    {
        auto it = std::ranges::find_if(backends, [&](const auto& b) { return b->type() == type; });
        return it == backends.end() ? nullptr : it->get();
    }

    [[nodiscard]] backend* backend_of_extension(std::string_view extension) const
    {
        auto it = std::ranges::find_if(backends, [&](const auto& b) { return b->extension() == extension; });
        return it == backends.end() ? nullptr : it->get();
    }

    // Whether `path` is named as a package archive.
    [[nodiscard]] bool is_archive(const std::filesystem::path& path) const
    {
        return !cfg.archive_extension.empty() && path.extension() == cfg.archive_extension;
    }

    [[nodiscard]] std::string extensions() const
    {
        std::string out;
        for (const auto& b : backends) {
            out += std::format("{}{}", out.empty() ? "" : " or ", b->extension());
        }
        return out;
    }

    // ------------------------------------------------------------ plugins

    // An event a plugin's manifest declares (integration.events.emit): its
    // declaration, with a copy of the registry's types and the lists and
    // options it adds (the registry's own table is shared with workers, and
    // never changes once plugins load). Kept after its plugin is gone: a
    // worker may still be reading it.
    struct plugin_event {
        Event event;
        std::unique_ptr<type_table> types;
        std::string owner;
        bool live = true;
    };

    // Declares the events `m` declares, for plugin `id`. Throws plugin_error
    // (nothing declared then) if one is another plugin's, the host's (unless
    // the host lets plugins emit it, and the manifest gives it no other
    // arguments), or has a type the host doesn't know.
    void declare_events(const std::string& id, const manifest& m)
    {
        std::vector<plugin_event*> declared;
        try {
            for (const manifest_event& e : m.integration.emit) {
                if (const Event* host = registry_.find_event(e.name); host != nullptr) {
                    if (!host->plugins_emit) {
                        throw plugin_error(std::format("plugin {} declares event {}, which is the host's (library "
                                                       "{}), and plugins may not emit it",
                                                       id, e.name, host->library));
                    }
                    check_host_event_args(id, e, *host);
                    continue; // the host's declaration: nothing to declare
                }
                for (const plugin_event& other : plugin_events) {
                    if (other.live && other.event.name == e.name && other.owner != id) {
                        throw plugin_error(
                            std::format("plugin {} declares event {}, which is plugin {}'s", id, e.name, other.owner));
                    }
                }
                auto types = std::make_unique<type_table>(registry_.types());
                Signature sig;
                for (const manifest_param& a : e.args) {
                    const type_ref t = schema::parse_type(*types, a.type);
                    if (t == 0) {
                        throw plugin_error(std::format("plugin {}: event {}: argument {} has type '{}', which this "
                                                       "host doesn't know",
                                                       id, e.name, a.name, a.type));
                    }
                    sig.params.push_back(t);
                    sig.names.push_back(a.name);
                }
                plugin_event& pe = plugin_events.emplace_back();
                pe.types = std::move(types);
                pe.event = Event{e.name, std::move(sig), id, pe.types.get(), {}, {}, true};
                pe.owner = id;
                if (!events_.declare(pe.event)) {
                    pe.live = false;
                    throw plugin_error(std::format("plugin {}: cannot declare event {}", id, e.name));
                }
                declared.push_back(&pe);
            }
        } catch (...) {
            for (plugin_event* pe : declared) {
                events_.undeclare(pe->event);
                pe->live = false;
            }
            throw;
        }
    }

    // A host's event a manifest lists to emit: with no arguments (the host's
    // are used), or the same as the host's.
    void check_host_event_args(const std::string& id, const manifest_event& e, const Event& host) const
    {
        if (e.args.empty()) {
            return;
        }
        type_table types(registry_.types());
        bool same = e.args.size() == host.signature.params.size();
        for (size_t i = 0; same && i < e.args.size(); ++i) {
            same = schema::parse_type(types, e.args[i].type) == host.signature.params[i];
        }
        if (!same) {
            throw plugin_error(std::format("plugin {}: event {} is the host's: list it without arguments, or with "
                                           "its own ({})",
                                           id, e.name, host.signature.params.size()));
        }
    }

    void undeclare_events(std::string_view id)
    {
        for (plugin_event& pe : plugin_events) {
            if (pe.live && pe.owner == id) {
                events_.undeclare(pe.event);
                pe.live = false;
            }
        }
    }

    struct entry {
        std::unique_ptr<plugin> instance;
        std::filesystem::path source; // the package or file it was loaded from, if any
        std::shared_ptr<const forge::manifest> manifest; // null if none
        plugin_state state = plugin_state::loaded;
        signature_info signature; // its package's
    };

    // The key its grants are kept under: a trusted signer's id, else none.
    static std::string signer_of(const signature_info& s)
    {
        return s.status == signature_status::trusted ? s.key_id : std::string();
    }

    // What the runtime decides for plugin `id`, with manifest `m` (or none):
    // its limits, the services it may import, the host's say on its
    // compatibility (unless `resolved` already) and extensions. Throws
    // plugin_error.
    plugin_spec decide(std::string id, std::shared_ptr<const manifest> m, bool resolved, const std::string& signer)
    {
        plugin_spec spec{std::move(id), cfg.limits, {}, std::move(m), {}, {}};
        const manifest* man = spec.manifest.get();
        if (man == nullptr) {
            // Trusted (the host's own, or development mode): everything.
            for (const Service& s : registry_.services()) {
                spec.services.push_back(&s);
            }
            spec.declared.assign(registry_.permissions().size(), true);
            spec.granted.assign(registry_.permissions().size(), true);
            return spec;
        }

        if (!resolved) {
            if (std::string why = unresolved(spec.id, man->runtime.type, man); !why.empty()) {
                throw plugin_error(why);
            }
        }
        for (const auto& [name, json] : man->extensions) {
            if (cfg.policy.on_extension && !cfg.policy.on_extension(*man, name, json)) {
                throw plugin_error(std::format("the host refused plugin {}'s extension {}", spec.id, name));
            }
        }

        // Lower only: a manifest never raises the host's limits, and cannot
        // turn on fuel or timeouts the host doesn't use.
        Limits& l = spec.limits;
        lower(l.max_memory_bytes, man->runtime.memory_limit);
        if (l.call_timeout && man->runtime.call_timeout_ms != 0) {
            l.call_timeout = std::min(*l.call_timeout, std::chrono::milliseconds(man->runtime.call_timeout_ms));
        }
        if (l.fuel_per_call) {
            lower(*l.fuel_per_call, man->runtime.fuel_per_call);
        }

        // Only what it lists (all there: unresolved()), in the registry's order.
        for (const Service& s : registry_.services()) {
            if (std::ranges::contains(man->integration.services, s.name)) {
                spec.services.push_back(&s);
            }
        }
        decide_permissions(spec, *man, signer);
        return spec;
    }

    // Which permissions plugin spec.id, with manifest `m`, may hold (those
    // it lists that the host has) and holds (what the policy grants).
    // Throws plugin_error if a required one is not granted.
    void decide_permissions(plugin_spec& spec, const manifest& m, const std::string& signer)
    {
        spec.declared.assign(registry_.permissions().size(), false);
        spec.granted.assign(registry_.permissions().size(), false);
        std::vector<std::string> required;
        std::vector<std::string> optional;
        for (const std::string& name : m.permissions.required) {
            spec.declared.at(static_cast<size_t>(registry_.permission_id(name))) = true; // all known: unresolved()
            required.push_back(name);
        }
        for (const std::string& name : m.permissions.optional) {
            const int32_t id = registry_.permission_id(name);
            if (id < 0) {
                detail::log(log_, log_level::warn, "Plugin {} asks for permission {}, which this host doesn't have",
                            spec.id, name);
                continue;
            }
            spec.declared[static_cast<size_t>(id)] = true;
            optional.push_back(name);
        }
        if (required.empty() && optional.empty()) {
            return;
        }
        // What was decided before: only the rest goes to the policy.
        const grant_record before = load_grants(spec.id, signer).value_or(grant_record{});
        grant_record after = before;
        const auto decided = [&](const std::string& name) {
            return std::ranges::contains(before.granted, name) || std::ranges::contains(before.refused, name);
        };
        std::vector<std::string> new_required;
        std::vector<std::string> new_optional;
        for (const std::string& name : required) {
            if (!std::ranges::contains(before.granted, name)) {
                new_required.push_back(name); // refused before: asked again (else it never loads)
            }
        }
        for (const std::string& name : optional) {
            if (!decided(name)) {
                new_optional.push_back(name);
            }
        }
        for (const std::string& name : before.granted) {
            const int32_t id = registry_.permission_id(name);
            if (id >= 0 && spec.declared[static_cast<size_t>(id)]) {
                spec.granted[static_cast<size_t>(id)] = true;
            }
        }
        if (!new_required.empty() || !new_optional.empty()) {
            const std::vector<std::string> given =
                cfg.policy.on_install ? cfg.policy.on_install(m, new_required, new_optional) : new_required;
            for (const std::string& name : given) {
                const int32_t id = registry_.permission_id(name);
                if (id < 0
                    || (!std::ranges::contains(new_required, name) && !std::ranges::contains(new_optional, name))) {
                    detail::log(log_, log_level::warn,
                                "The host's policy granted plugin {} permission {}, which it doesn't ask for: ignored",
                                spec.id, name);
                    continue;
                }
                spec.granted[static_cast<size_t>(id)] = true;
                remember(after, name, true);
            }
            for (const std::string& name : new_optional) {
                if (!std::ranges::contains(given, name)) {
                    remember(after, name, false);
                }
            }
        }
        for (const std::string& name : required) {
            if (!spec.granted[static_cast<size_t>(registry_.permission_id(name))]) {
                throw plugin_error(
                    std::format("plugin {} requires permission {}, which the host did not grant", spec.id, name));
            }
        }
        if (after != before) {
            save_grants(spec.id, signer, after);
        }
    }

    // `name` granted (or refused) in `r`.
    static void remember(grant_record& r, const std::string& name, bool granted)
    {
        std::erase(r.granted, name);
        std::erase(r.refused, name);
        (granted ? r.granted : r.refused).push_back(name);
    }

    // The store's record for plugin `id` signed by `signer` (a key id, or
    // none). A failing store is logged, and decides nothing.
    std::optional<grant_record> load_grants(const std::string& id, const std::string& signer)
    {
        try {
            return grants->load(id, signer);
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Grant store: cannot load plugin {}'s grants: {}", id, e.what());
            return std::nullopt;
        }
    }

    void save_grants(const std::string& id, const std::string& signer, const grant_record& r)
    {
        try {
            grants->save(id, signer, r);
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Grant store: cannot save plugin {}'s grants: {}", id, e.what());
        }
    }

    // Plugin `p` holds permission `perm` (or not) from now on, and the store keeps it.
    void set_grant(plugin& p, uint32_t perm, bool granted)
    {
        p.set_granted(perm, granted);
        if (p.manifest() == nullptr) {
            return; // trusted code: nothing to remember
        }
        const auto it = std::ranges::find_if(plugins, [&](const entry& e) { return e.instance.get() == &p; });
        const std::string signer = it != plugins.end() ? signer_of(it->signature) : std::string();
        grant_record r = load_grants(p.name(), signer).value_or(grant_record{});
        remember(r, registry_.permissions()[perm].name, granted);
        save_grants(p.name(), signer, r);
    }

    // Plugin `id`'s permission `name`, checked for grant and revoke.
    std::pair<plugin*, uint32_t> permission_of(std::string_view id, std::string_view name)
    {
        plugin& p = get(id);
        const int32_t perm = registry_.permission_id(name);
        if (perm < 0) {
            throw plugin_error(std::format("there is no permission {}", name));
        }
        const auto ids = std::array{static_cast<uint32_t>(perm)};
        if (!p.declares(ids)) {
            throw plugin_error(std::format("plugin {}'s manifest doesn't list permission {}", id, name));
        }
        return {&p, static_cast<uint32_t>(perm)};
    }

    // Checks shared by every kind of plugin, then the backend's load (which may throw).
    void load(backend& b, std::string id, std::shared_ptr<const manifest> m, std::span<const uint8_t> bytes,
              std::filesystem::path source = {}, bool resolved = false, signature_info signature = {})
    {
        if (!valid_plugin_name(id)) {
            throw plugin_error(std::format("invalid plugin name '{}'", id));
        }
        if (find(id) != nullptr) {
            throw plugin_error(std::format("a plugin named {} is already loaded", id));
        }
        if (bytes.size() > cfg.limits.max_module_bytes) {
            throw plugin_error(std::format("plugin {} is {} bytes, more than the limit ({})", id, bytes.size(),
                                           cfg.limits.max_module_bytes));
        }
        registry_.seal(); // before decide(): the services it may import are final
        plugin_spec spec = decide(std::move(id), m, resolved, signer_of(signature));
        const std::string name = spec.id;
        if (m) {
            declare_events(name, *m); // before it runs: its start function may emit
        }
        try {
            plugins.push_back({b.load(*this, std::move(spec), bytes), std::move(source), std::move(m),
                               plugin_state::loaded, signature});
        } catch (const std::exception& e) {
            undeclare_events(name);
            throw plugin_error(std::format("cannot load plugin {}: {}", name, e.what()));
        }
        if (signature.status == signature_status::trusted) {
            detail::log(log_, log_level::info, "Loaded plugin {} ({}), signed by {} (key {})", name, b.type(),
                        signature.publisher, signature.key_id);
        } else {
            detail::log(log_, log_level::info, "Loaded plugin {} ({})", name, b.type());
        }
        // Loaded into a started runtime: started too.
        if (started) {
            entry& e = plugins.back();
            invoke(*e.instance, "on_load");
            e.state = plugin_state::started;
            pump();
        }
    }

    [[nodiscard]] static plugin_info info_of(const entry& e)
    {
        const plugin& p = *e.instance;
        plugin_info info;
        info.id = p.name();
        info.type = p.type();
        info.path = e.source;
        info.state = e.state;
        info.manifest = e.manifest;
        info.signature = e.signature;
        return info;
    }

    void load(std::string_view type, std::string_view name, std::span<const uint8_t> bytes,
              std::shared_ptr<const manifest> m = nullptr)
    {
        backend* b = backend_of_type(type);
        if (b == nullptr) {
            throw plugin_error(std::format("cannot load plugin {}: this runtime has no {} backend", name, type));
        }
        load(*b, std::string(name), std::move(m), bytes);
    }

    // What `path` is, without running anything: a package (a directory
    // with a manifest, or an archive of one) or, in development mode, a plugin file; resolved if
    // it can be loaded, rejected (and why) if not.
    [[nodiscard]] plugin_info inspect(const std::filesystem::path& path)
    {
        plugin_info info;
        info.path = path;
        info.state = plugin_state::discovered;
        const auto reject = [&](std::string why) {
            info.state = plugin_state::rejected;
            info.problem = std::move(why);
            return info;
        };
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            package_manifest pm;
            try {
                pm = read_package_manifest(path);
            } catch (const std::exception& e) {
                return reject(e.what());
            }
            info.id = pm.m.plugin.id;
            info.type = pm.m.runtime.type;
            // Verified after it was read: what was read is what was signed.
            info.signature = verify_package(path, cfg.trust);
            if (!info.signature.files.empty() && signed_hash(info.signature, pm.file) != pm.sha512) {
                info.signature = {signature_status::invalid,
                                  info.signature.key_id,
                                  {},
                                  std::format("{} was changed while it was verified", pm.file),
                                  {}};
            }
            info.manifest = std::make_shared<const manifest>(std::move(pm.m));
            if (std::string why = refused_signature(info.id, *info.manifest, info.signature); !why.empty()) {
                return reject(std::move(why));
            }
        } else if (is_archive(path)) {
            // Read once: the manifest, the signature and the code are all of
            // these bytes, whatever happens to the file.
            try {
                std::vector<package_file> files =
                    read_archive(read_file(path, cfg.limits.max_archive_bytes), cfg.limits.max_archive_bytes);
                package_manifest pm = read_package_manifest(files, path);
                info.id = pm.m.plugin.id;
                info.type = pm.m.runtime.type;
                info.signature = verify_package(files, cfg.trust);
                info.manifest = std::make_shared<const manifest>(std::move(pm.m));
                const std::string main_path =
                    std::filesystem::path(info.manifest->runtime.entrypoint).lexically_normal().generic_string();
                const auto main_file = std::ranges::find(files, main_path, &package_file::path);
                if (main_file != files.end()) {
                    info.code = std::make_shared<const std::vector<uint8_t>>(std::move(main_file->bytes));
                }
            } catch (const archive_error& e) {
                return reject(std::format("{}: {}", path.string(), e.what()));
            } catch (const std::exception& e) {
                return reject(e.what());
            }
            if (std::string why = refused_signature(info.id, *info.manifest, info.signature); !why.empty()) {
                return reject(std::move(why));
            }
            if (!info.code) {
                return reject(std::format("plugin {}: its entrypoint {} is not a file in its package", info.id,
                                          info.manifest->runtime.entrypoint));
            }
        } else {
            const backend* b = backend_of_extension(path.extension().string());
            if (b == nullptr) {
                return reject(std::format("{} is not a plugin: plugins are packages (directories with a "
                                          "forge.toml), or {} files in development mode",
                                          path.string(), extensions()));
            }
            info.id = "local." + path.stem().string();
            info.type = b->type();
            if (!b->sandboxed()) {
                return reject(std::format("{}: {} plugins are not sandboxed, and load only from packages "
                                          "(signed by a trusted key), never as bare files",
                                          path.string(), b->type()));
            }
            if (!cfg.development_mode) {
                return reject(std::format("{}: plugin files load in development mode only "
                                          "(Config::development_mode); otherwise, plugins are packages",
                                          path.string()));
            }
            if (!valid_plugin_id(info.id)) {
                return reject(
                    std::format("{}: '{}' is not a plugin id (file names are [a-z0-9_-])", path.string(), info.id));
            }
        }
        if (std::string why = unresolved(info.id, info.type, info.manifest.get()); !why.empty()) {
            return reject(std::move(why));
        }
        info.state = plugin_state::resolved;
        return info;
    }

    // The SHA-512 that signature `s` lists for `path` ("" if none).
    static std::string signed_hash(const signature_info& s, std::string_view path)
    {
        const auto it = std::ranges::find(s.files, path, &signed_file::path);
        return it == s.files.end() ? std::string() : it->sha512;
    }

    // Why package `id`, with manifest `m` and signature `s`, is refused ("" if
    // it is accepted): invalid signatures always, a trusted key of another
    // publisher always, the rest as the policy (or its default) says.
    std::string refused_signature(const std::string& id, const manifest& m, const signature_info& s) const
    {
        if (s.status == signature_status::invalid) {
            return std::format("plugin {}: its signature is invalid: {}", id, s.problem);
        }
        if (s.status == signature_status::trusted && m.plugin.publisher != s.publisher) {
            return std::format("plugin {} is signed by key {} of publisher '{}', but its manifest says publisher "
                               "'{}' (plugin.publisher)",
                               id, s.key_id, s.publisher, m.plugin.publisher);
        }
        const backend* b = backend_of_type(m.runtime.type);
        const bool sandboxed = b == nullptr || b->sandboxed();
        if (cfg.policy.on_verify) {
            if (!cfg.policy.on_verify(m, s)) {
                return std::format("plugin {} ({}) is refused by the host's policy", id, to_string(s.status));
            }
            if (s.status != signature_status::trusted) {
                detail::log(log_, log_level::warn, "Plugin {} is {}, accepted by the host's policy", id,
                            to_string(s.status));
            }
            return {};
        }
        if (!sandboxed && s.status != signature_status::trusted) {
            // Native code: development mode doesn't relax this.
            return std::format("plugin {} is {} code, not sandboxed: it loads only if signed by a trusted key "
                               "(or if Policy::on_verify accepts it), and it is {}{}",
                               id, m.runtime.type, to_string(s.status), s.problem.empty() ? "" : ": " + s.problem);
        }
        switch (s.status) {
        case signature_status::trusted: return {};
        case signature_status::none:
            if (cfg.development_mode) {
                return {};
            }
            return std::format("plugin {} is not signed: unsigned packages load in development mode only "
                               "(Config::development_mode); sign it with forge-sign{}",
                               id, s.problem.empty() ? "" : " (" + s.problem + ")");
        case signature_status::untrusted:
        case signature_status::invalid: break;
        }
        return std::format("plugin {}: {}", id, s.problem);
    }

    // Why plugin `id` of type `type`, with manifest `m` (or none), cannot be
    // loaded now ("" if it can). Asks the policy about its compatibility.
    std::string unresolved(const std::string& id, std::string_view type, const manifest* m)
    {
        if (backend_of_type(type) == nullptr) {
            return std::format("plugin {}: this runtime has no {} backend", id, type);
        }
        if (find(id) != nullptr) {
            return std::format("a plugin named {} is already loaded", id);
        }
        if (m == nullptr) {
            return {};
        }
        if (std::string why = incompatibility(*m, cfg); !why.empty()) {
            if (!cfg.policy.on_incompatible || !cfg.policy.on_incompatible(*m, why)) {
                return std::format("plugin {} is incompatible: {}", id, why);
            }
            detail::log(log_, log_level::warn, "Plugin {} is incompatible ({}), accepted by the host's policy", id,
                        why);
        }
        for (const std::string& name : m->integration.services) {
            if (registry_.find(name) == nullptr) {
                return std::format("plugin {} needs service {}, which this host doesn't provide", id, name);
            }
        }
        for (const std::string& name : m->permissions.required) {
            if (registry_.find_permission(name) == nullptr) {
                return std::format("plugin {} requires permission {}, which this host doesn't have", id, name);
            }
        }
        return {};
    }

    // Loads what inspect() resolved. Throws plugin_error.
    void load_info(const plugin_info& info)
    {
        if (info.state == plugin_state::rejected) {
            throw plugin_error(
                std::format("cannot load {}: {}", info.id.empty() ? info.path.string() : info.id, info.problem));
        }
        if (info.state != plugin_state::resolved) {
            throw plugin_error(std::format("cannot load {}: it is {}, not resolved (Runtime::discover)", info.id,
                                           to_string(info.state)));
        }
        backend* b = backend_of_type(info.type);
        if (b == nullptr) {
            throw plugin_error(
                std::format("cannot load plugin {}: this runtime has no {} backend", info.id, info.type));
        }
        if (!info.manifest) {
            const auto bytes = read_file(info.path, cfg.limits.max_module_bytes);
            load(*b, info.id, nullptr, bytes, info.path, true);
            return;
        }
        if (info.code) {
            load(*b, info.id, info.manifest, *info.code, info.path, true, info.signature);
            return;
        }
        // The entrypoint: a regular file, inside the package (no symbolic
        // link out of it).
        const std::filesystem::path& dir = info.path;
        const std::filesystem::path main_file = dir / info.manifest->runtime.entrypoint;
        std::error_code ec;
        const auto root = std::filesystem::canonical(dir, ec);
        const auto real = std::filesystem::weakly_canonical(main_file, ec);
        const auto inside = std::ranges::mismatch(root, real).in1 == root.end();
        if (ec || !plain_file(main_file) || !inside) {
            throw plugin_error(std::format("cannot load plugin {}: its entrypoint {} is not a file in its package",
                                           info.id, info.manifest->runtime.entrypoint));
        }
        const auto bytes = read_file(main_file, cfg.limits.max_module_bytes);
        if (!info.signature.files.empty()) {
            // What runs is what was verified, whatever changed since.
            const std::string main_path =
                std::filesystem::path(info.manifest->runtime.entrypoint).lexically_normal().generic_string();
            if (signed_hash(info.signature, main_path) != sha512_hex(bytes)) {
                throw plugin_error(std::format("cannot load plugin {}: {} was changed after its signature was verified",
                                               info.id, main_path));
            }
        }
        load(*b, info.id, info.manifest, bytes, dir, true, info.signature);
    }

    // Every package in `dir` and, in development mode, its plugin files; or
    // `dir` itself, if it is a package or a file.
    std::vector<plugin_info> discover(const std::filesystem::path& path)
    {
        std::error_code ec;
        const bool is_dir = std::filesystem::is_directory(path, ec);
        const auto has_manifest = [](const std::filesystem::path& dir) {
            std::error_code e;
            return std::ranges::any_of(
                std::array{manifest_format::toml, manifest_format::json, manifest_format::yaml}, [&](auto f) {
                    return std::filesystem::exists(std::filesystem::symlink_status(dir / manifest_file_name(f), e));
                });
        };
        if (!is_dir || has_manifest(path)) {
            if (!is_dir && !std::filesystem::exists(path, ec)) {
                throw plugin_error(std::format("{} does not exist", path.string()));
            }
            return {inspect(path)};
        }
        std::vector<std::filesystem::path> packages;
        std::vector<std::filesystem::path> files;
        for (const auto& item : std::filesystem::directory_iterator(path, ec)) {
            std::error_code e;
            if (item.is_symlink(e)) {
                continue; // a package is where it is
            }
            if (item.is_directory(e)) {
                if (has_manifest(item.path())) {
                    packages.push_back(item.path());
                }
            } else if (item.is_regular_file(e) && is_archive(item.path())) {
                packages.push_back(item.path());
            } else if (item.is_regular_file(e) && backend_of_extension(item.path().extension().string()) != nullptr) {
                files.push_back(item.path());
            }
        }
        if (ec) {
            throw plugin_error(std::format("cannot list plugins in {}: {}", path.string(), ec.message()));
        }
        // The same load order (and event order) every run.
        std::ranges::sort(packages);
        std::ranges::sort(files);
        std::vector<plugin_info> out;
        for (const auto* list : {&packages, &files}) {
            for (const auto& p : *list) {
                out.push_back(inspect(p));
            }
        }
        return out;
    }

    [[nodiscard]] auto find_entry(std::string_view name)
    {
        return std::ranges::find_if(plugins, [&](const entry& e) { return e.instance->name() == name; });
    }

    [[nodiscard]] plugin* find(std::string_view name)
    {
        auto it = find_entry(name);
        return it == plugins.end() ? nullptr : it->instance.get();
    }

    [[nodiscard]] plugin& get(std::string_view name)
    {
        plugin* p = find(name);
        if (p == nullptr) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        return *p;
    }

    // Calls a hook, logging failures; true on success (or no such hook).
    bool invoke(plugin& p, std::string_view hook)
    {
        try {
            if (auto result = p.call(hook); result && *result != 0) {
                detail::log(log_, log_level::error, "Plugin {}: {} failed: {}", p.name(), hook,
                            p.last_error().empty() ? "unknown error" : p.last_error());
                return false;
            }
            return true;
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Plugin {}: {}: {}", p.name(), hook, e.what());
            return false;
        }
    }

    // Removes plugin `name`, calling on_unload first if started. Returns the
    // file it came from, if any.
    std::filesystem::path unload(std::string_view requested)
    {
        const std::string name(requested); // `requested` may be a view of the plugin's own name
        auto it = find_entry(name);
        if (it == plugins.end()) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        plugin* p = it->instance.get();
        if (p->busy()) {
            throw plugin_error(std::format("cannot unload plugin {} while it is running", name));
        }
        if (started) {
            invoke(*p, "on_unload");
        }
        // Workers may hold an instance of it, or be running one of its tasks:
        // stop them (they finish their current task), drop its pending tasks,
        // and start them again for the other plugins'.
        stop_workers();
        {
            const std::scoped_lock lock(tasks_mutex);
            std::erase_if(tasks, [&](const task& t) { return t.owner == p; });
        }
        events_.forget(p);
        {
            const std::scoped_lock lock(done_mutex);
            std::erase_if(done, [&](const finished& f) { return f.owner == p; });
        }
        std::filesystem::path source = std::move(it->source);
        undeclare_events(name);
        plugins.erase(it);
        if (!tasks.empty()) {
            start_workers();
        }
        detail::log(log_, log_level::info, "Unloaded plugin {}", name);
        return source;
    }

    // ------------------------------------------------------------ workers

    // Most tasks waiting for a worker: beyond, spawn fails (a plugin spawning
    // in a loop cannot exhaust the host's memory).
    static constexpr size_t max_pending_tasks = size_t{64} * 1024;

    struct task {
        plugin* owner = nullptr;
        int64_t id = 0;
        std::string name, args;
    };

    // A task's outcome, waiting for the main thread.
    struct finished {
        plugin* owner = nullptr;
        int64_t id = 0;
        task_outcome outcome;
    };

    [[nodiscard]] unsigned worker_count() const
    {
        return cfg.worker_threads.value_or(std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1);
    }

    void start_workers()
    {
        const std::scoped_lock lock(workers_mutex);
        if (!workers.empty()) {
            return;
        }
        for (unsigned i = 0; i < worker_count(); ++i) {
            workers.emplace_back([this](const std::stop_token& stop) { work(stop); });
        }
    }

    // Joins the workers: they finish their current task, and drop the
    // plugin instances they hold.
    void stop_workers()
    {
        std::vector<std::jthread> stopping;
        {
            const std::scoped_lock lock(workers_mutex);
            stopping.swap(workers);
        }
        for (auto& w : stopping) {
            w.request_stop();
        }
        tasks_ready.notify_all();
        stopping.clear();
    }

    void work(const std::stop_token& stop)
    {
        // This thread's instances, one per plugin, kept for its next tasks.
        std::unordered_map<plugin*, std::unique_ptr<plugin_worker>> instances;
        for (;;) {
            task t;
            {
                std::unique_lock lock(tasks_mutex);
                if (!tasks_ready.wait(lock, stop, [&] { return !tasks.empty(); })) {
                    return;
                }
                t = std::move(tasks.front());
                tasks.pop_front();
            }
            task_outcome outcome;
            try {
                auto& w = instances[t.owner];
                if (!w) {
                    w = t.owner->make_worker();
                }
                outcome = w->run(t.name, t.args);
                if (!outcome.reusable) {
                    instances.erase(t.owner); // after a trap, a fresh instance
                }
            } catch (const std::exception& e) {
                outcome = {false, FORGE_ERROR_FAILED, e.what(), false};
                instances.erase(t.owner);
            }
            if (!outcome.ok && outcome.code == 0) {
                outcome.code = FORGE_ERROR_FAILED;
            }
            {
                const std::scoped_lock lock(done_mutex);
                done.push_back({t.owner, t.id, std::move(outcome)});
            }
            events_.wake();
        }
    }

    // Hands finished tasks to their plugins: those running now (a service
    // they called pumps) get theirs at the next pump.
    void complete_tasks()
    {
        std::vector<finished> ready;
        {
            const std::scoped_lock lock(done_mutex);
            ready.swap(done);
        }
        std::vector<finished> later;
        for (finished& f : ready) {
            // A plugin unloaded meanwhile (by a hook of another) is gone.
            if (std::ranges::find_if(plugins, [&](const entry& e) { return e.instance.get() == f.owner; })
                == plugins.end()) {
                continue;
            }
            if (f.owner->busy()) {
                later.push_back(std::move(f));
                continue;
            }
            try {
                f.owner->complete(f.id, std::move(f.outcome));
            } catch (const std::exception& e) {
                detail::log(log_, log_level::error, "Plugin {}: task {}: {}", f.owner->name(), f.id, e.what());
            }
        }
        if (!later.empty()) {
            const std::scoped_lock lock(done_mutex);
            done.insert(done.begin(), std::make_move_iterator(later.begin()), std::make_move_iterator(later.end()));
        }
    }

    // Posted events, then finished tasks. Main thread.
    void pump()
    {
        events_.pump();
        answer_requests();
        complete_tasks();
    }

    // ------------------------------------------------------------ state

    // Destroyed in reverse: workers, plugins, the backends that made them,
    // the registry (the libraries' services), events (libraries may post
    // until unloaded).
    forge::Config cfg;
    log_sink log_;
    Events events_;
    Registry registry_;
    std::vector<std::unique_ptr<backend>> backends;
    std::deque<plugin_event> plugin_events; // before the plugins: destroyed after them
    std::vector<entry> plugins;
    bool started = false;

    std::mutex tasks_mutex;
    std::condition_variable_any tasks_ready;
    std::deque<task> tasks;
    std::atomic<int64_t> next_task{1};
    std::mutex done_mutex;
    std::vector<finished> done;
    struct answer {
        std::string plugin;
        int64_t request;
        uint32_t permission;
        bool granted;
    };
    struct answer_queue {
        std::mutex mutex;
        std::vector<answer> list;
    };
    std::shared_ptr<answer_queue> answers = std::make_shared<answer_queue>();
    std::shared_ptr<GrantStore> grants;
    std::mutex workers_mutex;
    std::vector<std::jthread> workers; // last: stopped first
};

// ---------------------------------------------------------------- Runtime

Runtime::Runtime(Config config) : impl_(std::make_unique<impl>(std::move(config)))
{
}

Runtime::~Runtime() = default;

Registry& Runtime::registry()
{
    return impl_->registry_;
}

Events& Runtime::events()
{
    return impl_->events_;
}

const Config& Runtime::config() const
{
    return impl_->cfg;
}

void Runtime::add_backend(std::unique_ptr<backend> b)
{
    impl_->add(std::move(b));
}

bool Runtime::supports(std::string_view type) const
{
    return impl_->backend_of_type(type) != nullptr;
}

std::vector<std::string> Runtime::backend_types() const
{
    std::vector<std::string> out;
    out.reserve(impl_->backends.size());
    for (const auto& b : impl_->backends) {
        out.emplace_back(b->type());
    }
    return out;
}

void Runtime::load_plugin(const std::filesystem::path& path)
{
    const auto found = impl_->discover(path);
    if (found.size() != 1) {
        throw plugin_error(std::format("{} is not a package (it has no forge.toml) nor a plugin file", path.string()));
    }
    impl_->load_info(found.front());
}

std::vector<plugin_info> Runtime::discover(const std::filesystem::path& path) const
{
    return impl_->discover(path);
}

void Runtime::load(const plugin_info& info)
{
    impl_->load_info(info);
}

std::optional<plugin_info> Runtime::info(std::string_view id) const
{
    auto it = impl_->find_entry(id);
    if (it == impl_->plugins.end()) {
        return std::nullopt;
    }
    return impl_->info_of(*it);
}

void Runtime::load_plugin(std::string_view type, std::string_view name, std::span<const uint8_t> bytes)
{
    impl_->load(type, name, bytes);
}

void Runtime::load_plugin(std::string_view type, std::string_view name, std::string_view source)
{
    impl_->load(type, name, as_bytes(source));
}

void Runtime::load_plugin(const manifest& m, std::span<const uint8_t> bytes)
{
    if (std::string why = validate(m); !why.empty()) {
        throw plugin_error(std::format("cannot load plugin {}: {}", m.plugin.id, why));
    }
    impl_->load(m.runtime.type, m.plugin.id, bytes, std::make_shared<const manifest>(m));
}

void Runtime::load_plugin(const manifest& m, std::string_view source)
{
    load_plugin(m, as_bytes(source));
}

size_t Runtime::load_plugins(const std::filesystem::path& dir, const std::function<bool(std::string_view)>& filter)
{
    std::vector<plugin_info> found;
    try {
        found = impl_->discover(dir);
    } catch (const std::exception& e) {
        detail::log(impl_->log_, log_level::error, "Cannot list plugins in {}: {}", dir.string(), e.what());
        return 0;
    }
    size_t loaded = 0;
    size_t development_files = 0;
    for (const plugin_info& info : found) {
        std::error_code ec;
        if (!info.manifest && !impl_->cfg.development_mode && !impl_->is_archive(info.path)
            && !std::filesystem::is_directory(info.path, ec)) {
            ++development_files;
            continue;
        }
        if (filter && !info.id.empty() && !filter(info.id)) {
            detail::log(impl_->log_, log_level::info, "Plugin {} is turned off", info.id);
            continue;
        }
        try {
            impl_->load_info(info);
            ++loaded;
        } catch (const std::exception& e) {
            detail::log(impl_->log_, log_level::error, "{}", e.what());
        }
    }
    if (development_files != 0) {
        detail::log(impl_->log_, log_level::warn,
                    "{} plugin file(s) in {} skipped: plugin files load in development mode only", development_files,
                    dir.string());
    }
    return loaded;
}

void Runtime::unload_plugin(std::string_view name)
{
    impl_->unload(name);
}

void Runtime::reload_plugin(std::string_view name)
{
    {
        auto it = impl_->find_entry(name);
        if (it == impl_->plugins.end()) {
            throw plugin_error(std::format("no plugin named {}", name));
        }
        if (it->source.empty()) {
            throw plugin_error(std::format("cannot reload plugin {}: it was not loaded from a file", name));
        }
    }
    const std::filesystem::path source = impl_->unload(name);
    const plugin_info info = impl_->inspect(source);
    if (info.id != name) {
        throw plugin_error(std::format("cannot reload plugin {}: {} is now plugin {}", name, source.string(),
                                       info.id.empty() ? "nothing" : info.id));
    }
    impl_->load_info(info); // started too, if the runtime is
}

void Runtime::start()
{
    if (impl_->started) {
        return;
    }
    // By index: an on_load may not load plugins (it is running), but keep
    // this robust to the vector changing anyway.
    for (size_t i = 0; i < impl_->plugins.size(); ++i) {
        impl_->invoke(*impl_->plugins[i].instance, "on_load");
        impl_->plugins[i].state = plugin_state::started;
        impl_->pump();
    }
    impl_->started = true;
}

void Runtime::stop()
{
    if (!impl_->started) {
        return;
    }
    impl_->started = false;
    for (auto& p : std::views::reverse(impl_->plugins)) {
        impl_->invoke(*p.instance, "on_unload");
        p.state = plugin_state::stopped;
    }
}

size_t Runtime::broadcast(std::string_view hook)
{
    size_t failed = 0;
    // By index: a hook may not unload plugins (they are running), but keep
    // this robust to the vector changing anyway.
    for (size_t i = 0; i < impl_->plugins.size(); ++i) {
        if (!impl_->invoke(*impl_->plugins[i].instance, hook)) {
            ++failed;
        }
        impl_->pump();
    }
    return failed;
}

std::optional<int32_t> Runtime::call(std::string_view plugin, std::string_view hook)
{
    return impl_->get(plugin).call(hook);
}

void Runtime::pump()
{
    impl_->pump();
}

std::vector<std::string> Runtime::plugins() const
{
    std::vector<std::string> names;
    names.reserve(impl_->plugins.size());
    for (const auto& p : impl_->plugins) {
        names.push_back(p.instance->name());
    }
    return names;
}

bool Runtime::has_plugin(std::string_view name) const
{
    return impl_->find(name) != nullptr;
}

std::string_view Runtime::plugin_type(std::string_view name) const
{
    return impl_->get(name).type();
}

const manifest* Runtime::plugin_manifest(std::string_view name) const
{
    return impl_->get(name).manifest();
}

void Runtime::grant(std::string_view id, std::string_view permission)
{
    auto [p, perm] = impl_->permission_of(id, permission);
    impl_->set_grant(*p, perm, true);
}

void Runtime::revoke(std::string_view id, std::string_view permission)
{
    auto [p, perm] = impl_->permission_of(id, permission);
    impl_->set_grant(*p, perm, false);
}

std::vector<std::string> Runtime::granted(std::string_view id) const
{
    const auto now = impl_->get(id).granted();
    std::vector<std::string> out;
    const auto& all = impl_->registry_.permissions();
    for (size_t i = 0; i < now->size() && i < all.size(); ++i) {
        if ((*now)[i]) {
            out.push_back(all[i].name);
        }
    }
    return out;
}

std::string_view to_string(plugin_state state)
{
    switch (state) {
    case plugin_state::discovered: return "discovered";
    case plugin_state::verified: return "verified";
    case plugin_state::resolved: return "resolved";
    case plugin_state::rejected: return "rejected";
    case plugin_state::loaded: return "loaded";
    case plugin_state::started: return "started";
    case plugin_state::stopped: return "stopped";
    }
    return "unknown";
}

} // namespace forge
