-- Cloud sync: works without the network, and asks for it when it starts.
local notes <const> = forge.service.notes
local perm <const> = forge.permissions

return {
    on_load = function()
        notes.write("cloud: installed")
        if not perm.has("networking") then
            perm.request("networking"):then_(function(granted)
                print("networking " .. (granted and "granted" or "refused"))
            end)
        end
    end,
    daily = function()
        if perm.has("networking") then
            print("synced " .. notes.sync() .. " notes")
        else
            print("offline: not synced")
        end
    end,
}
