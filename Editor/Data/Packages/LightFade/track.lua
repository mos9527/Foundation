-- Loaded by both Timeline VMs. Only the inspector callback depends on editor UI.
local register = ...
register {
    type = "foundation.light_fade",
    label = "Light fade",
    duration = 1,
    defaults = {from = 0, to = 100},
    sample = function(t, p, output)
        output.light_power(p.from * (1 - t) + p.to * t)
    end,
    describe = function(p)
        return string.format("%.2f to %.2f", p.from, p.to)
    end,
    properties = function(ui, animation, track, scene)
        local labels, selected = {"Unbound"}, 1
        for i, light in ipairs(scene.lights) do
            labels[i+1] = light.name .. " / #" .. light.id
            if light.id == track.target then selected = i+1 end
        end
        if selected == 1 then
            ui:text(track.target and "Missing light #" .. track.target or "Choose a light for this player.")
        end
        local choice, changed = ui:combo("Target light", labels, selected)
        if changed then animation:edit(track, "bind_light", scene.lights[choice-1]) end
        local start, moved = ui:drag_number("Start (s)", track.start, 0.01, 0, 1e6)
        local finish, resized = ui:drag_number("End (s)", track.finish, 0.01, 0, 1e6)
        if (moved or resized) and finish > start then animation:edit(track, "range", start, finish) end
        for _, key in ipairs({"from", "to"}) do
            local power, edited = ui:drag_number("Power " .. key, track.parameters[key], 0.1, 0, 1e9)
            if edited then animation:edit(track, "parameter", key, power) end
        end
    end
}
