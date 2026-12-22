# Changelog

Forge is pre-1.0: any release may break the API. Breaking changes are listed
first. The plan these changes follow is in [architecture.md](architecture.md).

## Unreleased

### Breaking

- Backend interface version 5: `backend::sandboxed()` (default `true`). A
  backend that isn't loads only packages signed by a trusted key, unless
  `Policy::on_verify` accepts them, and never bare files.

- Bindings come from schemas (docs/bindings.md). forge-bindgen,
  `<forge/bindgen.hpp>`, `forge::rust_bindings`, `write_rust_bindings`,
  `write_lua_definitions`, `FORGE_BUILD_BINDGEN`, `forge_add_rust_bindings`
  and `forge_add_lua_definitions` are gone. `forge_add_services` writes
  `<name>.forge.json` and `<name>.lua` from the services' headers. forge-sdk
  reads schemas from `FORGE_SCHEMA` (files or directories of `*.forge.json`);
  `FORGE_BINDINGS` (generated `.rs` files) is gone. Lua definitions:
  `forge::schema::lua_definitions(document)`, for a registry
  `lua_definitions(schema::of(registry))`.
- Outside development mode, unsigned packages are rejected
  (docs/signing.md), and with `FORGE_SIGNING` (the default) the runtime's
  registry loads only signed libraries. Sign them (`forge-sign`, `SIGN_KEY`),
  trust the key (`Config::trust`), or set `Config::development_mode` or
  `Config::require_signed_libraries = false`.
- Plugins are packages: a directory with a manifest and its entrypoint
  (docs/packages.md), known by their manifest's `plugin.id`.
  `load_plugin(path)` and `load_plugins(dir)` load packages; bare `.wasm` and
  `.lua` files load only with `Config::development_mode` (off by default), as
  `local.<file stem>`. `load_plugins`' filter gets ids.
- Backend interface version 3 (`forge::backend_api_version`):
  `backend::load(host, plugin_spec, bytes)`. `forge::plugin` is constructed
  from the `plugin_spec` (its id, limits, the services it may import, its
  manifest) and has `limits()`, `services()` and `manifest()`.
  `plugin_host::allowed_services` is gone: use `plugin::services()`.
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
- `Config::allow_service` is removed: a package's manifest lists the
  services it uses (`integration.services`), and `Config::policy.on_install`
  decides its permissions.
- Backend interface version 4: `plugin_spec` gained `declared` and `granted`
  (permissions, by id); `check_subscribe` takes the event's declaration.
  Backends link only the methods a plugin `declares()`.
- C ABI version 5 (`FORGE_ABI_VERSION`): libraries must be rebuilt.
  `forge_signature` gained `permissions` and `permission_count` (what a
  method needs, or an event), `forge_registrar` `declare_permission`, and
  `forge_call` `permission_arguments`.
- Schema version 4: `permissions`, on methods and events and as a list.
  Older documents are still read.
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
- Events must be declared, with the types of their arguments
  (`registrar::event(forge::event<A...>)`, or `add_event`, a new last field of
  the C ABI's `forge_registrar`). Sending, posting or emitting an undeclared
  event, or one with arguments that don't fit, is refused (and logged once
  per event); so is subscribing to one. Until plugins can declare their own,
  the host declares the events its plugins emit.
- `forge::event` is a class template, `forge::event<A...>{name, {arg names}}`,
  with `send`, `post` and `wanted`. `Events` lost its untyped, by-name
  overloads (`send(name, ...)`, `post(name, ...)`, `subscribe(name,
  handler(const args&))`, `post_to`): use a declared event, or the id-based
  overloads, which check values against the declaration.
  `Events::subscribe(event, handler)` gives the handler typed arguments.
- Wasm guest ABI: `forge_on_event` and `forge_worker` are replaced by
  `forge_dispatch(handler, ptr, len)` and one export per task,
  `forge_task_<name>(args, len)`;
  `forge.subscribe` takes a handler, `forge.unsubscribe` a subscription,
  `forge.emit` takes encoded arguments and returns a status, and `forge.spawn`
  takes a task name, encoded arguments and a handler. Modules exporting the
  old hooks are refused ([docs/guest-abi.md](docs/guest-abi.md)).
