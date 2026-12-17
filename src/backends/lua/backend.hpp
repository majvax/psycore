// Internal: the Lua backend: sandboxed Lua plugins (see docs/lua.md for what
// plugins see). Its plugins are in plugin.cpp, Lua itself in vm/.
//
// A Lua plugin is one chunk of Lua 5.4 source (text only, never bytecode),
// run in its own lua_State. The chunk returns a table of hooks:
//
//     local scores = require "scores"           -- a service (also a global)
//     local plugin = {}
//     function plugin.on_load() forge.subscribe("app.tick") end
//     function plugin.on_event(name, ...) ... end       -- result: handled
//     function plugin.worker(job, input) return output end   -- on a worker
//     return plugin
//
// The sandbox:
//   - libraries: base (no dofile/loadfile; load takes text only), coroutine,
//     math (deterministic random), string (no dump), table, utf8. io, os,
//     package and debug are not even compiled in (see vm/vm.cpp);
//   - capabilities: the services Config::allow_service grants it, and the
//     `forge` module (events, workers, logging);
//   - limits: its own allocator bounded by Limits::max_memory_bytes; a count
//     hook enforcing Limits::fuel_per_call (VM instructions) and
//     Limits::call_timeout, which a plugin cannot catch with pcall: once a
//     budget is spent every instruction raises again until control is back
//     in the host;
//   - workers get their own state, made on the worker thread by running the
//     chunk again; there only any-thread methods can be called.
#pragma once

#include <forge/backend.hpp>

#include <memory>

namespace forge::detail {

// .lua files: a plugin runs its source's top level when it loads.
[[nodiscard]] std::unique_ptr<backend> make_lua_backend();

} // namespace forge::detail
