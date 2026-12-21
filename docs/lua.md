# Lua plugins

Besides WebAssembly, the runtime loads plugins written in Lua 5.4: a `.lua`
file, no build step. They call the same services, handle and emit the same
events, run tasks on the same workers and live under the same `forge::Limits`
as wasm plugins. Each plugin gets a Lua state of its own.
[examples/lua](../examples/lua) is a complete host with Lua plugins: state,
services, events, tasks, custom hooks, errors, and a plugin that misbehaves on
purpose.

```lua
-- plugins/announcer/main.lua, with its forge.toml (docs/packages.md)
local console <const> = forge.service.console   -- a service
local text <const> = forge.service.text

local plugin = { tasks = {} }

function plugin.tasks.shout(player)             -- on a worker thread, in a separate Lua state
    return text.upper(player)                   -- any_thread services only
end

function plugin.on_load()
    forge.events.on("app.player_joined", function(player)
        console.print("welcome ", player)
        forge.tasks.spawn("shout", player):then_(function(ok, shouted)
            if ok then forge.events.emit("announcer.shouted", shouted) end
        end)
    end)
end

return plugin
```

```cpp
runtime.load_plugins("plugins");                       // packages (docs/packages.md)
runtime.load_plugin("plugins/com.example.announcer");  // one
runtime.load_plugin("plugins/announcer.lua");          // a bare file: development mode only
runtime.load_plugin("lua", "inline", source);          // from memory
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
| anything else | by `Runtime::call(plugin, hook)` and `Runtime::broadcast(hook)` |

`tasks`, if present, is a table of functions too: the [tasks](#tasks) the
plugin can run on workers. (`on_event` and `worker`, the hooks before typed
events, are refused when the plugin loads.)

A hook succeeds when it returns nothing, `nil` or `true`. It fails when it
returns `false` and an optional message (`Runtime::call` returns 1, and the
message goes to the log), or when it raises an error. It can also return an
integer, which `Runtime::call` passes on.

## Events

Every event is declared by the host or a library (`registrar::event`), with
the types of its arguments. A plugin subscribes a handler to one:

```lua
local sub = forge.events.on("game.kill", function(monster, level)
    -- monster: a string, level: an integer, as declared
end)
sub:cancel()                                  -- no more calls
forge.events.emit("quests.completed", "Slime slayer", 50)
```

Handlers get the event's arguments, converted like a service's results
(records are tables). A handler that returns `true` or a non-zero integer
handled the event: when it was sent with `Events::send` (not posted), the next
subscribers don't get it. A plugin can subscribe several handlers to the same
event; they are called in order.

`forge.events.emit` checks the arguments against the event's declaration,
like a service's: an undeclared event raises a `forge.error` with code
`not_found`, wrong arguments one with `invalid_argument`. Emitted events are
delivered at the host's next `Runtime::pump`.

A plugin's own events are declared in its manifest
(`integration.events.emit`), and a plugin with a manifest emits only those,
and subscribes only to the events it lists (`integration.events.subscribe`):
anything else raises `denied`. The host lets plugins emit some of its own
events too, declared with `forge::plugins_emit`. A plugin emits one if it
lists it in `integration.events.emit` without arguments (the host's are
used), and holds the event's permissions:

```toml
[integration.events]
emit = [{ name = "settings.show" }]
```

## Services

Every service the plugin may use (those its manifest lists) is a table of
functions in `forge.service`, and only there: services are not globals, and
`require` doesn't load them.

```lua
local scores <const> = forge.service.scores   -- the recommended style
scores.add("ada", 10)
```

These tables are strict:

- An unknown name raises a `forge.error` rather than giving `nil`:
  `forge.service.scors` (`not_found`: "unknown service 'scors'"),
  `scores.ad` ("unknown method 'scores.ad'"), and a service the plugin may not
  use (`denied`). The `forge` tables are the same: `forge.evnets` raises.
  Test for an optional service with `pcall(function() return forge.service.x end)`,
  or list them with `pairs(forge.service)`.
- They are read-only, and their metatables are locked.
- Methods are called with a dot. `scores:add("ada", 1)` would pass the table
  as the first argument, so it raises (`invalid_argument`).

Methods and services named like Lua keywords need brackets:
`forge.service.text["repeat"]("ab", 3)`.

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

A global, also `require("forge")`, read-only like its tables:

| | |
| --- | --- |
| `forge.events.on(name, handler)` → subscription | call `handler(...)` for each event `name` (not from a worker); `subscription:cancel()` |
| `forge.events.emit(name, ...)` | post an event to its subscribers: plugins of any kind, and the host |
| `forge.tasks.spawn(name, ...)` → task | run `plugin.tasks[name](...)` on a worker thread (not from a worker, nor while loading); `task:then_(continuation)` |
| `forge.permissions.has(name)`, `.granted()`, `.request(name)` → request | permissions: see below |
| `forge.log(level, ...)` | log at `"trace"`, `"debug"`, `"info"`, `"warn"` or `"error"` |
| `forge.name`, `forge.worker`, `forge.version` | the plugin's name, whether this is a worker state, Forge's version |
| `forge.service` | the services, by name |
| `forge.errors` | the codes of `forge.error` values |

`print` writes to the host's log too, at the `info` level, prefixed with the
plugin's name. So does `warn`.

## Tasks

`forge.tasks.spawn(name, ...)` runs `plugin.tasks[name](...)` on the runtime's
thread pool, in a **separate Lua state** created from the same file. It shares
nothing with the plugin's main state: its arguments are copied there, and its
results back. They can be `nil`, booleans, numbers, strings and tables of them
(not functions, userdata or cycles). Only services marked `forge::any_thread`
can be called there, and events and tasks aren't available. A worker state
that runs out of budget is replaced.

Methods marked `forge::worker_only` block (the network, a disk), so they are
the other way round: they can only be called from a task, and a call from the
main state raises a `denied` error. The time a task spends in one doesn't
count against `call_timeout`; its own computation does.

```lua
function plugin.tasks.appraise(monster, level)
    return { item = items.name(level), value = items.value(level) }
