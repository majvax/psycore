# Forge architecture and roadmap

Status: agreed plan, 2026-12-17. Source of intent: [future.md](future.md).
This document says where Forge is today, where it is going, what changes on the
way, and in which order. Decisions marked **(decision)** were agreed on
2026-12-17. §15 lists them.

---

## 1. Goals

Forge is a sandboxed plugin system for C++ applications.

1. **Backend agnostic, like ImGui.** The kernel knows nothing about any plugin
   language. Backends (WebAssembly, Lua, then native) are separate modules,
   each turned on with a CMake option. Users can write their own.
2. **Services are plain C++.** Classes and functions become services through
   C++26 reflection and annotations (`[[= forge::service]]`). Nothing is written
   twice.
3. **Secure by default.** Each sandboxed plugin has its own memory and bounded
   CPU, memory and stack. It reaches nothing it wasn't given. That covers
   services, permissions, events and signatures.
4. **Strictly typed from end to end.** Signatures, events and tasks are typed.
   Plugins reach services through one explicit path
   (`forge.service.<name>`), not through ambient globals.
5. **Plugins have an identity.** A manifest declares who the plugin is, what it
   needs (required permissions) and what it may ask for (optional permissions).
   A signature proves who published it.
6. **The host stays in control.** Every policy decision is a hook with a
   sensible default: trusting a signer, granting a permission, accepting an
   incompatible plugin, storing grants. A UI library built on Forge can, for
   example, show an install dialog for optional permissions.
7. **Tooling through CMake.** Bindings for plugin authors (Rust, Lua and others)
   are produced by CMake functions. The host doesn't call
   `forge::write_*_definitions`, and no separate `forge-bindgen` binary is
   needed (see §9).
8. **Opt-in ready-made services ("modules").** Common capabilities, such as an
   HTTP client, ship as optional services with their permissions already
   designed. The host turns each one on with a CMake option and registers it
   like any other service (see §11).

Non-goals:
- Containing native code. Native plugins and shared libraries of services are
  *trusted*. Signing tells you who wrote them; it doesn't sandbox them.
- Shipping application features (UI panels, workflows) inside the kernel.
  Forge provides the mechanisms (manifest extensions, permissions, services).
  The application, or optional Forge modules, provide the features. A UI module
  (ImGui) is possible later but not planned now.
- Python, for now. In-process CPython can't be sandboxed, and a trusted-only
  Python backend isn't worth it yet (§10.3).

---

## 2. Where Forge is today (branch `forge-library`)

| Area | Today | Problem |
| --- | --- | --- |
| Backends | `detail::backend` and `detail::plugin` are internal. The wasm backend is always built, Lua with `FORGE_LUA` | A backend can't be made optional (wasmtime is mandatory) or written by a user |
| Call path | Each backend checks `any_thread`, argument counts and string limits on its own (e.g. `src/lua/plugin.cpp:466`) | The same rule is enforced twice, and a third backend would need a third copy |
| Types | `i32 i64 f64 bool str`, and `args` for variadic methods | No lists, records, optionals or results. `future.md` wants `result<std::vector<user>>` |
| Events | One `on_event(name, ...)` / `forge_on_event` entry point per plugin. Arguments are untyped | Every plugin writes a big dispatch switch. Wrong arguments are found at run time |
| Workers | `spawn(job: str, input: str)` → event `forge.worker(task, job, ok, output: str)` | Everything is passed as strings. The result comes back through the event switch |
| Lua surface | Services are globals, `require "name"` modules and `forge.services.name`, and colon calls work | Too many ways to call, ambient globals, and typos become nil |
| Identity | A plugin is the file's stem | No id, version, publisher or compatibility |
| Permissions | `Config::allow_service(plugin, service)`, all or nothing per service | No per-method or scoped permissions, no optional ones, no runtime grants |
| Trust | None ("verify signatures yourself") | No signatures for plugins or shared libraries |
| Lifecycle | load → start → stop, then destruction | No unload or reload of one plugin, and no explicit states |
| Bindings | `forge::write_rust_bindings` / `write_lua_definitions` called from the host's own `main`. `forge-bindgen` loads shared libraries (and runs their init) to read signatures | Host code is polluted, native init runs at build time, and cross-compiling is impossible |

What stays: the C ABI as the boundary with native code, reflection-driven
binding, per-plugin sandboxes and limits, bounds-checked guest memory, the
re-entrancy rules, failure isolation (a failing plugin never takes the host
down), the in-tree Lua compiled as C++, and the CMake presets and tooling.

---

## 3. Target architecture

```
                 ┌──────────────────────── host application ────────────────────────┐
                 │  services ([[= forge::service]])   policy hooks   grant store      │
                 └───────────────┬──────────────────────────┬─────────────────────────┘
                                 │ registrar (C ABI v4)      │ forge::Policy
┌────────────────────────────────▼──────────────────────────▼─────────────────────────┐
│ kernel                                                                               │
│   registry ── schema (services, methods, types, events, permissions)                 │
│   packages ── manifest (TOML) ── signature verification ── trust store               │
│   lifecycle ── discovered → verified → resolved → loaded → started → stopped         │
│   permissions ── declared, required/optional, granted (per plugin, revocable)        │
│   call path ── one checker for every backend: permission, thread, types, limits      │
│   events (typed) ── tasks (typed) ── log                                             │
└───────┬──────────────────┬──────────────────┬──────────────────┬────────────────────┘
        │ forge::backend   │                  │                  │ forge::service
   ┌────▼────┐       ┌─────▼────┐       ┌─────▼─────┐      ┌─────▼─────┐
   │  wasm   │       │   lua    │       │  native   │      │  modules  │
   │sandboxed│       │sandboxed │       │ trusted   │      │ http, …   │
   └─────────┘       └──────────┘       └───────────┘      └───────────┘
   FORGE_BACKEND_WASM FORGE_BACKEND_LUA  FORGE_BACKEND_NATIVE FORGE_MODULE_HTTP
```

Rules:
- The **kernel** depends on no backend and no third-party runtime (no wasmtime,
  no Lua). It depends on **glaze** (header-only, C++23), for manifests, the
  `.forge.json` schema and grant files, and on **Monocypher** for signatures,
  which `FORGE_SIGNING=OFF` compiles out. **(decision)** glaze is required:
  one serializer everywhere, and no build without it to maintain. It is a
  modern C++ library that uses C++26 reflection when available, so it reads
  the same structs Forge reflects over, with no extra metadata to write.
- A **backend** only converts between its language's values and `forge_value`s
  and runs code. It never decides whether a call is allowed. The kernel's call
  path does that.
- **Policy** lives in the host, behind `forge::Policy`. Forge ships a default
  policy, so that nothing has to be written for the common case.

