---@meta forge
-- Definitions of what every Forge Lua plugin can use, for lua-language-server
-- (LuaLS). Add this file, and the definitions generated for your services
-- (forge::write_lua_definitions, forge-bindgen --lua), to Lua.workspace.library.
-- See docs/lua.md.

---The host: events, workers and logging. Also `require("forge")`.
---@class forge
---@field name string The plugin's name (its file's stem).
---@field worker boolean Whether this state is a worker's (see forge.spawn).
---@field version string Forge's version.
---@field services forge.services Every service this plugin may call, by name.
---@field errors forge.errors The codes of forge.error values.
forge = {}

---What a failed service call raises (catch it with pcall): `tostring(e)` is
---its position and message.
---@class forge.error
---@field code integer One of forge.errors, or a service's own (from forge.errors.user up).
---@field message string What happened.
---@field where string Where the plugin made the call ("plugin.lua:12: "), or "".

---@class forge.errors
---@field failed integer The service failed.
---@field denied integer The plugin may not do this.
---@field invalid_argument integer The call doesn't fit the method.
---@field not_found integer What was asked for doesn't exist.
---@field user integer The first code of a service's own.

---Delivers event `name` to `on_event` from now on. Not from a worker.
---@param name string
---@return integer id The event's id.
function forge.subscribe(name) end

---Stops delivering event `name`. Not from a worker.
---@param name string
function forge.unsubscribe(name) end

---Posts event `name` to its subscribers (plugins and the host), delivered on the
---host's next pump. Integers are sent as i64, other numbers as f64.
---@param name string
---@param ... integer|number|boolean|string
function forge.emit(name, ...) end

---Runs the plugin's `worker(job, input)` on a worker thread, in a state of its
---own. Its end comes back as the event "forge.worker": `on_event("forge.worker",
---task, job, ok, output)`, `output` being the result or the error. Not from a
---worker, nor from the top level (call it from on_load or later).
---@param job string
---@param input? string
---@return integer task
function forge.spawn(job, input) end

---Writes to the host's log, like print (which logs at "info").
---@param level "trace"|"debug"|"info"|"warn"|"error"
---@param ... any
function forge.log(level, ...) end

---The services this plugin may call (Config::allow_service), by name.
---@class forge.services

---What a plugin's chunk returns: its hooks, all optional. A hook returns
---nothing or true (success), false and a message (failure), or an integer
---(0: success). An error it raises is reported like a trap.
---@class forge.plugin
---@field on_load? fun(): (boolean|integer|nil), string?
---@field on_unload? fun(): (boolean|integer|nil), string?
---@field on_event? fun(name: string|integer, ...: integer|number|boolean|string): boolean|integer|nil Handled: true or non-zero.
---@field worker? fun(job: string, input: string): string? Runs on a worker (see forge.spawn).
---@field [string] fun(): (boolean|integer|nil), string? Other hooks the host calls (Runtime::call, broadcast).
