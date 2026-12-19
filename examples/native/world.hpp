// The world's services and events: what native plugins call and handle.
#pragma once

#include <forge/service.hpp>

#include <cmath>
#include <cstdint>
#include <format>
#include <print>
#include <string>
#include <string_view>

namespace world {

struct state {
    int64_t frame = 0;
    int64_t sparks = 0; // drawn by plugins
};

// Where plugins draw (prints, here).
class[[= forge::name("canvas")]] FORGE_SERVICE canvas_service {
public:
    explicit canvas_service(state& s) : s_(s) { }

    void spark(double x, double y)
    {
        ++s_.sparks;
        if (s_.sparks % 640 == 0) { // every 10 frames of 64 particles
            std::println("  [canvas] spark #{} at ({:.2f}, {:.2f})", s_.sparks, x, y);
        }
    }
    void text(std::string_view line) { std::println("  [canvas] {}", line); }
    [[nodiscard]] int64_t frame() const { return s_.frame; }

private:
    state& s_;
};

// Pure functions, safe from any thread: plugins' tasks may call them.
namespace FORGE_SERVICE FORGE_ANY_THREAD noise {
inline double at(int64_t seed)
{
    const uint64_t x = static_cast<uint64_t>(seed) * 0x9E3779B97F4A7C15ULL;
    return static_cast<double>((x >> 11U) & 0xFFFFU) / 65535.0;
}
} // namespace FORGE_SERVICEFORGE_ANY_THREAD noise

FORGE_EVENT inline constexpr forge::event<double> frame{"app.frame", {"dt"}};
inline constexpr forge::event<int64_t> burst{"particles.burst", {"count"}};

} // namespace world
