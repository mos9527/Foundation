local game = require("foundation")
local grid = require("Shift.Grid")
local motion = require("Shift.Motion")
local gate = {fields = {feed = {type = "Node"}, height = 2.45}}

function gate:start()
    self.switch = assert(game.get_component(self.feed, "Socket"))
    self.x, self.y, self.z = game.position(self.node)
end

function gate:fixed_update(dt)
    if self.round ~= grid.round then
        self.round, self.travel = grid.round, 0
        game.set_local_pose(self.node, self.x, self.y, self.z)
    end
    local t = motion.approach(self.travel, self.switch:powered() and 1 or 0, dt)
    if t ~= self.travel then
        self.travel = t
        game.set_local_pose(self.node, self.x, self.y + self.height * motion.ease(t), self.z)
    end
end

return gate