### Proposed layout

```
include/forge/
  forge.hpp          everything below
  abi.h              C ABI v4 (C99)
  value.hpp          values, codec for composite types
  service.hpp        service SDK: annotations, bind, registrar
  event.hpp task.hpp typed events and tasks (host and library side)
  runtime.hpp        the runtime
  config.hpp         limits and options
  policy.hpp         hooks: trust, permissions, compatibility, grants
  permission.hpp     permission names, sets, grants
  manifest.hpp       the parsed manifest
  schema.hpp         the description of services/events/permissions (bindgen IR)
  backend.hpp        the backend interface (public: write your own)
  modules/http.hpp   opt-in modules (§11), one header each
src/
  kernel/            runtime, registry, events, tasks, call path, lifecycle, permissions
  package/           manifests (glaze: TOML, JSON, YAML), package loading, signatures (Monocypher)
  schema/            schema building, JSON (glaze), emitters (lua, …)
  backends/wasm/     wasmtime
  backends/lua/      Lua 5.4 as C++ (vm/)
  backends/native/   later
  modules/http/      the HTTP module
sdk/
  rust/forge-sdk     generates its bindings from schema JSON in build.rs
  lua/forge.lua      LuaLS definitions of the forge module
  c/forge_plugin.h   native plugins (later)
cmake/forge/         services.cmake, plugins.cmake, packages.cmake
tools/forge-sign/    key generation and package signing
```

`tools/forge-bindgen` disappears (§9). `src/core` becomes `src/kernel`, and
`src/wasm`/`src/lua` move under `src/backends/`.

---

## 4. Kernel

### 4.1 Plugin identity and lifecycle

A plugin is identified by its manifest's `plugin.id` (reverse DNS,
`[a-z0-9_-]` segments separated by dots, at most 128 bytes). A plugin without a
manifest (development mode, §6.4) gets the id `local.<file stem>`.

```
discovered ──verify──▶ verified ──resolve──▶ resolved ──load──▶ loaded ──start──▶ started
     │                    │                     │                 │                 │
     └──── rejected ◀─────┴─────────────────────┘                 └──── unloaded ◀──stop
```

- **discovered**: the package was found and its manifest parsed.
- **verified**: the signature was checked against the trust store, and the
  policy accepted the result (§8).
- **resolved**: compatibility was checked, imports were matched with the
  registry, and permissions were granted by the policy (§7).
- **loaded**: the backend instantiated it.
- **started**: `on_load` ran.

New public API: `Runtime::discover(path)` returns a `plugin_info` (manifest,
signature status, requested permissions) *without running anything*. That is
what an installer UI shows. Then `Runtime::load(info, grants)`,
`Runtime::unload(id)` and `Runtime::reload(id)`. `load_plugins(dir)` remains as
the one-line convenience that runs the whole chain with the policy.
*(Done in phase 5: `discover(path)` returns every package of a directory, or
the one package or file `path` is; `load(info)` (grants come with phase 6);
`unload_plugin(id)` and `reload_plugin(id)` keep their names. A loaded plugin
is `loaded`, `started` or `stopped`: `Runtime::info(id)`.)*

### 4.2 One call path

Every call from a plugin to a service goes through `kernel::invoke(plugin_ctx&,
method_id, std::span<const forge_value>)`, which checks, in order:
1. the method's permissions against the plugin's granted set (a precomputed
   per-plugin bitset over method ids, so the check is one lookup);
2. thread rules (`any_thread` for task workers);
3. argument types and limits (strings, list lengths, nesting depth);
4. then the native call, turning exceptions into errors.

Backends call it. They don't reimplement it. The Lua `any_thread` check, the
wasm string-limit checks and the like move into the kernel.

### 4.3 Public backend interface (`forge/backend.hpp`)

Today's `detail::host`, `detail::plugin`, `detail::backend` and
`detail::worker` become public and versioned (`FORGE_BACKEND_API_VERSION`):

```cpp
class backend {
public:
    virtual std::string_view type() const = 0;            // manifest runtime.type: "wasm", "lua"
    virtual std::span<const std::string_view> extensions() const = 0; // dev-mode files
    virtual bool sandboxed() const = 0;                   // false: native
    virtual std::unique_ptr<plugin> load(plugin_context&, std::span<const uint8_t> entrypoint) = 0;
};
```

- `plugin_context` gives a backend the plugin's identity, its granted
  imports (already filtered), limits (host limits lowered by the manifest),
  `invoke`, events, tasks and the log.
- The runtime registers the backends compiled in. `Runtime::add_backend()`
  adds the user's own.
- The kernel refuses `sandboxed() == false` backends unless
  `Config::allow_trusted_backends` is set *and* the policy approves the plugin.
  By default the plugin must also be signed (§8).

### 4.4 CMake options

| Option | Default | Notes |
| --- | --- | --- |
| `FORGE_BACKEND_WASM` | `ON` | wasmtime is only fetched or built when on |
| `FORGE_BACKEND_LUA` | `ON` | replaces `FORGE_LUA` (kept one release as a deprecated alias) |
| `FORGE_BACKEND_NATIVE` | `OFF` | trusted native plugins (§10.1) |
| `FORGE_MANIFEST_TOML` | `ON` | accept `forge.toml` |
| `FORGE_MANIFEST_JSON` | `OFF` | accept `forge.json` |
| `FORGE_MANIFEST_YAML` | `OFF` | accept `forge.yaml` |
| `FORGE_SIGNING` | `ON` | Monocypher, signature verification |
| `FORGE_SHARED_LIBRARIES` | `ON` | unchanged |
| `FORGE_MODULE_HTTP` | `OFF` | the HTTP client module (§11), glaze's networking |

With every manifest format off, only development mode can load plugins (§6.2).

A build with every backend off still compiles the kernel. That makes it a CI
configuration, and it proves the kernel doesn't depend on any backend.

---

## 5. Types, events and tasks

### 5.1 Type system (ABI v4)

| Forge type | C++ | Rust | Lua |
| --- | --- | --- | --- |
| `i32 i64 f64 bool str` | as today | as today | as today |
| `bytes` | `std::span<const std::byte>`, `std::vector<std::byte>` | `&[u8]`, `Vec<u8>` | string |
| `list<T>` | `std::vector<T>`, `std::span<const T>` | `Vec<T>`, `&[T]` | sequence table |
| `record` | an aggregate struct, fields by reflection | generated struct | table with named fields |
| `option<T>` | `std::optional<T>` | `Option<T>` | value or nil |
| `result<T>` | `std::expected<T, forge::error>` | `Result<T>` | the value, or a raised error |
| `args` | `const forge::args&` | variadic tuple | `...` |

