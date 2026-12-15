local game = require("foundation")
local grid = require("Shift.Grid")
local motion = require("Shift.Motion")
local freight = {fields = {crane = {type = "Node"}, barrier = {type = "Node"}, cargo = {type = "Node"},
                           distance = 5.2}}

function freight:start()
    self.hoist = assert(game.get_component(self.crane, "Hoist"))
    self.gate = assert(game.get_component(self.barrier, "Gate"))
    self.x, self.y, self.z = game.position(self.node)
    self.cx, self.cy, self.cz = game.position(self.cargo)
    self.chime = game.audio(self.node)
end

-- Both machines finish their fixed updates before the cart reads their positions.
function freight:late_update(dt)
    if self.round ~= grid.round then
        self.round, self.travel, self.moving, self.done = grid.round, 0, false, false
    end
    if self.done then return end
    if self.hoist.loaded and self.hoist.travel == 0 and self.gate.travel == 1 then
        self.moving = true
    end
    if self.moving then
        self.travel = math.min(1, self.travel + dt / 2.2)
        if self.travel == 1 then
            self.done = true
            if self.chime then self.chime:play() end
        end
    end
    local ride = self.distance * motion.ease(self.travel)
    local drop = self.hoist.loaded and self.hoist.drop or self.hoist.offset
    if ride ~= self.ride then game.set_local_pose(self.node, self.x + ride, self.y, self.z) end
    if ride ~= self.ride or drop ~= self.drop then
        game.set_local_pose(self.cargo, self.cx + ride, self.cy - drop, self.cz)
    end
    self.ride, self.drop = ride, drop
end

return freight
