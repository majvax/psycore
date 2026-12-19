// The host's own declarations: an event it sends plugins (FORGE_EVENT: in
// its schema, app.forge.json, which the plugins build against).
#pragma once

#include <forge/service.hpp>

#include <cstdint>

namespace libraries {

// Sent to the plugins, a few times.
FORGE_EVENT inline constexpr forge::event<int32_t> call{"app.call", {"index"}};

} // namespace libraries
