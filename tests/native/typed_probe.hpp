// A service both tests/native/native_test.cpp (which binds it) and the probe
// plugin (which calls it, host::call<^^...>) include.
#pragma once

#include <forge/service.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace native_typed {

struct point {
    int32_t x = 0;
    int32_t y = 0;
};

class[[= forge::name("typed")]] FORGE_SERVICE typed_probe {
public:
    int64_t add(int64_t a, int64_t b) { return a + b; }
    std::string echo(std::string_view text) { return std::string(text) + "?"; }
    int32_t count(const forge::args& a) { return static_cast<int32_t>(a.size()); }
    point sum(const std::vector<point>& points)
    {
        point t;
        for (const point& p : points) {
            t.x += p.x;
            t.y += p.y;
        }
        return t;
    }
    [[= forge::name("half_of")]] double half(double x) { return x / 2; }
};

} // namespace native_typed
