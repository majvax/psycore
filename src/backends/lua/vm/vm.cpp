// Lua 5.4 compiled into the runtime, as C++, in namespace forge::lua (see lua.hpp).
//
// The same single translation unit as Lua's own onelua.c, with only the core
// and the libraries plugins get: base, coroutine, math, string, table, utf8.
// io, os, package (loadlib), debug and linit are not compiled at all: nothing
// reachable from a plugin can touch files, processes, native modules, or the
// debug hooks that bound a plugin's time.

#include "prelude.hpp" // IWYU pragma: keep (the standard headers, outside the namespace)

#if !defined(__cplusplus)
#error "Lua must be compiled as C++ here: its errors must be C++ exceptions"
#endif

namespace forge::lua {
// NOLINTBEGIN
#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c
#include <luaconf.h>

// Internal symbols stay internal to this file (as in onelua.c); only the C API
// (lua_*, luaL_*, luaopen_*) is visible to the rest of the runtime.
#undef LUAI_FUNC
#undef LUAI_DDEC
#undef LUAI_DDEF
#define LUAI_FUNC static
#define LUAI_DDEC(def) /* empty */
#define LUAI_DDEF static

// The core, in onelua.c's order (not sorted).
// clang-format off
#include <lzio.c>
#include <lctype.c>
#include <lopcodes.c>
#include <lmem.c>
#include <lundump.c>
#include <ldump.c>
#include <lstate.c>
#include <lgc.c>
#include <llex.c>
#include <lcode.c>
#include <lparser.c>
#include <ldebug.c>
#include <lfunc.c>
#include <lobject.c>
#include <ltm.c>
#include <lstring.c>
#include <ltable.c>
#include <ldo.c>
#include <lvm.c>
#include <lapi.c>
// clang-format on

// The auxiliary library, and the safe standard libraries.
#include <lauxlib.c>
#include <lbaselib.c>
#include <lcorolib.c>
#include <lmathlib.c>
// The pattern matcher (string.find, match, gmatch, gsub) runs in C, where no
// count hook fires, and backtracking makes it exponential: on its own,
// string.find(("a"):rep(1e5), ".-.-.-.-b") would run for hours past every
// budget. match(), entered at each backtracking step, starts with
// l_unlikely(ms->matchdepth-- == 0): within lstrlib, l_unlikely also charges
// the call's budget (match_step, in lua/plugin.cpp) wherever a MatchState* ms
// is in scope. Elsewhere `ms` finds the null pointer below, and costs nothing.
void match_step(lua_State* L); // raises when the call's fuel or time is spent
inline constexpr std::nullptr_t ms = nullptr;
inline bool match_probe(std::nullptr_t /*no match state*/, bool x)
{
    return x;
}
template <class M>
bool match_probe(M* state, bool x)
{
    match_step(state->L);
    return x;
}
template <class M>
bool match_probe(const M& /*a MatchState being set up*/, bool x)
{
    return x;
}
#undef l_unlikely
#define l_unlikely(x) luai_unlikely(::forge::lua::match_probe(ms, (x)))
#include <lstrlib.c>
#undef l_unlikely
#define l_unlikely(x) luai_unlikely(x)
#include <ltablib.c>
#include <lutf8lib.c>
// NOLINTEND
} // namespace forge::lua
