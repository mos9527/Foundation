local game = require("foundation")
local quest = {fields = {
    player = {type="Node"}, first = {type="Node"}, second = {type="Node"}, third = {type="Node"},
    radius = .85
}}

function quest:start()
    self.suns = {}
    for _, id in ipairs({self.first, self.second, self.third}) do
        local x, y, z = game.position(id)
        self.suns[#self.suns+1] = {id=id, x=x, y=y, z=z}
    end
    self:reset()
end

function quest:reset()
    self.count, self.time = 0, 0
    for _, sun in ipairs(self.suns) do sun.taken = false end
    game.set_status("Suns 0/3")
end

function quest:fixed_update(dt)
    local reset = game.pressed("reset")
    if reset then self:reset() end
    self.time = self.time + dt
    local x, y, z = game.position(self.player)
    for i, sun in ipairs(self.suns) do
        if not sun.taken then
            local d2 = (x-sun.x)^2 + (y-sun.y)^2 + (z-sun.z)^2
            if not reset and d2 < self.radius^2 then
                sun.taken = true
                self.count = self.count + 1
                game.set_local_pose(sun.id, sun.x, -3, sun.z)
                game.set_status("Suns " .. self.count .. "/3")
            else
                local angle = .45*math.sin(self.time*1.8 + i)
                local height = sun.y + .08*math.sin(self.time*3 + i)
                game.set_local_pose(sun.id, sun.x, height, sun.z, 0, math.sin(angle/2), 0, math.cos(angle/2))
            end
        end
    end
end

function quest:on_draw_gizmos(g)
    local w = g:size()
    local text = self.count == 3 and "All suns found!   R to restart" or "Find the suns   " .. self.count .. " / 3"
    local tw, th = g:measure(text)
    g:rect_filled((w-tw)/2-12, 14, tw+24, th+12, {.04,.025,.015,.8}, 5)
    g:text_centered(w/2, 20, text, {1,.81,.42,1})
end

return quest
