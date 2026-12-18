-- Loot: appraises what monsters drop on a worker thread, then hands the gold
-- to the hero. The host's errors are Lua errors: pcall catches them.

local log <const> = forge.service.log
local hero <const> = forge.service.hero
local items <const> = forge.service.items

---@type forge.plugin
local plugin = { tasks = {} }

-- On a worker thread, in a Lua state of its own: it shares nothing with the
-- plugin's, gets copies of its arguments, and may only call any_thread
-- services (items, not hero).
function plugin.tasks.appraise(monster, level)
    assert(not pcall(hero.gold), "hero.gold is not callable from a worker")
    return { item = ("%s's %s"):format(monster, items.name(level)), value = items.value(level) }
end

function plugin.on_load()
    forge.events.on("game.kill", function(monster, level)
        forge.tasks.spawn("appraise", monster, level):then_(function(ok, loot)
            if not ok then
                log.print("appraising a ", monster, " failed: ", tostring(loot))
                return
            end
            -- hero.give_gold refuses worthless loot: catch it rather than fail.
            local given, err = pcall(hero.give_gold, loot.value)
            if given then
                forge.events.emit("loot.collected", loot.item, loot.value)
            else
                log.print("left the ", loot.item, " behind: ", tostring(err))
            end
        end)
    end)
end

return plugin