- Records are found by reflection (`nonstatic_data_members_of`), named after the
  type, and registered once in the schema. Nesting is bounded by
  `Limits::max_value_depth`.
- `forge::error` carries a code (`denied`, `invalid_argument`, `not_found`,
  `failed`, or user-defined) and a message, so plugins can tell "permission
  denied" from "the service failed". A method throwing an exception still works
  and becomes `failed`.
- Over the C ABI, composite values travel as a `forge_value` of type
  `FORGE_TYPE_BLOB` holding a compact binary encoding. The same codec serves
  wasm (copied into guest memory), events, tasks and native libraries.
- **Codec: a spike in phase 2.** There are two candidates:
  - glaze's **BEVE** binary format: free and fast on the C++ side, but the
    Rust SDK (running inside wasm) and the Lua backend need decoders. The
    spike checks for a usable Rust implementation, its code size in wasm, and
    how strictly it validates hostile input.
  - a minimal **Forge encoding**: schema-driven, little-endian,
    length-prefixed, no field names on the wire. Fully under our control, and
    roughly 300 lines each in C++ and Rust.

  Choose BEVE if it decodes safely and compactly in Rust. Otherwise write the
  Forge encoding. Either way, the codec stays behind one internal interface,
  so it can be replaced.

  **Spike result (2026-12-17): the Forge encoding (decision).** The `beve`
  crate (11.2.1, serde, `default-features = false`) decodes and validates
  well, but it adds **~135 KB** to a release wasm plugin (16.8 KB → 151.5 KB
  for a plugin decoding a `Vec<struct>`, `opt-level = "s"`, LTO, stripped).
  Today's example plugins are 23–50 KB, and every worker instance loads its
  own copy. The Forge encoding is generated per type by bindgen (plain Rust,
  no serde), so it costs a few KB.

  It is also faster. A native Rust benchmark (release, LTO) decoded the same
  owned structs, with UTF-8 validation on both sides:

  | Case | Forge encoding | `beve` (serde) |
  | --- | --- | --- |
  | decode 10 records (`Vec<User>`) | 1.4 µs | 2.4 µs (1.7× slower) |
  | decode 1000 records | 211 µs | 268 µs (1.3× slower) |
  | encode 1000 records | 12 µs | 34 µs (2.9× slower) |
  | decode 100 000 `f64` | 26 µs | 295 µs (11× slower) |
  | size of 1000 records | 49 KB | 63 KB |

  BEVE is self-describing (a type tag per value), and the serde path decodes
  numeric arrays one element at a time. A schema-driven decoder skips both.
  BEVE's speed comes from glaze's C++ implementation, which doesn't help
  inside a Rust plugin. glaze stays the C++ serializer for JSON,
  TOML and YAML. BEVE could still be used where size doesn't matter (native
  libraries, host tooling).
- **(decision)** Keep Forge's own core-wasm ABI, and don't move to the
  WebAssembly Component Model before 1.0. The Component Model has records,
  lists and results natively. But it would tie the type system to wasm while
  Lua and native backends need the same types, it adds wit-bindgen to every
  plugin build, and today's build disables it in wasmtime for a smaller attack
  surface. To be revisited after 1.0.

### 5.2 Typed events

Events are declared, like methods, with a signature and an optional permission:

```cpp
// host or library
inline constexpr forge::event<int64_t /*dt*/> tick{"app.tick"};
inline constexpr forge::event<std::string_view /*player*/> player_joined{"app.player_joined",
                                                                         forge::perm::global("players.observe")};
r.event(tick);  r.event(player_joined);      // or found by reflection on annotated services

tick.send(dt);                                // type-checked at compile time
```

Plugins subscribe **per event, with a handler**. There is no more central
`on_event` switch:

```lua
local events <const> = forge.events
events.on("app.tick", function(dt) ... end)          -- arguments checked against the declaration
local sub <const> = events.on("app.player_joined", greet)
sub:cancel()
```

```rust
#[derive(Default)]
struct MyPlugin;
#[forge::plugin]
impl MyPlugin {
    #[on(app::Tick)]                     // generated typed event from the schema
    fn tick(&mut self, dt: i64) -> Result<()> { ... }
}
```

- At the core wasm level a single dispatch export stays, because a module can't
  export a closure: `forge_dispatch(handler_id, payload ptr, len) -> i32`. The
  Rust SDK hides it, and the guest ABI documents it.
- Plugins can declare their own events (`integration.events.emit` in the
  manifest, with types). Emitting an undeclared event, or one with the wrong
  types, is an error.
- Subscribing needs the event's permission if it has one. Subscriptions must
  be listed in the manifest (`integration.events.subscribe`) unless the plugin
  is in development mode.

### 5.3 Typed tasks (replacing workers)

```lua
local tasks <const> = forge.tasks
function plugin.tasks.resize(w, h)            -- runs on a worker, in its own state
    return image.resize(w, h)                  -- any_thread services only
end

tasks.spawn("resize", 640, 480):then_(function(ok, result_or_err) ... end)
```

```rust
#[task] fn resize(w: i32, h: i32) -> Result<Image> { ... }
spawn(resize, (640, 480)).then(|r: Result<Image>| { ... })?;
```

- Tasks are named functions with typed arguments and results, encoded with the
  §5.1 codec. No more strings.
- Completion is delivered to the continuation on the main thread by `pump()`,
  not through `on_event("forge.worker")`.
- The manifest lists tasks (`integration.tasks`), so the kernel knows their
  signatures before any spawn.
- The worker pool, per-thread instances and "replace the instance after a trap"
  behave as today.

---

## 6. Manifest and packages

### 6.1 Formats: TOML, JSON or YAML **(decision)**

- The manifest is one C++ struct, `forge::manifest` (`<forge/manifest.hpp>`).
  Each format is parsed into one schema-less tree (TOML 1.0 by toml++, JSON and
  YAML 1.2 by glaze). The free-form parts (permission arguments, extensions)
  are taken out as JSON text, and the rest is read by glaze's strict reader
  into the struct. So the three formats can never disagree on fields or types.
  *(Done, phase 5. glaze's own TOML reader was the plan, but it refuses the
  free-form tables `[permissions.<name>]` and `[extensions.<name>]` need.
  toml++ is pinned past 3.4.0, which asserts, in release builds assumes, on
  input the fuzz tests found.)*
- Each format sits behind a CMake option (§4.4). TOML is the only one on by
  default and the one the documentation uses. JSON suits generated manifests,
  and YAML suits hosts whose users already write YAML.
- A package has **exactly one** of `forge.toml`, `forge.json` or `forge.yaml`.
  Two is an error, so a signed package never has ambiguous content.
