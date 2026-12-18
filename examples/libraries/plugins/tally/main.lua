-- A Lua plugin using the store library: kv_t and counter_t (classes) and text
-- (a namespace), all bound by reflection, all called as plain Lua functions.
local kv <const> = forge.service.kv
local counter <const> = forge.service.counter
local text <const> = forge.service.text

local plugin = {}

local function call(index)
    local calls = counter.increment("tally.calls", 1)
    local motto = kv.get("motto")
    print(("call %d (%d): %s (%d words)"):format(index, calls, text.upper(motto), text.words(motto)))
    -- Service errors are Lua errors: pcall catches them like any other.
    local ok, err = pcall(kv.get, "missing")
    assert(not ok and tostring(err):find("no key 'missing'"), "kv.get should have failed")
end

function plugin.on_load()
    forge.events.on("app.call", call)
    kv.set("motto", "small sandboxed plugins")
end

function plugin.on_unload()
    -- `repeat` is a Lua keyword: brackets reach it.
    print("bye" .. text["repeat"]("!", counter.value("tally.calls")))
end

return plugin
