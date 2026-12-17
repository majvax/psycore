# What Forge Will Become?

## Forge

Forge is a sandboxed plugin system for C++ applications. Similarly to ImGui it is backend agnostics. Multiple backend are written and the user can easily enable them through CMake options.

The design is simple, your application exposes **services** (plain C++ classes and functions), and they are automatically bound using c++26 to the desired plugin language.

Currently there are 2 backends available:
- WebAssembly (using wasmtime)
- Lua

The security is also one of our priority. Each plugin is sandboxed: separate memory, bounded CPU time, memory, and stack and can't access to anything not exposed.


What Forge needs. Currently a lot of the stuff is in alpha development. For example, I don't like the event dispatch table being it's own function (same as worker - argument are even passed as string…).

The core kernel isn't as robust as I would like, some stricter typing is required in my mind, like in lua:
```lua
-- Not being able to do that:
hero.hp()

-- But a more verbose way
local hero <const> = forge.service.hero
hero.hp()
```

Moreover, plugins really lacks of a permissions system as well as cryptographic signing for trusted services.

A plugin manifest should be embedded in the plugin itself or in a plugin directory? I'm still thinking about the architecture.
As Example (either YAML or TOML):

```toml
manifest_version = "1.0"

[plugin]
id = "com.example.crm"
name = "CRM Integration"
version = "1.0.0"
publisher = "Example"
description = "Integrates CRM capabilities into the core system."

[compatibility]
core_api = "^2.0"
kernel = "^1.0"

[runtime]
type = "wasm"
entrypoint = "plugin.wasm"
memory_limit = "256MB"
execution_timeout = 30

capabilities = [
    "api",
    "events",
    "ui",
    "workflows",
    "storage"
]

[permissions]
required = [
    "customers.read"
]
optional = [
    "customers.write",
    "reports.create"
]

[integration]
api = [
    "customers",
    "reports"
]

[integration.events]
subscribe = [
    "customer.created",
    "customer.updated"
]

[integration.ui]
extensions = [
    "dashboard.panel",
    "navigation.item"
]

[storage]
namespace = "crm"
quota = "100MB"

[security]
signed = true
network_access = false
secrets_access = "explicit"
```

As you saw this is a much more integrated system. Services should be able to declare permissions and the kernel should check for them automatically (this is either an embedded service or an externally loaded service)

```cpp
[[= forge::service]] class User
{
public:
    [[= forge::perm::scoped("write")]]      // automatically resolve to user.write, user.perm.has("write")?
    [[= forge::perm::global("networking")]] // shared permission
    auto fetch_and_update() -> result<const std::vector<user>>;
private:
    ...
}
```

```lua
function foo()
    local user <const> = forge.service.user
    local ok, vec = pcall(user.fetch_and_update)
    if ok then print(vec) end
    
    -- or
    local user <const> = forge.service.user
    local perm <const> = forge.service.permission
    local ok = perm.has("networking") && perm.has(user, "write") -- unsure of the semantic but you get the idea
    
    if ~ok then return end
    local vec = user.fetch_and_update()
    print(vec)
    ...    
end

```


I also want more backend. As for now only rust through WebAssembly and Lua are supported. Unsecured language like C++ through dynamic library could be loaded as the user choice.
Python would be a great backend choice too.

The automatic binding is also a great feature but I'm unsure if I quite like them as they are for now. At least CMake functions is better than having forge::write_lua_definitions.

For all the permissions stuff I also want forge library hook. As example, a dev could use forge to make a UI library, He then hooks the part where optional permission are asked to display to the user on the plugin installation if they want to grant more permissions.

As this is a library, the user should always be in total control of what he wants to do with the library.


