-- A Lua plugin using the store library: kv_t and counter_t (classes) and text
-- (a namespace), all bound by reflection, all called as plain Lua functions.
local plugin = {}

function plugin.on_load()
    forge.subscribe("app.call")
    kv.set("motto", "small sandboxed plugins")
end

function plugin.on_event(name)
    if name ~= "app.call" then
        return
    end
    local calls = counter.increment("tally.calls", 1)
    local motto = kv.get("motto")
    print(("call %d: %s (%d words)"):format(calls, text.upper(motto), text.words(motto)))
    -- Service errors are Lua errors: pcall catches them like any other.
    local ok, err = pcall(kv.get, "missing")
    assert(not ok and err:find("no key 'missing'"), "kv.get should have failed")
end

function plugin.on_unload()
    -- `repeat` is a Lua keyword: brackets reach it.
    print("bye" .. text["repeat"]("!", counter.value("tally.calls")))
end

return plugin
