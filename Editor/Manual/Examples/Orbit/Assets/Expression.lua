local game = require("foundation")
local show = {fields = {
    face = {type = "Node"},
    morning = {type = "Node"},
    evening = {type = "Node"}
}}

function show:start()
    game.bind_action("wink", "W", "Wink")
    game.bind_action("smile", "S", "Smile")
    game.bind_action("surprise", "Space", "Surprise")
    self.time = 0
    self.held = {}
    assert(#game.shape_keys(self.face) == 5, "Bind the Face mesh")
end

-- Hold a key to take over one expression. Release it to resume the current clip.
function show:perform(action, name, weight)
    local down = game.down(action)
    if down then
        game.set_shape_key(self.face, name, weight)
    elseif self.held[name] then
        game.set_shape_key(self.face, name, nil)
    end
    self.held[name] = down
end

function show:late_update(dt)
    self.time = self.time + dt
    self:perform("wink", "Blink.L", 1)
    self:perform("smile", "Smile", 1)
    self:perform("smile", "Blush", 1)
    self:perform("surprise", "JawOpen", 1)
    local pulse = .5 + .5 * math.cos(math.pi * self.time)
    game.set_shape_key(self.morning, "Twinkle", pulse)
    game.set_shape_key(self.evening, "Twinkle", 1 - pulse)
    game.set_status(string.format("W  Wink     S  Smile     Space  Surprise      |      Smile %.2f",
        game.shape_key(self.face, "Smile")))
end

return show
