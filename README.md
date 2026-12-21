# Forge

A sandboxed plugin system for C++ applications: plugins in WebAssembly or Lua.

Your application exposes **services** (plain C++ classes and functions), and
plugins call them through **typed imports**. Each WebAssembly plugin runs in its
own [wasmtime](https://wasmtime.dev) sandbox: separate memory, bounded CPU time,
memory and stack, and no access to anything you didn't expose to it. Lua plugins
get the same services and limits, each in its own restricted Lua state.

C++26 static reflection writes the bindings: every public method of a class,
or every function of a namespace, becomes a service plugins can call.

```cpp
namespace [[= forge::library("app")]] app {                    // a library: what's annotated in it

class [[= forge::name("scores")]] FORGE_SERVICE scoreboard {
public:
    explicit scoreboard(game_state& game);
    int64_t add(std::string_view player, int64_t points);
    std::string leader() const;
};

FORGE_EVENT inline constexpr forge::event<int64_t> tick{"app.tick", {"dt"}};   // a declared, typed event

} // namespace app

forge::Runtime runtime;
runtime.registry().add_library<^^app>(game);  // scores (made with `game`): add(player, points), leader()
runtime.load_plugins("plugins");             // packages: wasm and Lua, each in its own sandbox
runtime.start();                           // their on_load hooks
tick.send(1);                              // to every handler of app.tick
```

A Rust plugin, compiled to WebAssembly:

```rust
use forge_sdk::prelude::*;
use forge_sdk::services::{AppTick, scores};  // generated from the host's declarations

#[derive(Default)]
struct MyPlugin;

#[plugin]
impl MyPlugin {
    #[on(AppTick)]
    fn tick(&mut self, dt: i64) -> Result<()> {  // the event's arguments, typed
        scores::add("ada", dt)?;      // a typed call into the host
        Ok(())
    }
}

impl Plugin for MyPlugin {}           // on_load, on_unload: optional
```

The same in Lua, the `main.lua` of its package:

```lua
local scores <const> = forge.service.scores   -- a misspelled name is an error, not a nil
local plugin = {}

function plugin.on_load()
    forge.events.on("app.tick", function(dt)
        scores.add("ada", dt)         -- a Lua error if the host refuses it
    end)
end

return plugin
```

## Features

- **Plugins in Rust (WebAssembly) or Lua**, side by side, under the same
  services, limits and permissions. Lua plugins need no build step; see
  [docs/lua.md](docs/lua.md). Other languages that compile to WebAssembly can
  follow the [guest ABI](docs/guest-abi.md).
- **Native plugins, for code you trust.** Shared libraries in C++
  (`forge/native.hpp`) or C (`forge/native.h`), at native speed. Their service
  calls are checked like every plugin's, but they are not sandboxed: the host
  turns them on (`Config::native_plugins`), and only packages signed by a key
  it trusts load. See [docs/native.md](docs/native.md).
- **Bindings written by reflection.** `registry.add_library<^^ns>(args...)`
  registers a namespace as a library: its `FORGE_SERVICE` classes and
  namespaces, events and permissions, the classes made from `args`. Or one at
  a time: `forge::bind<T>(r, "name", args...)` binds a class,
  `forge::bind<^^ns>(r)` a namespace, `r.bind(object)` an object the host
  keeps (an argument of `add_library` that is a service's class is bound
  that way too), and annotations do the rest:
  `struct FORGE_SERVICE logger_t {...}`, `FORGE_ANY_THREAD`, `FORGE_IGNORE`. The
  registrar also takes methods one by one, when you want other names.
- **Services where you want them.** In your own application, or in
  `.dll`/`.so`/`.dylib` files loaded at run time (`FORGE_LIBRARY()`). Shared
  library support can be compiled out entirely (`FORGE_SHARED_LIBRARIES=OFF`).
- **Typed from end to end.** Every method is imported as
  `<service>.<method>(<params>)-><result>`: a wasm plugin built against other
  services, or other signatures, is refused when it loads, and a Lua call with
  the wrong arguments raises an error. Records, lists and optionals cross too:
  structs in Rust, tables in Lua. Rust bindings and Lua editor definitions
  are generated from the host, so a wrong call doesn't compile (Rust) or is
  flagged by your editor (Lua).
- **Typed events and tasks.** Events are declared with the types of their
  arguments (`forge::event<std::string_view, int64_t>`): plugins subscribe a
  handler per event and get its arguments typed, and what anyone emits is
  checked against the declaration. Work for the thread pool goes to tasks,
  functions with typed arguments whose result comes back to a continuation.
- **Packages with a manifest.** A plugin is a directory with a `forge.toml`
  (or JSON, YAML): its id, version, the Forge and application versions it is
  made for, the services it imports, the events it emits, lower limits, and
  sections for your application. Manifests are read strictly and fuzzed; see
  [docs/packages.md](docs/packages.md). Bare files load in development mode.
- **Permissions.** Methods and events can need permissions (`user.write`,
  `networking`), declared by annotation. A package asks for them in its
  manifest, the host's policy grants them (an install dialog, a request at
  run time), a grant store remembers the answers, and every call is checked;
  see [docs/permissions.md](docs/permissions.md).
