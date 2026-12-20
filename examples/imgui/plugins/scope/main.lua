-- Waves in a canvas: its coordinates start at its top left corner, and what
-- is drawn stays inside it. Colors are 0xRRGGBBAA.
local gui <const> = forge.service.gui

local time, frequency, amplitude, waves = 0, 1.5, 0.8, 2
local colors <const> = { 0x4FC3F7FF, 0xFFB74DFF, 0x81C784FF, 0xE57373FF }

forge.events.on("gui.frame", function(dt)
    time = time + dt
    gui.set_next_window_pos(420, 60, false)
    gui.set_next_window_size(480, 360, false)
    if gui.begin_window("Scope", {}) then
        frequency = gui.slider_float("frequency", frequency, 0.1, 5)
        amplitude = gui.slider_float("amplitude", amplitude, 0, 1)
        waves = gui.slider_int("waves", waves, 1, #colors)

        local c = gui.begin_canvas("wave", 0, 0) -- the room left
        local w, h = c.width, c.height
        gui.draw_rect(0, 0, w, h, 0x15181DFF, 6, 0)
        gui.draw_line(0, h / 2, w, h / 2, 0x3A3F4BFF, 1)
        for k = 1, waves do
            local points = {}
            for i = 0, 128 do
                local x = i / 128
                local y = math.sin((x * frequency * k + time * 0.5 * k) * 2 * math.pi) * amplitude / k
                points[#points + 1] = { x = x * w, y = h / 2 - y * h / 2 * 0.9 }
            end
            gui.draw_polyline(points, colors[k], false, 2)
        end
        if c.hovered then
            gui.draw_line(c.mouse_x, 0, c.mouse_x, h, 0xFFFFFF60, 1)
            gui.draw_text(c.mouse_x + 6, 6, 0xFFFFFFC0, string.format("t = %.2f", c.mouse_x / w))
        end
        gui.end_canvas()
    end
    gui.end_window()
end)

return {}
