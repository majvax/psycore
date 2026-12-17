-- A Lua plugin next to the Rust ones: it calls the same services, under the
-- same sandbox, and hears what the Rust greeter emits (events cross languages).
local console = require "console"
local text = require "text"

---@type forge.plugin
local plugin = {}

function plugin.on_load()
    forge.subscribe("greeter.welcomed")
    console.print("announcer ready (", _VERSION, ")")
end

function plugin.on_event(name, ...)
    if name == "greeter.welcomed" then
        local player, score = ...
        forge.spawn("banner", ("%s (%d points)"):format(player, score))
    elseif name == "forge.worker" then
        local task, _, ok, output = ...
        if not ok then
            error(("banner %d failed: %s"):format(task, output))
        end
        console.print(output)
        forge.emit("announcer.announced", output)
    end
end

-- On a worker thread, in a Lua state of its own: only any-thread services
-- (text.upper) can be called here, console.print would be refused.
function plugin.worker(job, input)
    assert(job == "banner", "unknown job " .. job)
    return "*** " .. text.upper(input) .. " ***"
end

function plugin.on_unload()
    console.print("announcer done")
end

return plugin
