#pragma once

#include <forge/service.hpp>

#include <cstdint>
#include <string>
#include <string_view>

// A namespace is a service too: its functions are its methods, with no object
// behind them. Pure functions, so callable from plugin workers.
namespace FORGE_SERVICE FORGE_ANY_THREAD text {

std::string upper(std::string_view s);
std::string repeat(std::string_view s, int32_t times); // fails if times < 0
int64_t words(std::string_view s);

} // namespace FORGE_SERVICE FORGE_ANY_THREAD text
