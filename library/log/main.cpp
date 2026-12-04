#include <forgelibsdk.hpp>

#include <cstdint>
#include <print>
#include <string>
#include <string_view>

struct [[=forge::service]] logger_t
{
    // Variadic: logger::log(("a", 1, 2.5, true)) -> "a12.5true"
    void log(const forge::args& args)
    {
        std::string line;
        for (const auto& v : args) {
            line += forge::to_string(v);
        }
        std::println("[{}][{}] {}", prefix_, args.caller(), line);
        ++lines_;
    }

    void set_prefix(std::string_view prefix) { prefix_ = prefix; }
    std::string prefix() const { return prefix_; }
    int64_t count() const { return lines_; }

private:
    std::string prefix_ = "log";
    int64_t lines_ = 0;
};

FORGE_LIBRARY()