- Parsing is strict. Unknown keys are an error (glaze's `error_on_unknown_keys`)
  except in permission arguments and under `extensions`. There are size and
  depth limits (64 KiB, 16 levels), and dates and times are refused. A manifest is untrusted input. The loader is fuzzed in each enabled
  format (phase 5).
- YAML caveat: implicit typing (`no` → false, `1.0` → number) can surprise
  authors. Fields where it matters (`version`, ranges) are strings in the
  struct, so a YAML number there is refused with a clear message rather than
  converted.

### 6.2 Location: a package directory **(decision)**

```
com.example.crm/
  forge.toml          the manifest
  plugin.wasm         runtime.entrypoint
  assets/...          anything else the plugin ships (read through a service, never directly)
  forge.sig           signature over forge.toml and every file (§8)
```

- A directory is the canonical form: one manifest per plugin, readable by
  humans and installers without loading any code.
- An archive form (`.forgepkg`, a zip with the same content) comes **after
  1.0** **(decision)** and will install into a directory.
- **Embedded manifests** are accepted for single-file wasm plugins as a custom
  section `forge.manifest`. The Rust SDK writes it from the crate's metadata
  (`[package.metadata.forge]`). There is no embedded form for Lua; a
  development-mode Lua file has no manifest.
- **Development mode** **(decision)**: a bare `.wasm` or `.lua` file loads as
  today, with id `local.<stem>`, only if the host opts in with
  `Config::development_mode` (default `false`, in every build type). It is
  unsigned and gets no permissions except what the policy grants explicitly.
  That makes it useful for modding and quick scripts, and safe to leave off.

### 6.3 Schema

Starting from the example in future.md. Forge reads the core sections. Anything
application-specific goes under `[extensions.<name>]` and is handed to the host
through a hook, so Forge never has to know what "ui" or "workflows" mean.

```toml
manifest_version = 1

[plugin]
id = "com.example.crm"
name = "CRM Integration"
version = "1.0.0"
publisher = "example"            # must match the signing key's publisher (§8)
description = "Integrates CRM capabilities into the core system."

[compatibility]
forge = "^1.0"                   # Forge's own version (the "kernel")
api = "^2.0"                     # the host application's API version (Config::api_version)

[runtime]
type = "wasm"                    # a backend's type()
entrypoint = "plugin.wasm"
memory_limit = "256MB"           # may only lower the host's limits, never raise them (B, KB, MB, GB, KiB, MiB, GiB)
call_timeout = "30s"             # ms, s, m
fuel_per_call = 1000000          # wasm

[permissions]
required = ["customers.read"]    # refused to load if not granted
optional = ["customers.write", "reports.create", "net.http"]   # may be granted later, or never

[permissions.net.http]           # arguments of a listed permission (the HTTP module's, §11)
hosts = ["api.example-crm.com"]

[integration]
services = ["customers", "reports"]                # imports. Others are not linked

[integration.events]
subscribe = ["customer.created", "customer.updated"]
emit = [{ name = "crm.synced", args = ["count: i64"] }]   # the plugin's own events: "name: type", or a type

[extensions.ui]                   # for the host: Forge passes it to Policy::on_extension
extensions = ["dashboard.panel", "navigation.item"]

[extensions.storage]
namespace = "crm"
quota = "100MB"
```

Changes from future.md, and why:
- `capabilities` was dropped: it overlaps permissions and services. What a
  plugin may do is what it is granted. What it uses is what it imports.
- `kernel` / `core_api` were renamed `forge` / `api`. Both are semver ranges.
  The host declares `Config::api_version`. A mismatch calls
  `Policy::on_incompatible` (default: refuse).
- `security.signed` was dropped. Whether a plugin is signed is a fact (the
  signature file exists), not a claim. Whether it must be is the host's policy.
- Storage and UI moved to `extensions`, which keeps the kernel generic.
  Storage may become an optional Forge module (a service with quotas) later.
- `[security]` was dropped, like `security.signed`: network access is a
  permission, not a claim.
- `integration.tasks` was dropped: a plugin's tasks are its exports
  (`forge_task_<name>`, `plugin.tasks`), found when it loads.
- `integration.events.emit` declares the plugin's own events, with their
  argument types, instead of the host declaring them for it.
- Ids starting with `local.` are reserved for development mode.

### 6.4 Rules

- A manifest's limits can only lower `Config::limits`.
- Imports not listed in `integration.services` are not linked (wasm) or not
  visible (Lua).
- A permission in `required` or `optional` must be declared by some service or
  by the host. An unknown permission is an error, which catches typos.

---

## 7. Permissions

### 7.1 Model

- **Permission names**: `<service>.<scope>` for scoped permissions
  (`user.write`), or a bare name for global ones (`networking`). Global
  permissions are declared by the host (`registry.declare_permission("networking",
  "Access the network")`). Scoped ones are declared by the service.
- **Declared on services** by annotation. Class-level annotations apply to every
  method. Method-level ones add to them:

```cpp
class [[= forge::service, = forge::perm::scoped("read")]] user_t {
public:
    auto get(int64_t id) -> std::expected<user, forge::error>;          // needs user.read

    [[= forge::perm::scoped("write")]]                                  // user.read + user.write
    [[= forge::perm::global("networking")]]                             // + networking
    auto fetch_and_update() -> std::expected<std::vector<user>, forge::error>;
};
```

  (A class annotation goes after the class key: `class [[= ...]] user_t`. That is
  where C++26 attaches it to the class.)
- **Manual registration** says the same thing: `.method<&user_t::fetch>("fetch",
  {}, forge::requires_("user.write", "networking"))`. **C ABI v4**:
  `forge_signature` gains `const char* const* permissions` and a count, and
  `forge_registrar` gains `declare_permission` and `add_event`.
- **Events and tasks** can carry permissions too (§5.2).

### 7.2 Enforcement (the kernel, automatically)

1. At resolve time, every `required` permission must be granted, or the plugin
   is refused. Any permission the plugin uses must be listed in its manifest,
   so a plugin can never hold a permission it didn't declare.
2. Methods whose permissions are all within `required ∪ optional` are linked.
   Methods needing an undeclared permission are not linked: a wasm import fails
   to link, and in Lua the method doesn't exist.
3. At call time, `kernel::invoke` checks the granted bitset. A call without the
   grant fails with `forge::error{denied}`: a Lua error (catchable by `pcall`) or
   a Rust `Err(Error::Denied)`.
4. Grants change at run time on the main thread (`Runtime::grant`, `revoke`).
   Workers see a snapshot taken when their task starts.

Native code (shared libraries, native plugins) is checked the same way when it
calls through Forge, but it can bypass Forge entirely. This is documented as
cooperative, not a security boundary.

### 7.3 From plugins

```lua
local user <const> = forge.service.user
local perm <const> = forge.permissions

local ok, users = pcall(user.fetch_and_update)       -- error "denied" if not granted

if perm.has("networking") and perm.has("user.write") then
    print(#user.fetch_and_update())
end

perm.request("user.write"):then_(function(granted) ... end)   -- an optional permission, asks the host
```

`forge.permissions` is built in rather than a registry service, because it
needs the caller's identity: `has(name)`, `granted()` and `request(name)`.
`request` only works for `optional` permissions and goes to
`Policy::on_permission_request`. **(decision)** Permissions are always spelled
by their full name (`"user.write"`). There is no `has(service, scope)` form,
so a permission is written the same way in code, manifests and logs.

### 7.4 Host hooks (`forge::Policy`)

```cpp
struct Policy {
    virtual ~Policy() = default;
    // §8: accept a plugin given its signature status. Default: signed by a trusted key, or dev mode.
    virtual bool on_verify(const plugin_info&, const signature_status&);
    // At resolve: what to grant. Default: required ones if trusted, nothing optional.
    virtual permission_set on_install(const plugin_info&, std::span<const permission> required,
                                      std::span<const permission> optional);
    // A running plugin asks for an optional permission. May answer later (async UI).
    virtual void on_permission_request(const plugin_info&, const permission&, grant_reply reply);
    virtual bool on_incompatible(const plugin_info&, const compatibility_error&);   // default: false
    virtual void on_extension(const plugin_info&, std::string_view name, const toml_view&); // [extensions.*]
};

struct GrantStore {          // where decisions persist between runs. Default: in memory only.
    virtual std::optional<permission_set> load(std::string_view plugin_id, const key_id& signer) = 0;
    virtual void save(std::string_view plugin_id, const key_id& signer, const permission_set&) = 0;
};
// forge::file_grant_store: a ready-made one, persisted as JSON with glaze.
```

**(decision)** Grants are keyed by **plugin id + signing key**, not by
version. An update from the same publisher keeps its grants. If the update
requests permissions that weren't granted before, `on_install` runs again,
with only the new ones. A different key (or an unsigned development plugin) is
never matched with stored grants.

A UI library built on Forge implements `on_install` and
`on_permission_request` as dialogs, and `GrantStore` with its settings file.
`Config::allow_service` is removed: its job is done by `on_install` and by
`integration.services`.

---

## 8. Signing and trust

- **Algorithm**: Ed25519 (RFC 8032), using Monocypher (small, vendorable C,
  public domain/BSD) with its optional SHA-512 module, so keys and signatures
  interoperate with OpenSSL and other tools. Behind `FORGE_SIGNING`.
- **What is signed**: `forge.sig` holds a canonical list of
  `(path, size, SHA-512)` for `forge.toml` and every file in the package, the
  key id, and the signature over that list. Verification hashes every file. A
  missing, extra or modified file fails.
- **Trust store**: `forge::TrustStore` holds public keys with an id, a
  publisher name and a scope (plugins, libraries, or both). The host fills it
  (embedded keys, a config file, an OS store). `plugin.publisher` must match
  the key's publisher.
- **Outcome**: `signature_status` = unsigned, valid-trusted, valid-untrusted
  (unknown key), invalid. `Policy::on_verify` decides. Default: invalid is
  always refused, trusted is accepted, unsigned is accepted only in development
  mode, and an untrusted key is refused.
- **Shared libraries of services ("trusted services")**: the same signature,
  checked by `Registry::load_library` when `Config::require_signed_libraries` is
  set (default on when `FORGE_SIGNING` is on). This needs care: the file is
  verified, then loaded by path, which leaves a window between check and use.
  It is documented: load only from directories untrusted users can't write. On
  Linux it can later be closed by loading from a sealed `memfd`.
- **Tooling**: `forge-sign keygen`, `forge-sign sign <package> --key`,
  `forge-sign verify`, plus a `SIGN_KEY` argument on the CMake package
  functions (§9).
- Not in scope: revocation lists and timestamping. Hooks are left for them
  (`TrustStore::is_revoked`).

---

## 9. Bindings without `forge-bindgen`

### 9.1 Why the binary can go

Today, `forge-bindgen` *loads* a shared library and *runs* `forge_library_init`
to find out what its services look like. That has four problems:
- it runs native init code at build time, which constructs every service;
- it can't work when cross-compiling (it has to load a library built for the
  target);
