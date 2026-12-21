#include <forge/events.hpp>
#include <forge/manifest.hpp>
#include <forge/registry.hpp>
#include <forge/signing.hpp>
#include <forge/version.hpp>

#include "kernel/log_util.hpp"

#if FORGE_WITH_SHARED_LIBRARIES
#include "kernel/platform/shared_library.hpp"
#endif

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

namespace forge {

namespace {

bool valid_signature(const type_table& types, const Signature& s)
{
    const auto valid = [&](type_ref t) { return types.valid(t); };
    return (s.result == FORGE_TYPE_VOID || valid(s.result)) && (s.variadic() || std::ranges::all_of(s.params, valid));
}

// Service, method and parameter names end up in wasm import names and in
// generated code: identifiers only ([A-Za-z_][A-Za-z0-9_]*, at most 128 bytes).
bool valid_identifier(std::string_view name)
{
    if (name.empty() || name.size() > 128) {
        return false;
    }
    auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    return alpha(name.front()) && std::ranges::all_of(name, [&](char c) { return alpha(c) || digit(c); });
}

bool valid_segment(std::string_view name)
{
    auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    return !name.empty() && alpha(name.front())
           && std::ranges::all_of(name, [&](char c) { return alpha(c) || digit(c); });
}

// For registries without a runtime (bindings generators): events go nowhere.
const forge_events no_events{
    nullptr,
    [](void*, const char*, size_t) { return int32_t{0}; },
    [](void*, int32_t) { return false; },
    [](void*, int32_t, const forge_value*, size_t) { return int32_t{0}; },
    [](void*, int32_t, const forge_value*, size_t) { },
    [](void*, void (*)(void*), void*) { },
};

} // namespace

bool valid_event_name(std::string_view name)
{
    if (name.empty() || name.size() > 128) {
        return false;
    }
    return std::ranges::all_of(std::views::split(name, '.'),
                               [](auto segment) { return valid_segment(std::string_view(segment)); });
}

static std::string import_name(const type_table& types, std::string_view name, const Signature& sig)
{
    std::string out = std::format("{}(", name);
    for (size_t i = 0; i < sig.params.size(); ++i) {
        std::format_to(std::back_inserter(out), "{}{}", i != 0 ? "," : "", types.name_of(sig.params[i]));
    }
    out += ')';
    if (sig.result != FORGE_TYPE_VOID) {
        std::format_to(std::back_inserter(out), "->{}", types.name_of(sig.result));
    }
    return out;
}

// ---------------------------------------------------------------- libraries

class Registry::library_handle {
public:
#if FORGE_WITH_SHARED_LIBRARIES
    explicit library_handle(platform::shared_library lib) : lib_(std::move(lib)) { }

private:
    platform::shared_library lib_;
#endif
};

Registry::Registry(const forge_events* events, log_sink log)
    : events_(events != nullptr ? events : &no_events)
    , log_(std::move(log))
{
}

Registry::Registry(Events& events, log_sink log) : Registry(events.abi(), std::move(log))
{
    declare_to_ = &events;
}

Registry::~Registry()
{
    // Services first (their code lives in the libraries), in reverse order.
    while (!services_.empty()) {
        services_.pop_back();
    }
    libraries_.clear(); // they may still post events while they go
    if (declare_to_ != nullptr) {
        for (const Event& e : events_list_) {
            declare_to_->undeclare(e);
        }
    }
}

const Event* Registry::find_event(std::string_view name) const
{
    auto it = std::ranges::find(events_list_, name, &Event::name);
    return it == events_list_.end() ? nullptr : &*it;
}

void Registry::declare_permission(std::string_view name, std::string_view description)
{
    check_open(std::format("permission {}", name));
    const std::string n(name);
    const std::string d(description);
    if (declare_permission(this, n.c_str(), d.c_str()) != 0) {
        throw registry_error(std::format("cannot declare permission '{}': invalid name ([a-z0-9_] segments "
                                         "joined by dots, at most 128 bytes)",
                                         name));
    }
}

const Permission* Registry::find_permission(std::string_view name) const
{
    auto it = std::ranges::find(permissions_, name, &Permission::name);
    return it == permissions_.end() ? nullptr : &*it;
}

int32_t Registry::permission_id(std::string_view name) const
{
    auto it = std::ranges::find(permissions_, name, &Permission::name);
    return it == permissions_.end() ? -1 : static_cast<int32_t>(it - permissions_.begin());
}

std::string Registry::use_permissions(const forge_signature& sig, std::string_view owner,
                                      std::vector<std::string>& names, std::vector<uint32_t>& ids)
{
    if (sig.permission_count > 64 || (sig.permission_count > 0 && sig.permissions == nullptr)) {
        return "invalid permissions";
    }
    for (uint32_t i = 0; i < sig.permission_count; ++i) {
        const char* name = sig.permissions[i];
        if (name == nullptr || !valid_permission_name(name)) {
            return std::format("'{}' is not a permission name ([a-z0-9_] segments joined by dots)",
                               name != nullptr ? name : "");
        }
        const std::string_view n(name);
        int32_t id = permission_id(n);
        if (id < 0) {
            // One of the owner's own: declared by using it.
            if (owner.empty() || !n.starts_with(owner) || n.size() <= owner.size() + 1 || n[owner.size()] != '.') {
                return std::format(
                    "permission {} is not declared (declare_permission), nor one of {}'s own ({}.<scope>)", n,
                    owner.empty() ? std::string_view("a service") : owner,
                    owner.empty() ? std::string_view("<service>") : owner);
            }
            permissions_.push_back({std::string(n), {}, current_library_});
            id = static_cast<int32_t>(permissions_.size() - 1);
        }
        if (!std::ranges::contains(ids, static_cast<uint32_t>(id))) {
            ids.push_back(static_cast<uint32_t>(id));
        }
    }
    std::ranges::sort(ids);
    for (uint32_t id : ids) {
        names.push_back(permissions_[id].name);
    }
    return {};
}

bool Registry::supports_shared_libraries()
{
    return FORGE_WITH_SHARED_LIBRARIES != 0;
}

std::string_view Registry::shared_library_extension()
{
#if FORGE_WITH_SHARED_LIBRARIES
    return platform::shared_library_extension();
#elif defined(_WIN32)
    return ".dll";
#elif defined(__APPLE__)
    return ".dylib";
#else
    return ".so";
#endif
}

const Service* Registry::find(std::string_view service) const
{
    auto it = std::ranges::find(services_, service, &Service::name);
    return it == services_.end() ? nullptr : &*it;
}

void Registry::check_open(std::string_view what) const
{
    if (sealed_) {
        throw registry_error(
            std::format("cannot add {}: plugins are already loaded (register services before loading plugins)", what));
    }
}

void Registry::add_library(std::string_view name, forge_library_init_fn init)
{
    if (init == nullptr) {
        throw registry_error(std::format("library {}: no init function", name));
    }
    add_library_impl(name, [init](const forge_registrar* r) { return init(r); });
}

void Registry::add_library_impl(std::string_view name, const std::function<int32_t(const forge_registrar*)>& init,
                                const std::string* why)
{
    check_open(std::format("library {}", name));
    detail::log(log_, log_level::info, "Loading library {}", name);

    const size_t before = services_.size();
    const size_t types_before = types_.types().size();
    const size_t events_before = events_list_.size();
    const size_t permissions_before = permissions_.size();
    current_library_ = name;
    const forge_registrar registrar{FORGE_ABI_VERSION, this,      events_,    &add_service,
                                    &add_method,       &add_type, &add_event, &declare_permission};
    int32_t status = 1;
    try {
        status = init(&registrar);
    } catch (...) {
        status = 1; // a C init must not throw; a C++ one is wrapped by run_library_init
    }
    current_library_.clear();
    if (status != 0) {
        // Nothing half-registered stays behind.
        while (services_.size() > before) {
            services_.pop_back();
        }
        while (events_list_.size() > events_before) {
            if (declare_to_ != nullptr) {
                declare_to_->undeclare(events_list_.back());
            }
            events_list_.pop_back();
        }
        types_.truncate(types_before);
        permissions_.resize(permissions_before);
        if (why != nullptr && !why->empty()) {
            throw registry_error(std::format("library {} failed to initialize: {}", name, *why));
        }
        throw registry_error(std::format("library {} failed to initialize (status {})", name, status));
    }
}

void Registry::require_signed_libraries(TrustStore trust, bool allow_unsigned)
{
    library_trust_ = std::make_shared<const TrustStore>(std::move(trust));
    allow_unsigned_libraries_ = allow_unsigned;
}

void Registry::load_library(const std::filesystem::path& path)
{
#if FORGE_WITH_SHARED_LIBRARIES
    check_open(std::format("library {}", path.string()));
    if (library_trust_) {
        const signature_info s = verify_file(path, *library_trust_, trust_scope::libraries);
        if (s.status == signature_status::none && allow_unsigned_libraries_) {
            detail::log(log_, log_level::warn, "Library {} is not signed: loaded in development mode", path.string());
        } else if (s.status == signature_status::none) {
            throw registry_error(std::format("cannot load {}: it is not signed ({}.sig), and this host loads signed "
                                             "libraries only (Config::require_signed_libraries){}",
                                             path.string(), path.filename().string(),
                                             s.problem.empty() ? "" : ": " + s.problem));
        } else if (s.status != signature_status::trusted) {
            throw registry_error(
                std::format("cannot load {}: its signature is {}: {}", path.string(), to_string(s.status), s.problem));
        } else {
            detail::log(log_, log_level::info, "Library {} is signed by {} (key {})", path.string(), s.publisher,
                        s.key_id);
        }
    }
    std::unique_ptr<library_handle> handle;
    forge_library_init_fn init = nullptr;
    try {
        platform::shared_library lib(path);
        init = reinterpret_cast<forge_library_init_fn>(lib.symbol(FORGE_LIBRARY_INIT_SYMBOL));
        if (init == nullptr) {
            throw registry_error(std::format("{} does not export " FORGE_LIBRARY_INIT_SYMBOL, path.string()));
        }
        handle = std::make_unique<library_handle>(std::move(lib));
    } catch (const registry_error&) {
        throw;
    } catch (const std::exception& e) {
        throw registry_error(e.what());
    }
    // Kept even if init fails: services it registered before failing were
    // removed, but code it started (threads...) may still run.
    libraries_.push_back(std::move(handle));
    add_library(path.stem().string(), init);
#else
    throw registry_error(std::format("cannot load {}: forge was built without shared library support "
                                     "(FORGE_SHARED_LIBRARIES=OFF)",
                                     path.string()));
#endif
}

void Registry::load_directory(const std::filesystem::path& dir)
{
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == shared_library_extension()) {
            paths.push_back(entry.path());
        }
    }
    std::ranges::sort(paths); // the same order, hence the same service ids, every run
    for (const auto& path : paths) {
        load_library(path);
    }
}

