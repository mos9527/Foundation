local timeline = require("foundation.timeline")
local f32 = timeline.float32

timeline.register(function(seconds, solo, dt, speed, loop, duration, playing)
    if solo then
        timeline.sample(solo, seconds, 1)
        return
    end

    if playing then
        seconds = seconds + dt * speed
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
    return seconds, playing
end)
