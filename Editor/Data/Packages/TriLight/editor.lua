local editor = require("foundation.editor")

local rig_tag = "trilight.rig"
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
        tx:create_node {
            name = "Tri-Light Rig", tag = rig_tag, children = children,
            position = ctx.selection:position() or {0, 0, 0},
        }
    end)
end)

editor.panel("trilight.panel", "Tri-Light", function(ctx, ui)
    ui:command("trilight.create")
end)

editor.command("trilight.preview_cue", "Preview lighting cue", function(ctx)
    local transport = ctx.services:find("timeline.transport", 1)
    if transport then
        transport:seek(1.5)
        transport:play()
    end
end)

editor.inspector("trilight.controls", {tag = rig_tag, title = "Three-Point Lighting"}, function(ctx, ui)
    for _, lamp in ipairs(lamps) do
        local child = ctx.object:child_with_tag(lamp.tag)
        local light = child and child:component("Light")
        if light then
            ui:property(lamp.name .. " power", light, "power")
        end
    end
    if ctx.services:find("timeline.transport", 1) then
        ui:command("trilight.preview_cue")
    end
end)

editor.gizmo("trilight.guides", function(ctx, g)
    for _, lamp in ipairs(lamps) do
        local c = lamp.color
        local tint = {c[1], c[2], c[3], 0.8}
        for _, node in ipairs(ctx.document:nodes(lamp.tag)) do
            local rig = node.parent
            if node.visible and rig and rig.visible and rig.tag == rig_tag then
                g:polyline({node.position, rig.pivot}, tint)
            end
        end
    end
end)
