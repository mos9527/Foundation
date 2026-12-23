local game = require("foundation")
local walker = {
    fields = {
        player = {type="Node"}, shutter = {type="Node"}, torch = {type="Node"},
        block1 = {type="Node"}, block2 = {type="Node"}, block3 = {type="Node"},
    }
}

local eyeHeight, reach = 1.23, 4

local function hall(x, z)
    return x > .2 and z > 4.7
end

function walker:reset()
    self.held, self.target = nil, nil
    self.body:reset()
    for _, block in pairs(self.blocks) do block:reset() end
    self.yaw, self.pitch, self.travel = 0, 0, 0
    self.open, self.lit, self.inside, self.guides = false, false, true, false
    self.light:set("power", 0)
    game.set_local_pose(self.shutter, self.sx, self.sy, self.sz)
end

function walker:start()
    game.configure_view{capture_mouse=true, auto_exposure=true, realtime_pt=true}
    game.bind_axis("strafe", {negative="A", positive="D", axis="GamepadLeftX"}, "Strafe")
    game.bind_axis("walk", {negative="W", positive="S", axis="GamepadLeftY"}, "Walk")
    game.bind_axis("turn", {negative="LeftArrow", positive="RightArrow", axis="GamepadRightX"}, "Turn")
    game.bind_axis("look", {negative="UpArrow", positive="DownArrow", axis="GamepadRightY"}, "Look")
    game.bind_action("run", {"LeftShift", "GamepadL3"}, "Sprint (hold left stick)")
    game.bind_action("jump", {"Space", "GamepadFaceDown"}, "Jump (A)")
    game.bind_action("interact", {"E", "GamepadFaceLeft"}, "Pick up / drop box or operate shutter (X)")
    game.bind_action("light", {"F", "GamepadFaceUp"}, "Flashlight (Y)")
    game.bind_action("reset", {"R", "GamepadBack"}, "Reset (View)")
    game.bind_action("guides", {"G", "GamepadDpadUp"}, "Show lightwell guides")
    self.body = assert(game.body(self.player))
    game.interpolate_position(self.node, self.body)
    self.light = assert(game.light(self.torch))
    self.blocks = {
        [self.block1] = assert(game.body(self.block1)),
        [self.block2] = assert(game.body(self.block2)),
        [self.block3] = assert(game.body(self.block3)),
    }
    self.sx, self.sy, self.sz = game.position(self.shutter)
    self:reset()
end

function walker:drop()
    self.held:set_velocity(0, 0, 0)
    self.held = nil
end

function walker:carry(x, eye, z, c, s)
    local bx, by, bz = self.held:position()
    local dx, dy, dz = bx-x, by-eye, bz-z
    local distance = math.sqrt(dx*dx + dy*dy + dz*dz)
    -- Let go if the box gets stuck behind a wall or left behind around a corner.
    if distance > reach+1 or (distance > .01 and game.raycast(x,eye,z,dx,dy,dz,distance,"static")) then
        self:drop()
        return
    end

    -- Pull the dynamic body toward a point below the crosshair. Keep it clear of the
    -- player's feet when looking down and cap its speed during large turns.
    local forward = math.max(1.25, 2.1*math.cos(self.pitch))
    local lift = math.max(-.83, 2.1*math.sin(self.pitch) - .36)
    local ex, ey, ez = -s*forward-dx, lift-dy, -c*forward-dz
    local gain = math.min(14, 10/math.max(.001, math.sqrt(ex*ex + ey*ey + ez*ez)))
    self.held:set_velocity(ex*gain, ey*gain, ez*gain)
end

function walker:update(dt)
    local _, y = self.body:position()
    if y < -4 or game.pressed("reset") then
        self:reset()
        self:sync_view()
        return
    end
    local dx, dy = game.pointer_delta()
    self.yaw = self.yaw - dx * .0025 - game.axis("turn") * dt * 2.2
    self.pitch = math.max(-1.52, math.min(1.52, self.pitch - dy * .0025 - game.axis("look") * dt * 1.7))

    if game.pressed("guides") then self.guides = not self.guides end
    if game.pressed("light") then
        self.lit = not self.lit
        self.light:set("power", self.lit and 65 or 0)
    end
    -- Act on the prompt from the last frame, even if the view turns this frame.
    if game.pressed("interact") then
        if self.held then
            self:drop()
        elseif self.target then
            self.held = self.target
        elseif self.inside then
            self.open = not self.open
        end
    end
    local t = math.max(0, math.min(1, self.travel + (self.open and dt or -dt) / 2.4))
    if t ~= self.travel then
        self.travel = t
        game.set_local_pose(self.shutter, self.sx + 5.65*t*t*(3-2*t), self.sy, self.sz)
    end
    self:sync_view()