- Rust SDK: `Plugin::on_event`, `Plugin::worker`, `subscribe`,
  `unsubscribe`, `emit` and `spawn(job, input)` are gone. Events are types
  generated with the bindings (`AppTick::emit(dt)`); handlers are methods
  marked `#[on(AppTick)]` in a `#[forge_sdk::plugin]` impl block, which also
  replaces `export_plugin!` (still there for plugins that subscribe by hand,
  `AppTick::on(Self::tick)`). Tasks are functions marked `#[task]`;
  `name::spawn(args)?.then(...)` gets the result. The attributes come from a
  new crate, `forge-sdk-macros`, which `forge-sdk` depends on and re-exports.
- Lua: `plugin.on_event`, `plugin.worker`, `forge.subscribe`,
  `forge.unsubscribe`, `forge.emit` and `forge.spawn` are gone (a plugin
  table with `on_event` or `worker` is refused when it loads). Use
  `forge.events.on(name, handler)`, `forge.events.emit(name, ...)`,
  `plugin.tasks` and `forge.tasks.spawn(name, ...):then_(continuation)`.
- Backend interface version 2: `plugin_worker::run(task, args)` returns a
  `task_outcome`, which the runtime gives back to `plugin::complete`;
  `plugin::has_worker` is `has_tasks`, `plugin_host::spawn` takes a task name
  and arguments, and `plugin_host::worker_event` is gone.
- Schema version 3: `events`. Versions 1 and 2 are still read.

- Lua: services are only reached through `forge.service.<name>` (formerly
  `forge.services`). They are no longer globals, and `require` no longer
  loads them. `forge.service`, the service tables and the `forge` tables are
  read-only, and an unknown name raises a `forge.error` (`not_found`, or
  `denied` for a service the plugin may not use) instead of giving `nil`.
  Colon calls (`scores:add(...)`) raise instead of being accepted.
- Lua: strict globals, on by default (`Config::lua.strict_globals`): reading
  an undeclared global raises, and only the chunk's top level declares new
  ones.

### Added

- Packages as one file (docs/packages.md, "One file"): a zip of the package
  directory, verified and loaded from memory. `Config::archive_extension`
  (`.forgepkg`), `Limits::max_archive_bytes`, `<forge/archive.hpp>`,
  `forge-sign pack`; `FORGE_ARCHIVES` (on by default, with miniz).
- Libraries by annotation: `registry.add_library<^^ns>(args...)` registers
  every `FORGE_SERVICE`, `FORGE_EVENT` and `FORGE_PERMISSION` of namespace
  `ns`, under its `forge::library("name")` or the namespace's name; class
  services are made from `args`. `forge::bind_library<^^ns>(r, args...)` does
  it on a registrar. The examples' hosts register this way.
- Native plugins: typed calls, `host().call<^^service::method>(args...)`,
  from the services' own header (names and types from the declaration,
  checked at compile time). `forge_add_plugin(... TYPE native SERVICES ...)`
  puts the headers on the include path.
- Native plugins (docs/native.md, `FORGE_BACKEND_NATIVE`): shared libraries
  loaded by the native backend once the host sets `Config::native_plugins`.
  The C ABI is `<forge/native.h>`, and `<forge/native.hpp>` is a
  header-only C++ SDK (`forge::native::plugin`, `FORGE_NATIVE_PLUGIN`) with
  typed calls, events, tasks and permissions. Calls go through
  `forge::invoke`. Each load runs a private copy of the verified bytes.
  `forge_add_plugin(... TYPE native ...)` builds a package, and
  examples/native has plugins in C++ and C. Not sandboxed: signed packages
  only, even in development mode.
