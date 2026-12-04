local game = require("foundation")
local zone = { fields = { marble = {type = "Node"} } }

function zone:on_trigger_enter(other)
    if other == self.marble and not self.finished then
        self.finished = true
        game.set_status("Finished! Press R to play again")
    end
end

function zone:fixed_update()
    if game.pressed("marble.reset") then self.finished = false end
end

return zone
