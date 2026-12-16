// Typed Rust bindings for the services of a registry: one module per service,
// one function per method, compiled into the forge-sdk crate as
// `forge_sdk::services` (point FORGE_BINDINGS at the generated file).
#pragma once

#include <forge/registry.hpp>

#include <filesystem>
#include <string>

namespace forge {

[[nodiscard]] std::string rust_bindings(const Registry& registry);

// Writes rust_bindings(registry) to `path`, only if it changed (so cargo does
// not rebuild plugins for nothing). Throws std::runtime_error.
void write_rust_bindings(const Registry& registry, const std::filesystem::path& path);

} // namespace forge