// ---------------------------------------------------------------- forge_registrar

int32_t Registry::add_service(void* host, const char* name, void* instance, void (*destroy)(void*))
{
    auto& self = *static_cast<Registry*>(host);
    if (name == nullptr || !valid_identifier(name) || self.find(name) != nullptr || self.sealed_) {
        detail::log(self.log_, log_level::error, "Library {}: cannot register service '{}' (invalid or taken name)",
                    self.current_library_, name != nullptr ? name : "");
        return -1;
    }
    Service service;
    service.name = name;
    service.library = self.current_library_;
    service.instance = {instance, destroy != nullptr ? destroy : [](void*) { }};
    self.services_.push_back(std::move(service));
    detail::log(self.log_, log_level::debug, "  service {}", name);
    return static_cast<int32_t>(self.services_.size() - 1);
}

int32_t Registry::add_method(void* host, int32_t service, const char* name, const forge_signature* sig,
                             forge_method_fn fn)
{
    auto& self = *static_cast<Registry*>(host);
    auto reject = [&](std::string_view why) {
        detail::log(self.log_, log_level::error, "Library {}: cannot register method '{}': {}", self.current_library_,
                    name != nullptr ? name : "", why);
        return -1;
    };
    if (service < 0 || static_cast<size_t>(service) >= self.services_.size() || sig == nullptr || fn == nullptr
        || self.sealed_) {
        return reject("invalid call");
    }
    Service& svc = self.services_[static_cast<size_t>(service)];
    if (svc.library != self.current_library_) {
        return reject("the service belongs to another library");
    }
    if (name == nullptr || !valid_identifier(name)) {
        return reject("invalid name");
    }
    if (std::ranges::find(svc.methods, std::string_view(name), &Method::name) != svc.methods.end()) {
        return reject("name taken");
    }
    if (sig->param_count > 64 || (sig->param_count > 0 && sig->params == nullptr)) {
        return reject("invalid parameters");
    }

    Signature signature;
    signature.params.assign(sig->params, sig->params + sig->param_count);
    signature.result = sig->result;
    for (uint32_t i = 0; i < sig->param_count; ++i) {
        const char* param = sig->param_names != nullptr ? sig->param_names[i] : nullptr;
        signature.names.emplace_back(param != nullptr && valid_identifier(param) ? std::string(param)
                                                                                 : std::format("arg{}", i));
    }
    if (!valid_signature(self.types_, signature)) {
        return reject("unsupported signature");
    }

    // A scoped permission is under the service's name, in lowercase only.
    std::vector<std::string> permissions;
    std::vector<uint32_t> permission_ids;
    if (std::string why = self.use_permissions(*sig, svc.name, permissions, permission_ids); !why.empty()) {
        return reject(why);
    }

    std::string import = import_name(self.types_, name, signature);
    uint32_t flags = sig->flags & (FORGE_METHOD_ANY_THREAD | FORGE_METHOD_WORKER_ONLY);
    if ((flags & FORGE_METHOD_WORKER_ONLY) != 0) {
        flags |= FORGE_METHOD_ANY_THREAD;
    }
    svc.methods.push_back({name, std::move(signature), fn, flags, std::move(import), &self.types_,
                           std::move(permissions), std::move(permission_ids)});
    detail::log(self.log_, log_level::debug, "    method {}.{}", svc.name, svc.methods.back().import_name());
    return 0;
}

