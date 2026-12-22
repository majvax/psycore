# Packages and manifests

A plugin ships as a **package**: a directory with a manifest, which says who
the plugin is, what it needs and what it uses, and the code it runs.

```
com.example.crm/
  forge.toml          the manifest (or forge.json, forge.yaml: exactly one)
  plugin.wasm         its runtime.entrypoint
  assets/...          anything else it ships
```

```cpp
runtime.load_plugins("plugins");                    // every package in plugins/
runtime.load_plugin("plugins/com.example.crm");     // one
runtime.call("com.example.crm", "report");          // plugins are known by their id
const forge::manifest* m = runtime.plugin_manifest("com.example.crm");
```

## One file

A package can also be one file, an archive: a zip of its directory.

```sh
forge-sign sign com.example.crm --key studio.key
forge-sign pack com.example.crm com.example.crm.forgepkg
```

```cpp
runtime.load_plugin("com.example.crm.forgepkg");
runtime.load_plugins("plugins");   // directories and archives
```

It is checked as its directory is, with the same signature. It is read once,
verified and loaded from memory, and never unpacked to disk. So assets in it
are not files your application can open by path.

`Config::archive_extension` is the extension archives have (`.forgepkg`).
Set your own, or `""` to load none. `Limits::max_archive_bytes` (128 MiB)
bounds the file, and what it unpacks to.

An archive is parsed before its signature can be checked, so reading is
strict. Refused: more than 4096 files, a path twice, a path out of the
package, links, directory entries, encryption, compressions other than
deflate. `forge-sign pack` (or `forge::pack_package`) writes one that
passes; many zip tools add directory entries. `FORGE_ARCHIVES=OFF` builds
Forge without archives.

## The manifest

```toml
manifest_version = 1

[plugin]
id = "com.example.crm"            # reverse DNS: [a-z0-9_-] segments, dots between, at most 128 bytes
version = "1.0.0"                 # a semantic version
name = "CRM Integration"          # optional, for people
publisher = "example"             # optional ([a-z0-9_-]); a signed package's must be its key's
description = "Syncs customers."  # optional

[compatibility]                   # optional: version ranges
forge = "^0.1"                    # Forge's version
api = "^2.0"                      # your application's (Config::api_version)

[runtime]
type = "wasm"                     # a backend's type: wasm, lua, or one of yours
entrypoint = "plugin.wasm"        # a path in the package
memory_limit = "64MiB"            # optional: B, KB, MB, GB, KiB, MiB, GiB
call_timeout = "250ms"            # optional: ms, s, m
fuel_per_call = 1000000           # optional

[permissions]                     # read and checked; enforced from phase 6
required = ["customers.read"]
optional = ["net.http"]

[permissions.net.http]            # a listed permission's arguments
hosts = ["api.example.com"]

[integration]
services = ["customers"]          # the services it imports

[integration.events]
subscribe = ["customer.created"]
emit = [{ name = "crm.synced", args = ["count: i64"] }]

[extensions.ui]                   # anything for your application (Policy::on_extension)
panels = ["dashboard"]
```

Reading is strict, because a manifest is untrusted input:

- An unknown key is an error (`nmae = ...` is not silently ignored), except
  inside permission arguments and extensions, which are free-form.
- Values have their type. `version = 1.0` is a number, not the string "1.0",
  and is refused. In YAML, quote nothing or quote everything, but a YAML
  `1.0` is a number there too.
- Dates and times are refused, and so are manifests over 64 KiB or nested
  deeper than 16 levels.
- Ids starting with `local.` are for development mode.

`forge::read_manifest(text, format)` reads one, and `forge::validate(m)` checks
one you built. See [forge/manifest.hpp](../include/forge/manifest.hpp).

Version ranges are comma-separated comparators, all of which must hold:

| Range | Means |
| --- | --- |
| `1.2.3`, `=1.2.3` | exactly |
| `1.2` | `>=1.2.0, <1.3.0` |
| `>1.2`, `>=1.2`, `<2`, `<=2.1` | as written; missing parts are zeros |
| `^1.2` | `>=1.2.0, <2.0.0`. For `^0.3`: `<0.4.0`. For `^0.0.3`: `<0.0.4` |
| `~1.2` | `>=1.2.0, <1.3.0` |
| `*` | anything |

A pre-release (`2.0.0-rc.1`) only matches a range that names a pre-release of
the same version: `<2` does not match it.

## Formats

| File | CMake option | Default |
| --- | --- | --- |
| `forge.toml` | `FORGE_MANIFEST_TOML` | on (toml++, fetched) |
| `forge.json` | `FORGE_MANIFEST_JSON` | off |
| `forge.yaml` | `FORGE_MANIFEST_YAML` | off |

All three are read into the same struct by the same strict reader, so they
can only differ in syntax. A package has exactly one manifest. Two is an
error, so a signed package can never be read two ways.

## Loading

When a package loads, the runtime:

1. reads its manifest, and refuses the package if it doesn't validate.
2. finds the backend of `runtime.type`.
3. checks `[compatibility]` against Forge's version and `Config::api_version`.
   If it doesn't match, `Config::policy.on_incompatible(m, why)` decides
   (null: refuse).
4. shows each `[extensions.<name>]` to `Config::policy.on_extension(m, name, json)`,
   which may refuse the plugin (null: extensions are ignored).
5. lowers `Config::limits` to the manifest's. A manifest never raises a
   limit, and cannot turn on fuel or timeouts the host doesn't use.
6. links only the services listed in `integration.services`, and of those
   the methods whose permissions `[permissions]` lists. A listed service, or
   a required permission, the host doesn't have refuses the plugin. An
   unlisted service or method doesn't exist for it: a wasm module importing
   one fails to link, and `forge.service.x` raises `denied` in Lua.
   `Config::policy.on_install` decides which permissions it is granted
   ([permissions.md](permissions.md)); a required one refused, and it is not
   loaded.
7. reads the entrypoint, which must be a regular file inside the package (a
   symbolic link out of it is refused), and hands it to the backend, as
   `plugin.id`.

### Discover, then load

`discover` tells what a directory (or a package) holds without running
anything: what an installer shows before the user agrees.

```cpp
for (const forge::plugin_info& p : runtime.discover("plugins")) {
    if (p.state == forge::plugin_state::rejected) {
        std::println("{}: {}", p.path.string(), p.problem);       // incompatible, unknown service...
    } else if (user_accepts(p.id, p.manifest->permissions.required)) {
        runtime.load(p);
    }
}
```

A plugin goes `discovered → resolved → loaded → started → stopped`, or
`rejected` with the reason. `discover` also verifies each package's signature
(`p.signature`, see [signing.md](signing.md)): outside development mode an
unsigned package is rejected.
`runtime.info(id)` gives a loaded plugin's state, path and manifest. A plugin
loaded into a started runtime is started at once (its `on_load` runs).

`load_plugins(dir, filter)` loads each package in `dir` in name order;
`filter` gets ids. A package that fails is logged and skipped.
`reload_plugin(id)` reads the package again, which must still have the same id.

## Development mode

With `Config::development_mode = true`, a bare plugin file (`.wasm`, `.lua`)
loads without a package, as `local.<file stem>`. `load_plugins` loads those
after the packages. Such plugins have no manifest: no compatibility to check,
every service and every permission, the host's limits. Development mode is
off by default in every build type: leave it off where plugins come from
users.

## From memory

`load_plugin(type, name, bytes)` loads code your application trusts (an
embedded resource), under `name`, without a manifest.
`load_plugin(manifest, bytes)` takes a manifest too, checked as a package's.
