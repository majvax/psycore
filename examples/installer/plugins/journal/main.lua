-- Journal: needs notes.write, which the manifest requires: granted at install.
local notes <const> = forge.service.notes

return {
    daily = function()
        notes.write("dear diary: day " .. (notes.count() + 1))
    end,
}
