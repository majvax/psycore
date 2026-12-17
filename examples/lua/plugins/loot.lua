-- Loot: appraises what monsters drop on a worker thread, then hands the gold
-- to the hero. The host's errors are Lua errors: pcall catches them.

---@type forge.plugin
local plugin = {}

function plugin.on_load()
    forge.subscribe("game.kill")
end

function plugin.on_event(name, ...)
    if name == "game.kill" then
        local monster, level = ...
        -- Workers get a string: pass what they need in it.
        forge.spawn("appraise", ("%s:%d"):format(monster, level))
    elseif name == "forge.worker" then
        local task, job, ok, output = ...
        if not ok then
            log.print("task ", task, " (", job, ") failed: ", output)
            return
        end
        local item, value = output:match("^(.-)=(%d+)$")
        value = math.tointeger(value)
        -- hero.give_gold refuses worthless loot: catch it rather than fail.
        local given, err = pcall(hero.give_gold, value)
        if given then
            forge.emit("loot.collected", item, value)
        else
            log.print("left the ", item, " behind: ", err)
        end
    end
end

-- On a worker thread, in a Lua state of its own: it shares nothing with the
-- one above, and may only call any_thread services (items, not hero).
function plugin.worker(job, input)
    assert(job == "appraise", "unknown job " .. job)
    local monster, level = input:match("^(%a+):(%d+)$")
    level = math.tointeger(level)
    local item = items.name(level)
    assert(not pcall(hero.gold), "hero.gold is not callable from a worker")
    return ("%s's %s=%d"):format(monster, item, items.value(level))
end

return plugin