- Schemas at compile time (`<forge/describe.hpp>`): `FORGE_ANNOTATED_JSON`,
  `FORGE_ANNOTATED_LUA`, `FORGE_SCHEMA_PAYLOAD`. Reflection reads the
  annotated services, events and permissions in a constant expression. No
  service is constructed and nothing runs, so cross-compiled builds give the
  same `.forge.json` (tests/cross). `schema::json_text`, constexpr.
- `forge_add_services(<t> HEADERS ... [SOURCES ...] [SHARED])`: services
  linked in (static or interface library) or a shared library, and their
  schema, copied next to a shared library. `forge_add_plugin(<t> TYPE
  wasm|lua ...)`: plugins, Lua ones with several sources. The old
  `forge_add_library`, `forge_add_rust_plugin` and `forge_add_lua_plugin`
  stay for one release, deprecated.
- Annotations: `forge::name("x")` names a service or a method; `FORGE_EVENT`
  and `FORGE_PERMISSION` (`forge::permission_info`) variables are a library's
  events and declared permissions. `FORGE_BIND_ANNOTATED` declares them too.
- forge-sdk's build script generates `forge_sdk::services` from schemas,
  with no dependencies; its tests run with CTest (`forge-sdk.build`).
- Signatures (`<forge/signing.hpp>`, `FORGE_SIGNING`, on by default):
  Ed25519 keys (Monocypher, compiled into the runtime in its own namespace),
  `forge.sig` over every file of a package (path, size, SHA-512), `<file>.sig`
  for a single file, `TrustStore` (keys for plugins, libraries or both, with a
  revocation hook), `verify_package` and `verify_file`: trusted, untrusted,
  invalid or unsigned. `tools/forge-sign`: `keygen`, `sign`, `sign-file`,
  `verify`.
- The HTTP module (`FORGE_MODULE_HTTP`, `<forge/modules/http.hpp>`,
  docs/http.md): `forge::modules::http::bind` registers service `http`
  (`get`, `request`, worker_only) behind permission `net.http`, whose
  arguments list the hosts a plugin reaches. It runs over glaze's HTTP client
  (asio, OpenSSL). Each request and redirect is checked: scheme, host against
  the manifest and the application's `allowed_hosts`, every resolved address
  public unless allowed. There is a deadline, size and concurrency limits, and
  credentials are dropped across origins. The URL, host and address rules are
  public functions, built in every configuration. `examples/http`; a
  `modules` preset (CI on Linux).
- The ImGui module (`FORGE_MODULE_IMGUI`, `<forge/modules/imgui.hpp>`,
  target `forge::module_imgui`, docs/imgui.md). Plugins draw in the host's
  Dear ImGui: `context::bind` registers library `imgui` (service `gui`:
  windows, layout, text, widgets, trees, menus, tabs, tables, popups, and
  shapes in canvases), and `context::draw_plugins` sends event `gui.frame`
  to each plugin in turn, inside the host's frame.
  - The module checks every call against what the plugin has open. Calls
    ImGui would assert on fail for the plugin instead, and anything left
    open is closed after the plugin's turn.
  - A plugin's window ids are scoped to the plugin, and its titles show
    the plugin's id. Modal dialogs need `gui.modal`; overlays and windows
    without a title bar need `gui.overlay`.
  - Windows, scopes, shapes, texts and lists are bounded per frame.
  - It links the host's ImGui (`FORGE_IMGUI_TARGET`) or fetches Dear ImGui
    1.93.1 (`forge::imgui`, with no backend).
  - `examples/imgui`: GLFW and OpenGL 3, a to-do list and an oscilloscope
    in Lua, with live reload. It also runs headless.
  - Built in the `modules` preset.
