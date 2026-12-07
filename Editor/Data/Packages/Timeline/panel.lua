local gui = require("foundation.editor.ui")
local fps, row = 24, 32
local view = {}
local tracks = require("sequence")

local function clamp(x, lo, hi)
    return math.max(lo, math.min(x, hi))
end

local function toggle(t)
    if t:playing() then t:pause() else t:play() end
end

local function trackControls(ui, a, s, readOnly)
    local selected
    for _, track in ipairs(s.tracks) do
        if track.id == s.track then selected = track end
    end
    if readOnly or view.confirm ~= s.track or s.strip ~= view.confirmStrip then view.confirm = nil end
    ui:disabled(readOnly, function()
        if ui:button("+ Add Track") then
            local names = {}
            for _, track in ipairs(s.tracks) do names[track.name] = true end
            local n = 1
            while names["Track " .. n] do n = n + 1 end
            a:edit(nil, "add_track", "Track " .. n)
            view.scroll, view.confirm = 0, nil
        end
        if view.confirm and selected then
            local count = #selected.strips
            local label = count == 1 and "Remove track + 1 strip" or "Remove track + " .. count .. " strips"
            if selected.type then label = "Confirm removal" end
            if ui:button(label) then
                a:edit(selected, "remove_track")
                view.confirm = nil
            end
            if ui:button("Cancel") then view.confirm = nil end
        else
            ui:disabled(not selected, function()
                if ui:button("Remove Track") then
                    if #selected.strips == 0 and not selected.type then
                        a:edit(selected, "remove_track")
                    else
                        view.confirm, view.confirmStrip = selected.id, s.strip
                    end
                end
            end)
        end
    end)
end

local function dropPrompt(ui, a, s)
    local drop = view.drop
    if not drop then return end
    local track
    for _, row in ipairs(s.tracks) do
        if row.id == drop.track then track = row end
    end
    if not track then view.drop = nil return end
    ui:row(function()
        local roots = a:roots()
        local names, selected = {}, 1
        for i, root in ipairs(roots) do
            names[i] = root.name .. " / #" .. root.id
            if root.id == drop.target then selected = i end
        end
        if #names == 0 then
            ui:text("Add a target hierarchy first.")
        else
            local choice = ui:combo("Target", names, selected, 200)
            drop.target = roots[choice].id
            if ui:button("Bind and add strip") then
                a:edit(track, "drop_clip", drop.source, drop.part, roots[choice], drop.time)
                view.drop = nil
            end
        end
        if ui:button("Cancel") then view.drop = nil end
    end)
end

