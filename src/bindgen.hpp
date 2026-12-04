#pragma once

#include "registry.hpp"

#include <string>

namespace forge {

// Rust source declaring one module per service with one typed function per
// method, compiled into the forge-sdk crate as `forge_sdk::services`.
std::string rust_bindings(const Registry& registry);

} // namespace forge
