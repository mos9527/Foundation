local game = require("foundation")
local watch = {fields = {subject = {type = "Node"}}}

function watch:start()
    assert(self.subject, "Assign a subject to Watch")
    self.player = assert(game.timeline(self.node))
end

function watch:late_update(dt)
    local x = game.position(self.subject)
    local side = x >= 0 and "right" or "left"
    if side ~= self.side then
        self.side = side
        print("Beacon", side, self.player:time())
    end
end

return watch
