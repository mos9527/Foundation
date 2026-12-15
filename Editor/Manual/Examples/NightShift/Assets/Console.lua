local game = require("foundation")
local grid = require("Shift.Grid")
local console = {fields = {fuse = {type = "Node"}, cursor = {type = "Node"}, train = {type = "Node"}}}

function console:start()
    game.configure_view{realtime_pt = true, auto_exposure = false}
    game.bind_action("left", {"A", "LeftArrow", "GamepadDpadLeft"})
    game.bind_action("right", {"D", "RightArrow", "GamepadDpadRight"})
    game.bind_action("toggle", {"E", "Space", "GamepadFaceDown"})
    game.bind_action("reset", {"R", "GamepadBack"})
    self.sockets = game.find_components("Socket")
    table.sort(self.sockets, function(a,b) return game.position(a.node) < game.position(b.node) end)
    self.freight = assert(game.get_component(self.train, "Freight"))
    self.click = game.audio(self.node)
    self:reset()
end

function console:reset()
    self.index = 1
    grid.reset(self.sockets[1])
    self:place()
end

function console:place()
    local x,y,z = game.position(self.sockets[self.index].node)
    game.set_local_pose(self.cursor, x, y, z)
    if grid.supply then
        game.set_local_pose(self.fuse, game.position(grid.supply.node))
    else
        game.set_local_pose(self.fuse, x, y + .45, z)
    end
end

function console:fixed_update()
    if game.pressed("reset") then self:reset() return end
    if self.freight.moving then return end
    local i = self.index
    if game.pressed("left") then i = math.max(1, i - 1) end
    if game.pressed("right") then i = math.min(#self.sockets, i + 1) end
    local changed = game.pressed("toggle") and self.sockets[i]:toggle()
    if changed and self.click then self.click:play_one_shot() end
    if changed or i ~= self.index then
        self.index = i
        self:place()
    end
end

function console:late_update()
    local train, port = self.freight, self.sockets[self.index]
    local text
    if train.done then text = "Cargo delivered!   R to replay"
    elseif train.moving then text = "Dispatching freight..."
    elseif train.hoist.loaded then text = "Cargo secured. Power the gate."
    elseif train.hoist.switch:powered() then text = "Lowering cargo... Keep the hoist powered."
    elseif train.gate.switch:powered() then text = "Empty cart! Load the cargo first."
    else text = "Use one fuse to load the cart and open the gate." end
    local action = not grid.supply and "Insert fuse" or port:powered() and "Remove fuse" or "Fuse in " .. grid.supply.label
    self.banner = text
    self.prompt = port.label .. "    /    " .. action
    if text ~= self.last then game.set_status(text) self.last = text end
end

function console:on_draw_gizmos(g)
    if not self.banner then return end
    local w,h = g:size()
    local ink, white, mint = {.025,.045,.065,.92}, {.97,.96,.86,1}, {.34,1,.8,1}
    local function strip(y, text, color)
        local tw,th = g:measure(text)
        g:rect_filled((w-tw)/2-12, y-5, tw+24, th+10, ink, 5)
        g:text_centered(w/2, y, text, color)
    end
    strip(15, self.banner, self.freight.done and mint or white)
    if self.freight.moving then return end
    local _, line = g:measure("E")
    local keys = "A/D   Select     E   Use     R   Reset"
    strip(h - line - 14, keys, white)
    strip(h - line*2 - 29, self.prompt, mint)
end

return console
