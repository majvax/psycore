#include <forge/log.hpp>

#include <cstdio>
#include <mutex>
#include <string>

namespace forge {

std::string_view to_string(log_level level)
{
    switch (level) {
    case log_level::trace: return "trace";
    case log_level::debug: return "debug";
    case log_level::info: return "info";
    case log_level::warn: return "warning";
    case log_level::error: return "error";
    case log_level::off: return "off";
    }
    return "?";
}

log_sink stderr_sink(log_level min)
{
    return [min](log_level level, std::string_view message) {
        if (level < min || level == log_level::off) {
            return;
        }
        static std::mutex mutex; // whole lines, from worker threads too
        const std::scoped_lock lock(mutex);
        const std::string_view name = to_string(level);
        (void)std::fprintf(stderr, "[forge] %.*s: %.*s\n", static_cast<int>(name.size()), name.data(),
                           static_cast<int>(message.size()), message.data());
    };
}

} // namespace forge
