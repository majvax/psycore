# Native plugins

A native plugin is a shared library (`.so`, `.dll`, `.dylib`) that Forge
loads into the host's process. It runs at native speed and can use any
library, at a price: **it is not sandboxed.** Use it for plugins you trust
as much as your own code: your studio's, a vendor's you have a contract
with. Untrusted plugins should be wasm or Lua.

| | wasm, Lua | native |
| --- | --- | --- |
| service calls checked (permissions, threads, types, limits) | yes | yes |
| confined to what services give it | yes | **no**: it can do anything the process can |
| memory and time limits | enforced | **not enforced** |
| loads | packages, bare files in development mode | signed packages only, never bare files |
| on by default | yes | **no** (`Config::native_plugins`) |

Its calls go through the kernel like every plugin's (`forge::invoke`), so a
native plugin that plays by the rules gets the same checks as the others.
The checks don't confine it, though: its code can read the host's memory,
open files, or call the host's functions directly.

## Turning it on

The backend is built by default (`FORGE_BACKEND_NATIVE`, which needs
`FORGE_SHARED_LIBRARIES`). The host has to ask for it:

```cpp
forge::Config config;
config.native_plugins = true;
config.trust.add(forge::load_public_key("studio.pub"));   // whose native code it runs
forge::Runtime runtime(config);
```

Then `runtime.load_plugins(dir)` loads native packages along with the others.

**Signatures.** A native package loads only if it is signed by a key the host
trusts for plugins (docs/signing.md). Development mode does **not** relax
this, and bare `.so` files never load, even in development mode. A host can
accept other packages with `Policy::on_verify`, which decides for every
package. Check `m.runtime.type` there before accepting unsigned or untrusted
native code:

```cpp
config.policy.on_verify = [](const forge::manifest& m, const forge::signature_info& s) {
    if (m.runtime.type == "native") {
        return s.status == forge::signature_status::trusted;   // native: trusted keys only
    }
    return s.status == forge::signature_status::trusted || ask_user(m);
};
```

`load_plugin("native", name, bytes)` loads bytes the host gives it, with no
check: they are the host's own choice, like `Registry::add_library`.

**What runs is what was verified.** The runtime reads the package's files,
verifies the signature, and gives the backend the bytes it checked. The
backend writes them to a new file in a directory only the current user can
read, and loads that copy. On POSIX it removes the copy as soon as the
library is mapped; on Windows, after the library is unloaded. Each load gets
its own copy, so two plugins built from the same library share no globals.
Because the copy isn't in the package, libraries next to it in the package
aren't found: link what the plugin needs statically. System libraries are
found as usual.

## A plugin in C++

`forge/native.hpp` is header-only. A plugin links nothing of Forge
(`forge::sdk`, for its include path):

```cpp
#include <forge/native.hpp>

class particles final : public forge::native::plugin {
public:
    explicit particles(const forge_plugin_host* h) : plugin(h)
    {
        on("app.frame", [this](double dt) { step(dt); });      // typed event handler
        task("seed", [](forge::native::host& worker, std::string_view args) {
            return std::to_string(worker.call<double>("noise", "at", 42));   // on a worker
        });
    }

    void on_load() override
    {
        host().call("canvas", "text", "hello");                 // a service call, checked
        int64_t frame = host().call<int64_t>("canvas", "frame");
        spawn("seed", "", [this](const forge::native::task_result& r) { /* main thread */ });
        host().emit("particles.burst", int64_t{64});
    }
};

FORGE_NATIVE_PLUGIN(particles)
```

- **Lifetime.** The constructor runs when the plugin loads (before `on_load`),
  the destructor when it unloads (after `on_unload`). Throwing from either,
  or from a hook, fails it with the exception's message;
  `forge::native::error(code, message)` gives the code. `hook(name)` handles
  hooks other than `on_load` and `on_unload`.
