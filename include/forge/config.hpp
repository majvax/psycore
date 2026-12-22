// Runtime configuration: sandbox limits, threading, caching and permissions.
//
// The defaults are meant for untrusted plugins: bounded memory and stack,
// no compiled-code cache, every call interruptible. Loosen them for trusted
// code if you need to.
#pragma once

#include <forge/grants.hpp>
#include <forge/log.hpp>
#include <forge/policy.hpp>
#include <forge/signing.hpp>
#include <forge/version.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace forge {

// Per-plugin resource limits, applied to every instance (main and workers).
struct Limits {
    // Linear memory a plugin instance may grow to. memory.grow fails beyond it.
    uint64_t max_memory_bytes = uint64_t{64} << 20;
    // Elements in its tables (function pointers).
    uint32_t max_table_elements = uint32_t{16} * 1024;
    // Native stack its wasm code may use; deeper recursion traps.
    size_t max_stack_bytes = size_t{512} * 1024;
    // Deterministic budget per call into a plugin (instructions, roughly). A
    // call that runs out traps; the plugin keeps working for the next call.
    // nullopt: no fuel accounting (slightly faster code).
    std::optional<uint64_t> fuel_per_call;
    // Wall-clock budget per call into a plugin: a call that runs longer is
    // interrupted (it traps). Needs one ticker thread. nullopt: no timeout.
    std::optional<std::chrono::milliseconds> call_timeout = std::chrono::seconds(5);
    // Largest .wasm file accepted.
    size_t max_module_bytes = size_t{64} << 20;
    // Largest package archive accepted, and most bytes it may unpack to.
    size_t max_archive_bytes = size_t{128} << 20;
    // Most values a plugin may pass to a variadic method or emit in an event.
    uint32_t max_variadic_args = 1024;
    // Longest string (or encoded structured value) a plugin may hand to the
    // host: a method argument, an error, an event name...
    uint32_t max_string_bytes = uint32_t{16} << 20;
    // Deepest nesting of lists, options and records in a structured value a
    // plugin hands to the host (docs/encoding.md).
    uint32_t max_value_depth = 32;
};

struct Config {
    Limits limits;

    // Worker threads for plugins' background jobs (forge spawn). 0: no workers
    // (spawn fails); nullopt: one per core minus one, between 1 and 8. They are
    // started when a plugin first spawns.
    std::optional<unsigned> worker_threads;

    // Directory where compiled plugin code is cached, so that later runs skip
    // compilation. Empty: no cache.
    //
    // SECURITY: cached files are native code loaded without verification. Only
    // enable this with a directory that untrusted users and plugins cannot write.
    std::filesystem::path code_cache;

    // The version of your application's API, as plugins see it: a semantic
    // version ("2.1.0") that packages' [compatibility] api ranges are checked
    // against. Empty: a package that states a range is incompatible.
    std::string api_version;

    // The extension of packages that are one file (forge/archive.hpp,
    // docs/packages.md), yours if you like (".myapp"). Empty: none load.
    std::string archive_extension = ".forgepkg";

    // Loading bare plugin files (a .wasm, a .lua) without a package around
    // them, as local.<file stem>: for development and modding. They have no
    // manifest, so nothing to check them against: every service, every
    // permission. Off: load_plugin(file) refuses them, load_plugins skips
    // them.
    //
    // It also loads packages that are not signed (docs/signing.md), and
    // shared libraries that are not, when require_signed_libraries is on.
    bool development_mode = false;

    // The keys whose signatures this host trusts (forge/signing.hpp): for
    // packages (trust_scope::plugins) and for shared libraries of services
    // (trust_scope::libraries). Empty: no signature is trusted, so only
    // development mode loads packages.
    TrustStore trust;

    // Registry::load_library (through this runtime's registry) loads only
    // libraries signed by a key `trust` has for libraries: <file>.sig, made
    // by forge-sign sign-file. In development mode an unsigned one is
    // loaded too, with a warning. On by default when this build verifies
    // signatures (FORGE_SIGNING).
    //
    // SECURITY: the file is verified, then loaded by its path: someone who
    // can write the directory between the two can swap it. Load libraries
    // from a directory only your installer can write.
    bool require_signed_libraries = FORGE_SIGNING != 0;

    // The host's decisions about plugins (forge/policy.hpp).
    Policy policy;

    // Where decisions about plugins' permissions persist (forge/grants.hpp):
    // file_grant_store(path), or your own. Null: in memory, for this runtime.
    std::shared_ptr<GrantStore> grants;

    // Native plugins (docs/native.md): shared libraries, run in the host's
    // process with its rights, not sandboxed. Their service calls go through
    // the kernel's checks, but nothing confines the rest of their code, and
    // no limit on their memory or time is enforced. On: the runtime comes
    // with the native backend (if this build has it, FORGE_BACKEND_NATIVE),
    // which loads only packages signed by a key `trust` has for plugins,
    // unless Policy::on_verify accepts others; never bare files.
    bool native_plugins = false;

    // Lua plugins (docs/lua.md).
    struct lua_options {
        // Reading a global the plugin never declared raises an error, and
        // only the chunk's top level declares new globals (`x = nil` too):
        // a misspelled name is an error, not a nil.
        bool strict_globals = true;
    } lua;

    // Diagnostics. Null: warnings and errors go to stderr.
    log_sink log;
};

} // namespace forge