end

function walker:fixed_update()
    local x, y, z = self.body:position()
    local u, v = game.axis("strafe"), game.axis("walk")
    local speed = (game.down("run") and 6.6 or 3.5) / math.max(1, math.sqrt(u*u + v*v))
    local c, s = math.cos(self.yaw), math.sin(self.yaw)
    local _, vy = self.body:velocity()
    if game.pressed("jump") and math.abs(vy) < .6 and game.raycast(x,y,z,0,-1,0,.49,"static") then
        vy = 4.8
    end
    self.body:set_velocity((c*u+s*v)*speed, vy, (c*v-s*u)*speed)

    if self.held then self:carry(x, y+eyeHeight, z, c, s) end
end

function walker:late_update()
    -- A physics step may have moved the eye since this frame's input.
    self:sync_view()
end

function walker:sync_view()
    -- Follow the body's position only. The sphere rolls independently of the camera.
    local x, y, z = self.body:position()
    self.inside = hall(x,z)
    local cy, sy = math.cos(self.yaw*.5), math.sin(self.yaw*.5)
    local cp, sp = math.cos(self.pitch*.5), math.sin(self.pitch*.5)
    local eye = y + eyeHeight
    game.set_local_pose(self.node, x, eye, z, cy*sp, sy*cp, -sy*sp, cy*cp)
    self.target = nil
    if not self.held then
        -- The closest collider wins, so walls and other boxes occlude the target.
        local flat = math.cos(self.pitch)
        local _, _, _, _, _, _, hit = game.raycast(x, eye, z, -math.sin(self.yaw)*flat,
                                                   math.sin(self.pitch), -math.cos(self.yaw)*flat, reach)
        self.target = self.blocks[hit]
    end
end

local paper, shade, amber = {1,1,.97,.94}, {.025,.028,.032,.76}, {1,.69,.22,1}
local blue, yellow, ink = {.30,.72,1,1}, {1,.82,.24,1}, {.02,.04,.08,1}

-- Show the keyboard key and Xbox face button together so either device can take over.
local function prompt(g, x, y, key, button, color, label, centered, indicator)
    local kw, h = g:measure(key)
    local width = kw + h + g:measure(label) + 34 + (indicator and 14 or 0)
    if centered then x = x - width/2 end
    g:rect_filled(x, y, width, h+10, shade, 4)
    x = x+10
    if indicator then
        g:circle_filled(x+2, y+5+h/2, 3, indicator)
        x = x+14
    end
    g:text(x, y+5, key, paper)
    x = x+kw+6+h/2
    g:circle_filled(x, y+5+h/2, h/2+1, color)
    g:text_centered(x, y+5, button, ink)
    g:text(x+h/2+8, y+5, label, paper)
    return width-20, h
end

function walker:on_draw_gizmos(g)
    local w, h = g:size()
    local x, y = w/2, h/2
    if self.guides then
        local sx, sy, sz = game.position(self.shutter)
        g:box3d(sx, sy, sz, 5.65, .14, 4.86, amber, false)
        g:line3d(self.sx, sy, sz, self.sx+5.65, sy, sz, paper, false)
        local px, py = g:world_to_screen(sx, sy-.22, sz)
        if px then
            g:text_centered(px,py,string.format("Roof  %.0f%% open",100*self.travel*self.travel*(3-2*self.travel)),amber)
        end
        for _, block in pairs(self.blocks) do
            local bx, by, bz = block:render_position()
            g:sphere3d(bx,by+.9,bz,.07,amber)
        end
    end
    g:circle_filled(x,y,2.6,shade)
    g:circle_filled(x,y,1.55,self.target and amber or paper)
    local label
    if self.held then
        label = "Drop box"
    elseif self.target then
        label = "Pick up box"
    elseif self.inside then
        label = self.open and "Close shutter" or "Open shutter"
    end
    if label then
        local tw, th = prompt(g, x, y+24, "[E]", "X", blue, label, true)
        if not self.held and not self.target and self.travel > 0 and self.travel < 1 then
            g:rect_filled(x-tw/2,y+th+33,tw*self.travel,1.5,amber)
        end
    end
    if w > 310 and h > 180 then
        local _, th = g:measure("Flashlight")
        prompt(g, 14, h-th-24, "[F]", "Y", yellow, "Flashlight", false, self.lit and amber or {.55,.58,.6,1})
    end
end

return walker
