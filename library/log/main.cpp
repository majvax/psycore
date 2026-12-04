
#include <forgelibsdk.hpp>

#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include <fmt/format.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

// -----------------------------------------------------------------------------
// forge::value formatter
// -----------------------------------------------------------------------------

template <> struct fmt::formatter<forge::value> {
  constexpr auto parse(fmt::format_parse_context &ctx) { return ctx.begin(); }

  template <typename FormatContext>
  auto format(const forge::value &v, FormatContext &ctx) const {
    return std::visit(
        [&](const auto &x) { return fmt::format_to(ctx.out(), "{}", x); }, v);
  }
};

// -----------------------------------------------------------------------------
// forge::args formatter
// -----------------------------------------------------------------------------

template <> struct fmt::formatter<forge::args> {
  constexpr auto parse(fmt::format_parse_context &ctx) { return ctx.begin(); }

  template <typename FormatContext>
  auto format(const forge::args &args, FormatContext &ctx) const {
    auto out = ctx.out();

    for (const auto &v : args)
      out = fmt::format_to(out, "{}", v);

    return out;
  }
};

// -----------------------------------------------------------------------------
// Logger service
// -----------------------------------------------------------------------------

struct FORGE_SERVICE logger_t {
  logger_t()
      : logger_(std::make_shared<spdlog::logger>(
            "forge", std::make_shared<spdlog::sinks::stdout_sink_mt>())) {
    logger_->set_level(spdlog::level::info);
    logger_->set_pattern("%v");
  }

  // Variadic:
  // logger::log(("a", 1, 2.5, true))
  // -> [log][caller] a12.5true
  void log(const forge::args &args) {
    logger_->info("[{}][{}] {}", prefix_, args.caller(), args);

    ++lines_;
  }

  void set_prefix(std::string_view prefix) { prefix_ = prefix; }

  std::string prefix() const { return prefix_; }

  int64_t count() const { return lines_; }

private:
  std::shared_ptr<spdlog::logger> logger_;
  std::string prefix_ = "log";
  int64_t lines_ = 0;
};

FORGE_LIBRARY()
