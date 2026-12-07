local game = require("foundation")
local impact = {}

function impact:start()
    self.audio = game.audio(self.node)
    self.cooldown = 0
end

function impact:fixed_update(dt)
    self.cooldown = math.max(0, self.cooldown - dt)
end

function impact:on_collision_enter(hit)
    if self.audio and self.cooldown == 0 then
        self.audio:play_one_shot()
        self.cooldown = 0.1
    end
end

return impact