local function toolbar(ui, a, s, t, readOnly)
    ui:menu_bar(function()
        ui:disabled(s.live, function()
            if ui:button("NLA timeline", 0, not s.solo) then a:select("nla") end
        end)
        ui:disabled(s.live or #s.clips == 0, function()
            if ui:button("Source clips", 0, s.solo) then a:select("source") end
        end)
        if s.live then
            ui:text(s.paused and "Game paused" or "Game running")
        elseif not s.solo then
            trackControls(ui, a, s, readOnly)
            ui:disabled(readOnly, function()
                if ui:button("+ Markers") then
                    a:edit(nil, "add_track", "Gameplay markers", "markers")
                    view.scroll = 0
                end
                for _, def in ipairs(tracks.list) do
                    if ui:button("+ " .. def.label) then
                        a:edit(nil, "add_track", def.label, def.type, s.time, s.time + def.duration, def.defaults)
                        view.scroll = 0
                    end
                end
            end)
        end
    end)
    if #s.players > 0 then
        ui:row(function()
            local names, current = {}, 1
            for i, player in ipairs(s.players) do
                names[i] = player.name
                if player.id == s.player then current = i end
            end
            local index, changed = ui:combo("##player", names, current, 210)
            if changed then a:select("player", s.players[index]) end
            local pin, toggled = ui:checkbox("Pin", s.pinned)
            if toggled then a:select("pin", pin) end
            if ui:button("Player settings") then a:select("player", s.players[current]) end
            if s.live then
                ui:text(s.status)
            elseif ui:available() > 120 then
                local users = 0
                for _, player in ipairs(s.players) do
                    if player.sequence == s.players[current].sequence then users = users + 1 end
                end
                if users > 1 then ui:text("Shared by " .. users) end
            end
        end)
    end
    if not readOnly then dropPrompt(ui, a, s) end
    if not s.solo and #s.tracks == 0 then return end
    local width = ui:available()
    ui:row(function()
        if t then
            if ui:button("|<") then t:seek((t:range())) end
            if ui:button("<") then t:seek(t:time() - 1 / fps) end
            if ui:button(t:playing() and "Pause##play" or "Play##play", 56) then toggle(t) end
            if ui:button(">") then t:seek(t:time() + 1 / fps) end
            if s.player and not s.solo and ui:button("Stop") then t:stop() end
            local loop, changed = ui:checkbox("Loop", t:looping())
            if changed then t:looping(loop) end
            local frame, moved = ui:drag_number("Frame", math.floor(t:time() * fps + 0.5),
                                                1, nil, nil, 64, true)
            if moved then t:seek(frame / fps) end
        else
            ui:text(string.format("Frame %.0f", s.time * fps))
        end
        if ui:button("Fit") then view.first, view.zoom = nil, 1 end
        if width > 530 or not t then
            ui:text(string.format("%.3f s  /  24 fps", t and t:time() or s.time))
        end
    end)
    ui:separator()
end

local function label(c, x, y, width, text, color)
    if width <= 4 then return end
    c:clip(x, y, width, row, function()
        c:text(x + 5, y + 6, text, color or "Text")
    end)
end

local function drawStrip(c, strip, name, y, selected, muted, left, right, x, scale)
    local start = x(strip.start)
    local lo, hi = math.max(left, start), math.min(right, x(strip.finish))
    if hi - lo < 1 then return end
    local fill = muted and "FrameBg" or selected and "Header" or "TableHeaderBg"
    c:rect_filled(lo, y + 2, hi - lo, row - 4, fill, 3)
    if selected then c:rect(lo, y + 2, hi - lo, row - 4, "CheckMark", 3, 2) end
    if strip.cyclic and strip.rate > 0 then
        local step = (strip.clip_end - strip.clip_start) * scale / strip.rate
        if step > 5 then
            local first = lo + step - ((lo - start) % step)
            for px = first, hi - 2, step do c:line(px, y + 5, px, y + row - 5, "TextDisabled") end
        end
    end
    label(c, lo, y, hi - lo, name, muted and "TextDisabled" or "Text")
end

-- Keep the pointer's row in display order and the document in low-to-high blend order.
local function dragRow(a, s, g, target, p)
    local from, to = s.tracks[g.lane], s.tracks[target]
    -- History or another script may have replaced the row between the press and the first move.
    if not from or from.id ~= g.parent or
       (g.slot and (not from.strips[g.slot] or from.strips[g.slot].id ~= g.id)) then
        if g.moved then a:edit(nil, "cancel") end
        view.drag = nil
        return
    end
    if g.slot and to.type then return end
    if not g.slot then
        if from == to then return end
        a:edit(from, "reorder", to)
        table.insert(s.tracks, target, table.remove(s.tracks, g.lane))
        s.track = from.id
    else
        -- The current snapshot has the checked parent ID, even after crossing several tracks.
        local strip = from.strips[g.slot]
        local dx = p.x - g.x
        local start = g.start + dx / g.scale
        if p.shift then
            start = math.floor(start * fps + 0.5) / fps
        elseif target ~= g.origin and math.abs(dx) < 3 then
            start = g.start
        end
        local finish = g.finish + (start - g.start)
        local slot = target == g.origin and g.originalSlot or nil
        a:edit(strip, "move", start, finish, to, slot)
        -- Reflect the staged edit in this draw, before the host applies the successful callback.
        if from ~= to then
            table.remove(from.strips, g.slot)
            g.slot = slot or #to.strips + 1
            table.insert(to.strips, g.slot, strip)
            g.parent = to.id
        end
        strip.start, strip.finish = start, finish
        s.track, s.strip = to.id, strip.id
    end
    g.lane, g.moved = target, true