uint32_t Registry::add_type(void* host, const forge_type_desc* desc)
{
    auto& self = *static_cast<Registry*>(host);
    auto reject = [&](std::string_view why) {
        detail::log(self.log_, log_level::error, "Library {}: cannot register a type: {}", self.current_library_, why);
        return 0u;
    };
    if (desc == nullptr || self.sealed_) {
        return reject("invalid call");
    }
    try {
        switch (desc->kind) {
        case FORGE_KIND_LIST: return self.types_.add_list(desc->element);
        case FORGE_KIND_OPTION: return self.types_.add_option(desc->element);
        case FORGE_KIND_RECORD: {
            if (desc->name == nullptr || desc->field_count > 1024
                || (desc->field_count > 0 && desc->fields == nullptr)) {
                return reject("invalid record");
            }
            std::vector<field> fields;
            fields.reserve(desc->field_count);
            for (uint32_t i = 0; i < desc->field_count; ++i) {
                if (desc->fields[i].name == nullptr) {
                    return reject(std::format("record {}: field {} has no name", desc->name, i));
                }
                fields.push_back({desc->fields[i].name, desc->fields[i].type});
            }
            const type_ref t = self.types_.add_record(desc->name, std::move(fields));
            detail::log(self.log_, log_level::debug, "  type {}", desc->name);
            return t;
        }
        default: return reject(std::format("unknown kind {}", desc->kind));
        }
    } catch (const type_error& e) {
        return reject(e.what());
    }
}