- it doesn't cover services linked into the application, which is why the host
  has to call `forge::write_rust_bindings` from its own `main`;
- it is one more installed tool to build, version and keep in step with the ABI.

The information it extracts is known **at compile time**. Reflection already
reads every signature, parameter name and (soon) permission when the service
is bound. Nothing needs to run to know it.

### 9.2 Replacement

1. **A schema is the only artifact.** `forge::schema` (services, methods,
   types, records, events, permissions, any_thread flags, doc comments later)
   is serialized as versioned JSON (`<name>.forge.json`) with glaze, from the
   same structs the kernel uses. Every emitter reads only the schema.
2. **The schema is produced at compile time** by
   `forge::schema_of<^^services...>()` / `forge::annotated_schema()`. It is a
   consteval walk over annotated classes and namespaces that needs no
   instance and runs no service code.
3. **CMake drives it.** `forge_add_services()` takes the headers that declare
   the services and generates a tiny translation unit that includes them and
   prints the schema. It compiles that TU into a throwaway executable for the
   *build* machine and runs it. The schema is the same on every target, so
   cross-compiling works. The user writes no `main` code, and nothing is
   installed.
4. **Emitters**:
   - **Rust**: `forge-sdk`'s `build.rs` reads schema JSON
     (`FORGE_SCHEMA`, a path list) and generates `forge_sdk::services` itself.
     The C++ Rust emitter (`src/bindgen/rust.cpp`) is deleted. Plugin authors
     of a third-party application only need the application's `.forge.json`.
   - **Lua**: the LuaLS definitions are generated by the same CMake step (the
     emitter is linked into the throwaway generator).
   - Later: a C header for native plugins.
5. **Shipping**: `forge_add_library()` installs `<name>.forge.json` next to the
   `.dll`/`.so`. Whoever ships services ships their schema, and plugin authors
   never need to load the library.

### 9.3 CMake surface

