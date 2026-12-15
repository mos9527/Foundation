local game = require("foundation")
local motion = require("Shift.Motion")
local lamp = {fields = {feed = {type = "Node"}, power = 100, emergency = false}}

function lamp:start()
    self.switch = assert(game.get_component(self.feed, "Socket"))
    self.light = assert(game.light(self.node))
end

function lamp:fixed_update(dt)
    local enabled = self.switch:powered() ~= self.emergency
    local level = self.light:get("power")
    local nextLevel = motion.approach(level, enabled and self.power or 0, self.power * dt * 3)
    if nextLevel ~= level then self.light:set("power", nextLevel) end
end

return lamp
