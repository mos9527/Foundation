local game = require("foundation")
local marbles = game.create_bodies("marble.player", "sphere", "dynamic")
if #marbles == 0 then return end
game.create_bodies("marble.solid", "box", "static")
local goals = game.create_bodies("marble.goal", "box", "static")

game.bind_action("marble.forward", "W", "Forward")
game.bind_action("marble.back", "S", "Back")
game.bind_action("marble.left", "A", "Left")
game.bind_action("marble.right", "D", "Right")
game.bind_action("marble.reset", "R", "Restart")

local function axis(positive, negative)
    return (game.down(positive) and 1 or 0) - (game.down(negative) and 1 or 0)
end

local objective = "Roll to the green pad"
local finished = false
local spawn_y = {}
for i, marble in ipairs(marbles) do
    local _, y = marble:position()
    spawn_y[i] = y
end
game.set_status(objective)
game.on_tick(function(dt)
    local restart = game.pressed("marble.reset")
    if restart then
        finished = false
        game.set_status(objective)
    end
    local dx = axis("marble.right", "marble.left")
    local dz = axis("marble.back", "marble.forward")
    local length = math.max(1, math.sqrt(dx * dx + dz * dz))
    for i, marble in ipairs(marbles) do
        local x, y, z = marble:position()
        if restart or y < spawn_y[i] - 8 then
            marble:reset()
        else
            local vx, vy, vz = marble:velocity()
            local steering = math.min(1, 9 * dt)
            marble:set_velocity(vx + (5 * dx / length - vx) * steering, vy,
                                vz + (5 * dz / length - vz) * steering)
            if not finished then
                for _, goal in ipairs(goals) do
                    local gx, gy, gz = goal:position()
                    if (x - gx)^2 + (z - gz)^2 < .75^2 and math.abs(y - gy) < 1 then
                        finished = true
                        game.set_status("Finished! Press R to play again")
                        break
                    end
                end
            end
        end
    end
end)
