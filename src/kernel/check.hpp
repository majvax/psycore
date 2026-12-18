// Internal: the checks every value a plugin (or a library) hands over goes
// through, whatever its way in: a service call's arguments (invoke), an
// event's (Events).
#pragma once

#include <forge/abi.h>
#include <forge/config.hpp>
#include <forge/types.hpp>

#include <span>
#include <string>
#include <string_view>

namespace forge::detail {

// Whether a value of type `t` crosses encoded (FORGE_TYPE_ENCODED).
[[nodiscard]] inline bool encoded(type_ref t)
{
    return t == bytes_type || t >= first_structured;
}

// A value's type, in messages.
[[nodiscard]] std::string_view value_type_name(uint8_t type);

// Why `args` are not values of `params` (named `names`) under `limits`, or ""
// if they are: their number, types, string sizes, and encoded values
// validated against `types`.
[[nodiscard]] std::string check_values(const Limits& limits, const type_table* types, std::span<const type_ref> params,
                                       std::span<const std::string> names, std::span<const forge_value> args);

} // namespace forge::detail
