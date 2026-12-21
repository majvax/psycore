// The services plugins can call, and the libraries that provide them.
//
// A library is a set of services registered by one init function. It can be:
//   - a namespace of your application: registry.add_library<^^world>(state);
//                                      (its FORGE_SERVICE, FORGE_EVENT, FORGE_PERMISSION)
//   - linked into your application:   registry.add_library("app", register_app);
//   - a shared object loaded at run time (if built with FORGE_SHARED_LIBRARIES):
//                                     registry.load_library("libs/store.so");
// Either way plugins see the same thing: typed imports `<service>.<method>`.
//
// Register every service before loading the first plugin: the registry is
// sealed then (plugins are linked against it), and adding more throws.
#pragma once

#include <forge/abi.h>
#include <forge/log.hpp>
#include <forge/service.hpp>
#include <forge/types.hpp>

#include <concepts>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

struct Signature {
    std::vector<type_ref> params; // scalars, FORGE_TYPE_ARGS alone, or the registry's types
    std::vector<std::string> names;
    type_ref result = FORGE_TYPE_VOID;

    [[nodiscard]] bool variadic() const { return params.size() == 1 && params[0] == FORGE_TYPE_ARGS; }
};

struct Method {
    std::string name;
    Signature signature;
    forge_method_fn fn = nullptr;
    uint32_t flags = 0; // FORGE_METHOD_*
    // Wasm import name carrying the full signature, e.g. "count()->i64" or
    // "save(list<point>)", so wasmtime rejects mismatches that lower to the
    // same core wasm type. Set by the registry.
    std::string import;
    // The registry's types, which the signature's structured types refer to.
    const type_table* types = nullptr;
    // The permissions a plugin needs to call it (all of them): their names,
    // and their indices in Registry::permissions(), sorted.
    std::vector<std::string> permissions;
    std::vector<uint32_t> permission_ids;

    [[nodiscard]] bool any_thread() const { return (flags & FORGE_METHOD_ANY_THREAD) != 0; }
    [[nodiscard]] bool worker_only() const { return (flags & FORGE_METHOD_WORKER_ONLY) != 0; }
    [[nodiscard]] const std::string& import_name() const { return import; }
};

struct Service {
    std::string name;
    std::string library; // the library that registered it
    std::unique_ptr<void, void (*)(void*)> instance{nullptr, nullptr};
    std::vector<Method> methods;
};

// A declared event: its name and the types of its arguments (the signature's
// params and names; its result is void).
struct Event {
    std::string name;
    Signature signature;
    std::string library; // the first library that declared it
    // The registry's types, which the signature's structured types refer to.
    const type_table* types = nullptr;
    // The permissions a plugin needs to get it (all of them), as Method's.
    std::vector<std::string> permissions;
    std::vector<uint32_t> permission_ids;
    // Whether plugins may emit it: a plugin's own event, or one of the
    // host's declared with forge::plugins_emit (FORGE_EVENT_PLUGINS_EMIT).
    bool plugins_emit = false;
};

// A permission plugins may be granted: "networking" (declared by the host or
// a library), "user.write" (one of service user's own, declared by its
// methods using it).
struct Permission {
    std::string name;
    std::string description; // what it gives, for the user; may be empty
    std::string library; // the library that declared it ("" for the host)
};

// Event names: segments of [A-Za-z_][A-Za-z0-9_]* joined by dots ("app.tick"),
// at most 128 bytes.
[[nodiscard]] bool valid_event_name(std::string_view name);

class Events;

// A library or service could not be registered.
class registry_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TrustStore;

class Registry {
public:
    // `events`: what libraries call plugins back with (forge::Events::abi());
    // null: events go nowhere (e.g. a bindings generator). `log`: progress,
    // libraries at info, services and methods at debug.
    explicit Registry(const forge_events* events = nullptr, log_sink log = {});
    // The same, declaring the libraries' events to `events` too (what a
    // runtime does): they can be sent and subscribed to from then on.
    explicit Registry(Events& events, log_sink log = {});
    ~Registry();
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    // Registers the services of a library linked into the application. `init`
    // is `void(forge::registrar&)` (or a C forge_library_init_fn). If it fails
    // (throws), whatever it registered is removed and registry_error thrown,
    // with the exception's message.
    template <class F>
        requires std::invocable<F&, registrar&>
    void add_library(std::string_view name, F&& init)
    {
        std::string why;
        add_library_impl(
            name,
            [&](const forge_registrar* r) -> int32_t {
                try {
                    registrar reg(r);
                    init(reg);
                    return 0;
                } catch (const std::exception& e) {
                    why = e.what();
                } catch (...) {
                    why = "an exception";
                }
                return 1;
            },
            &why);
    }
    void add_library(std::string_view name, forge_library_init_fn init);

#if FORGE_HAS_REFLECTION // (0 only for editors: FORGE_TOOLING_ONLY)
    // Registers library `Library` (^^ns, a namespace), named by its
    // forge::library annotation or after the namespace: every FORGE_SERVICE,
    // FORGE_EVENT and FORGE_PERMISSION in it (forge::bind_library). Its
    // classes are made from `args` (lvalues: a service taking a state& refers
    // to yours).
    //
    //     namespace [[= forge::library("world")]] world { class FORGE_SERVICE canvas { ... }; ... }
    //     registry.add_library<^^world>(state);
    template <std::meta::info Library, class... A>
    void add_library(A&... args)
    {
        add_library(detail::library_name(Library), [&](registrar& r) { bind_library<Library>(r, args...); });
    }
#endif