- Services on objects the host owns: `registrar::bind(object)` and
  `bind(name, object)` register them with every public method (by
  reflection), without taking them, so the host and plugins call the same
  object. In `add_library<^^ns>(args...)` and `forge::bind_library`, an
  argument that is a service's own class is bound that way, before trying to
  make one from the arguments. `FORGE_BIND_ANNOTATED(r, objects...)` takes
  the objects too, so a header's annotated services and events register in
  one call (#1).
- Plugins emit the host's events it lets them: `forge::event{..., permission,
  forge::plugins_emit}` (ABI: `FORGE_EVENT_PLUGINS_EMIT`, in the signature's
  flags; older hosts refuse such an event). A plugin lists it in
  `integration.events.emit` without arguments (or with the host's), and needs
  the event's permissions to emit it. `check_emit(plugin, const Event&)` for
  backends checks them; `Event::plugins_emit` (#1).
- Logging from WebAssembly plugins: import `forge.log(level, ptr, len)`, to
  the host's log sink, tagged with the plugin's id, from workers too. Rust:
  `forge_sdk::log::{write, trace, debug, info, warn, error}` and macros
  `forge_sdk::info!`... formatted like `format!` (#1).
- `Events::broadcast` (and `broadcast_with`, typed): delivers an event to
  every subscriber, whatever each returns, with a callback after each one.
- `FORGE_ANNOTATE(...)`: an annotation (`[[= ...]]`) that editors without
  reflection (`FORGE_TOOLING_ONLY`) still parse, for public headers.
- A schema made for library `name` (`forge_add_services ... LIBRARY name`,
  `FORGE_ANNOTATED_SCHEMA`) is that of the namespace annotated
  `forge::library("name")`, when there is one, including in
  `forge::modules`. Otherwise it is every annotated declaration, as before.
- `Registry::add_library` with a C++ init: a `registry_error` carries the
  exception's message.
- Forge's CMake functions work in a project that `add_subdirectory()`s
  forge: their default directories used to be variables of forge's own
  directory only.
- `forge::worker_only` (`FORGE_METHOD_WORKER_ONLY`, `FORGE_WORKER_ONLY`):
  a method that blocks, callable from plugins' tasks only. A call from a
  main instance is `DENIED`. Time spent in it doesn't count against the
  task's `call_timeout`. The schema is version 5 (`worker_only`).
- Runtimes check signatures: `Config::trust`, `Policy::on_verify`,
  `plugin_info::signature`. Outside development mode only packages signed by
  a trusted key, whose publisher is the manifest's `plugin.publisher`, load.
  Grants are kept under the signer's key id. `Config::require_signed_libraries`
  (on with `FORGE_SIGNING`) makes `Registry::load_library` require a trusted
  `<file>.sig`; `Registry::require_signed_libraries` does it for a registry
  of your own.
- CMake: `SIGN_KEY` on `forge_add_lua_plugin`, `forge_add_rust_plugin` and
  `forge_add_library`; `forge_add_signing_key`. The examples are signed by a
  key their build makes.

- Permissions, declared (docs/permissions.md). A service's own are scoped
  under its name (`user.write`); global ones (`networking`) are declared by
  the host (`Registry::declare_permission`) or a library
  (`registrar::permission`). Methods need them by annotation
  (`[[= forge::perm::scoped("write")]]`, `[[= forge::perm::global("networking")]]`,
  on a class or namespace for each of its methods) or by hand
  (`.method<&f>("f", {}, forge::requires_("user.write"))`), and an event by
  its declaration (`forge::event<...>{"user.changed", {"id"}, "user.observe"}`).
  `Registry::permissions()`, `Method::permissions`, `Event::permissions`;
  generated bindings document what each method needs.
- Permissions, enforced. A package lists those it needs in its manifest
  (`[permissions] required`, `optional`); methods needing others are not
  linked (a wasm import fails, the Lua method doesn't exist), and calls
  needing one not granted fail with `denied`. `Config::policy.on_install`
  decides what a package is granted (default: its required ones); a
  required one refused, or unknown to the host, and it is not loaded.
  `Runtime::grant`, `revoke` and `granted`. An event's permission must be
  listed to subscribe, and granted to get it. Plugins without a manifest
  (the host's own, development mode) hold every permission.
- Plugins check and ask for permissions: `forge.permissions.has`,
  `granted`, `request(name):then_(function(granted) ... end)` in Lua;
  `forge_sdk::permissions::has` and `request(name)?.then(...)` in Rust; the
  `forge.permission` and `forge.request` wasm imports. A request goes to
  `Config::policy.on_permission_request`, which replies once, now or later,
  from any thread; the plugin gets the answer on a later pump.
  `plugin_host::request_permission` and `plugin::answer` for backends.
- Grant stores (`<forge/grants.hpp>`): `Config::grants` keeps the host's
  decisions between runs, keyed by plugin id and signer, so an update is
  asked only about the permissions it adds. `file_grant_store(path)` (JSON),
  `memory_grant_store()` (the default), or your own `GrantStore`.
- Permission arguments reach the service: during a call,
  `forge::permission_arguments(name)` is the caller's `[permissions.<name>]`
  table as JSON, and `forge::caller()` its id.
- `examples/installer`: an install dialog and a run-time request, answered
  by a scripted user, and remembered in a grant file.
- docs/permissions.md.

- Plugins declare their own events in their manifest
  (`integration.events.emit`, with the types of their arguments), and the
  host no longer declares them for them. A plugin with a manifest emits only
  the events it declares (never the host's or another plugin's) and
  subscribes only to those it lists (`integration.events.subscribe`): the
  wasm `subscribe` import returns -2 otherwise, `emit` `DENIED`; Lua raises
  `denied`. `forge_sdk::event!` declares a plugin's event in Rust, with a
  typed `emit`.
- CMake: `PACKAGE <forge.toml>` on `forge_add_rust_plugin` and
  `forge_add_lua_plugin` writes a package (`<plugin dir>/<plugin.id>/`).
  Every example plugin is a package.
- `Runtime::discover(path)`: what a directory or package holds, as
  `forge::plugin_info` (id, type, path, manifest, state, why it is rejected),
  without running anything; `Runtime::load(info)` loads one. Plugin states
  (`forge::plugin_state`: discovered, verified, resolved, rejected, loaded,
  started, stopped) and `Runtime::info(id)`.
- A plugin loaded into a started runtime is started at once (`on_load`), and
  `Runtime::start` starts each plugin once.
- Packages: `Config::api_version`, compatibility ranges checked when a
  package loads, `forge::Policy` (`Config::policy`) with `on_incompatible`
  and `on_extension`, limits a manifest lowers (never raises), and imports
  limited to the services a manifest lists. `Runtime::plugin_manifest(id)`,
  and `load_plugin(manifest, bytes)` for a plugin from memory with its
  manifest.
- Plugin manifests (`<forge/manifest.hpp>`): `forge::read_manifest` reads a
  `forge.toml`, `forge.json` or `forge.yaml` strictly (unknown keys, wrong
  types, size and depth are errors) and validates it (`forge::validate`): the
  plugin id, semantic versions, compatibility ranges (`forge::semver`,
  `forge::version_matches`), limits, permissions and their arguments,
  imported services, and the events a plugin subscribes to and declares.
  CMake options `FORGE_MANIFEST_TOML` (on, with toml++), `FORGE_MANIFEST_JSON`
  and `FORGE_MANIFEST_YAML` choose the formats. Each is fuzzed by seeded
  mutation in the tests (`FORGE_FUZZ_ITERATIONS`, `FORGE_FUZZ_SEED`).
- Typed events and tasks. Host handlers get typed arguments
  (`events.subscribe(tick, [](int64_t dt) {...})`, structured types
  included). Plugins subscribe one handler per event, any number of them, and
  cancel them one by one. Tasks run a plugin's function on a worker with
  arguments of any type (Rust: anything the codec encodes; Lua: nil,
  booleans, numbers, strings and tables), and their result or error (with its
  code) comes back to a continuation at the next `Runtime::pump`. Generated
  Rust bindings define an event type per event, and LuaLS definitions type
  `forge.events.on` and `emit` for each.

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