```cmake
# Services, embedded in the app or as a shared library. Writes <name>.forge.json and <name>.lua.
forge_add_services(app_services
    HEADERS src/services/scores.hpp src/services/console.hpp
    [SHARED]                 # a .dll/.so loaded with Registry::load_library; default: a static library to link
    [SIGN_KEY keys/vendor.key])
target_link_libraries(app PRIVATE app_services forge::forge)

# Plugins: build, write the manifest into a package directory, optionally sign.
forge_add_plugin(crm TYPE wasm MANIFEST plugins/crm/forge.toml CARGO plugins/crm/Cargo.toml
                 SERVICES app_services [SIGN_KEY keys/dev.key])
forge_add_plugin(tally TYPE lua MANIFEST plugins/tally/forge.toml SOURCES plugins/tally/main.lua
                 SERVICES app_services)
```

Replaced: `forge_add_library`, `forge_add_rust_bindings`,
`forge_add_rust_plugin`, `forge_add_lua_definitions` and
`forge_add_lua_plugin`. Old names stay one release as thin wrappers with a
deprecation message.

### 9.4 What is lost, and the escape hatches

- **Services registered by hand** (`r.service<T>(...).method<&T::f>("other_name")`)
  are runtime calls, so the consteval walk can't see them. Two options:
  - prefer annotations (`[[= forge::name("other_name")]]` on a method covers
    renaming);
  - or call `Registry::schema()`, which returns the schema of whatever is
    registered at run time. The host can dump it in whatever way *it* chooses.
    That is an API, not a Forge-owned command-line flag.
- **Libraries written in C or another language** against `abi.h`: their
  authors write or dump a `.forge.json`, the same way.
- **Prebuilt libraries without a schema**: not supported. Ask the vendor for
  the `.forge.json`.

---

## 10. More backends

### 10.1 Native (C/C++ dynamic libraries), `FORGE_BACKEND_NATIVE`

- Trusted, not sandboxed. `sandboxed() == false`, so the host must opt in
  (`Config::native_plugins`), and the default policy requires a valid trusted
  signature, even in development mode. Bare files never load.
- Entry point `forge_plugin_init(const forge_plugin_host*, forge_plugin*)`
  (C ABI, `<forge/native.h>`). It gets the same service imports (function
  pointers to `forge::invoke` trampolines), events and tasks. The C++ SDK
  (`<forge/native.hpp>`) wraps it.
- Permission checks run because calls go through the kernel. Native code can
  still bypass them, which the docs say plainly.
- Limits (memory, time) are not enforced, also documented. Unload calls
  `on_unload` and then unloads the library.

### 10.2 Existing backends

- **wasm**: moves to `backends/wasm`, uses the kernel's call path and the v4
  codec, gains `forge_dispatch` and the `forge.manifest` custom section, and
  drops `forge_on_event` and `forge_worker`.
- **lua**: moves to `backends/lua`, gets the strict surface (§12), and uses the
  kernel's call path.

### 10.3 Python: dropped for now **(decision)**

CPython can't be sandboxed in-process, and restricted-Python approaches have a
long history of escapes. A trusted-only Python backend (like native) isn't
worth maintaining yet. If Python comes back, the likely route is a CPython
build compiled to wasm and run inside the wasm backend, which gets the full
sandbox at the cost of size and start-up time. Since the backend interface is
public (§4.3), users can still write their own.

---

## 11. Modules: opt-in ready-made services

Some capabilities are needed by most hosts and are easy to get wrong
security-wise. Forge ships them as **modules**: ordinary services (they go
through the same registry, call path and permissions as any other), compiled
only when their CMake option is on, and registered only if the host asks:

```cpp
runtime.registry().add_library("forge", [&](forge::registrar& r) {
    forge::modules::http::bind(r, {.timeout = 10s, .max_response_bytes = 4 << 20,
                                   .allowed_hosts = {"api.example-crm.com"}});   // host-side ceiling
});
```

### 11.1 HTTP (`FORGE_MODULE_HTTP`), the first module

