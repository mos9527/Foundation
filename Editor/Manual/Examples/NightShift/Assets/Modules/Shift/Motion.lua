local motion = {}

function motion.ease(t)
    return t*t*(3 - 2*t)
end

function motion.approach(value, target, step)
    if value < target then return math.min(value + step, target) end
    return math.max(value - step, target)
end

return motion
