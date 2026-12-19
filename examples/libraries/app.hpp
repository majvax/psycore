// The host's own declarations: library "app", an event it sends plugins
// (FORGE_EVENT: in its schema, app.forge.json, which the plugins build
// against; registered by add_library<^^libraries>).
#pragma once

#include <forge/service.hpp>

#include <cstdint>

namespace[[= forge::library("app")]] libraries {

// Sent to the plugins, a few times.
FORGE_EVENT inline constexpr forge::event<int32_t> call{"app.call", {"index"}};

} // namespace libraries
