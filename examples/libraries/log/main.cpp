// The "log" library: a logger service built on spdlog, found by C++26
// reflection (FORGE_SERVICE) and exported by FORGE_LIBRARY().

#include <forge/service.hpp>

#include <fmt/format.h>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

template <>
struct fmt::formatter<forge::value> : fmt::formatter<std::string_view> {
    auto format(const forge::value& v, fmt::format_context& ctx) const
    {
        return std::visit([&](const auto& x) { return fmt::format_to(ctx.out(), "{}", x); }, v);
    }
};

template <>
struct fmt::formatter<forge::args> : fmt::formatter<std::string_view> {
    auto format(const forge::args& args, fmt::format_context& ctx) const
    {
        auto out = ctx.out();
        for (const auto& v : args) {
            out = fmt::format_to(out, "{}", v);
        }
        return out;
    }
};

struct FORGE_SERVICE logger_t {
    logger_t() : logger_(std::make_shared<spdlog::logger>("forge", std::make_shared<spdlog::sinks::stdout_sink_mt>()))
    {
        logger_->set_level(spdlog::level::info);
        logger_->set_pattern("%v");
    }

    // Variadic: logger::log(("a", 1, 2.5, true)) -> [log][caller] a12.5true
    void log(const forge::args& args)
    {
        logger_->info("[{}][{}] {}", prefix_, args.caller(), args);
        ++lines_;
    }

    void set_prefix(std::string_view prefix) { prefix_ = prefix; }

    [[nodiscard]] std::string prefix() const { return prefix_; }

    FORGE_ANY_THREAD [[nodiscard]] int64_t count() const { return lines_; }

private:
    std::shared_ptr<spdlog::logger> logger_;
    std::string prefix_ = "log";
    std::atomic<int64_t> lines_{0}; // count() is called from plugin workers too
};

FORGE_LIBRARY()
