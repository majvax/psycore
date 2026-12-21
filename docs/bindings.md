# Bindings: schemas

What plugin authors build against is a **schema**, `<name>.forge.json`: the
services a host or a library offers, with their methods, types, records,
events and permissions (`forge/schema.hpp`). Everything for plugin authors
is made from it:

- **Rust**: forge-sdk's build script reads the schemas listed in
  `FORGE_SCHEMA` (a path list of files, or directories of `*.forge.json`) and
  generates `forge_sdk::services`: a module per service, a struct per
  record, a unit struct per event.
- **Lua**: `<name>.lua`, definitions for lua-language-server
  (`forge::schema::lua_definitions`). Add it to the workspace's library,
  next to `sdk/lua/forge.lua`.

Whoever ships services ships their schema, so nobody has to load native
code to know what a service looks like.

## Made by the compiler

`forge_add_services` makes the schema from the headers that declare the
services:

```cmake
forge_add_services(app_services HEADERS src/services.hpp LIBRARY app)        # linked into the app
forge_add_services(store SHARED HEADERS store/kv.hpp SOURCES store/library.cpp store/kv.cpp)  # store.so + store.forge.json
forge_add_plugin(crm TYPE wasm CARGO plugins/crm/Cargo.toml MANIFEST plugins/crm/forge.toml
                 SERVICES app_services store)
```

It generates a translation unit that includes the headers and
`<forge/describe.hpp>`, and compiles it to an object file. Reflection reads
the annotated declarations in a constant expression, which writes the schema
and the Lua definitions into the object as text. A CMake script then reads
the text out of the object. Nothing is linked or run, and no service is
constructed. Because the compiler writes the text, it is the same for every
target: a cross-compiled build gives the same files, byte for byte
(`tests/cross` checks a 32-bit Windows build against a native one).

What it sees is what `add_library<^^ns>` (for a namespace) or
`FORGE_BIND_ANNOTATED` (for everything) registers, in the same order:

```cpp
FORGE_PERMISSION inline constexpr forge::permission_info radio{"radio", "Talk on the radio"};

class [[= forge::name("scores")]] FORGE_SERVICE scores_service {   // service "scores"
public:
    explicit scores_service(app_state& app);                        // constructor arguments: fine
    int64_t add(std::string_view player, int64_t points);
    [[= forge::perm::global("radio")]] void announce(std::string_view text);
    FORGE_WORKER_ONLY std::optional<entry> fetch(std::string_view url);
    FORGE_IGNORE void internal();                                   // not exported
};

namespace FORGE_SERVICE FORGE_ANY_THREAD text { std::string upper(std::string_view s); }

FORGE_EVENT inline constexpr forge::event<int64_t> tick{"app.tick", {"tick"}};
```

- `FORGE_SERVICE` classes and namespaces, named after the class (`logger_t`
  becomes `logger`) or by `forge::name`. Methods can be renamed with
  `forge::name` too.
- `FORGE_EVENT` variables: the library's events.
- `FORGE_PERMISSION` variables: the permissions it declares, with their
  descriptions. A service's own (`scores.write`) need none. A global one a
  method uses must be declared, or the schema doesn't compile.

The host registers them in one line, if they are in a namespace:

```cpp
namespace [[= forge::library("app")]] app { /* the declarations above */ }
runtime.registry().add_library<^^app>(state);
```

The library is named by `forge::library`, or after the namespace (match
`forge_add_services`' `LIBRARY`). Its permissions are declared first, then
its services (at any depth, and the namespace itself if it is a
`FORGE_SERVICE`), then its events. A class is made from all the arguments
if it can be, else from the first one it can be made from (as an lvalue: a
`scores_service(app_state&)` refers to the host's), else by default; none of
those fails to compile. An argument that is the class itself is bound as it
is, never copied: the host and plugins call the same object, which stays the
host's (it must outlive the runtime). `FORGE_BIND_ANNOTATED(r, objects...)`
does the same for every annotated declaration of the translation unit:

```cpp
editor_t editor;                       // the application's own objects
settings_t settings;
runtime.registry().add_library("kiln", [&](forge::registrar& r) { FORGE_BIND_ANNOTATED(r, editor, settings); });
// One by one: r.bind(editor) (named after the class) or r.bind("editor", editor).
``` With other arguments per service, bind them one by
one (`forge::bind<scores_service>(r, "scores", app)`), under the name the
schema gives them. The schema is checked against the runtime's in
`tests/core/describe_test.cpp`: `schema::of(registry)` after the host's own
registration gives the same document.

In C++, `FORGE_ANNOTATED_JSON("app")` and `FORGE_ANNOTATED_LUA("app")` are
the same texts as constants, for a host that wants them itself.

## What it can't see

- **Services registered by hand** (`r.service<T>("x").method<&T::f>("y")`)
  are runtime calls. Annotate them instead (`forge::name` covers renaming),
  or write the schema from the registry: `schema::to_json(schema::of(registry))`.
- **Libraries in C or another language**, against `abi.h`: their authors
  write or dump a `.forge.json` the same way.
- **Prebuilt libraries without a schema**: ask their vendor for one.

## Plugin authors

A third-party plugin needs only the application's `.forge.json` (and the
libraries'). Point `FORGE_SCHEMA` at them, in the environment or in
`.cargo/config.toml` (`[env]`, so rust-analyzer sees them too). forge-sdk
refuses a schema of a version it doesn't know (update forge-sdk), and
schemas that clash: the same service twice, a record described with other
fields, two names that would be the same Rust type.

A plugin built against an older schema still loads if what it imports is
there: each import carries its whole signature (`add(str,i64)->i64`), and
one that no longer matches is refused when the plugin loads, with the
reason.
