-- Sloppy: a plugin that misbehaves on purpose. Each failure ends that call,
-- the host logs it, and the game goes on; the plugin stays loaded.

local log <const> = forge.service.log

---@type forge.plugin
local plugin = {}

local function turn(n)
    if n == 1 then
        log.print("turn 1: calling a service it may not use")
        print(forge.service.hero.hp()) -- raises: not in its manifest (integration.services)
    elseif n == 2 then
        log.print("turn 2: looping forever")
        while true do end -- stopped by Limits::call_timeout
    elseif n == 3 then
        log.print("turn 3: eating all the memory")
        local t = {}
        for i = 1, math.huge do t[i] = ("x"):rep(1024) .. i end -- stopped by Limits::max_memory_bytes
    elseif n == 4 then
        log.print("turn 4: still here, with ", collectgarbage("count") // 1, " KiB in use")
    end
end

function plugin.on_load()
    forge.events.on("game.tick", turn)
    -- What the sandbox leaves out.
    log.print("io: ", tostring(rawget(_G, "io")), ", os: ", tostring(rawget(_G, "os")))
    log.print("bytecode: ", select(2, load(string.char(27) .. "Lua")))
    log.print("finalizers: ", select(2, pcall(setmetatable, {}, { __gc = print })))
    -- Misspelled names are errors, not nils.
    log.print("typo: ", tostring(select(2, pcall(function() return forge.service.hreo end))))
    -- Events it doesn't declare (in its manifest) are refused.
    log.print("undeclared: ", tostring(select(2, pcall(forge.events.emit, "sloppy.anything", 1))))
end

return plugin
