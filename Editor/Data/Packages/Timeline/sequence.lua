local timeline = require("foundation.timeline")
local f32 = timeline.float32

timeline.register(function(seconds, solo)
    if solo then
        timeline.sample(solo, seconds, 1)
        return
    end

    for clip, muted, start, finish, source_start, source_end, rate, weight, cyclic in timeline.next_strip do
        if not muted and seconds >= start and seconds <= finish and weight > 0 then
            -- Match the document's float arithmetic at exact wraps and stepped keys.
            local span = f32(source_end - source_start)
            if span > 0 then
                local elapsed = f32(f32(seconds - start) * rate)
                local offset = cyclic and math.fmod(elapsed, span) or math.min(elapsed, span)
                timeline.sample(clip, source_start + offset, weight)
            end
        end
    end
end)
