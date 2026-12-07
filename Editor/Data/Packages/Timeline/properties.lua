local gui = require("foundation.editor.ui")

local tracks = require("sequence")

local function find(rows, id)
    for i, row in ipairs(rows) do
        if row.id == id then return row, i end
    end
end

gui.panel("timeline.properties", "Animation", function(ctx, ui)
    local animation = ctx.animation
    local s = animation:snapshot()
    local track = not s.solo and find(s.tracks, s.track)
    local strip = track and find(track.strips, s.strip)
    local clip = find(s.clips, s.solo and s.clip or (strip and strip.clip))
    local filter, found = s.filter:lower(), false
    local function section(name, keywords)
        if not (name:lower() .. " " .. keywords):find(filter, 1, true) then return false end
        found = true
        return ui:header(name, filter ~= "")
    end
    local function edit(label, field, lo, hi)
        local value, changed = ui:drag_number(label, strip[field], 0.01, lo, hi)
        if changed then animation:edit(strip, field, value) end
    end

    local player = find(s.players, s.player)
    if player and not s.solo and not track then
        local users = 0
        for _, other in ipairs(s.players) do
            if other.sequence == player.sequence then users = users + 1 end
        end
        if section("Timeline player", "sequence speed offset autoplay loop priority") then
            ui:text(player.name)
            ui:disabled(ctx.read_only, function()
                local names, selected = {}, 1
                for i, seq in ipairs(s.sequences) do
                    names[i] = seq.name
                    if seq.id == player.sequence then selected = i end
                end
                local choice, changed = ui:combo("Sequence", names, selected)
                if changed then animation:edit(player, "sequence", s.sequences[choice]) end
                if users > 1 then
                    ui:text("Shared edits affect " .. users .. " players.")
                    if ui:button("Make unique") then animation:edit(player, "unique") end
                end
                local function flag(label, key)
                    local value, edited = ui:checkbox(label, player[key])
                    if edited then animation:edit(player, key, value) end
                end
                local function number(label, key, speed, lo, hi)
                    local value, edited = ui:drag_number(label, player[key], speed, lo, hi)
                    if edited then animation:edit(player, key, value) end
                end
                flag("Autoplay in Game", "autoplay")
                flag("Loop by default", "loop")
                number("Start offset (s)", "offset", 0.01, 0, math.max(s.duration, 0.001))
                number("Playback speed", "speed", 0.01, 0.001, 100)
                number("Priority", "priority", 1, -100000, 100000)
            end)
        end
        if section("Clip bindings", "slots source target instance") then
            local choices, labels, seen = {}, {"Unbound"}, {}
            for _, c in ipairs(s.clips) do
                if not c.issue then
                    labels[#labels + 1] = c.name .. (c.target and " / #" .. c.target or "")
                    choices[#labels] = c
                end
            end
            ui:disabled(ctx.read_only, function()
                for _, lane in ipairs(s.tracks) do
                    for _, item in ipairs(lane.strips) do
                        if not seen[item.slot] then
                            seen[item.slot] = true
                            local slot = find(s.clips, item.slot)
                            local index = 1
                            for i = 2, #labels do
                                if not item.unbound and choices[i].id == item.clip then index = i end
                            end
                            local name = slot.name .. (slot.target and " / #" .. slot.target or "")
                            local choice, changed = ui:combo(name .. "###slot" .. slot.id, labels, index)
                            if changed then animation:edit(player, "slot", slot, choices[choice]) end
                        end
                    end
                end
            end)
            if not next(seen) then ui:text("Add a strip to create a clip slot.") end
        end
        if not found then ui:text("No matching sections.") end
        return
    end

    if track and not strip then
        if section("Track", "name mute strips") then
            ui:text(track.name)
            ui:text(string.format("Strips   %d", #track.strips))
            ui:disabled(ctx.read_only, function()
                local mute, changed = ui:checkbox("Mute", track.mute)
                if changed then animation:edit(track, "mute", mute) end
            end)
        end
        if track.type == "markers" then
            if section("Gameplay markers", "event time name") then
                ui:disabled(ctx.read_only, function()
                    if ui:button("+ Marker at playhead") then animation:edit(track, "add_marker", s.time) end
                    for i, marker in ipairs(track.markers) do
                        local suffix = "##marker" .. i
                        local name, renamed = ui:input_text("Name" .. suffix, marker.name)
                        local time, moved = ui:drag_number("Time (s)" .. suffix, marker.time, 0.01, 0, 1e6)
                        if (renamed or moved) and name ~= "" then animation:edit(track, "marker", i, name, time) end
                        if ui:button("Remove marker" .. suffix) then animation:edit(track, "remove_marker", i) end
                        ui:separator()
                    end
                end)
            end
        elseif track.type then
            local def = tracks[track.type]
            if not def then
                ui:text("Missing track package: " .. track.type)
            elseif section(def.label, "target start end power") then
                ui:disabled(ctx.read_only, function()
                    def.properties(ui, animation, track, s)
                end)
            end
        elseif not s.live and section("Add strip at playhead", "source animation clip") then
            if #s.clips == 0 then ui:text("No clips in this document.") end
            for i, source in ipairs(s.clips) do
                ui:disabled(ctx.read_only or source.issue ~= nil or source.finish <= source.start, function()
                    local name = source.name ~= "" and source.name or "Clip " .. i
                    if source.target then name = name .. " / #" .. source.target end
                    if ui:button("+ " .. name .. "###clip" .. i) then
                        animation:edit(track, "add_strip", source, s.time)
                    end
                end)
            end
        end
        if not found then ui:text("No matching sections.") end
        return
    end
    if not clip then
        ui:text("Select a track, strip or source clip in Timeline.")
        return
    end
    if strip and strip.unbound then ui:text("Choose a clip binding in Player settings.") end
    if clip.issue then ui:text(clip.issue) end
    if strip and strip.outside_source then ui:text("Trim extends outside the source range.") end
    if section("Source clip", "animation gltf index duration channels track") then
        ui:text(clip.name)
        if clip.target then ui:text("Target instance   #" .. clip.target) end
        ui:text(string.format("%.3f to %.3f s    %d channels", clip.start, clip.finish, clip.channels))
        if track then ui:text("Track   " .. track.name) end
    end
    if strip then
        if section("Strip timing", "strip start end clip start end time scale cyclic loop") then
            ui:disabled(ctx.read_only, function()
                edit("Strip start", "start")
                edit("Strip end", "finish")
                edit("Clip start", "clip_start")
                edit("Clip end", "clip_end")
                edit("Time scale", "rate", 0.001, 100)
                local cyclic, changed = ui:checkbox("Cyclic", strip.cyclic)
                if changed then animation:edit(strip, "cyclic", cyclic) end
            end)
        end
        if section("Blending", "mode replace influence") then
            ui:text("Mode   Replace")
            ui:disabled(ctx.read_only, function()
                local weight, changed = ui:slider_number("Influence", strip.influence, 0, 1)
                if changed then animation:edit(strip, "influence", weight) end
            end)
        end
    end
    if section(strip and "Skin preview" or "Preview", "time skeleton overlay") then
        local t = ctx.services:find("timeline.transport", 1)
        if s.solo and t and clip.finish > clip.start then
            local value, changed = ui:slider_number("Time", t:time(), clip.start, clip.finish)
            if changed then t:seek(value) end
        else
            ui:text(string.format("Time   %.3f s", s.time))
        end
        local bones, changed = ui:checkbox(s.live and "Skeleton overlay in Edit" or "Skeleton overlay", s.bones)
        if changed then animation:skeleton(bones) end
    end
    if not found then ui:text("No matching sections.") end
end, {mount = "animation_properties"})
