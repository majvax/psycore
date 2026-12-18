// Internal: the Lua backend: sandboxed Lua plugins (see docs/lua.md for what
// plugins see). Its plugins are in plugin.cpp, Lua itself in vm/.
//
// A Lua plugin is one chunk of Lua 5.4 source (text only, never bytecode),
// run in its own lua_State. The chunk returns a table of hooks:
//
//     local scores <const> = forge.service.scores   -- a service
//     local plugin = { tasks = {} }
//     function plugin.tasks.work(...) return ... end     -- on a worker
//     function plugin.on_load()
//         forge.events.on("app.tick", function(dt) ... end)  -- result: handled
//         forge.tasks.spawn("work", 1, "a"):then_(function(ok, ...) end)
//     end
//     return plugin
//
// The sandbox:
//   - libraries: base (no dofile/loadfile; load takes text only), coroutine,
//     math (deterministic random), string (no dump), table, utf8. io, os,
//     package and debug are not even compiled in (see vm/vm.cpp);
//   - capabilities: the services its manifest lists (the methods whose
//     permissions it lists), in forge.service only, and the `forge` module (declared events, tasks,
//     logging); these tables are read-only proxies that raise on unknown
//     names, and globals are strict unless Config::lua.strict_globals is off;
//   - limits: its own allocator bounded by Limits::max_memory_bytes; a count
//     hook enforcing Limits::fuel_per_call (VM instructions) and
//     Limits::call_timeout, which a plugin cannot catch with pcall: once a
//     budget is spent every instruction raises again until control is back
//     in the host;
//   - tasks run in a worker's own state, made on the worker thread by running
//     the chunk again; there only any-thread methods can be called. Their
//     arguments and results are copied between states (a tagged encoding of
//     Lua values).
#pragma once

#include <forge/backend.hpp>

#include <memory>

namespace forge::detail {

// .lua files: a plugin runs its source's top level when it loads.
[[nodiscard]] std::unique_ptr<backend> make_lua_backend();

} // namespace forge::detail
