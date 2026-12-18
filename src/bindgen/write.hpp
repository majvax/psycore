// Internal: writing generated bindings to disk.
#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace forge::detail {

// Writes `code` to `path`, only if it changed (so that builds depending on it
// do not run again for nothing). Throws std::runtime_error.
void write_if_changed(const std::string& code, const std::filesystem::path& path);

// "`a`, `b`": permission names in generated documentation.
inline std::string join(std::span<const std::string> names)
{
    std::string out;
    for (const std::string& n : names) {
        out += (out.empty() ? "`" : ", `") + n + "`";
    }
    return out;
}

} // namespace forge::detail
