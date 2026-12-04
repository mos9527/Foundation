local runtime = require("foundation")
local keys = runtime.bound_lights("trilight.rig", "key")
if #keys == 0 then return end

runtime.bind_action("trilight.fade", "Space", "Fade key lights")
local initial = {}
for i, light in ipairs(keys) do
    initial[i] = light:get("power")
end

local level, target = 1, 1
runtime.on_tick(function(dt)
    if runtime.pressed("trilight.fade") then target = 1 - target end
    if level == target then return end
    if target == 0 then
        level = math.max(0, level - dt)
    else
        level = math.min(1, level + dt)
    end
    for i, light in ipairs(keys) do
        light:set("power", initial[i] * level)
    end
end)
