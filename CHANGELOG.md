# Changelog

Forge is pre-1.0: any release may break the API. Breaking changes are listed
first. The plan these changes follow is in [architecture.md](architecture.md).

## Unreleased

### Breaking

- `Runtime::load_plugin(name, wasm_bytes)` and `Runtime::load_lua_plugin(name, source)`
  are replaced by `Runtime::load_plugin(type, name, bytes)` and
  `Runtime::load_plugin(type, name, source)`: `load_plugin("wasm", "p", bytes)`,
  `load_plugin("lua", "p", source)`.
- `Runtime::supports_lua()` (static) is replaced by `runtime.supports("lua")`,
  and `Runtime::plugin_kind` by `Runtime::plugin_type`.
- `forge::plugin_error` moved to `<forge/backend.hpp>` (still included by
  `<forge/runtime.hpp>`).
- CMake: `FORGE_LUA` is now `FORGE_BACKEND_LUA`. The old name still works, with
  a deprecation warning.
- Error messages from service calls that the kernel refuses now read
  `<service>.<method>: <why>`.
- C ABI version 4 (`FORGE_ABI_VERSION`): libraries must be rebuilt.
  `forge_signature`'s parameter and result types are `uint32_t` type
  references, `forge_registrar` gained `add_type`, and `FORGE_TYPE_BYTES`
  and `FORGE_TYPE_ENCODED` are new.
- `Signature::params` and `Signature::result` are `forge::type_ref`s, and
  `Method::import_name()` returns a reference to a string the registry sets.
- Schema version 2: `records`, and types such as `list<point>`. Version 1
  documents are still read.
- Errors carry a code. `forge_call::fail` takes one (`FORGE_ERROR_*`), and
  `call_result::error_code()` returns it. Wasm error buffers start with it
  (4 bytes), so the Rust SDK's `Error` is now `{ code, message }`
  (`Error::new(msg)` instead of `Error(msg)`).
- Lua: a failed service call raises a `forge.error` table (`code`, `message`,
  `where`; `tostring(e)` is the old text) instead of a string.

### Added

- `forge::error` (`<forge/error.hpp>`): a code (`errc::failed`, `denied`,
  `invalid_argument`, `not_found`, or a service's own from `errc::user`) and
  a message. Services return `std::expected<T, forge::error>` or throw one;
  other exceptions are `failed`. Plugins see the code: `Error::code` in Rust
  (`forge_sdk::code`), `err.code` and `forge.errors` in Lua.

- Structured parameters and results: services take and return
  `std::vector<T>`, `std::optional<T>`, `std::vector<std::byte>` and record
  structs (by reflection), encoded on the way
  ([docs/encoding.md](docs/encoding.md)). The registry keeps their types
  (`Registry::types()`). The kernel validates every encoded argument against
  its type before the service runs, within `Limits::max_string_bytes` and the
  new `Limits::max_value_depth`. Wasm plugins pass them as `(ptr, len)`, Lua
  plugins as tables (records with exactly their fields, lists as sequences,
  optionals as nil), with errors that name the offending field. LuaLS
  definitions describe records as `forge.record.<name>` classes. Generated
  Rust bindings define records as structs (`forge_sdk::services::<Name>`,
  CamelCase), take lists as `&[T]` and records as `&T`, and return owned
  values; the Rust SDK has a `codec` module (no serde, so plugins stay small).

- Public backend interface, `<forge/backend.hpp>`: `forge::backend`,
  `forge::plugin`, `forge::plugin_host`, `forge::plugin_worker`.
  `Runtime::add_backend` adds a plugin language of your own, and
  `Runtime::backend_types` lists them.
- `forge::invoke`: the one path every service call takes, whatever the
  backend. It checks the call site (workers may only call `any_thread`
  methods), argument count, types and limits, and the result's type. The wasm
  and Lua backends use it instead of their own copies of these checks.
- `Runtime::unload_plugin` and `Runtime::reload_plugin`. Unloading calls
  `on_unload` if the runtime was started, and drops the plugin's subscriptions,
  pending worker tasks and queued results.
- CMake: `FORGE_BACKEND_WASM` (on by default). Off, the runtime builds without
  wasmtime, so no Rust toolchain is needed.
- `kernel-only` preset (no backends at all), built and tested in CI.
- `forge::schema` (`<forge/schema.hpp>`): the services of a registry as a
  versioned, language-independent document, read and written as JSON
  (`to_json`, `from_json`, which validates untrusted input). The input to
  every bindings generator from now on.
- The Forge encoding of structured values ([docs/encoding.md](docs/encoding.md)):
  `<forge/codec.hpp>` encodes and decodes C++ values (records by reflection,
  `std::vector`, `std::optional`, bytes), `<forge/types.hpp>` holds type tables
  and `forge::validate_value`, which the kernel uses on untrusted input.
- glaze 9.1 (`FORGE_GLAZE_VERSION`), a private, header-only dependency of the
  runtime.

### Changed

- Sources: `src/core` is now `src/kernel`, and `src/wasm` and `src/lua` are
  under `src/backends/`.