- Built on `glz::http_client` (`glaze/net/http_client.hpp`,
  [docs](https://stephenberry.github.io/glaze/networking/http-client/)). It
  needs asio (glaze fetches standalone asio by default) and OpenSSL for HTTPS
  (`glaze_ENABLE_SSL`). On Windows it also links ws2_32 and crypt32. So
  `FORGE_MODULE_HTTP` brings in OpenSSL, which is one more reason the module is
  off by default.
- What glaze gives us, used as is:
  - Async calls with callbacks, running on glaze's own threads. Completions
    are handed to the kernel with `post` and delivered to the plugin's task
    continuation by `pump()`.
  - Certificate verification on by default (OS and OpenSSL trust stores).
    Forge never exposes a way to turn it off to plugins.
  - `max_response_body_size` (glaze default 100 MB, which Forge sets to the
    module's limit), connection pooling, and thread safety.
- What glaze doesn't do, so Forge does it:
  - **No timeout on ordinary calls.** Only streaming requests have one. The
    module enforces its own deadline on each async call and abandons the
    result when it expires (or uses `stream_request_v2`, whose `timeout`
    covers the headers, plus its own deadline for the body).
  - **Redirects**: glaze follows them only if `max_redirects(n)` is set, with
    no check on where they go. The module keeps `max_redirects(0)` and follows
    redirects itself, checking each hop against the allowlist and the address
    rules below, and capping the count.
  - **No hook to approve the resolved IP before connecting.** See the address
    rules below.
- If glaze's client turns out to be inadequate, the module's interface stays
  the same and its implementation changes.
- Service `net.http`: `get(url)`, `request(method, url, headers, body)` →
  `result<response>` (status, headers, body as `bytes`). Calls are asynchronous
  through typed tasks (§5.3). A plugin never blocks the main thread on the
  network.
- **Permissions (decision): per-host allowlist.**
  - The permission is `net.http`, with arguments in the manifest:
    `[permissions.net] hosts = ["api.example.com", "*.example.com"]`.
  - The effective allowlist is the intersection of the manifest's hosts, the
    host application's `allowed_hosts` ceiling, and what the policy granted. A
    UI can show "this plugin wants to reach api.example.com".
  - Address rules: loopback, private (RFC 1918, ULA), link-local and metadata
    addresses (169.254.169.254) are refused unless the host explicitly allows
    them. Each redirect hop is checked too (see above).
  - **The DNS-rebinding gap.** glaze resolves the name itself, so Forge can
    resolve and check the address *before* the call, but glaze may get a
    different answer when it connects. A hostile DNS server could answer
    "public" to Forge and "127.0.0.1" to glaze. Options, in order of
    preference:
    1. Contribute a resolver or connect-time hook upstream to glaze (an
       approve-endpoint callback before connect). That closes the gap cleanly.
    2. Until then, resolve and check in Forge, and document the remaining
       rebinding risk. The allowlist still limits it to hosts the plugin
       declared and the user granted.
    3. If the upstream hook never comes and the risk matters, swap the
       implementation for a client with a connect hook (libcurl's
       `CURLOPT_OPENSOCKETFUNCTION`, for instance). The module's interface
       doesn't change.
  - HTTPS only by default (`allow_plain_http` in the host config). Limits:
    timeout, response size and concurrent requests per plugin.
- Generic permission arguments (`[permissions.<name>]` tables passed to the
  module that declared the permission) are a kernel feature added in phase 6,
  so later modules (storage quotas, file roots) reuse it.

### 11.2 Later modules

- **storage**: a key-value store per plugin, with a quota
  (`[extensions.storage]` becomes `[permissions.storage]`).
- **ui** (ImGui): not planned now. If it comes, it will be a module like the
  others, gated by permissions, with Forge still not knowing about UI in the
  kernel.

---

## 12. Strict Lua surface

What future.md asks: no `hero.hp()` from nowhere. Services come from an explicit
handle.

| Today | Target |
| --- | --- |
| `scores.add(...)` (global) | removed |
| `require "scores"` | removed (`require` only loads the standard libraries and `forge`) |
| `forge.services.scores` | `forge.service.scores` |
| `scores:add(...)` | removed: a call through `:` passes the table as the first argument, which is refused with a clear error |
| unknown service or method → `nil`, then "attempt to call a nil value" | raises `unknown service 'scor'` / `unknown method 'scores.ad'` |
| plugin globals are free | strict globals: reading an undefined global raises, and new globals can only be created by the chunk's top level (`Config::lua.strict_globals`, on by default) |
| service tables are mutable | read-only (`__newindex` raises, metatable locked) |
| a failed call raises a string | raises a `forge.error` value (`code`, `message`, `__tostring`), so `pcall` callers can tell `denied` from `failed` **(decision: raise, not `nil, err`)** |

```lua
local plugin = {}
local hero <const> = forge.service.hero       -- the recommended style (<const> is Lua 5.4)

function plugin.on_load()
    forge.events.on("app.tick", function(dt) hero.heal(dt) end)
end

return plugin
```

`sdk/lua/forge.lua` and the generated definitions follow the new shape:
`forge.service` is a class with one field per service, so LuaLS completes
`forge.service.hero.` and flags unknown names.

---

## 13. C ABI v4 (`abi.h`)

Breaking. `FORGE_ABI_VERSION` goes from 3 to 4, and libraries built for v3
are refused with a clear message.
- `FORGE_TYPE_BYTES`, `FORGE_TYPE_BLOB` (composite values, §5.1). A
  `forge_type_desc` describes lists, records, options and results through
  indices into a type table passed at registration.
- `forge_signature`: `permissions`, `permission_count`, `result` may be a
  `result<T>`, and errors carry a `code`.
- `forge_registrar`: `declare_permission`, `add_event` (name, signature,
  permission), `add_type` (records).
- `forge_call`: `caller` becomes the plugin id. Add `error_code` to `fail`.
- New: `forge_plugin_host` / `forge_plugin_init` for native plugins (§10.1).

---

## 14. Roadmap

Each phase ends green on CI (all presets, sanitizers), with docs and examples
updated. Pre-1.0, so each phase may break the API. Breaks are listed in
CHANGELOG.md.

**Phase 0: Groundwork** (done. The decision records are in docs/adr/, one
per row of §15)
- Commit the current `forge-library` restructuring.
- Add `CHANGELOG.md` and short ADR files (`docs/adr/`) for the decisions in
  §15.
- Add glaze as a dependency (CPM, pinned version), and confirm that version
  has TOML, YAML and `glz::http_client`.

**Phase 1: Kernel and backends** (done 2026-12-17, except the lifecycle
states, which move to phase 5 with `Runtime::discover`. See CHANGELOG.md)
- Rename `src/core` → `src/kernel` and move the backends under `src/backends/`.
- Public `forge/backend.hpp` (`plugin_host` plays the role of the
  `plugin_context` of §4.3), and `Runtime::add_backend`.
- One call path (`forge::invoke`). Remove the duplicated checks from the Lua
  and wasm backends.
- Lifecycle states, `unload` and `reload`.
- CMake `FORGE_BACKEND_WASM/LUA`, a wasmtime-free build, and a no-backend CI
  configuration.
- Done when: a test backend written in `tests/` (a fake language) passes the
  same conformance suite as wasm and Lua.

**Phase 2: Schema, types and ABI v4** (done 2026-12-17)
- `forge::schema` and its JSON serialization (glaze). Registry → schema. (done)
- Codec spike first: BEVE or the Forge encoding (§5.1), judged on Rust
  support, wasm code size and hostile-input validation. (done: the Forge encoding)
- Composite types and the chosen codec. Records by reflection. (done: lists,
  options, bytes, records, validated by the kernel) `std::expected` and
  `forge::error` (done: a result is not a wire type; its error travels with
  `forge_call::fail` and a code, and every method can fail).
- ABI v4 (done, with wasm). Lua conversions (done). Rust SDK (done).
- Done when: `result<std::vector<user>>` round-trips through wasm and Lua, and
  every limit (depth, sizes) is tested with hostile inputs.

**Phase 3: Typed events and tasks** (done 2026-12-18. See CHANGELOG.md)
- `forge::event<T...>` and declared events. Per-event handlers in Lua
  (`forge.events.on`) and Rust (`#[on]`). `forge_dispatch`. (done: events are
  declared with `registrar::event`, also through the C ABI's `add_event`;
  plugin events are declared by the host until manifests (phase 5). Rust:
  `#[forge_sdk::plugin]` and `#[on(AppTick)]`, from a `forge-sdk-macros`
  crate, over a typed API usable by hand, `AppTick::on(Self::tick)`.)
- Typed tasks with continuations. Remove `on_event` dispatch, `forge_worker`
  and the `forge.worker` event. (done: `#[task]` in Rust, `plugin.tasks` in
  Lua; the old hooks are refused when a plugin loads. A wasm module exports
  each task, `forge_task_<name>`, so no list of tasks is kept by hand.)
- Done when: the examples contain no event switch and no string-encoded worker
  input.

**Phase 4: Strict Lua surface** (done 2026-12-18. See CHANGELOG.md)
- `forge.service`, strict globals, read-only service tables, no colon calls,
  errors for unknown names, `forge.error` values. Update the LuaLS definitions.
  (done: the tables are proxies, since Lua only calls `__newindex` for missing
  keys; the `forge` tables are strict too; `forge.error` values came with
  phase 2.)
- Can run in parallel with phase 3.

**Phase 5: Manifest and packages** (done 2026-12-18. The wasm custom section
`forge.manifest` is left for later, as decided: packages come first. See
CHANGELOG.md)
- `forge::manifest` read by glaze from TOML, JSON and YAML (CMake options),
  package directories, the wasm custom section, and development mode.
- Compatibility (`forge`, `api`), manifest limits (lower only),
  `integration.services` filtering, `[extensions.*]` → hook.
- `Runtime::discover`.
- Done when: every example plugin is a package, and the loader is fuzzed with
  malformed manifests in each format.

**Phase 6: Permissions** (done 2026-12-18. Workers read a plugin's grants
atomically at each call rather than a snapshot taken when the task starts: a
revoke applies to their next call. Events carry one permission, needed to
receive them; see docs/permissions.md and CHANGELOG.md)
- Annotations (`forge::perm::scoped/global`), declarations, and C ABI fields.
- Granted bitsets, call-time checks, grant and revoke.
- Permission arguments (`[permissions.<name>]`), passed to the declaring
  service.
- `forge.permissions` (Lua, Rust), `forge::Policy`, `GrantStore` keyed by id +
  signing key, and `file_grant_store`. Remove `Config::allow_service`.
- An example: a console "installer" that asks about optional permissions
  through the hook.

**Phase 7: Signing and trust** (done 2026-12-18. Key publishers follow
`plugin.publisher`'s rules. Packages are verified at `discover`, after their
manifest is read and checked against the signed hash, and the entrypoint is
checked again when it is read. `Policy::on_verify` takes the manifest and a
`signature_info`, and is not asked about invalid signatures or a publisher
mismatch. Development mode also loads unsigned libraries. CMake gained
`forge_add_signing_key`. See docs/signing.md and CHANGELOG.md)
- Monocypher. `forge.sig` format, verification, `TrustStore`, `on_verify`.
- `tools/forge-sign`, `SIGN_KEY` in CMake.
- Signed shared libraries (`require_signed_libraries`).
- Done when: tests cover tampered files, extra files, wrong publisher and
  unknown key.

**Phase 8: HTTP module** (after permissions and signing, so it ships with
real enforcement. Done 2026-12-18. The service is `http`, the permission
`net.http`. "Async through tasks" became `worker_only` methods: a task calls
them, and the time it spends in them doesn't count against its
call_timeout, so no asynchronous service ABI was needed. Every method goes
through glaze's `stream_request_v2`, the only public call that takes any
method and can be cut off at a deadline. Plain http connects to the checked
address with the name in `Host`, which closes the rebinding gap there; https
keeps it, documented in docs/http.md and tested where it can be. The
upstream glaze issue was dropped: the gap stays documented (docs/adr/0012).
See CHANGELOG.md)
- `FORGE_MODULE_HTTP`: the `net.http` service over `glz::http_client`
  (asio, OpenSSL), async through tasks.
- Per-host allowlist, address checks, redirects followed by Forge (glaze's
  `max_redirects(0)`), Forge's own deadlines, HTTPS only by default, and a
  body size limit.
- Open an upstream glaze issue or PR for a connect-time endpoint hook (closes
  the DNS-rebinding gap).
- Done when: SSRF tests pass (loopback, private ranges, a redirect to an
  internal address), the DNS-rebinding test passes or is marked as the known
  gap, and an example plugin calls an allowed API.

**Phase 9: Bindings through CMake** (done 2026-12-19. The schema is made in
a constant expression and written into an object file as text, which a
CMake script reads out: nothing is run, so cross-compiling needs no host
compiler, rather than the throwaway executable 9.2 planned. The walk is a
macro (`FORGE_ANNOTATED_SCHEMA`) because GCC evaluates `members_of` where
the consteval function is defined, not where it is called. Events and
declared permissions are annotated variables (`FORGE_EVENT`,
`FORGE_PERMISSION`). The Lua emitter is constexpr, in `<forge/describe.hpp>`,
public. See docs/bindings.md and CHANGELOG.md)
- The consteval schema walk, `forge_add_services`, `forge_add_plugin`, and
  schema-driven `build.rs` in forge-sdk.
- Delete `tools/forge-bindgen`, `src/bindgen/rust.cpp`, and
  `write_rust_bindings`/`write_lua_definitions` from the public API (the latter
  stays internal to the generator).
- Done when: the examples have no bindings code in their `main`, and a
  cross-compiled build produces the same `.forge.json`.

  Phase 9 could move earlier, right after phase 2, since it only needs the
  schema. Doing it late means the generator is written once for the final
  annotation set (permissions, events).

**Phase 10: Native backend** (done 2026-12-19. The ABI is `<forge/native.h>`,
with `forge_plugin_init(host, plugin)` filling in the plugin's hooks; the
host side is `src/backends/native`. The C++ SDK, `<forge/native.hpp>`, is
header-only. Opt-in is `Config::native_plugins`, and `backend::sandboxed()`
makes the runtime require a trusted signature, which development mode
doesn't relax, and refuse bare files. Each load runs a private copy of the
verified bytes, which also keeps two loads of one library apart. See
docs/native.md)
- Native backend and its C/C++ SDK.

After 1.0: the `.forgepkg` archive, a Component Model re-evaluation, a
storage module, possibly a UI module (ImGui), and possibly Python on wasm.

---

## 15. Decisions (2026-12-17)

Each is explained, with its context and costs, in [docs/adr/](docs/adr/README.md).

| Topic | Decision |
| --- | --- |
| Manifest formats | TOML, JSON and YAML, read by glaze into one struct. Each format behind a CMake option, TOML on by default. Exactly one manifest per package |
| Serializer | glaze, a required kernel dependency (manifests, schema, grant files) |
| Package form | A directory for 1.0. `.forgepkg` archive after 1.0 |
| Development mode | Bare `.wasm`/`.lua` files load only if the host sets `Config::development_mode` (default off, any build type) |
| Grant persistence | Keyed by plugin id + signing key. Re-ask only for newly requested permissions |
| Permission spelling | Full names only (`perm.has("user.write")`) |
| Lua call failures | Raise a `forge.error` (code, message). Catch with `pcall` |
| Wasm interface | Forge's own core-wasm ABI. No Component Model before 1.0 |
| Bindings tool | `forge-bindgen` removed. The schema is made at compile time and driven by CMake (§9) |
| Python | Dropped for now |
| Network permissions | `net.http` with a per-host allowlist, refusing private and loopback addresses by default |
| HTTP implementation | `glz::http_client`. Forge handles redirects and deadlines itself. DNS rebinding stays a documented gap until glaze has a connect hook |
| Modules | Opt-in, the first one (HTTP) right after permissions and signing. UI not planned now |
| Composite-value codec | The Forge encoding, generated per type (BEVE costs ~135 KB per wasm plugin, §5.1) |
