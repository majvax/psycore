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
| `forge_on_event` | `(event i32, block ptr, block len, count i32) -> i32` | an event it subscribed to. Non-zero: handled. `INT32_MIN`: failed |
| `forge_worker` | `(job ptr, job len, input ptr, input len) -> i32` | on a worker thread, in a separate instance. 0 with `forge.result` set, or an error |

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

Variadic and event records are 16 bytes: `{u32 type; u32 0; u64 bits}`, with
type 1 `i32`, 2 `i64`, 3 `f64` (bits), 4 `bool`, 5 `str` (`ptr | len << 32`).
An event block is the records followed by the bytes of their strings.

### `forge`

| Import | Signature | |
| --- | --- | --- |
| `error` | `(ptr, len)` | why the current hook failed |
| `result` | `(ptr, len)` | a worker's output |
| `subscribe` | `(name ptr, len) -> i32` | the event's id; delivered to `forge_on_event` from now on |
| `unsubscribe` | `(name ptr, len)` | |
| `emit` | `(name ptr, len, records ptr, count)` | posts an event to its subscribers (plugins and host) |
| `spawn` | `(job ptr, len, input ptr, len) -> i64` | runs `forge_worker` on a worker; the task id. Its end arrives as event `forge.worker` with `(task i64, job str, ok bool, output str)` |

From a worker, `subscribe`, `unsubscribe` and `spawn` trap, and methods not
marked `any_thread` return an error.
