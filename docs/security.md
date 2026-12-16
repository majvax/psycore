# Security model

## Trust boundaries

| Component | Trusted? | Why |
| --- | --- | --- |
| The host application | yes | it embeds Forge |
| Services registered in-process (`Registry::add_library`) | yes | your code |
| Shared libraries (`Registry::load_library`) | **yes** | native code runs with the host's privileges; Forge cannot contain it |
| Plugins (`.wasm`) | **no** | everything below is about containing them |
| Plugin bytes and compiled-code cache | see below | |

## What contains a plugin

**Memory isolation.** Each plugin instance has its own wasmtime store and linear
memory. Pointers coming from a plugin are offsets into that memory. Every host
access goes through a bounds-checked copy (`GuestMemory` in `src/plugin.cpp`),
and an out-of-bounds pointer traps the call. Memory returned by the plugin's own
`forge_alloc` is checked the same way. Workers are separate instances with separate memory.

**Capabilities.** A plugin's only imports are:
- the methods of the services `Config::allow_service` grants it, each under a
  name that carries its full signature (`add(i64,i64)->i64`), so a plugin
  compiled against another signature fails to link rather than misbehaving;
- `forge.error`, `forge.result`, `forge.subscribe`, `forge.unsubscribe`,
  `forge.emit`, `forge.spawn`.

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

Budgets are reset before each call *from the host* (a hook, an event delivery,
a worker task, instantiation). They are not reset on nested calls, so a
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

## Things to get right as an integrator

- **Shared libraries.** Load them only from directories that untrusted users
  and plugins can't write. Dependencies are searched next to the library and in
  system directories, never in `PATH` or the current directory. If you don't
  need them, build with `FORGE_SHARED_LIBRARIES=OFF`, which removes all native
  loading code.
- **Compiled-code cache.** `Config::code_cache` stores native code that is
  loaded *without verification* on the next run. It is off by default. Only
  point it at a directory that only the host can write.
- **Plugin provenance.** Forge contains plugins but doesn't authenticate
  them. If you download plugins, verify signatures or hashes yourself before
  `load_plugin(name, bytes)`.
- **Service design.** Thread-safety matters only for methods marked
  `any_thread` (workers may call them concurrently). Everything else runs on the
  main thread. Don't hand plugins capabilities you wouldn't hand a stranger.
- **Timeouts and determinism.** `call_timeout` depends on the machine's
  speed. Use `fuel_per_call` when results must not depend on it.
