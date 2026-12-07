local game = require("foundation")

local fox = {
    fields = {
        survey = {type = "Clip"}, walk = {type = "Clip"}, run = {type = "Clip"},
        head = {type = "Node"}, trail = {type = "Node"}, firefly = {type = "Node"},
        first = {type = "Node"}, second = {type = "Node"}, third = {type = "Node"},
    }
}

function fox:reset()
    self.distance, self.lit, self.elapsed, self.phase = 0, 0, 0, 0
    self.cooldown, self.missed, self.focus = 0, 0, 0
    self.motion = "Survey"
    self.actor:play(self.survey, 0)
    self.aim:weight(0)
    self.travel:seek(0)
    self.flight:seek(1)
    for _, lamp in ipairs(self.lamps) do lamp.player:seek(0) end
    game.set_status("0/3   Survey   W walk   R run   E watch")
end

function fox:start()
    self.actor = assert(game.animator(self.node))
    assert(self.actor:bone(self.head), "Bind the fox's head joint")
    self.aim = assert(self.actor:ik("Watch firefly"))
    self.travel = assert(game.timeline(self.trail))
    self.flight = assert(game.timeline(self.firefly))

    -- The shared camera and actor dolly advances one metre per Timeline second.
    local _, _, origin = game.position(self.firefly)
    self.lamps = {}
    for _, node in ipairs({self.first, self.second, self.third}) do
        local _, y, z = game.position(node)
        local stop = z - origin
        local previous = self.lamps[#self.lamps]
        assert(stop > (previous and previous.stop or 0) and stop <= self.travel:duration(),
               "Place each lantern farther along the trail, within the dolly's range")
        table.insert(self.lamps, {stop = stop, height = y, player = assert(game.timeline(node))})
    end
    assert(#self.lamps == 3, "Bind all three lanterns in trail order")
    game.bind_action("fox.walk", "W", "Walk")
    game.bind_action("fox.run", "R", "Run")
    game.bind_action("fox.watch", "E", "Hold to watch / tap inside the ring")
    game.bind_action("fox.reset", "Space", "Restart trail")
    self:reset()
end

function fox:fixed_update(dt)
    if game.pressed("fox.reset") then
        self:reset()
        return
    end

    local lamp = self.lamps[self.lit + 1]
    if not lamp then
        -- Keep the firefly hovering just above the last flame while the clock is stopped.
        self.phase = self.phase + dt * 3
        local hover = 0.96 + 0.04 * math.cos(self.phase)
        self.flight:seek(math.min(hover, self.flight:time() + dt * 2))
        return
    end
    local running = game.down("fox.run")
    local walking = game.down("fox.walk")
    if self.distance > 0 or running or walking then self.elapsed = self.elapsed + dt end
    self.cooldown = math.max(0, self.cooldown - dt)
    self.missed = math.max(0, self.missed - dt)

    local waiting = self.distance >= lamp.stop
    local motion, clip = "Survey", self.survey
    if not waiting and self.cooldown == 0 and (running or walking) then
        if running then
            motion, clip = "Run", self.run
        else
            motion, clip = "Walk", self.walk
        end
        self.distance = math.min(lamp.stop, self.distance + dt * (running and 3.4 or 1.1))
        self.travel:seek(self.distance)
    end
    if self.motion ~= motion then
        self.actor:crossfade(clip, 0.2)
        self.motion = motion
    end

    -- Judge the pose the player just saw, before advancing the firefly.
    if waiting and game.pressed("fox.watch") and self.missed == 0 then
        if self.inside then
            lamp.player:play()
            self.lit = self.lit + 1
            self.cooldown = 0.65
            if self.lit == #self.lamps then
                self.best = math.min(self.best or self.elapsed, self.elapsed)
                game.set_status(string.format("3/3 lit!   %.2fs   Best %.2fs   Space replay", self.elapsed, self.best))
                return
            end
        else
            self.missed = 0.28
        end
    end

    self.phase = self.phase + dt * (2.6 + self.lit * 0.65)
    self.flight:seek(0.5 + 0.5 * math.cos(self.phase))
end

function fox:late_update(dt)
    local lamp = self.lamps[self.lit + 1]
    local watch = game.down("fox.watch") or not lamp or self.distance >= lamp.stop
    self.focus = math.max(0, math.min(1, self.focus + (watch and 1 or -1) * dt * 4))
    self.aim:weight(self.focus * 0.65)
    if not lamp then return end

    local hint = "W walk   R run   E watch"
    if self.cooldown > 0 then
        hint = "Lantern lit!"
    elseif self.distance >= lamp.stop then
        local _, y = game.position(self.firefly)
        self.inside = math.abs(y - lamp.height) <= 0.17
        hint = self.inside and "E now!" or "Tap E inside the ring"
        if self.missed > 0 then hint = "Miss! Try again" end
    end
    game.set_status(string.format("%d/3   %s   %s", self.lit, self.motion, hint))
end

return fox
