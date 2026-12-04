#pragma once

#include "registry.hpp"

#include <wasmtime.hh>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace forge {

// One loaded WASM plugin with its own store (isolated memory and state).
//
// Every library method is a typed import `<service>` / `<method>(<params>)-><result>`
// (e.g. `logger` / `count()->i64`); wasmtime rejects a plugin whose imports
// don't exist or don't match when it is instantiated.
// Lowering of a method `R name(P...)` to core wasm:
//   params: i32/i64/f64 as is, bool as i32, str as (ptr, len),
//           variadic as (ptr, count) of 16-byte {u32 type; u32 pad; u64 bits},
//           then an i32 out pointer if R is not void
//   result: i64, 0 on success, else (ptr << 32 | len) of an error message
//   out:    i32/bool 4 bytes, i64/f64 8 bytes, str {u32 ptr; u32 len}
// Strings handed to the plugin are allocated with its `forge_alloc(len) -> ptr`.
//
// Other imports: forge.error(ptr, len) to report why a hook failed.
// Exports called by the host (all optional): forge_on_load, forge_on_call,
// forge_on_unload, each `() -> i32` returning 0 on success.
class Plugin {
public:
    Plugin(wasmtime::Engine& engine, const Registry& registry, const std::filesystem::path& path);
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    const std::string& name() const { return name_; }

    // Calls an exported lifecycle hook; throws on trap or failure.
    void invoke(std::string_view hook);

private:
    std::string name_;
    wasmtime::Store store_;
    std::optional<wasmtime::Instance> instance_;
    std::string error_;
};

class PluginHost {
public:
    explicit PluginHost(const Registry& registry) : registry_(registry) {}

    // Loads every .wasm in `dir`; a plugin that fails to load is reported and skipped.
    void load_directory(const std::filesystem::path& dir);

    // Calls `hook` on every plugin; failures are reported, not fatal.
    void broadcast(std::string_view hook);

private:
    wasmtime::Engine engine_;
    const Registry& registry_;
    std::vector<std::unique_ptr<Plugin>> plugins_;
};

} // namespace forge
