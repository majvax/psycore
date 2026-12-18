---@meta forge
-- Definitions of what every Forge Lua plugin can use, for lua-language-server
-- (LuaLS). Add this file, and the definitions generated for your services
-- (forge::write_lua_definitions, forge-bindgen --lua), to Lua.workspace.library.
-- See docs/lua.md.

---The host: services, events, tasks and logging. Also `require("forge")`.
---Read-only: an unknown field raises a forge.error.
---@class forge
---@field name string The plugin's name (its file's stem).
---@field worker boolean Whether this state is a worker's (see forge.tasks).
---@field version string Forge's version.
---@field service forge.service The services this plugin may call, by name: `local scores <const> = forge.service.scores`.
---@field errors forge.errors The codes of forge.error values.
---@field events forge.events
---@field tasks forge.tasks
---@field permissions forge.permissions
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

---Events: each is declared by the host or a library, with the types of its
---arguments (the generated definitions describe them, as overloads of `on`
---and `emit`).
---@class forge.events
forge.events = {}

---@alias forge.event_name string

---Calls `handler` with the arguments of every event `name` from now on, until
---the subscription is cancelled. A handler that returns true or a non-zero
---integer handled the event: the next subscribers don't get it when it was
---sent (not posted). Raises a forge.error (not_found) if no such event is
---declared. Not from a worker.
---@param name forge.event_name
---@param handler fun(...): boolean|integer|nil
---@return forge.subscription
function forge.events.on(name, handler) end

---Posts event `name` to its subscribers (plugins and the host), delivered on the
---host's next pump. Its arguments are checked against the event's declaration:
---a forge.error (not_found, invalid_argument) if they don't fit.
---@param name forge.event_name
---@param ... any
function forge.events.emit(name, ...) end

---A handler subscribed with forge.events.on.
---@class forge.subscription
---@field id integer
---@field event string The event's name.
local subscription = {}

---No more events to this handler.
function subscription:cancel() end

---Tasks: the functions of `plugin.tasks`, run on worker threads.
---@class forge.tasks
forge.tasks = {}

---Runs `plugin.tasks[name](...)` on a worker thread, in a state of its own:
---its arguments (nil, booleans, numbers, strings and tables of them) are
---copied there, and its results back. Add what to do with them with
---`:then_`. Not from a worker, nor from the top level (call it from on_load or
---later). Raises a forge.error (not_found) for a task the plugin doesn't have.
---@param name string
---@param ... any
---@return forge.task
function forge.tasks.spawn(name, ...) end

---A running task.
---@class forge.task
---@field id integer
---@field name string
local task = {}

---Calls `continuation(true, results...)` when the task returns, or
---`continuation(false, err)` (a forge.error) when it fails. A failure without
---a continuation goes to the host's log. Once per task.
---@param continuation fun(ok: boolean, ...: any)
---@return forge.task
function task:then_(continuation) end

---Permissions (docs/permissions.md): those this plugin's manifest lists, and
---which of them it holds. A method needing one it doesn't hold raises a
---forge.error (denied).
---@class forge.permissions
forge.permissions = {}

---Whether the plugin holds permission `name` now ("user.write").
---@param name string
---@return boolean
function forge.permissions.has(name) end

---The permissions the plugin holds now.
---@return string[]
function forge.permissions.granted() end

---Asks the host for permission `name`, which the manifest lists (usually an
---optional one): `request:then_(function(granted) ... end)` gets the answer,
---on a later pump (at once if it is held already). Raises a forge.error
---(not_found for an unknown permission, denied for one the manifest doesn't
---list). Not from a worker.
---@param name string
---@return forge.permission_request
function forge.permissions.request(name) end

---A permission request.
---@class forge.permission_request
---@field id integer
---@field name string The permission.
local permission_request = {}

---Calls `continuation(granted)` with the host's answer. Once per request.
---@param continuation fun(granted: boolean)
---@return forge.permission_request
function permission_request:then_(continuation) end

---Writes to the host's log, like print (which logs at "info").
---@param level "trace"|"debug"|"info"|"warn"|"error"
---@param ... any
function forge.log(level, ...) end

---The services this plugin may call (those its manifest lists), by name. An
---unknown name raises a forge.error (not_found; denied for a service the
---plugin may not use); `rawget(forge.service, name)` tests for one. Read-only,
---like each service's table; call methods with a dot, never a colon.
---@class forge.service

---What a plugin's chunk returns: its hooks, all optional. A hook returns
---nothing or true (success), false and a message (failure), or an integer
---(0: success). An error it raises is reported like a trap.
---@class forge.plugin
---@field on_load? fun(): (boolean|integer|nil), string?
---@field on_unload? fun(): (boolean|integer|nil), string?
---@field tasks? table<string, fun(...: any): ...: any> Functions run on workers (see forge.tasks.spawn).
---@field [string] fun(): (boolean|integer|nil), string? Other hooks the host calls (Runtime::call, broadcast).
