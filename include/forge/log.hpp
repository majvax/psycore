// Where the host's diagnostics go. Forge never writes to stdout/stderr on its
// own: give it a sink (spdlog, your UI's console...) or use stderr_sink().
#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

namespace forge {

enum class log_level : uint8_t {
    trace,
    debug,
    info,
    warn,
    error,
    off,
};

// Receives every message at `level` or above the sink's own filter. Called from
// the thread that produced the message (worker threads included).
using log_sink = std::function<void(log_level level, std::string_view message)>;

[[nodiscard]] std::string_view to_string(log_level level);

// Writes "[forge] <level>: <message>" lines to stderr, for messages at `min` or above.
[[nodiscard]] log_sink stderr_sink(log_level min = log_level::info);

} // namespace forge
