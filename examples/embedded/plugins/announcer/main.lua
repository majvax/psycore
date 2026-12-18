-- A Lua plugin next to the Rust ones: it calls the same services, under the
-- same sandbox, and hears what the Rust greeter emits (events cross languages).
local console <const> = forge.service.console
local text <const> = forge.service.text

---@type forge.plugin
local plugin = { tasks = {} }

-- On a worker thread, in a Lua state of its own: only any-thread services
-- (text.upper) can be called here, console.print would be refused.
function plugin.tasks.banner(player, score)
    return "*** " .. text.upper(("%s (%d points)"):format(player, score)) .. " ***"
end

function plugin.on_load()
    forge.events.on("greeter.welcomed", function(player, score)
        forge.tasks.spawn("banner", player, score):then_(function(ok, banner)
            if not ok then
                error(("banner for %s failed: %s"):format(player, banner))
            end
            console.print(banner)
            forge.events.emit("announcer.announced", banner)
        end)
    end)
    console.print("announcer ready (", _VERSION, ")")
end

function plugin.on_unload()
    console.print("announcer done")
end

return plugin
