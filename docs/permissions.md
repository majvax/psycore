# Permissions

A plugin calls only the services its manifest lists. Permissions go finer:
a method, or an event, can need one, and a plugin holds only those its
manifest asks for and the host grants. [examples/installer](../examples/installer)
is a complete host: an install dialog, a request at run time, and a grant
file.

## Names

- A service's own permissions are **scoped** under its name: `notes.write`,
  `user.read`. Using one declares it.
- **Global** permissions (`networking`) are declared first, by the host
  (`Registry::declare_permission`) or by a library (`registrar::permission`),
  with a description for the user.

Names are `[a-z0-9_]` segments joined by dots, at most 128 bytes. They are
always written in full, the same way in C++, manifests, plugins and logs.

## Declaring them on services

By annotation. On a class or a namespace, a permission applies to each of
its methods; on a method, it adds to those:

```cpp
namespace [[= forge::library("app")]] app {

// A global permission, declared with what it gives, for the user.
FORGE_PERMISSION inline constexpr forge::permission_info networking{"networking", "Connect to the Internet"};

class FORGE_SERVICE [[= forge::perm::scoped("read")]] user_t {
public:
    user get(int64_t id);                                    // user.read

    [[= forge::perm::scoped("write")]] [[= forge::perm::global("networking")]]
    std::vector<user> fetch_and_update();                    // user.read, user.write, networking
};

// An event's permission: plugins without it don't get it.
FORGE_EVENT inline constexpr forge::event<int64_t> changed{"user.changed", {"id"}, "user.observe"};

} // namespace app

registry.add_library<^^app>();   // networking first, then user, then user.changed
```

By hand:

```cpp
registry.declare_permission("networking", "Connect to the Internet");
registry.add_library("app", [&](forge::registrar& r) {
    r.service<user_t>("user")
        .method<&user_t::get>("get", {"id"}, forge::requires_("user.read"))
        .method<&user_t::fetch_and_update>("fetch_and_update", {}, forge::requires_("user.write", "networking"));
    r.event(forge::event<int64_t>{"user.changed", {"id"}, "user.observe"});   // an event's permission
});
```

In the C ABI, `forge_signature::permissions` lists them, for methods and
events, and `forge_registrar::declare_permission` declares global ones. The
schema (version 4) and the generated bindings list them too.

## Asking for them: the manifest

```toml
[permissions]
required = ["user.read", "user.write"]   # not loaded without them
optional = ["networking"]                # may be granted later

[permissions.networking]                 # its arguments: for the service that checks it
hosts = ["api.example.com"]
```

A service reads a permission's arguments while a plugin calls it:
`forge::permission_arguments("networking")` is that table as JSON text ("" if
the manifest gives none), and `forge::caller()` the plugin's id. What they
mean is the service's business: Forge checks only their syntax.

## What the kernel enforces

1. **At load**, every required permission must exist (otherwise the package
   is rejected by `discover`) and be granted (otherwise it isn't loaded).
2. **Linking.** A method needing a permission the manifest doesn't list is
   not linked: a wasm module importing it fails to load ("it imports
   user.fetch_and_update, which needs permission networking"), and in Lua the
   method doesn't exist (`denied`). An event needing one can't be subscribed
   to.
3. **Calls.** A call needing a permission the plugin doesn't hold right now
   fails with `denied`: a Lua error, a Rust `Err` with `code::DENIED`. The
   check is in `forge::invoke`, the one path every call takes, from the main
   instance and from workers. An event needing one is not delivered to a
   plugin that doesn't hold it.

Plugins without a manifest (loaded from memory by the host, or bare files
in development mode) are trusted code: they hold every permission.

Native code (the host, its libraries) is not sandboxed. Permissions say
what plugins may do through Forge, not what a library does.

## Deciding: the host's policy

```cpp
config.policy.on_install = [&](const forge::manifest& m, std::span<const std::string> required,
                               std::span<const std::string> optional) {
    return dialog.ask(m.plugin.name, required, optional);      // the ones the user ticked
};
config.policy.on_permission_request = [&](const forge::manifest& m, std::string_view permission,
                                          std::function<void(bool)> reply) {
    dialog.ask_later(m.plugin.name, permission, std::move(reply));
};
config.grants = forge::file_grant_store(settings_dir / "grants.json");
```

- `on_install` runs when a package loads, on the main thread, before it
  runs, with the permissions the grant store has no answer for. It returns
  those granted. Null: every required one, no optional one.
- `on_permission_request` runs when a running plugin asks. Call `reply`
  once, now or later, from any thread. Null: refused.
- `Runtime::grant(id, name)` and `Runtime::revoke(id, name)` change them at
  any time, on the main thread (a settings page). `Runtime::granted(id)`
  lists them.

## Remembering: the grant store

Decisions persist in a `forge::GrantStore` (`<forge/grants.hpp>`):
`file_grant_store(path)` keeps them as JSON, and `memory_grant_store()` (the
default) keeps them for one run. Implement `GrantStore` to keep them in your
settings.

They are keyed by plugin id and signer (the id of the trusted key that
signed the package, see [signing.md](signing.md); empty for an unsigned
one), not by version. An update from the same
publisher keeps its grants, and `on_install` is asked only about the
permissions it adds. Optional permissions the user refused are not asked
again at install; required ones are, since the plugin can't load without
them.

## From plugins

Lua ([lua.md](lua.md#permissions)):

```lua
local perm <const> = forge.permissions
if not perm.has("networking") then
    perm.request("networking"):then_(function(granted) ... end)
end
```

Rust:

```rust
if !permissions::has("networking") {
    permissions::request("networking")?.then(|me: &mut Sync, granted| me.online(granted));
}
```

Core wasm: the `forge.permission` and `forge.request` imports
([guest-abi.md](guest-abi.md)). The answer comes on a later
`Runtime::pump`, at once if the permission is held already. A request for
one the manifest doesn't list fails with `denied`.
