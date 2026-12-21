# Guest ABI

How a WebAssembly module talks to a Forge host. The Rust SDK implements it;
this page is for writing plugins in other languages. All integers are
little-endian, and pointers are `i32` offsets into the plugin's exported `memory`.

## Exports

| Export | Signature | Called |
| --- | --- | --- |
| `memory` | memory | required |
| `forge_alloc` | `(len i32) -> ptr i32` | when the host hands data to the plugin; the plugin owns the buffer |
| `forge_scratch` | `() -> i64` | once, optional: `ptr << 32 \| size` of a block the host may write small data to instead of calling `forge_alloc`. The plugin copies it out at once |
| `forge_on_load`, `forge_on_unload`, `forge_<hook>` | `() -> i32` | `Runtime::start`, `stop`, `call`, `broadcast`. 0 is success; otherwise `forge.error` says why |
| `forge_dispatch` | `(handler i32, ptr, len) -> i32` | an event to a handler it subscribed, or a task's end to the handler it spawned it with: the payload below. Non-zero: handled (events). `INT32_MIN`: failed, `forge.error` says why |
| `forge_task_<name>` | `(args ptr, args len) -> i32` | task `<name>`, which it spawned, on a worker thread, in a separate instance. 0 with `forge.result` set (its result, any bytes), or the error's code (`INT32_MIN`: `FAILED`) with `forge.error` set |

A module that exports `forge_on_event` or `forge_worker` (the ABI before
typed events) is refused when it loads.

## Imports

### Services

Each method is imported from module `<service>` under the name
`<method>(<params>)-><result>` (no `->...` for `void`), with types
`i32 i64 f64 bool str args`, and the structured types `bytes`, `list<T>`,
`option<T>` and records, by name. Examples: `scores` / `add(str,i64)->i64`,
`scores` / `table()->list<entry>`.

Core wasm lowering:
- parameters: `i32`, `i64` and `f64` as themselves; `bool` as `i32`; `str` as `(ptr, len)`;
  structured types as `(ptr, len)` of their encoding ([encoding.md](encoding.md)), which
  the host validates before the service runs; `args` (variadic, alone) as `(ptr, count)`
  of records (below);
- then, if the result is not `void`, an `i32` pointer where the result is written:
  4 bytes for `i32`/`bool`, 8 for `i64`/`f64`, `{u32 ptr; u32 len}` for `str` and
  structured types (from `forge_alloc`);
- the return value is an `i64` status: 0, or `ptr << 32 | len` of an error (from `forge_alloc`):
  its code (`i32`, little-endian: `FORGE_ERROR_*` or a service's own), then its message.

Variadic records are 16 bytes: `{u32 type; u32 0; u64 bits}`, with
type 1 `i32`, 2 `i64`, 3 `f64` (bits), 4 `bool`, 5 `str` (`ptr | len << 32`).

### `forge`

| Import | Signature | |
| --- | --- | --- |
| `error` | `(ptr, len)` | why the current hook, handler or task failed |
| `result` | `(ptr, len)` | a task's result |
| `log` | `(level i32, ptr, len)` | a line for the host's log, tagged with the plugin's id: `level` 0 trace, 1 debug, 2 info, 3 warn, 4 error (out of range: the nearest). From workers too. In Rust: `forge_sdk::log` and `forge_sdk::info!`... |
| `subscribe` | `(name ptr, len, handler i32) -> i32` | from now on, event `name` goes to `forge_dispatch(handler, ...)`. The subscription's id, -1 if no such event is declared, or -2 if the plugin's manifest doesn't list it (`integration.events.subscribe`) |
| `unsubscribe` | `(subscription i32)` | |
| `emit` | `(name ptr, len, args ptr, len) -> i64` | posts event `name` to its subscribers (plugins and host), delivered at the host's next pump. A status, like a method's: `NOT_FOUND` for an undeclared event, `DENIED` for one the plugin's manifest doesn't declare, `INVALID_ARGUMENT` for arguments that don't fit its declaration |
| `spawn` | `(task ptr, len, args ptr, len, handler i32, out ptr) -> i64` | runs `forge_task_<task>(args)` on a worker, and its end goes to `forge_dispatch(handler, ...)`. A status (`NOT_FOUND` if the module exports no such task); the task's id (`i64`) is written at `out` |

| `permission` | `(name ptr, len) -> i32` | 1 if the plugin holds permission `name` now, 0 if not (or no such permission) |
| `request` | `(name ptr, len, handler i32) -> i64` | asks the host for permission `name`, which the manifest lists; the answer goes to `forge_dispatch(handler, ...)` with the payload `u8 granted`, on a later pump. A status: `NOT_FOUND` for an unknown permission, `DENIED` for one the manifest doesn't list |

A method needing a permission the manifest doesn't list is not linked: a
module importing it fails to load. One the plugin was not granted returns
`DENIED`.

From a worker, `subscribe` and `unsubscribe` trap, `spawn` and `request` return `DENIED`,
and methods not marked `any_thread` return an error. Methods marked
`worker_only` (they block) are the reverse: from the main instance they return
`DENIED`, and on a worker the time spent in them doesn't count against
`call_timeout`.

## Events

Every event is declared, with a name (dotted identifiers:
`app.player_joined`) and the types of its arguments: by the host or a library
(the schema and the generated bindings list them), or by a plugin's manifest
(`integration.events.emit`; in Rust, `forge_sdk::event!` writes its type). A
plugin only subscribes to and emits declared events, with arguments of their
types. One with a manifest subscribes only to those its manifest lists, and
emits only those its manifest lists in `integration.events.emit`: its own,
and the host's declared with `forge::plugins_emit` (listed without
arguments, or with the host's), if it holds their permissions.

An event's arguments, emitted or delivered, are encoded one after the other
like a record's fields ([encoding.md](encoding.md)): `app.player_joined(player
str, score i64)` is the `u32` length and bytes of `player`, then 8 bytes of
`score`. The host validates what a plugin emits before anyone gets it.

## Tasks

A task is a function of the plugin, exported as `forge_task_<name>` (`<name>`
an identifier), which runs on the runtime's thread pool in a separate instance (its own memory: nothing is shared with
the plugin's instance). Its arguments and result are bytes the host passes
through unchanged (the Rust SDK encodes them like an event's). Spawning is
refused while the plugin loads, and from a worker.

Its end comes to the handler given to `spawn`, through `forge_dispatch`, once:
`u8 1` followed by the result's bytes, or `u8 0`, the error's code (`i32`), a
`u32` length and the error's message. If the plugin is unloaded first, it
never comes.