- **Signed packages and libraries.** Ed25519 signatures over every file of a
  package (`forge.sig`) or a library (`.sig`), made by `forge-sign` or by
  `SIGN_KEY` in CMake, checked against the keys the host trusts. Unsigned
  code loads in development mode only; see [docs/signing.md](docs/signing.md).
- **An HTTP module.** `forge::modules::http::bind` gives plugins service
  `http` (`FORGE_MODULE_HTTP`, off by default): only to the hosts their
  manifest lists and the host allows, HTTPS only, no private or metadata
  addresses, each redirect checked, with deadlines and size limits; see
  [docs/http.md](docs/http.md).
- **An ImGui module.** Plugins draw windows, widgets and shapes in the host's
  Dear ImGui through service `gui` (`FORGE_MODULE_IMGUI`, off by default),
  each in its turn of the frame. Every call is checked before ImGui sees it,
  and anything a plugin leaves open is closed. Its windows are its own, and
  dialogs and overlays need permissions; see [docs/imgui.md](docs/imgui.md).
- **Secure by default.** See [Security](#security).
- **Events** in both directions: the host and libraries call plugins back, and
  plugins notify the host and each other, whatever their language.
- **Workers.** Plugins run jobs on a thread pool, each in a separate instance.
  Only methods marked any-thread can be called from there, and methods that
  block (`forge::worker_only`) can only be called from there.
- **Backends of your own.** Each language is a backend (`FORGE_BACKEND_WASM`,
  `FORGE_BACKEND_LUA`, `FORGE_BACKEND_NATIVE`, any can be off). `Runtime::add_backend` adds yours
  ([forge/backend.hpp](include/forge/backend.hpp)). Every backend's service calls
  go through one kernel function (`forge::invoke`), so the rules are the same
  in every language.
- **Hot reload.** `unload_plugin` and `reload_plugin` replace one plugin
  while the others keep running.
- **A stable C ABI** (`forge/abi.h`, C99) between the host and native libraries.
- **Tooling.** CMake presets, a CMake package with helper functions, clangd,
  clang-format, clang-tidy, rust-analyzer, lua-language-server, sanitizers, CI.

## Requirements

| To build | You need |
| --- | --- |
| anything | CMake ≥ 3.25 and a C++ compiler with C++26 static reflection: GCC 16 (`-std=c++26 -freflection`, which `forge::sdk` turns on for you) |
| the runtime (`forge::forge`) | Rust (`cargo`, to build wasmtime), or a [prebuilt wasmtime C API](https://github.com/bytecodealliance/wasmtime/releases) (`FORGE_WASMTIME_ROOT`) |
| Lua plugins | nothing more: Lua 5.4 is fetched and built into the runtime (`FORGE_BACKEND_LUA`) |
| Rust plugins | Rust ≥ 1.85 with `rustup target add wasm32-unknown-unknown` |

## Using it in your project

```cmake
include(FetchContent)
FetchContent_Declare(forge GIT_REPOSITORY https://github.com/majvax/psycore GIT_TAG main)
FetchContent_MakeAvailable(forge)

# The services plugins call, declared in headers (FORGE_SERVICE...): their
# schema, app.forge.json, is written by the compiler, with nothing run.
forge_add_services(app_services HEADERS src/services.hpp LIBRARY app)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE app_services forge::forge)

# Plugins, built against those services.
forge_add_plugin(my_plugin TYPE wasm CARGO plugins/my_plugin/Cargo.toml MANIFEST plugins/my_plugin/forge.toml
                 SERVICES app_services)
forge_add_plugin(my_script TYPE lua SOURCES plugins/my_script/main.lua MANIFEST plugins/my_script/forge.toml
                 SERVICES app_services)
```

No bindings code in your app: [docs/bindings.md](docs/bindings.md) explains
how schemas are made and what plugin authors do with them (see
[examples/embedded](examples/embedded/services.hpp)). Or install Forge (`cmake --install build/release`) and use `find_package(forge 0.1 REQUIRED)`.
The CMake functions are documented at the top of [cmake/Forge.cmake](cmake/Forge.cmake):

| Function | Does |
| --- | --- |
| `forge_add_services(<t> HEADERS ... [SOURCES ...] [SHARED] [LINK ...])` | services, linked in or a shared library (`SHARED`), and their schema: `<name>.forge.json` (Rust) and `<name>.lua` (Lua definitions) |
| `forge_add_plugin(<t> TYPE wasm CARGO Cargo.toml [MANIFEST forge.toml] [SERVICES ...])` | a Rust plugin built to `.wasm`, as a package |
| `forge_add_plugin(<t> TYPE lua SOURCES file.lua... [MANIFEST forge.toml] [SERVICES ...])` | a Lua plugin, copied to the plugin directory as a package |
| `forge_add_signing_key(<t> <prefix> PUBLISHER <name>)` | a development key; `SIGN_KEY` on the others signs what they build |

`forge_add_library`, `forge_add_rust_plugin` and `forge_add_lua_plugin` still
work for one release, with a deprecation warning.

### Configuration

Build options (CMake cache variables):

| Option | Default | |
| --- | --- | --- |
| `FORGE_BUILD_RUNTIME` | `ON` | the runtime; `OFF` installs only the ABI and SDK headers (for library authors) |
| `FORGE_SHARED_LIBRARIES` | `ON` | let the runtime load native libraries; `OFF` removes that code |
| `FORGE_BACKEND_WASM` | `ON` | WebAssembly plugins; `OFF` removes wasmtime (no Rust needed) |
| `FORGE_BACKEND_LUA` | `ON` | Lua plugins; `OFF` removes Lua (`FORGE_LUA` is the old name) |
| `FORGE_BACKEND_NATIVE` | `ON` | native plugins (shared libraries), if the host sets `Config::native_plugins`; needs `FORGE_SHARED_LIBRARIES` |
| `FORGE_MANIFEST_TOML` | `ON` | read `forge.toml` manifests (toml++, fetched) |
| `FORGE_MANIFEST_JSON`, `FORGE_MANIFEST_YAML` | `OFF` | read `forge.json`, `forge.yaml` manifests |
| `FORGE_WASMTIME_ROOT` | | use a prebuilt wasmtime C API instead of building it |
| `FORGE_WASMTIME_VERSION` | `49.0.2` | the wasmtime version built from source |
| `FORGE_BUILD_EXAMPLES`, `FORGE_BUILD_TESTS`, `FORGE_INSTALL` | top-level only | |
| `FORGE_WARNINGS_AS_ERRORS`, `FORGE_CLANG_TIDY`, `FORGE_SANITIZERS` | `OFF` | for forge's own targets |

Runtime options are in `forge::Config` ([include/forge/config.hpp](include/forge/config.hpp)):

```cpp
forge::Config config;
config.limits.max_memory_bytes = 32 << 20;                    // per plugin instance
config.limits.call_timeout = std::chrono::milliseconds(100);  // per call into a plugin
config.limits.fuel_per_call = 50'000'000;                     // deterministic budget instead
config.worker_threads = 2;                                    // 0: no workers
config.api_version = "2.1.0";                                 // checked against packages' [compatibility]
config.policy.on_incompatible = [](const forge::manifest&, std::string_view why) { return false; };
config.log = [](forge::log_level level, std::string_view msg) { /* your logger */ };
forge::Runtime runtime(config);
```

## Security

The model: **plugins are untrusted; the host and its native libraries are
trusted.** Forge contains what a plugin can do, not what a native library does.

What a plugin gets:
- Its own memory: a wasm linear memory, or a Lua state. The host reads and
  writes wasm memory only through bounds-checked copies, and a bad pointer is a
  trap, never a host memory access.
- The services its manifest lists, among those the host registered, the
  methods of those whose permissions it was granted, and a
  few `forge` functions (errors, events, tasks). No WASI, and only Lua's safe
  standard libraries: no files, network, clock or environment unless a service
  provides them.
- Bounded resources. Memory, tables, stack, string and argument sizes are capped
  (`Config::limits`). Every call is interruptible by wall-clock timeout (5 s by
  default) or by fuel. Event queues are bounded.

What happens when a plugin misbehaves: the call traps or returns an error, the
host logs it, and the plugin stays loaded for its next call. It can't
crash the host, re-enter itself, or reach another plugin's memory.

Native code is a different matter: a shared library, or a native plugin,
runs with the host's privileges. Native plugins load only when the host turns
them on, and only from packages signed by a key it trusts
([docs/native.md](docs/native.md)). Only load libraries you trust, from directories untrusted users can't
write. On Windows, their dependencies are never searched in `PATH` or the current
directory. Build with `FORGE_SHARED_LIBRARIES=OFF` to rule native libraries out
completely. The compiled-code cache (`Config::code_cache`, off by default) is
native code too: give it a directory only the host can write.

More in [docs/security.md](docs/security.md).

## Building this repository

```sh
cmake --preset dev               # Debug, examples and tests, in build/dev
cmake --build --preset dev
ctest --preset dev
build/dev/examples/embedded/forge-example-embedded   # Rust and Lua plugins
build/dev/examples/lua/forge-example-lua             # Lua plugins only
build/dev/examples/installer/forge-example-installer # permissions: install, request, grant file
build/dev/examples/native/forge-example-native       # native plugins in C++ and C, signed
```

Other presets: `release`, `ci` (warnings as errors), `kernel-only` (no backend
at all: no wasmtime, no Lua), `embedded-only`
(`FORGE_SHARED_LIBRARIES=OFF`), `tidy` (clang-tidy), `asan` (sanitizers).
`cmake --workflow --preset ci` configures, builds and tests in one go.

Editors: clangd reads `build/dev/compile_commands.json` (see `.clangd`). Its
Clang has no reflection yet, so `.clangd` defines `FORGE_TOOLING_ONLY`: sources
still parse, without the registration. With GCC, start clangd with
`--query-driver=**/g++*,**/c++*` (set in `.vscode/settings.json`) so it uses
GCC's headers and target rather than its own defaults. rust-analyzer finds the
plugins' bindings through each example's `plugins/.cargo/config.toml`, and
lua-language-server the Lua definitions through `plugins/.luarc.json`. VS Code
settings and recommended extensions are in `.vscode/`. Format with
`cmake --build --preset dev --target format`.

## Layout

```
include/forge/        public headers
  service.hpp         the service SDK: reflection (bind, FORGE_SERVICE), the registrar, events
  runtime.hpp         the runtime: plugins (load, unload, reload), registry, events
  backend.hpp         the backend interface: add a plugin language of your own
  config.hpp          limits and options
  schema.hpp          the schema of services: what bindings are made from (JSON)
  describe.hpp        the schema of annotated services, at compile time; Lua definitions
  abi.h               the C ABI between hosts and native libraries
  native.h, native.hpp  native plugins: their C ABI, and the C++ SDK on top
src/
  kernel/             the runtime, whatever the plugins' language: registry,
                      events, workers, the plugin and backend interfaces
  backends/wasm/      WebAssembly plugins: the wasmtime engine, the guest ABI
  backends/lua/       Lua plugins: the sandbox; vm/ compiles Lua 5.4 as C++
  backends/native/    native plugins: shared libraries, loaded from a private copy
  schema/             reading, writing and checking schemas
sdk/
  rust/forge-sdk      the Rust plugin SDK (a crate; build.rs: bindings from schemas)
  lua/forge.lua       the Lua plugin API, for lua-language-server
tools/forge-sign      keys and signatures
cmake/
  Forge.cmake, forge/ the helpers for your project (services, plugins, signing)
  build/              forge's own build: wasmtime, Lua sources, warnings, install
examples/
  embedded            services in the application; Rust and Lua plugins
  libraries           services in shared libraries; Rust and Lua plugins
  lua                 Lua plugins only: no Rust needed
  installer           permissions asked of a user, and remembered
  native              native plugins in C++ and C, in signed packages
  http                the HTTP module: a Lua plugin calls a web API
  imgui               the ImGui module: Lua plugins draw windows in the host's UI
tests/                sdk/, core/, wasm/ (plugins in WAT), lua/, native/, modules/, cross/ (schemas cross-compiled)
docs/                 guest ABI (wasm), Lua plugins, native plugins, packages, permissions, security, modules (http, imgui)
```
