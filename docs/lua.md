# Lua plugins

Besides WebAssembly, the runtime loads plugins written in Lua 5.4: a `.lua`
file, no build step. They call the same services, receive the same events,
spawn the same workers and live under the same `forge::Limits` as wasm plugins.
Each plugin gets a Lua state of its own. [examples/lua](../examples/lua) is a
complete host with Lua plugins: state, services, events, workers, custom hooks,
errors, and a plugin that misbehaves on purpose.

```lua
-- plugins/announcer.lua
local console = require "console"   -- a service: also the global `console`

local plugin = {}

function plugin.on_load()
    forge.subscribe("app.player_joined")
end

function plugin.on_event(name, player)
    if name == "app.player_joined" then
        console.print("welcome ", player)
        forge.spawn("shout", player)            -- runs plugin.worker on a worker thread
    elseif name == "forge.worker" then
        local task, job, ok, output = ...
        if ok then forge.emit("announcer.shouted", output) end
    end
end

function plugin.worker(job, input)              -- in a separate Lua state
    return text.upper(input)                    -- any_thread services only
end

return plugin
```

```cpp
runtime.load_plugins("plugins");               // *.wasm and *.lua
runtime.load_plugin("plugins/announcer.lua");  // one file
runtime.load_plugin("lua", "inline", source);  // from memory
runtime.supports("lua");                       // false if built with FORGE_BACKEND_LUA=OFF
```

Lua is compiled into the runtime (`FORGE_BACKEND_LUA`, on by default; the sources are
fetched at configure time). It is built as C++ inside `namespace forge::lua`,
so it never clashes with a Lua your application links itself.

## A plugin

The file is run once when the plugin loads. It **returns a table of hooks**,
all optional:

| Hook | Called |
| --- | --- |
| `on_load()` | by `Runtime::start` |
| `on_unload()` | by `Runtime::stop`, or when the plugin is unloaded |
| `on_event(name, ...)` | for each event it subscribed to |
| `worker(job, input)` | on a worker thread, for each `forge.spawn` |
| anything else | by `Runtime::call(plugin, hook)` and `Runtime::broadcast(hook)` |

A hook succeeds when it returns nothing, `nil` or `true`. It fails when it
returns `false` and an optional message (`Runtime::call` returns 1, and the
message goes to the log), or when it raises an error. It can also return an
integer, which `Runtime::call` passes on. `on_event` returns whether it handled
the event: `true` or a non-zero integer stops `Events::send` there.

Events arrive with their name, then their arguments: i32 and i64 values as
integers, f64 as numbers, then booleans and strings. A worker's end arrives as
the event `"forge.worker"`, with `task, job, ok, output` (`output` is the
error message when `ok` is false).

## Services

Every service the plugin may use (`Config::allow_service`) is a table of
functions:

```lua
scores.add("ada", 10)              -- a global...
local scores = require "scores"    -- ...a module...
forge.services.scores.add("ada", 1) -- ...and a field of forge.services
scores:add("ada", 1)               -- colon calls work too
```

A service named like a standard global (`string`, `table`, `print`...) or a Lua
keyword doesn't replace it: it is only reachable through `forge.services`.
Methods named like keywords need brackets: `text["repeat"]("ab", 3)`.

