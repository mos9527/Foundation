-- Open this package from File > Open Lua package to try a custom preview ruler.
local gui = require("foundation.editor.ui")
local fps = 24
local zoom, first, drag = 1, nil, nil

local function ruler(c, transport)
    local w, h = c:size()
    local p = c:pointer()
    local start, finish = transport:range()
    local duration = finish - start
    local span = duration / zoom
    first = first or start
    if p.wheel ~= 0 then
        local anchor = first + span * p.x / w
        zoom = math.max(1, math.min(64, zoom * 1.25 ^ p.wheel))
        span = duration / zoom
        first = anchor - span * p.x / w
    end
    first = first - p.wheel_x * span / 10
    if p.pressed then
        drag = {button = p.button, x = p.x, first = first,
                time = transport:time(), playing = transport:playing()}
    end
    if drag and p.cancelled then
        first = drag.first
        transport:seek(drag.time)
        if drag.playing then transport:play() end
    elseif drag and (p.down or p.released) then
        if drag.button == "left" then
            transport:seek(first + span * p.x / w)
        else
            first = drag.first - (p.x - drag.x) * span / w
        end
    end
    if not p.down then drag = nil end
    if c:key_pressed("Space") then
        if transport:playing() then transport:pause() else transport:play() end
    end
    if c:key_pressed("LeftArrow", true) then transport:seek(transport:time() - 1 / fps) end
    if c:key_pressed("RightArrow", true) then transport:seek(transport:time() + 1 / fps) end
    first = math.max(start, math.min(finish - span, first))

    c:rect_filled(0, 0, w, h, "FrameBg", 4)
    local step = 1
    while step * w / (span * fps) < 52 do step = step * 2 end
    local tick = math.ceil(first * fps / step) * step
    for i = 0, math.ceil(w / 52) do
        local frame = tick + i * step
        local x = (frame / fps - first) * w / span
        c:line(x, 0, x, h, "TableBorderLight")
        c:text(x + 4, 5, string.format("%.0f", frame), "TextDisabled")
    end
    local x = (transport:time() - first) * w / span
    if x >= 0 and x <= w then
        c:line(x, 0, x, h, "CheckMark", 2)
        c:triangle_filled(x - 6, 0, x + 6, 0, x, 8, "CheckMark")
    end
end

gui.panel("canvas.preview", "Preview ruler", function(ctx, ui)
    local t = ctx.services:find("timeline.transport", 1)
    if not t then
        ui:text("Select a playable animation in Timeline.")
        first, drag, zoom = nil, nil, 1
        return
    end
    ui:row(function()
        if ui:button(t:playing() and "Pause##play" or "Play##play") then
            if t:playing() then t:pause() else t:play() end
        end
        if ui:button("<") then t:seek(t:time() - 1 / fps) end
        if ui:button(">") then t:seek(t:time() + 1 / fps) end
        local loop, changed = ui:checkbox("Loop", t:looping())
        if changed then t:looping(loop) end
        if ui:button("Fit") then first, zoom = nil, 1 end
        ui:text(string.format("%.3f s", t:time()))
    end)
    ui:separator()
    ui:text("Drag to scrub. Wheel to zoom. Middle or right drag to pan.")
    ui:canvas("ruler", function(c) ruler(c, t) end)
end, {open = true})