end

local function gesture(a, s, t, p, left, scale, duration, lane, writable)
    if p.pressed then
        local g = {first = view.first, x = p.x, scale = scale, duration = duration, scroll = view.scroll}
        if p.button ~= "left" then
            g.pan = true
        elseif p.x >= left and p.y < row and t then
            g.time, g.playing = t:time(), t:playing()
        elseif lane then
            local track = s.tracks[lane]
            if p.x < math.min(left, 26) then
                if writable then a:edit(track, "mute", not track.mute) end
            else
                if p.x >= left then
                    local time = view.first + (p.x - left) / scale
                    -- Later strips draw on top and receive the first hit.
                    for j = #track.strips, 1, -1 do
                        local strip = track.strips[j]
                        if time >= strip.start and time < strip.finish then
                            g.slot, g.originalSlot = j, j
                            g.start, g.finish, g.id = strip.start, strip.finish, strip.id
                            break
                        end
                    end
                end
                if g.slot then a:select("strip", track.strips[g.slot]) else a:select("track", track) end
                if writable and (g.slot or p.x < left) then
                    g.lane, g.origin, g.parent = lane, lane, track.id
                    view.confirm = nil
                end
            end
        end
        view.drag = g
    end
    local g = view.drag
    if not g then return end
    if p.cancelled then
        view.first, view.scroll = g.first, g.scroll
        if g.moved and writable then a:edit(nil, "cancel") end
        if g.time and t then
            t:seek(g.time)
            if g.playing then t:play() end
        end
    elseif p.down or p.released then
        if g.pan then
            view.first = g.first - (p.x - g.x) / g.scale
        elseif g.time and t then
            t:seek(g.first + (p.x - left) / g.scale)
        elseif g.lane and lane and writable and (p.dragging or g.moved or (p.released and lane ~= g.lane)) then
            dragRow(a, s, g, lane, p)
        end
    end
    if not p.down then view.drag = nil end
end

