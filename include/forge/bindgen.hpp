// Bindings plugin authors build against, generated from the services of a
// registry:
//   - Rust: one module per service, one typed function per method, compiled
//     into the forge-sdk crate as `forge_sdk::services` (point FORGE_BINDINGS
//     at the generated file);
//   - Lua: definitions for lua-language-server (LuaLS): editors complete and
//     type-check service calls. Add the generated file, with
//     sdk/lua/forge.lua, to the workspace's library (Lua.workspace.library).
#pragma once

#include <forge/registry.hpp>

#include <filesystem>
#include <string>

namespace forge {

[[nodiscard]] std::string rust_bindings(const Registry& registry);
[[nodiscard]] std::string lua_definitions(const Registry& registry);

// Write the above to `path`, only if it changed (so that cargo does not
// rebuild plugins for nothing). Throw std::runtime_error.
void write_rust_bindings(const Registry& registry, const std::filesystem::path& path);
void write_lua_definitions(const Registry& registry, const std::filesystem::path& path);

} // namespace forge
