// Internal: formatting messages for a forge::log_sink.
#pragma once

#include <forge/log.hpp>

#include <format>
#include <utility>

namespace forge::detail {

template <class... A>
void log(const log_sink& sink, log_level level, std::format_string<A...> fmt, A&&... args)
{
    if (sink) {
        sink(level, std::format(fmt, std::forward<A>(args)...));
    }
}

} // namespace forge::detail
