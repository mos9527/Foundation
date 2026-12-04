local editor = require("foundation.editor")
local offset = require("settings").offset
require("foundation").component("test.fields", {
    enabled = "boolean", title = "string", amount = "number", owner = "Node", light = "Light",
    mesh = "Mesh", clip = "Clip",
})
print("Loaded test settings", offset)
local old_light, old_tx

editor.command("raise", "Raise", function(ctx)
    local light = assert(ctx.selection:component("Light"))
    old_light = light
    ctx.document:edit("Raise", function(tx)
        old_tx = tx
        tx:set(light, "power", tx:get(light, "power") + offset)
        tx:set(light, "power", tx:get(light, "power") + offset)
    end)
end)

editor.command("fail", "Fail", function(ctx)
    local light = ctx.selection:component("Light")
    ctx.document:edit("First", function(tx) tx:set(light, "power", 80) end)
    ctx.document:edit("Second", function(tx)
        tx:create_node {name = "Uncommitted", light = {type = "point"}}
        tx:set(light, "power", 90)
        error("intentional failure")
    end)
end)

editor.command("expired", "Expired transaction", function(ctx)
    ctx.document:edit("Expired", function()
        old_tx:set(old_light, "power", 70)
    end)
end)

editor.command("remembered", "Remembered light", function()
    old_light:get("power")
end)

editor.command("recover", "Recover from invalid edit", function(ctx)
    local light = ctx.selection:component("Light")
    local ok = pcall(function()
        ctx.document:edit("Invalid", function(tx)
            tx:set(light, "power", 80)
            tx:set(light, "power", -1)
        end)
    end)
    assert(not ok)
    ctx.document:edit("Preserve power", function(tx)
        local ok = pcall(function()
            tx:create_node {name = "Partial", children = {{name = "Valid"}, {name = "Bad", aim_at = {0, 0, 0}}}}
        end)
        assert(not ok)
        assert(tx:get(light, "power") == 4)
        tx:set(light, "power", 4)
    end)
end)

editor.panel("read_only", "Read only", function(ctx, ui)
    ui:text("Power")
    ctx.document:edit("Draw", function() end)
end)

local function draw_line(g)
    g:polyline({{0, 0, 0}, {1, 0, 0}, {1, 1, 0}}, {1, 0, 0, 1})
end
editor.gizmo("bad_guide", function(ctx, g)
    draw_line(g)
    ctx.document:edit("Illegal gizmo edit", function() end)
end)
editor.gizmo("good_guide", function(ctx, g)
    local ok = pcall(function() g:polyline({{0, 0, 0}, {1, 0, 0}, {}}, {1, 0, 0, 1}) end)
    assert(not ok)
    draw_line(g)
end)

local previous_transport, previous_object
editor.command("transport", "Transport", function(ctx)
    assert(ctx.services:find("timeline.transport", 2) == nil)
    assert(ctx.services:find("missing", 1) == nil)
    local t = assert(ctx.services:find("timeline.transport", 1))
    previous_transport, previous_object = t, ctx.object
    t:seek(10)
    assert(t:time() == 4)
    t:play()
    assert(not pcall(function() t:seek(0/0) end))
    t:seek(-10)
    assert(t:time() == 2)
    t:pause()
end)
editor.command("failed_cue", "Failed cue", function(ctx)
    assert(not pcall(function() previous_transport:time() end))
    assert(not pcall(function() previous_object:component("Light") end))
    local t = assert(ctx.services:find("timeline.transport", 1))
    t:seek(4)
    t:play()
    error("failed cue")
end)
editor.inspector("readonly_transport", {tag = "test", title = "Read-only transport"}, function(ctx, ui)
    ui:property("Power", ctx.object:component("Light"), "power")
    assert(ctx.services:find("timeline.transport", 1)):play()
end)
