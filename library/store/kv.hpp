#pragma once

#include <forgelibsdk.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

// Key/value store shared by every plugin.
struct [[=forge::service]] kv_t
{
    void set(std::string_view key, std::string_view value);
    std::string get(std::string_view key) const; // fails if the key is missing
    bool has(std::string_view key) const;
    bool erase(std::string_view key);
    int64_t size() const;

private:
    std::map<std::string, std::string, std::less<>> entries_;
};