local function draw(c, a, s, t, clips, writable)
    local w, h = c:size()
    local p = c:pointer()
    local clip = s.solo and clips[s.clip]
    local library = clip and math.min(190, w * 0.21) or 0
    local left = library + math.min(220, (w - library) * 0.24)
    local width = math.max(1, w - left - 4)
    local start = clip and clip.start or 0
    local duration = view.drag and view.drag.duration or math.max(1 / fps, (clip and clip.finish or s.duration) - start)
    local span = duration / view.zoom
    local visible = math.max(0, math.ceil(h / row) - 1)
    local count = clip and clip.channels or #s.tracks
    view.first = view.first or start
    if view.drag and view.drag.lane and p.down and p.dragging then
        -- Scroll beyond the visible lanes without changing the time scale under the pointer.
        local edge = p.y < row and -1 or p.y >= h - 4 and 1 or 0
        view.scroll = view.scroll + edge * math.min(p.dt, 0.1) * 8 - p.wheel * 3
    elseif not view.drag then
        if p.ctrl and p.wheel ~= 0 then
            local anchor = clamp((p.x - left) / width, 0, 1)
            view.zoom = clamp(view.zoom * 1.25 ^ p.wheel, 1, 128)
            view.first = view.first + anchor * (span - duration / view.zoom)
            span = duration / view.zoom
        elseif p.x < library then
            view.library = view.library - p.wheel * 3
        else
            view.scroll = view.scroll - p.wheel * 3
        end
        view.first = view.first - p.wheel_x * span / 10
    end
    local function offset(value, n)
        return clamp(value, 0, math.max(0, n - math.max(1, math.floor(h / row) - 1)))
    end
    view.scroll = offset(view.scroll, count)
    view.library = offset(view.library, #s.clips)
    local skip, top = math.floor(view.scroll), math.floor(view.library)
    local scale = width / span
    view.first = clamp(view.first, start, start + duration - span)
    local function x(time) return left + (time - view.first) * scale end
    local rowAtPointer = math.floor(p.y / row)
    local lane
    if clip then
        if p.pressed and p.button == "left" and p.x < library and rowAtPointer >= 1 and not s.live then
            local choice = s.clips[top + rowAtPointer]
            if choice then a:select("source", choice) end
        end
    elseif count > 0 then
        if view.drag and view.drag.lane then
            rowAtPointer = clamp(rowAtPointer, 1, math.min(visible, count - skip))
        end
        if rowAtPointer >= 1 and rowAtPointer <= count - skip then
            lane = count - skip - rowAtPointer + 1
        end
    end
    local hovered = lane and s.tracks[lane]
    local drop = writable and s.player and hovered and not hovered.type and p.x >= left and
                 c:asset_drop("Animation Clip")
    if drop then
        local at = view.first + (p.x - left) / scale
        c:rect(left, rowAtPointer * row, width, row, "CheckMark", 2, 1.5)
        c:line(p.x, row, p.x, h, "CheckMark", 2)
        if drop.delivered then
            -- Resolve through this player's clip overrides. Mixed or unresolved lanes need a choice.
            local root
            for _, strip in ipairs(hovered.strips) do
                local clip = clips[strip.clip]
                if strip.unbound or clip.issue or not clip.target or (root and root ~= clip.target) then
                    root = nil
                    break
                end
                root = clip.target
            end
            if root then
                a:edit(hovered, "drop_clip", drop.source, drop.part, {id=root, document=s.document}, at)
            else
                drop.track, drop.time = hovered.id, at
                for _, player in ipairs(s.players) do
                    if player.id == s.player then drop.target = player.owner end
                end
                view.drop = drop
            end
        end
    else
        gesture(a, s, t, p, left, scale, duration, lane, writable)
    end
    view.first = clamp(view.first, start, start + duration - span)
    if t and not view.drag then
        if c:key_pressed("Space") then toggle(t) end
        if c:key_pressed("LeftArrow", true) then t:seek(t:time() - 1 / fps) end
        if c:key_pressed("RightArrow", true) then t:seek(t:time() + 1 / fps) end
    end

    c:rect_filled(0, 0, w, row, "FrameBg")
    label(c, library, 0, left - library, clip and "Channels" or "Tracks")
    local step = 1
    while step * scale / fps < 54 do step = step * 2 end
    local tick = math.ceil(view.first * fps / step) * step
    for i = 0, math.ceil(width / 54) do
        local frame = tick + i * step
        local px = x(frame / fps)
        if px > w then break end
        c:line(px, row - 6, px, h, "TableBorderLight")
        c:text(px + 4, 5, string.format("%.0f", frame), "TextDisabled")
    end
    if clip then
        label(c, 0, 0, library, "Source clips")
        for i = 1, math.min(visible, #s.clips - top) do
            local item = s.clips[top + i]
            if item.id == clip.id then c:rect_filled(0, i * row, library, row, "Header") end
            label(c, 0, i * row, library, item.label)
        end
        c:line(library, 0, library, h, "TableBorderLight")
        local channels = a:channels(clip, skip + 1, visible, view.first, view.first + span)
        for i, ch in ipairs(channels) do
            local y = i * row
            label(c, library, y, left - library, ch.name .. " / " .. ch.path)
            c:line(library, y, w, y, "TableBorderLight")
            local last = -10
            for _, time in ipairs(ch.times) do
                local px, cy = x(time), y + row / 2
                if px - last >= 1 then
                    c:triangle_filled(px - 4, cy, px, cy - 4, px + 4, cy, "PlotLines")
                    c:triangle_filled(px - 4, cy, px + 4, cy, px, cy + 4, "PlotLines")
                    last = px
                end
            end
        end
    else
        for i = 1, math.min(visible, count - skip) do
            local track, y = s.tracks[count - skip - i + 1], i * row
            if track.id == s.track then c:rect_filled(0, y, left, row, "Header") end
            c:line(0, y, w, y, "TableBorderLight")
            c:rect_filled(1, y + 4, 23, row - 8, track.mute and "HeaderActive" or "FrameBg", 3)
            c:text(6, y + 6, "M", track.mute and "CheckMark" or "TextDisabled")
            if writable and left > 44 then
                for dy = 11, 21, 5 do
                    c:circle_filled(31, y + dy, 1.2, "TextDisabled")
                    c:circle_filled(36, y + dy, 1.2, "TextDisabled")
                end
            end
            local nameX = writable and 40 or 26
            local name = track.name
            if track.type == "markers" then
                for _, m in ipairs(track.markers) do
                    local px = x(m.time)
                    if px >= left and px <= w then
                        c:line(px, y+4, px, y+row-4, "CheckMark", 2)
                        c:triangle_filled(px, y+4, px+8, y+4, px, y+12, "CheckMark")
                        label(c, px+4, y, w-px-4, m.name)
                    end
                end
            elseif track.type then
                local def = tracks[track.type]
                local lo, hi = math.max(left, x(track.start)), math.min(w, x(track.finish))
                local bound = false
                for _, light in ipairs(s.lights) do if light.id == track.target then bound = true end end
                if not def or not bound then name = "! " .. name end
                if hi > lo then
                    c:rect_filled(lo, y+2, hi-lo, row-4, track.mute and "FrameBg" or "TableHeaderBg", 3)
                    label(c, lo, y, hi-lo, not def and "Missing package" or not bound and "Missing light" or
                          def.describe(track.parameters))
                end
            end
            label(c, nameX, y, left - nameX, name)
            for _, strip in ipairs(track.strips) do
                drawStrip(c, strip, (strip.unbound and "Unbound / " or strip.outside_source and "! " or "") .. clips[strip.clip].label, y, s.strip == strip.id, track.mute,
                          left, left + width, x, scale)
            end
            if view.drag and view.drag.moved and view.drag.lane == count - skip - i + 1 then
                c:rect(0, y + 1, w, row - 2, "CheckMark", 2, 1.5)
            end
        end
    end
    local head = x(t and t:time() or s.time)
    if head >= left and head <= w then
        c:line(head, 0, head, h, "CheckMark", 2)
        c:triangle_filled(head - 6, 0, head + 6, 0, head, 8, "CheckMark")
    end
end

gui.panel("timeline.panel", "Timeline", function(ctx, ui)
    local a = ctx.animation
    local s = a:snapshot()
    local t = ctx.services:find("timeline.transport", 1)
    local source = s.solo and s.clip
    if view.document ~= s.document or view.live ~= s.live or view.source ~= source or view.player ~= s.player then
        local library = view.document == s.document and view.library or 0
        view = {document = s.document, live = s.live, player = s.player, source = source, zoom = 1, scroll = 0, library = library}
    end
    toolbar(ui, a, s, t, ctx.read_only)
    if not s.solo and #s.tracks == 0 then
        view.drag = nil
        ui:text(s.live and "No NLA tracks." or "Use + Add Track to create the first NLA track.")
        return
    end
    local clips = {}
    for _, clip in ipairs(s.clips) do
        clip.label = (clip.issue and "! " or "") .. clip.name .. (clip.target and " / #" .. clip.target or "")
        clips[clip.id] = clip
    end
    ui:canvas("tracks", function(c) draw(c, a, s, t, clips, not ctx.read_only) end)
end, {mount = "timeline"})
