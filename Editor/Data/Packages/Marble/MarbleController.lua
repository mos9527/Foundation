local game = require("foundation")
local controller = { fields = { marble = {type = "Node"}, speed = 5 } }

function controller:start()
    self.body = assert(game.body(self.marble), "Bind Marble to a node with a rigid body")
    local _, y = self.body:position()
    self.spawn_y = y
    game.bind_action("marble.forward", "W", "Forward")
    game.bind_action("marble.back", "S", "Back")
    game.bind_action("marble.left", "A", "Left")
    game.bind_action("marble.right", "D", "Right")
    game.bind_action("marble.reset", "R", "Restart")
    game.set_status("Roll to the green pad")
end

local function axis(positive, negative)
    return (game.down(positive) and 1 or 0) - (game.down(negative) and 1 or 0)
end

function controller:fixed_update(dt)
    local _, y = self.body:position()
    if game.pressed("marble.reset") or y < self.spawn_y - 8 then
        self.body:reset()
        game.set_status("Roll to the green pad")
        return
    end
    local dx = axis("marble.right", "marble.left")
    local dz = axis("marble.back", "marble.forward")
    local length = math.max(1, math.sqrt(dx*dx + dz*dz))
    local x, vy, z = self.body:velocity()
    local steer = math.min(1, 9*dt)
    self.body:set_velocity(x + (self.speed*dx/length - x)*steer, vy, z + (self.speed*dz/length - z)*steer)
end

return controller