    // Loads a shared library and registers its services (its name is the
    // file's stem). Its dependencies are searched next to it, never in the
    // current directory or PATH. Throws registry_error; also when this build
    // has no shared library support (see supports_shared_libraries()).
    void load_library(const std::filesystem::path& path);
    // Loads every shared library in `dir`, in name order.
    void load_directory(const std::filesystem::path& dir);

    // From now on, load_library loads only libraries signed (<file>.sig) by a
    // key `trust` has for libraries; `allow_unsigned`: one without a .sig
    // too, with a warning (an invalid or untrusted signature is refused).
    // A Runtime's registry does this when Config::require_signed_libraries
    // is on (docs/signing.md). Off by default for a Registry of its own.
    void require_signed_libraries(TrustStore trust, bool allow_unsigned = false);

    [[nodiscard]] static bool supports_shared_libraries();
    // ".dll", ".so" or ".dylib".
    [[nodiscard]] static std::string_view shared_library_extension();

    [[nodiscard]] const std::vector<Service>& services() const { return services_; }
    [[nodiscard]] const Service* find(std::string_view service) const;
    // The structured types (records, lists, options) of the services' methods.
    [[nodiscard]] const type_table& types() const { return types_; }
    // The declared events, in declaration order.
    [[nodiscard]] const std::deque<Event>& events() const { return events_list_; }
    [[nodiscard]] const Event* find_event(std::string_view name) const;

    // Declares permission `name` ([a-z0-9_] segments joined by dots, at most
    // 128 bytes), giving what it is for. Declaring it again changes nothing.
    // Before the registry is sealed; throws registry_error.
    void declare_permission(std::string_view name, std::string_view description);
    // The declared permissions, in declaration order: a permission's index
    // here is its id (Method::permission_ids).
    [[nodiscard]] const std::deque<Permission>& permissions() const { return permissions_; }
    [[nodiscard]] const Permission* find_permission(std::string_view name) const;
    // Its index in permissions(), or -1.
    [[nodiscard]] int32_t permission_id(std::string_view name) const;

    // No more libraries: plugins are being linked against these services.
    void seal() { sealed_ = true; }
    [[nodiscard]] bool sealed() const { return sealed_; }

private:
    class library_handle;

    // `why`: the init's own error, for the message, if it has one.
    void add_library_impl(std::string_view name, const std::function<int32_t(const forge_registrar*)>& init,
                          const std::string* why = nullptr);
    void check_open(std::string_view what) const;

    static int32_t add_service(void* host, const char* name, void* instance, void (*destroy)(void*));
    static int32_t add_method(void* host, int32_t service, const char* name, const forge_signature* signature,
                              forge_method_fn fn);
    static uint32_t add_type(void* host, const forge_type_desc* desc);
    static int32_t add_event(void* host, const char* name, const forge_signature* signature);
    static int32_t declare_permission(void* host, const char* name, const char* description);
    // The ids of `sig`'s permissions, in `names` too (sorted): each declared,
    // or one of service `owner`'s own (declared now); an error message if not.
    std::string use_permissions(const forge_signature& sig, std::string_view owner, std::vector<std::string>& names,
                                std::vector<uint32_t>& ids);

    const forge_events* events_;
    Events* declare_to_ = nullptr;
    log_sink log_;
    bool sealed_ = false;
    std::string current_library_;
    std::shared_ptr<const TrustStore> library_trust_; // null: libraries are not checked
    bool allow_unsigned_libraries_ = false;
    // Declared first: destroyed last, after the service instances they own.
    std::vector<std::unique_ptr<library_handle>> libraries_;
    std::vector<Service> services_;
    type_table types_;
    std::deque<Event> events_list_; // stable addresses: Events points to them
    std::deque<Permission> permissions_;
};

} // namespace forge
