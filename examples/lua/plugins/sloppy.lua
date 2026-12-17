-- Sloppy: a plugin that misbehaves on purpose. Each failure ends that call,
-- the host logs it, and the game goes on; the plugin stays loaded.

---@type forge.plugin
local plugin = {}

function plugin.on_load()
    forge.subscribe("game.tick")
    -- What the sandbox leaves out.
    log.print("io: ", tostring(io), ", os: ", tostring(os), ", hero: ", tostring(hero))
    log.print("bytecode: ", select(2, load(string.char(27) .. "Lua")))
    log.print("finalizers: ", select(2, pcall(setmetatable, {}, { __gc = print })))
end

function plugin.on_event(name, turn)
    local he <const> = forge.services.hero
    print(he.hp())
    if turn == 2 then
        log.print("turn 2: looping forever")
        while true do end -- stopped by Limits::call_timeout
    elseif turn == 3 then
        log.print("turn 3: eating all the memory")
        local t = {}
        for i = 1, math.huge do t[i] = ("x"):rep(1024) .. i end -- stopped by Limits::max_memory_bytes
    elseif turn == 4 then
        log.print("turn 4: still here, with ", collectgarbage("count") // 1, " KiB in use")
    end
end

return plugin
