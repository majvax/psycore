// Internal: names the Lua side of forge treats specially, shared by the Lua
// plugin runtime and the Lua definitions (forge/describe.hpp).
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace forge::detail {

// Lua's reserved words: not usable as plain identifiers (`end.x` does not parse).
inline bool lua_keyword(std::string_view name)
{
    static constexpr std::array<std::string_view, 22> keywords{
        "and", "break", "do",  "else", "elseif", "end",    "false",  "for",  "function", "goto",  "if",
        "in",  "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until", "while"};
    return std::ranges::find(keywords, name) != keywords.end();
}

} // namespace forge::detail
