// Internal: names the Lua side of forge treats specially, shared by the Lua
// plugin runtime (plugin.cpp) and the Lua definitions (bindgen/lua.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace forge::detail {

// Standard globals and modules of a plugin's Lua state, and `forge`: a
// service with one of these names does not replace it. It is reachable as
// forge.services.<name> only.
inline bool lua_reserved_global(std::string_view name)
{
    static constexpr std::array<std::string_view, 30> names{
        "_G",       "_VERSION", "assert", "collectgarbage", "coroutine", "error",        "forge",  "getmetatable",
        "ipairs",   "load",     "math",   "next",           "pairs",     "pcall",        "print",  "rawequal",
        "rawget",   "rawlen",   "rawset", "require",        "select",    "setmetatable", "string", "table",
        "tonumber", "tostring", "type",   "utf8",           "warn",      "xpcall"};
    return std::ranges::find(names, name) != names.end();
}

// Lua's reserved words: not usable as plain identifiers (`end.x` does not parse).
inline bool lua_keyword(std::string_view name)
{
    static constexpr std::array<std::string_view, 22> keywords{
        "and", "break", "do",  "else", "elseif", "end",    "false",  "for",  "function", "goto",  "if",
        "in",  "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until", "while"};
    return std::ranges::find(keywords, name) != keywords.end();
}

} // namespace forge::detail
