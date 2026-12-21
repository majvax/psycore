// Internal: the Lua 5.4 C API, as compiled into the runtime (see vm.cpp).
//
// Lua is compiled as C++ inside namespace forge::lua, so that
//   - its errors are C++ exceptions: a Lua error unwinding through the
//     runtime's C++ frames runs their destructors (with longjmp it would not);
//   - its symbols are forge's own: no clash with a Lua the application links.
#pragma once

#include "prelude.hpp" // IWYU pragma: keep

namespace forge::lua {
// NOLINTBEGIN
// clang-format off: lua.h first, as Lua's own sources do
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
// clang-format on
// NOLINTEND

// Charges the current call's budget for a step of the pattern matcher; raises
// when it is spent. Defined by the runtime (lua/plugin.cpp), called by Lua's
// string library (vm.cpp).
void match_step(lua_State* L);
} // namespace forge::lua
