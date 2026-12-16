# Forge

A sandboxed WebAssembly plugin system for C++ applications.

Your application exposes **services** (plain C++ objects), and plugins compiled
to WebAssembly call them through **typed imports**. Each plugin runs in its own
[wasmtime](https://wasmtime.dev) sandbox: separate memory, bounded CPU time,
memory and stack, and no access to anything you didn't expose to it.

```cpp
struct scoreboard {
    int64_t add(std::string_view player, int64_t points);
    std::string leader() const;
};

forge::Runtime runtime;
runtime.registry().add_library("app", [&](forge::registrar& r) {
    r.service<scoreboard>("scores")
        .method<&scoreboard::add>("add", {"player", "points"})
        .method<&scoreboard::leader>("leader");
});
runtime.load_plugins("plugins");      // *.wasm, each in its own sandbox
runtime.start();                      // forge_on_load
runtime.events().send("app.tick", int64_t{1});
```

```rust
use forge_sdk::prelude::*;
use forge_sdk::services::scores;      // generated from the host's services

#[derive(Default)]
struct MyPlugin;

impl Plugin for MyPlugin {
    fn on_load(&mut self) -> Result<()> {
        scores::add("ada", 10)?;      // a typed call into the host
        subscribe("app.tick")?;
        Ok(())
    }
}
export_plugin!(MyPlugin);
```

## Features

- **Services where you want them.** Register them from your own code (no shared
  libraries at all), or load them from `.dll`/`.so`/`.dylib` files at run time.
  Shared library support can be compiled out entirely (`FORGE_SHARED_LIBRARIES=OFF`).
- **Typed from end to end.** Every method is imported as
  `<service>.<method>(<params>)-><result>`: a plugin built against other
  services, or other signatures, is refused when it loads. The Rust bindings are
  generated from the host, so a wrong call doesn't compile.
- **Secure by default.** See [Security](#security).
- **Two ways to describe services.** Explicitly with member pointers, which works on
  any C++20 compiler (MSVC, Clang, GCC). Or with C++26 static reflection
  (`struct FORGE_SERVICE logger_t {...}`), where every public method is found for you.
- **Events** in both directions: the host and libraries call plugins back, and
  plugins notify the host and each other, with no polling.
- **Workers.** Plugins run jobs on a thread pool, each in a separate instance.
  Only methods marked `any_thread` can be called from there.
- **A stable C ABI** (`forge/abi.h`, C99) between the host and native libraries,
  so libraries can be built with another compiler, or in another language.
- **Tooling.** CMake presets, a CMake package with helper functions, clangd,
  clang-format, clang-tidy, rust-analyzer, sanitizers, CI.

## Requirements

| To build | You need |
| --- | --- |
| the runtime (`forge::forge`) | CMake ≥ 3.25, a C++20 compiler, and either Rust (`cargo`, to build wasmtime) or a [prebuilt wasmtime C API](https://github.com/bytecodealliance/wasmtime/releases) (`FORGE_WASMTIME_ROOT`) |
| services | `forge::sdk`: C++20, header-only. C++26 reflection (GCC 16 `-freflection`) only for `FORGE_SERVICE` |
| Rust plugins | Rust ≥ 1.85 with `rustup target add wasm32-unknown-unknown` |

Plugins can be written in any language that compiles to WebAssembly and
follows the [guest ABI](docs/guest-abi.md). The Rust SDK is provided.

## Using it in your project

```cmake
include(FetchContent)
FetchContent_Declare(forge GIT_REPOSITORY https://github.com/majvax/psycore GIT_TAG main)
FetchContent_MakeAvailable(forge)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE forge::forge)

# A Rust plugin using the services the app registers.
forge_add_bindings(app_bindings COMMAND app --bindings DEPENDS app)
forge_add_plugin(my_plugin MANIFEST plugins/my_plugin/Cargo.toml SERVICES app_bindings)
```

Or install it (`cmake --install build/release`) and use `find_package(forge 0.1 REQUIRED)`.
The CMake functions are documented at the top of [cmake/Forge.cmake](cmake/Forge.cmake):

| Function | Does |
| --- | --- |
| `forge_add_library(<t> SOURCES ... [REFLECTION] [LINK ...])` | a shared library of services, plus its Rust bindings |
| `forge_add_bindings(<t> COMMAND ...)` | Rust bindings written by your app (`forge::write_rust_bindings`) for the services linked into it |
| `forge_add_plugin(<t> MANIFEST Cargo.toml [SERVICES ...])` | a Rust plugin built to `.wasm` |

### Configuration

Build options (CMake cache variables):

| Option | Default | |
| --- | --- | --- |
| `FORGE_BUILD_RUNTIME` | `ON` | the runtime; `OFF` installs only the ABI and SDK headers (for library authors) |
| `FORGE_SHARED_LIBRARIES` | `ON` | let the runtime load native libraries; `OFF` removes that code |
| `FORGE_BUILD_BINDGEN` | = `FORGE_SHARED_LIBRARIES` | the `forge-bindgen` tool |
| `FORGE_WASMTIME_ROOT` | | use a prebuilt wasmtime C API instead of building it |
| `FORGE_WASMTIME_VERSION` | `49.0.2` | the wasmtime version built from source |
| `FORGE_LIBRARY_CXX` | | a reflection-capable compiler for `REFLECTION` libraries when yours has none |
| `FORGE_BUILD_EXAMPLES`, `FORGE_BUILD_TESTS`, `FORGE_INSTALL` | top-level only | |
| `FORGE_WARNINGS_AS_ERRORS`, `FORGE_CLANG_TIDY`, `FORGE_SANITIZERS` | `OFF` | for forge's own targets |

Runtime options are in `forge::Config` ([include/forge/config.hpp](include/forge/config.hpp)):

```cpp
forge::Config config;
config.limits.max_memory_bytes = 32 << 20;                    // per plugin instance
config.limits.call_timeout = std::chrono::milliseconds(100);  // per call into a plugin
config.limits.fuel_per_call = 50'000'000;                     // deterministic budget instead
config.worker_threads = 2;                                    // 0: no workers
config.allow_service = [](std::string_view plugin, std::string_view service) {
    return service != "admin" || plugin == "trusted";         // per-plugin permissions
};
config.log = [](forge::log_level level, std::string_view msg) { /* your logger */ };
forge::Runtime runtime(config);
```

## Security

The model: **plugins are untrusted; the host and its native libraries are
trusted.** Forge contains what a plugin can do, not what a native library does.

What a plugin gets:
- Its own linear memory. The host reads and writes it only through bounds-checked
  copies, and a bad pointer is a trap, never a host memory access.
- The services the host registered, filtered by `Config::allow_service`, and a
  few `forge.*` imports (errors, events, workers). No WASI: no files, network,
  clock or environment unless a service provides them.
- Bounded resources. Memory, tables, stack, string and argument sizes are capped
  (`Config::limits`). Every call is interruptible by wall-clock timeout (5 s by
  default) or by fuel. Event queues are bounded.

What happens when a plugin misbehaves: the call traps or returns an error, the
host logs it, and the plugin stays loaded for its next call. It can't
crash the host, re-enter itself, or reach another plugin's memory.

Native code is a different matter: a shared library runs with the host's
privileges. Only load libraries you trust, from directories untrusted users can't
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
build/dev/examples/embedded/forge-example-embedded
```

Other presets: `release`, `ci` (warnings as errors), `embedded-only`
(`FORGE_SHARED_LIBRARIES=OFF`), `tidy` (clang-tidy), `asan` (sanitizers).
`cmake --workflow --preset ci` configures, builds and tests in one go.

Editors: clangd reads `build/dev/compile_commands.json` (see `.clangd`). With GCC,
start clangd with `--query-driver=**/g++*,**/c++*` (set in `.vscode/settings.json`) so it
uses GCC's headers and target rather than its own defaults.
rust-analyzer finds the plugins' bindings through each example's
`plugins/.cargo/config.toml`. VS Code settings and recommended extensions are in
`.vscode/`. Format with `cmake --build --preset dev --target format`.

## Layout

```
include/forge/      public headers
  abi.h             the C ABI between hosts and native libraries
  service.hpp       the service SDK (builder API, reflection, events)
  runtime.hpp       the runtime: plugins, registry, events
  config.hpp        limits and options
src/                the runtime's implementation
sdk/rust/forge-sdk  the Rust plugin SDK
tools/forge-bindgen Rust bindings from shared libraries
cmake/              dependencies, the CMake package, Forge.cmake helpers
examples/embedded   services in the application, no shared libraries
examples/libraries  services in shared libraries, with C++26 reflection
tests/              unit and end-to-end tests (plugins written in WAT)
docs/               guest ABI, security
```