Arguments are checked against the method's signature. A call that fails (wrong
arguments, the service's error or exception) raises a `forge.error`: a table
with a `code` (one of `forge.errors`, or a service's own), a `message`, and
a `tostring` that puts the position in front. Catch it with `pcall`:

```lua
scores.add("ada", "ten")   -- bad argument #2 (points) to 'scores.add' (integer expected, got string)
local ok, err = pcall(kv.get, "missing")
if not ok and err.code == forge.errors.not_found then
    print(err.message)     -- "kv: no key 'missing'"
end
```

| `forge.errors.` | |
| --- | --- |
| `failed` | the service failed (an exception) |
| `denied` | not allowed (a worker calling a main-thread method) |
| `invalid_argument` | the call doesn't fit the method |
| `not_found` | what was asked for doesn't exist |
| `user` | the first code of a service's own |

A service reports a code by returning `std::expected<T, forge::error>` or
throwing a `forge::error` (`<forge/error.hpp>`).

An integer parameter takes an integer, or a float with an exact integer value
(`2.0`). i32 parameters also refuse out-of-range values. Results come back as
integers, numbers, booleans and strings. Variadic methods (`forge::args`) take
any number of integers, numbers, booleans and strings.

### Records, lists and optionals

Services can take and return structured values ([encoding.md](encoding.md)).
In Lua:

| C++ | Lua |
| --- | --- |
| a record struct | a table with exactly its fields as keys |
| `std::vector<T>` | a sequence (`{a, b, c}`) |
| `std::optional<T>` | `nil` or a value |
| `std::vector<std::byte>` | a string |

```lua
local total = shop.total({ id = 1, items = { { name = "tea", qty = 2 } } })  -- note: nil
local order = shop.find(7)          -- a new table: order.items[1].name
```

A table that doesn't match raises an error that says where: a missing field
(`items[1].qty: integer expected, got nil`), a key that is not a field (a
typo: `order has no field 'nmae'`), a value of the wrong type. Values are
bounded by `Limits::max_string_bytes` (the whole encoded value) and
`Limits::max_value_depth`. A `nil` in a list of optionals comes back as a
hole in the sequence.

## The `forge` module

A global, also `require("forge")`:

| | |
| --- | --- |
| `forge.subscribe(name)` → `id` | receive event `name` in `on_event` (not from a worker) |
| `forge.unsubscribe(name)` | stop receiving it |
| `forge.emit(name, ...)` | post an event to its subscribers: plugins of any kind, and the host |
| `forge.spawn(job [, input])` → `task` | run `worker(job, input)` on a worker thread (not from a worker, nor while loading) |
| `forge.log(level, ...)` | log at `"trace"`, `"debug"`, `"info"`, `"warn"` or `"error"` |
| `forge.name`, `forge.worker`, `forge.version` | the plugin's name, whether this is a worker state, Forge's version |
| `forge.services` | the services, by name |
| `forge.errors` | the codes of `forge.error` values |

`print` writes to the host's log too, at the `info` level, prefixed with the
plugin's name. So does `warn`.

## Workers

`forge.spawn` runs the plugin's `worker` function on the runtime's thread pool,
in a **separate Lua state** created from the same file. It shares nothing with
the plugin's main state, so pass what it needs in `input`. Only services
marked `forge::any_thread` can be called there. `forge.subscribe`, `forge.spawn`
and the other hooks aren't available. Its result, or its error, comes back
to the main state as a `"forge.worker"` event. A worker state that runs out of
budget is replaced.

## The sandbox

A Lua plugin is as untrusted as a wasm plugin. Here is what it gets:

- **The safe standard libraries only**: base, `coroutine`, `math`, `string`,
  `table` and `utf8`. No `io`, `os`, `package` or `debug`, so no files,
  processes, clock, environment, native modules or debug hooks; those libraries
  aren't even compiled in. `dofile`, `loadfile` and `string.dump` are removed.
  `load` only accepts source text, never bytecode, and `require` only finds
  services and `forge`.
- **Its own memory**, counted by the state's allocator and capped by
  `Limits::max_memory_bytes`. Over the limit, allocations fail with a Lua
  "not enough memory" error.
- **Bounded time.** A count hook charges every call from the host against
  `Limits::call_timeout` and `Limits::fuel_per_call` (one unit of fuel per VM
  instruction). Pattern matching (`string.find`, `match`, `gmatch`, `gsub`),
  which runs in C, is charged too. Once the budget is spent, every instruction
  raises again, so `pcall` can catch the error but can't keep running: the
  call ends and is reported as "time limit exceeded" or "out of fuel". The
  top-level chunk runs under the same budget.
- **No finalizers.** `setmetatable` refuses tables with a `__gc` field: Lua runs
  finalizers with hooks disabled, where no budget could stop them. (`__close`
  is fine: it runs under the budget.)
- **Deterministic by default.** `math.random` is seeded with 0, so a plugin
  can't fingerprint the host. Strings from the plugin are limited by
  `Limits::max_string_bytes`, and variadic arguments by `Limits::max_variadic_args`.

A plugin that fails (an error, the budget, memory) fails *that call*, which is
logged and reported like a wasm trap. The plugin stays loaded, and its next call
gets a fresh budget. A plugin is never re-entered: events sent to it while it
runs skip it.

Lua's sandbox is narrower than wasmtime's in one way: a single C function call
on a large input (say, `table.sort` of a million elements, or `string.rep`
just under the memory limit) completes before the budget is checked again. Its
cost is bounded by the memory limit, not by the budget.

## Editor support

[lua-language-server](https://luals.github.io) completes and type-checks
service calls from generated definitions:

- your application's services: `forge::write_lua_definitions(registry, "app.lua")`,
  or `forge_add_lua_definitions(<target> COMMAND app --lua-definitions DEPENDS app)`;
- a shared library's: `forge-bindgen --lua -o store.lua store.dll`.
  `forge_add_library` writes them for you, next to the Rust bindings
  (`FORGE_BINDINGS_DIR/<name>.lua`).

Then point LuaLS at them and at the `forge` module's definitions
(`sdk/lua/forge.lua`), in `.luarc.json`:

```json
{
  "runtime.version": "Lua 5.4",
  "workspace.library": ["path/to/forge/sdk/lua", "build/bindings"]
}
```

Annotate the hooks table with `---@type forge.plugin` to have hooks checked too.

## CMake

```cmake
forge_add_lua_plugin(announcer SOURCE plugins/announcer.lua)   # copied to FORGE_PLUGIN_DIR
```
