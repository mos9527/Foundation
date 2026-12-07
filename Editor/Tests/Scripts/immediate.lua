local gui = require("foundation.editor.ui")
local old_ui, old_canvas, old_image
gui.panel("test", "Immediate UI", function(ctx, ui)
    if phase:sub(1, 4) == "pick" then
        assert(not ctx.document:object(0) and not ctx.document:object(999))
        assert(ctx.document:object(101):id() == 101)
        local options = {width=200, none="Automatic", candidates={101, {id=102}}}
        if phase == "pick_all" then options.candidates = nil end
        if phase == "pick_removed" then options.candidates = {102} end
        local id, changed = ui:object_picker("Target", 0, options)
        if phase == "pick_result" then
            assert(changed and id == 101)
        elseif phase == "pick_search" then
            assert(changed and id == 102)
        else
            assert(not changed and id == 0)
        end
        return
    end
    if old_ui then
        assert(not pcall(function() old_ui:text("expired") end))
        assert(not pcall(function() old_canvas:size() end))
    end
    local t = ctx.services:find("timeline.transport", 1)
    local icon = ui:texture("scene_icons")
    assert(icon and not ui:texture("unknown"))
    ui:canvas("surface", {width = 240, height = 100}, function(c)
        assert(not pcall(function() ui:button("bad") end))
        assert(not pcall(function() c:line(0/0, 0, 1, 1) end))
        assert(not pcall(function() c:rect(0, 0, 1, 2, "bogus") end))
        assert(not pcall(function() c:image(123, 0, 0, 10, 10) end))
        if old_image then assert(not pcall(function() c:image(old_image, 0, 0, 2, 2) end)) end
        local w, h = c:size()
        assert(math.abs(w-240) < 0.01 and math.abs(h-100) < 0.01)
        assert(c:measure("Hello") > 0)
        c:rect_filled(0, 0, w, h, "FrameBg")
        c:rect(0, 0, w, h, {0.2, 0.3, 0.4, 1}, 2, 1)
        c:line(0, 0, w, h)
        c:circle_filled(50, 50, 4, "CheckMark")
        c:triangle_filled(0, 0, 10, 10, 0, 10, {1, 0, 0})
        c:bezier(0, 0, 25, 10, 30, 50, 100, 0)
        c:image(icon, 0, 0, 10, 10)
        assert(not c:asset_drop("Mesh"))
        local drop = c:asset_drop("Animation Clip")
        if phase == "preview" or phase == "drop" then
            assert(drop and drop.kind == "Animation Clip" and #drop.source == 36 and #drop.part == 36)
            assert(drop.delivered == (phase == "drop"))
        else
            assert(not drop)
        end
        local p = c:pointer()
        if phase == "press" then
            assert(p.pressed and p.down and p.button == "left" and c:hit_test(0, 0, w, h))
            t:seek(1)
        elseif phase == "drag" then
            assert(p.down and p.dragging and not p.hovered and p.x > w and p.shift)
            t:seek(3)
        elseif phase == "release" then
            assert(p.released and not p.down and not p.hovered)
            t:seek(5)
        elseif phase == "wheel" then
            assert(p.hovered and p.wheel == 1)
        elseif phase == "cancel" then
            assert(p.cancelled and not p.down and not p.released)
        elseif phase == "key" then
            assert(c:key_pressed("RightArrow"))
        end
        c:clip(5, 5, 50, 20, function()
            c:text(5, 5, "Hello", "Text")
            if phase == "fail" or phase == "edit" then
                local light = ctx.selection:component("Light")
                ctx.document:edit("Panel power", function(tx) tx:set(light, "power", 10) end)
                t:seek(2)
                t:looping(true)
                t:play()
                if phase == "fail" then error("nested draw failure") end
            end
        end)
        old_canvas = c
    end)
    assert(not pcall(function() old_canvas:size() end))
    assert(not pcall(function()
        ui:row(function()
            ui:with_id("group", function()
                ui:disabled(true, function() error("recoverable") end)
            end)
        end)
    end))
    ui:row(function()
        ui:button("Play")
        ui:checkbox("Loop", false)
        ui:drag_number("Frame", 1, 1, 0, 100, 60)
    end)
    ui:slider_number("Blend", 0.5, 0, 1)
    ui:selectable("Clip", true)
    ui:separator()
    ui:text("Still balanced")
    old_ui, old_image = ui, icon
end, {open = true})