- **Calls.** `host().call<R>(service, method, args...)` converts each argument
  to the parameter's type in the method's signature: integers to `i32`
  (range-checked) or `i64`, numbers to `f64`, string-likes to `str`, and
  vectors, optionals, records and `std::vector<std::byte>` through the Forge
  encoding (`forge/codec.hpp`; records need C++26 reflection). A failure
  throws `forge::native::error`, with the kernel's code: `denied`,
  `invalid_argument`, `not_found`, or the service's own.
- **Typed calls**, if the plugin includes the services' header (the host's
  own, with its `FORGE_SERVICE` declarations):
  `host().call<^^world::canvas_service::spark>(x, y)`. The service and
  method names (and `forge::name`), parameter types and result type come
  from the declaration, so a wrong name, argument count or type, or a
  narrowing conversion, doesn't compile. The host checks the call as any
  other: the plugin may have been built against another version of the
  header. Both forms can be mixed; the string form needs no header.
- **Events.** `on(event, handler)` takes the event's arguments as C++ types;
  the handler returns nothing, a `bool` or an `int` (non-zero: handled). It
  returns an id for `off()`. `host().emit(event, args...)` posts an event the
  manifest declares. Each argument goes by its own C++ type (`int64_t{64}`
  for an `i64`: a plain `64` is an `i32`), and the kernel checks it against
  the declaration.
- **Tasks** run on worker threads, **concurrently** with the main instance
  and with each other. Their `host&` is the worker's, which calls only
  any-thread methods. Whatever a task touches besides its arguments must be
  thread-safe. Register tasks in the constructor.
- **Permissions.** `host().holds(name)`, and `request(name, then)` for one
  the manifest lists.

## A plugin in C (or anything with a C ABI)

`forge/native.h` is the whole contract, in C99. The library exports

```c
FORGE_EXPORT int32_t forge_plugin_init(const forge_plugin_host* host, forge_plugin* plugin);
```

`forge_plugin_init` fills `plugin` with its instance and the functions the
host calls: `hook`, `on_event`, `run_task`, `complete`, `answer`, `destroy`.
Through `host` the plugin calls back:

- `method(service, method)` gives an id, and `call(id, args, count, &result)`
  calls it. The result's strings stay valid until the next call.
- `subscribe` and `emit` handle events, `spawn` starts tasks, `holds` and
  `request` handle permissions, and `log` writes to the host's log.
- `set_error` says why a hook (or init) failed. `last_error` says why the
  last `subscribe`, `emit`, `spawn` or `request` failed.

Nothing may unwind across these functions. Both sides check
`FORGE_NATIVE_ABI_VERSION`. See `examples/native/plugins/hello_c/hello.c`.

## Packages and CMake

A native package's manifest says `type = "native"`. Its entrypoint is the
library, under any name: the file isn't found by its extension, so
`particles.plugin` works on every platform.

```toml
[runtime]
type = "native"
entrypoint = "particles.plugin"
```

```cmake
forge_add_plugin(particles TYPE native SOURCES particles.cpp MANIFEST forge.toml
                 SERVICES world_services SIGN_KEY ${MY_KEY})
```

This builds a `MODULE` library named as the entrypoint, in the package
directory, with the manifest next to it and the package signed. Symbols are
hidden by default: only `forge_plugin_init` is exported. `SERVICES
<forge_add_services targets>` is optional: it puts their headers on the
plugin's include path, for typed calls. They are never linked: the plugin
calls the host's services, and compiles nothing of them it doesn't use.

## What isn't enforced

- **Memory and time.** `Limits::max_memory_bytes`, `call_timeout` and
  `fuel_per_call` don't apply. A plugin stuck in a loop hangs the thread it
  runs on.
- **Crashes.** A crash in a native plugin crashes the host.
- **Confinement.** The kernel checks only calls made through `host`. Native
  code can call anything in the process, including the host's services
  directly, skipping their permissions.
- **Unloading.** `unload_plugin` calls `on_unload`, destroys the instance and
  unloads the library. Threads the plugin started, or callbacks it left with
  other libraries, must be stopped by its destructor. Otherwise they run
  code that is no longer there.
