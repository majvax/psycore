// Internal: the native backend: plugins that are shared libraries
// (forge/native.h, docs/native.md). Not sandboxed: Config::native_plugins
// turns it on, and the runtime loads only trusted packages through it.
//
// A plugin's bytes (what the runtime read and verified) are loaded from a
// private copy, never from the package's file: what runs is what was
// verified. The copy is a file in a new directory only this user can read,
// removed once loaded (on Windows, once unloaded).
#pragma once

#include <forge/backend.hpp>

#include <memory>

namespace forge::detail {

// .so / .dll / .dylib files.
[[nodiscard]] std::unique_ptr<backend> make_native_backend();

} // namespace forge::detail
