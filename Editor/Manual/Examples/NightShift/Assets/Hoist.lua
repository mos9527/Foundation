local game = require("foundation")
local grid = require("Shift.Grid")
local motion = require("Shift.Motion")
local hoist = {fields = {feed = {type = "Node"}, drop = 1.45, seconds = 1.6}}

function hoist:start()
    self.switch = assert(game.get_component(self.feed, "Socket"))
    self.x, self.y, self.z = game.position(self.node)
end

function hoist:fixed_update(dt)
    if self.round ~= grid.round then
        self.round, self.travel, self.loaded, self.offset = grid.round, 0, false, 0
        game.set_local_pose(self.node, self.x, self.y, self.z)
    end
    -- Lose power early and the counterweight pulls the crate back up.
    local down = self.switch:powered() and not self.loaded
    local t = motion.approach(self.travel, down and 1 or 0, dt / self.seconds)
    if t ~= self.travel then
        self.travel, self.offset = t, motion.ease(t) * self.drop
        game.set_local_pose(self.node, self.x, self.y - self.offset, self.z)
    end
    if t == 1 then self.loaded = true end
end

return hoist
