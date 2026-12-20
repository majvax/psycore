-- A to-do list. Immediate mode: the plugin keeps its state, and draws all
-- of it on every gui.frame; each widget returns its new value.
local gui <const> = forge.service.gui

local items = { { text = "Draw a window from Lua", done = true }, { text = "Reload me (host window)", done = false } }
local draft = ""

forge.events.on("gui.frame", function()
    gui.set_next_window_pos(40, 60, false)
    gui.set_next_window_size(340, 300, false)
    if gui.begin_window("To do", {}) then
        gui.set_next_item_width(-60)
        draft = gui.input_text("##draft", draft, "Something to do")
        gui.same_line()
        if gui.button("Add") and draft ~= "" then
            table.insert(items, { text = draft, done = false })
            draft = ""
        end
        gui.separator()
        local left = 0
        for i, item in ipairs(items) do
            gui.push_id(tostring(i)) -- the same labels on every row
            item.done = gui.checkbox(item.text, item.done)
            gui.same_line()
            if gui.small_button("x") then
                table.remove(items, i)
                gui.pop_id()
                break
            end
            gui.pop_id()
            if not item.done then left = left + 1 end
        end
        gui.separator()
        gui.text_disabled(string.format("%d left, %d done", left, #items - left))
    end
    gui.end_window()
end)

return {}
