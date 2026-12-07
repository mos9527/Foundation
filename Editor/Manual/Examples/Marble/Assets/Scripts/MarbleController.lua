local game = require("foundation")
local controller = { fields = { marble = {type = "Node"}, speed = 5 } }

function controller:start()
    self.body = assert(game.body(self.marble), "Bind Marble to a node with a rigid body")
    local _, y = self.body:position()
    self.spawn_y = y
    game.bind_axis("marble.x", {negative="A", positive="D", axis="GamepadLeftX"}, "Left / Right")
    game.bind_axis("marble.z", {negative="W", positive="S", axis="GamepadLeftY"}, "Forward / Back")
    game.bind_action("marble.reset", {"R", "GamepadBack"}, "Restart")
    game.set_status("Roll to the green pad")
end

function controller:fixed_update(dt)
    local _, y = self.body:position()
    if game.pressed("marble.reset") or y < self.spawn_y - 8 then
        self.body:reset()
        game.set_status("Roll to the green pad")
        return
    end
    local dx = game.axis("marble.x")
    local dz = game.axis("marble.z")
    local length = math.max(1, math.sqrt(dx*dx + dz*dz))
    local x, vy, z = self.body:velocity()
    local steer = math.min(1, 9*dt)
    self.body:set_velocity(x + (self.speed*dx/length - x)*steer, vy, z + (self.speed*dz/length - z)*steer)
end

return controller
