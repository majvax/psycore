-- Fetches the weather from the URL the host gives, on a worker (http calls
-- block, so they are only allowed in tasks), and reports it back.
local http <const> = forge.service.http
local app <const> = forge.service.app

local plugin = { tasks = {} }

function plugin.tasks.fetch(url)
    local r = http.get(url)
    return r.status, r.body
end

function plugin.on_load()
    forge.tasks.spawn("fetch", app.url()):then_(function(ok, status, body)
        if ok then
            app.report(string.format("%d %s", status, body))
        else
            app.report("failed: " .. tostring(status))
        end
    end)
end

return plugin
