-- Quests: a plugin keeps its state between events, in plain Lua variables.
-- It calls the host's services, emits events of its own, and answers a custom
-- hook the host calls (report).

local log <const> = forge.service.log
local hero <const> = forge.service.hero

---@type forge.plugin
local plugin = {}

local quests = {
    { name = "Slime slayer", monster = "slime", needed = 3, reward = 50 },
    { name = "Goblin hunter", monster = "goblin", needed = 2, reward = 80 },
}
local kills = {} -- monster name -> count
local completed = 0

local function killed(monster)
    kills[monster] = (kills[monster] or 0) + 1
    for _, quest in ipairs(quests) do
        if not quest.done and quest.monster == monster and kills[monster] >= quest.needed then
            quest.done = true
            completed = completed + 1
            local gold = hero.give_gold(quest.reward)
            log.print("quest '", quest.name, "' completed: +", quest.reward, " gold (now ", gold, ")")
            forge.events.emit("quests.completed", quest.name, quest.reward)
        end
    end
end

function plugin.on_load()
    forge.events.on("game.kill", killed)
    log.print(#quests, " quests available, the hero has ", hero.gold(), " gold")
end

-- Called by the host: Runtime::call("example.quests", "report"). An integer result
-- is passed on to it.
function plugin.report()
    for _, quest in ipairs(quests) do
        local count = math.min(kills[quest.monster] or 0, quest.needed)
        log.print(quest.done and "[x] " or "[ ] ", quest.name, " (", count, "/", quest.needed, ")")
    end
    return completed
end

function plugin.on_unload()
    log.print("the hero leaves with ", hero.gold(), " gold and ", hero.hp(), " hp")
end

return plugin
