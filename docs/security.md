# Security model

## Trust boundaries

| Component | Trusted? | Why |
| --- | --- | --- |
| The host application | yes | it embeds Forge |
| Services registered in-process (`Registry::add_library`) | yes | your code |
| Shared libraries (`Registry::load_library`) | **yes** | native code runs with the host's privileges; Forge cannot contain it |
| Plugins (`.wasm`, `.lua`) | **no** | everything below is about containing them |
| Native plugins (`type = "native"`) | **yes** | not contained: off unless `Config::native_plugins`, and only packages signed by a trusted key (or that `Policy::on_verify` accepts); see [native.md](native.md) |
| Plugin bytes and compiled-code cache | see below | |

## What contains a plugin

**Memory isolation.** Each plugin instance has its own wasmtime store and linear
memory. Pointers coming from a plugin are offsets into that memory. Every host
access goes through a bounds-checked copy (`GuestMemory` in `src/backends/wasm/plugin.cpp`),
and an out-of-bounds pointer traps the call. Memory returned by the plugin's own
`forge_alloc` is checked the same way. Workers are separate instances with separate memory.

**Capabilities.** A plugin's only imports are:
- the methods of the services its manifest lists whose permissions it lists
  too (a call needs them granted: `denied` otherwise), each under a
  name that carries its full signature (`add(i64,i64)->i64`), so a plugin
  compiled against another signature fails to link rather than misbehaving;
- `forge.error`, `forge.result`, `forge.subscribe`, `forge.unsubscribe`,
  `forge.emit`, `forge.spawn` (events and tasks). A plugin can only subscribe
  to and emit declared events: a plugin with a manifest emits only the events
  its manifest declares (never the host's or another plugin's), and subscribes
  only to those it lists. What it emits is
  validated against the declaration (types, limits, encoded values) before
  any handler sees it. Task arguments and results are opaque bytes that go
  back to the same plugin only, bounded by `Limits::max_string_bytes`.

There is no WASI. A plugin has no files, sockets, clock, randomness or
environment unless a service gives it one. Treat every service method as an
attack surface: validate its arguments as you would any untrusted input.

**Resource limits** (`forge::Limits`):

| Limit | Default | Enforced by |
| --- | --- | --- |
| linear memory | 64 MiB | wasmtime store limiter (`memory.grow` returns -1) |
| table elements | 16384 | store limiter |
| instances / memories / tables per store | 1 / 1 / 8 | store limiter |
| native stack | 512 KiB | `max_wasm_stack` (deep recursion traps) |
| wall-clock time per call | 5 s | epoch interruption (one ticker thread, 10 ms resolution) |
| fuel per call | off | wasmtime fuel (deterministic) |
| module size | 64 MiB | checked before compiling |
| string from a plugin | 16 MiB | checked before copying |
| variadic / event arguments | 1024 | checked before copying |
| queued events | 65536 | further posts are dropped and logged |

Budgets are reset before each call *from the host* (a hook, an event handler,
a task or its continuation, instantiation). They are not reset on nested calls, so a
plugin can't extend its own deadline by calling the host.

**Wasm features** that plugins don't need are disabled, both at compile time
(the wasmtime build has no WASI, component model, async or threads) and at run
time (no shared memory, memory64, multi-memory, GC or function references).

**Failure handling.** A trap, an exhausted budget or a failing hook ends *that
call*. It is reported through the log and the API (`plugin_error`), the
plugin stays loaded, and a worker instance that trapped is replaced. Exceptions
thrown by services never cross the ABI: they become error values the plugin
receives.

**Re-entrancy.** A plugin is never entered while it is already running. Events
sent meanwhile skip it, and `Runtime::call` on it throws.

## Lua plugins

Lua plugins (`FORGE_BACKEND_LUA`, see [lua.md](lua.md)) get the same capabilities
(the allowed services and the `forge` functions) and the same failure handling
and re-entrancy rules. They are contained differently:

| | Enforced by |
| --- | --- |
| memory (`max_memory_bytes`) | the Lua state's allocator, which refuses allocations over the limit |
| time (`call_timeout`) and fuel (`fuel_per_call`) | a count hook every 1000 VM instructions; the pattern matcher (`string.find`, `match`, `gmatch`, `gsub`), which runs in C, charges the same budget at each step. Once spent, every instruction raises, so `pcall` cannot swallow it |
| strings and variadic arguments | checked before copying, as for wasm |

- **Only the safe standard libraries.** `io`, `os`, `package` and `debug` are not
  compiled in. `dofile`, `loadfile` and `string.dump` are removed, and `load`
  refuses bytecode (malformed bytecode can corrupt the Lua VM). `require` only
  finds services and `forge`.
- **No finalizers.** Lua runs `__gc` metamethods with hooks disabled, where no
  budget could stop an endless loop, so `setmetatable` refuses tables that
  have one.
- **No randomness from the host.** `math.random` is seeded with 0.
- **Separate states.** Each plugin, and each worker, has its own `lua_State`;
  values never cross between them except as copies of service arguments,
  results and events.
- **Lua is compiled as C++ into the runtime**, in `namespace forge::lua`: Lua
  errors are C++ exceptions, and nothing clashes with a Lua the host links.

Limitation: a single call to a built-in function runs to completion before the
budget is checked again. Apart from pattern matching, these functions do work
bounded by the size of their input (`table.sort`, `table.concat`,
`string.rep`...), and the input is bounded by the memory limit. Lower
`max_memory_bytes` if that matters to you.

## Things to get right as an integrator

- **Shared libraries.** Load them only from directories that untrusted users
  and plugins can't write. Dependencies are searched next to the library and in
  system directories, never in `PATH` or the current directory. If you don't
  need them, build with `FORGE_SHARED_LIBRARIES=OFF`, which removes all native
  loading code.
- **Compiled-code cache.** `Config::code_cache` stores native code that is
  loaded *without verification* on the next run. It is off by default. Only
  point it at a directory that only the host can write.
- **Plugin provenance.** Packages and libraries are signed with Ed25519
  ([signing.md](signing.md)). Outside development mode, a runtime loads only
  packages signed by a key in `Config::trust` whose publisher is the
  manifest's, and libraries signed by a key trusted for libraries. A changed,
  missing or added file invalidates a signature. The entrypoint is checked
  again when it is read. Libraries are verified, then loaded by path: keep
  their directory writable by your installer only.
- **The network.** Plugins have none unless the host binds the HTTP module
  ([http.md](http.md)), and then only to the hosts their manifest lists, the
  host allows and the user granted. Every request and redirect is checked:
  HTTPS only by default, and no loopback, private, link-local or metadata
  addresses. Plain http connects to the address that was checked. HTTPS
  resolves the name again, which leaves a DNS-rebinding gap, documented
  there.
- **Manifests** ([packages.md](packages.md)) are read strictly, with size and
  depth limits, and fuzzed in each format. A manifest can only lower the
  host's limits, and a plugin links only the services its manifest lists.
- **Development mode** (`Config::development_mode`) loads bare plugin files
  without a manifest, and unsigned packages and libraries. It is off by default: keep it off where users can put
  files in your plugin directory.
- **Service design.** Thread-safety matters only for methods marked
  `any_thread` (workers may call them concurrently). Everything else runs on the
  main thread. Don't hand plugins capabilities you wouldn't hand a stranger.
- **Timeouts and determinism.** `call_timeout` depends on the machine's
  speed. Use `fuel_per_call` when results must not depend on it.