int32_t Registry::add_event(void* host, const char* name, const forge_signature* sig)
{
    auto& self = *static_cast<Registry*>(host);
    auto reject = [&](std::string_view why) {
        detail::log(self.log_, log_level::error, "Library {}: cannot declare event '{}': {}", self.current_library_,
                    name != nullptr ? name : "", why);
        return -1;
    };
    if (sig == nullptr || self.sealed_) {
        return reject("invalid call");
    }
    if (name == nullptr || !valid_event_name(name)) {
        return reject("invalid name (segments of [A-Za-z_][A-Za-z0-9_]* joined by dots)");
    }
    if (sig->param_count > 64 || (sig->param_count > 0 && sig->params == nullptr) || sig->result != FORGE_TYPE_VOID
        || (sig->flags & ~uint32_t{FORGE_EVENT_PLUGINS_EMIT}) != 0) {
        return reject("invalid parameters");
    }
    Signature signature;
    signature.params.assign(sig->params, sig->params + sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; ++i) {
        const char* param = sig->param_names != nullptr ? sig->param_names[i] : nullptr;
        signature.names.emplace_back(param != nullptr && valid_identifier(param) ? std::string(param)
                                                                                 : std::format("arg{}", i));
    }
    if (signature.variadic() || !valid_signature(self.types_, signature)) {
        return reject("unsupported argument types");
    }
    // An event's permissions: declared ones, or those of one of the library's services.
    std::vector<std::string> permissions;
    std::vector<uint32_t> permission_ids;
    std::string_view owner;
    const std::string_view n(name);
    for (const Service& svc : self.services_) {
        if (svc.library == self.current_library_ && n.starts_with(svc.name) && n.size() > svc.name.size()
            && n[svc.name.size()] == '.') {
            owner = svc.name;
        }
    }
    if (std::string why = self.use_permissions(*sig, owner, permissions, permission_ids); !why.empty()) {
        return reject(why);
    }
    const bool by_plugins = (sig->flags & FORGE_EVENT_PLUGINS_EMIT) != 0;
    if (const Event* other = self.find_event(name)) {
        // The same event from another library: fine if it carries the same values.
        if (other->signature.params != signature.params || other->permissions != permissions
            || other->plugins_emit != by_plugins) {
            return reject(
                std::format("declared by library {} with other types, permissions or emitters", other->library));
        }
        return 0;
    }
    self.events_list_.push_back({name, std::move(signature), self.current_library_, &self.types_,
                                 std::move(permissions), std::move(permission_ids), by_plugins});
    if (self.declare_to_ != nullptr && !self.declare_to_->declare(self.events_list_.back())) {
        self.events_list_.pop_back();
        return reject("refused by the runtime's events");
    }
    detail::log(self.log_, log_level::debug, "  event {}", name);
    return 0;
}

int32_t Registry::declare_permission(void* host, const char* name, const char* description)
{
    auto& self = *static_cast<Registry*>(host);
    if (name == nullptr || !valid_permission_name(name) || self.sealed_) {
        detail::log(self.log_, log_level::error, "Library {}: cannot declare permission '{}'", self.current_library_,
                    name != nullptr ? name : "");
        return -1;
    }
    if (self.find_permission(name) == nullptr) {
        self.permissions_.push_back({name, description != nullptr ? description : "", self.current_library_});
        detail::log(self.log_, log_level::debug, "  permission {}", name);
    }
    return 0;
}

} // namespace forge
