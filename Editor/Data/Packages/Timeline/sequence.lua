local timeline = require("foundation.timeline")
local f32 = timeline.float32
local tracks = {list = {}}
local function register(def)
    assert(type(def.type) == "string" and def.type ~= "markers" and not tracks[def.type])
    assert(type(def.sample) == "function" and type(def.properties) == "function")
    tracks[def.type] = def
    table.insert(tracks.list, def)
end
for _, install in ipairs(timeline.packages) do install(register) end

timeline.register(function(seconds, solo, dt, speed, loop, duration, playing)
    if solo then
        timeline.sample(solo, seconds, 1)
        return
    end

    if playing and dt > 0 then
        seconds = seconds + dt * speed
        timeline.cross(seconds)
        if seconds >= duration then
            if loop and duration > 0 then
                seconds = math.fmod(seconds, duration)
            else
                seconds, playing = duration, false
            end
        end
    end
    local sample = f32(seconds)
    for clip, muted, start, finish, source_start, source_end, rate, weight, cyclic in timeline.next_strip do
        if not muted and sample >= start and sample <= finish and weight > 0 then
            -- Match the document's float arithmetic at exact wraps and stepped keys.
            local span = f32(source_end - source_start)
            if span > 0 then
                local elapsed = f32(f32(sample - start) * rate)
                local offset = cyclic and math.fmod(elapsed, span) or math.min(elapsed, span)
                timeline.sample(clip, source_start + offset, weight)
            end
        end
    end
    for kind, start, finish, params in timeline.next_track do
        local def = tracks[kind]
        if def and finish > start and sample >= start and sample <= finish then
            def.sample((sample - start) / (finish - start), params, timeline)
        end
    end
    return seconds, playing
end)

return tracks
