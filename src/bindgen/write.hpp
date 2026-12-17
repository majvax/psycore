// Internal: writing generated bindings to disk.
#pragma once

#include <filesystem>
#include <string>

namespace forge::detail {

// Writes `code` to `path`, only if it changed (so that builds depending on it
// do not run again for nothing). Throws std::runtime_error.
void write_if_changed(const std::string& code, const std::filesystem::path& path);

} // namespace forge::detail
