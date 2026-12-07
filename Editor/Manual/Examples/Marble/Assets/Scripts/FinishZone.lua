local game = require("foundation")
local zone = { fields = { marble = {type = "Node"} } }

function zone:on_trigger_enter(other)
    if other == self.marble and not self.finished then
        self.finished = true
        local audio = game.audio(self.node)
        if audio then audio:play() end
        game.set_status("Finished! Press R or Back to play again")
    end
end

function zone:fixed_update()
    if game.pressed("marble.reset") then self.finished = false end
end

return zone
