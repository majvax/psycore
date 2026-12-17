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

### Added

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
