local editor = require("foundation.editor")

local rig_tag = "trilight.rig"
require("foundation").component(rig_tag, {
    cue_time = "number", key = "Light", fill = "Light", rim = "Light",
})
local lamps = {
    { name = "Key", tag = "trilight.key", position = {3, 3, 3}, color = {1, 0.86, 0.72}, power = 250 },
    { name = "Fill", tag = "trilight.fill", position = {-3, 1, 2}, color = {0.64, 0.80, 1}, power = 85 },
    { name = "Rim", tag = "trilight.rim", position = {1, 2.5, -3}, color = {1, 0.94, 0.80}, power = 170 },
}

editor.command("trilight.create", "Create Tri-Light Rig", function(ctx)
    local children = {}
    for i, lamp in ipairs(lamps) do
        children[i] = {
            name = lamp.name, tag = lamp.tag, position = lamp.position, aim_at = {0, 0, 0},
            light = {type = "rect", color = lamp.color, power = lamp.power},
        }
    end
    ctx.document:edit("Create Tri-Light Rig", function(tx)
        local root = tx:create_node {
            name = "Tri-Light Rig", tag = rig_tag, children = children,
            position = ctx.selection:position() or {0, 0, 0},
        }
        local rig = tx:add_component(root, rig_tag)
        tx:set(rig, "cue_time", 1.5)
        for _, lamp in ipairs(lamps) do
            local light = root:child_with_tag(lamp.tag):component("Light")
            tx:set(rig, lamp.name:lower(), light)
        end
    end)
end, {add_menu = "Tri-Light Rig"})

editor.panel("trilight.panel", "Tri-Light", function(ctx, ui)
    ui:command("trilight.create")
end)

editor.command("trilight.preview_cue", "Preview lighting cue", function(ctx)
    local transport = ctx.services:find("timeline.transport", 1)
    if transport then
        local rig = ctx.selection:component(rig_tag)
        transport:seek(rig and rig:get("cue_time") or 1.5)
        transport:play()
    end
end)

local function bound_light(root, rig, lamp)
    if rig then
        return rig:get(lamp.name:lower())
    end
    -- Rigs authored before component storage used tagged children.
    local child = root:child_with_tag(lamp.tag)
    return child and child:component("Light")
end

editor.inspector("trilight.controls", {tag = rig_tag, title = "Three-Point Lighting"}, function(ctx, ui)
    local rig = ctx.object:component(rig_tag)
    local lights = {}
    for _, lamp in ipairs(lamps) do
        local light = bound_light(ctx.object, rig, lamp)
        if light then
            lights[#lights + 1] = light
            ui:property(lamp.name .. " power", light, "power")
        end
    end
    ui:distance_slider("Distance", ctx.object, lights, 0.05, 100)
    ui:property("Intensity scale", lights, "intensity_scale")
    ui:property("Type", lights, "type")
    ui:property("Size (half extents)", lights, "size")
    if rig then
        ui:property("Cue time (s)", rig, "cue_time")
        for _, lamp in ipairs(lamps) do
            ui:property(lamp.name .. " light", rig, lamp.name:lower())
        end
    end
    if ctx.services:find("timeline.transport", 1) then
        ui:command("trilight.preview_cue")
    end
end)

editor.gizmo("trilight.guides", function(ctx, g)
    for _, root in ipairs(ctx.document:nodes(rig_tag)) do
        if root.visible then
            local rig = root.object:component(rig_tag)
            for _, lamp in ipairs(lamps) do
                local light = bound_light(root.object, rig, lamp)
                local node = light and light:node()
                if node and node.visible then
                    local c = lamp.color
                    g:polyline({node.position, root.pivot}, {c[1], c[2], c[3], 0.8})
                end
            end
        end
    end
end)
