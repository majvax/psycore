#pragma once

#include <forgelibsdk.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

// Named counters shared by every plugin.
struct [[=forge::service]] counter_t
{
    int64_t increment(std::string_view name, int64_t by); // returns the new value
    int64_t value(std::string_view name) const;           // 0 if never incremented
    void reset(std::string_view name);

private:
    std::map<std::string, int64_t, std::less<>> counters_;
};