end

forge.tasks.spawn("appraise", "slime", 1):then_(function(ok, loot)
    if ok then print(loot.item, loot.value) else print("failed: " .. tostring(loot)) end
end)
```

When the task ends, at the host's next `Runtime::pump`, its continuation is
called on the main state: `continuation(true, results...)`, or
`continuation(false, err)` with a `forge.error` (the task's error code, or
`failed`). A task gets one continuation; one that fails without any is logged.
Spawning a task the plugin doesn't have raises a `not_found` error.

## Permissions

A method that needs a permission ([permissions.md](permissions.md)) exists in
`forge.service` only if the manifest lists it (`[permissions] required` or
`optional`), and calling it without the permission granted raises `denied`.
`forge.permissions` tells which are held, and asks for more:

```lua
local perm <const> = forge.permissions

if perm.has("user.write") then
    user.save(profile)
else
    perm.request("user.write"):then_(function(granted)   -- an optional one: the host asks the user
        if granted then user.save(profile) end
    end)
end
print(table.concat(perm.granted(), ", "))
```

`has` and `granted` work from workers too; `request` doesn't. A request for
a permission the manifest doesn't list raises `denied`, for an unknown one
`not_found`. The answer comes on a later `Runtime::pump`, at once if it is
held already.

## Strict globals

With `Config::lua.strict_globals` (on by default), a misspelled name is an
error instead of a `nil`:

- reading a global that was never declared raises `undefined global 'x'`;
- only the chunk's top level declares globals. `counter = 0`, or
  `maybe = nil` to declare one without a value. Assigning a new global from
  a function raises.

```lua
local hits = 0            -- locals are the usual way
total = 0                 -- a global, declared by the top level

function plugin.hit()
    hits = hits + 1
    total = total + 1     -- fine: declared
    totl = 1              -- error: assignment to undeclared global 'totl'
end
```

`rawget(_G, name)` and `rawset(_G, name, value)` go around it when a plugin
really needs to.

## The sandbox

A Lua plugin is as untrusted as a wasm plugin. Here is what it gets:

- **The safe standard libraries only**: base, `coroutine`, `math`, `string`,
  `table` and `utf8`. No `io`, `os`, `package` or `debug`, so no files,
  processes, clock, environment, native modules or debug hooks; those libraries
  aren't even compiled in. `dofile`, `loadfile` and `string.dump` are removed.
  `load` only accepts source text, never bytecode, and `require` only finds
  the standard libraries and `forge`.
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
gets a fresh budget (each event handler and continuation gets its own). A
plugin is never re-entered: events sent to it while it runs skip it.

Lua's sandbox is narrower than wasmtime's in one way: a single C function call
on a large input (say, `table.sort` of a million elements, or `string.rep`
just under the memory limit) completes before the budget is checked again. Its
cost is bounded by the memory limit, not by the budget.

## Editor support

[lua-language-server](https://luals.github.io) completes and type-checks
service calls, event handlers and emits from generated definitions:

- `forge_add_services` writes them, from the services' headers, next to the
  schema: `FORGE_BINDINGS_DIR/<name>.lua` ([bindings.md](bindings.md));
- from any schema: `forge::schema::lua_definitions(forge::schema::from_json(text))`,
  or of what a registry holds: `lua_definitions(schema::of(registry))`.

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
forge_add_plugin(announcer TYPE lua SOURCES plugins/announcer/main.lua   # FORGE_PLUGIN_DIR/<its id>/
                 MANIFEST plugins/announcer/forge.toml                  # a package (without: a bare file)
                 SERVICES app_services)                                 # their definitions written first
```
