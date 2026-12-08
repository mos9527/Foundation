local game = require("foundation")
local sin, cos, sqrt = math.sin, math.cos, math.sqrt
local function clamp(x, low, high) return math.max(low, math.min(x, high)) end
local function axis(a, b) return (game.down(a) and 1 or 0) - (game.down(b) and 1 or 0) end
local function length(x, z) return sqrt(x*x + z*z) end

-- Yaw about +Y followed by local pitch. The fox faces +Z and the camera looks down -Z.
local function pose(node, x, y, z, yaw, pitch)
    local sy, cy, sp, cp = sin(yaw/2), cos(yaw/2), sin(pitch/2), cos(pitch/2)
    game.set_local_pose(node, x, y, z, cy*sp, sy*cp, -sy*sp, cy*cp)
end

local hollow = {
    fields = {
        survey = {type = "Clip"}, walk = {type = "Clip"}, run = {type = "Clip"},
        pivot = {type = "Node"}, actor = {type = "Node"}, camera = {type = "Node"},
        firefly = {type = "Node"}, brook = {type = "Node"}, grove = {type = "Node"},
        summit = {type = "Node"},
    }
}

function hollow:start()
    self.anim = assert(game.animator(self.node))
    self.aim = assert(self.anim:ik("Watch firefly"))
    local x, _, z = game.position(self.pivot)
    self.spawnX, self.spawnZ = x, z
    self.pads = {}
    for _, node in ipairs({self.brook, self.grove, self.summit}) do
        local x, y, z = game.position(node)
        table.insert(self.pads, {x=x, y=y, z=z, heart=assert(game.timeline(node))})
    end
    assert(#self.pads == 3, "Bind the three landing pads")
    game.bind_action("forward", "W", "Move forward")
    game.bind_action("back", "S", "Move back")
    game.bind_action("left", "A", "Move left")
    game.bind_action("right", "D", "Move right")
    game.bind_action("sprint", "LeftShift", "Sprint")
    game.bind_action("jump", "Space", "Jump into a crystal")
    game.bind_action("look.left", "LeftArrow", "Look left / right-drag")
    game.bind_action("look.right", "RightArrow", "Look right / right-drag")
    game.bind_action("look.up", "UpArrow", "Look up")
    game.bind_action("look.down", "DownArrow", "Look down")
    game.bind_action("near", "Q", "Zoom in / wheel up")
    game.bind_action("far", "E", "Zoom out / wheel down")
    game.bind_action("center", "C", "Recenter behind fox")
    game.bind_action("restart", "R", "Restart")
    self:reset()
end

function hollow:reset()
    self.x, self.y, self.z = self.spawnX, 0, self.spawnZ
    self.vx, self.vy, self.vz = 0, 0, 0
    self.facing, self.yaw, self.pitch, self.zoom = 0, 0, .31, 3.92
    self.cx, self.cy, self.cz = self.x, 0, self.z
    self.grounded, self.grace, self.buffer = true, .1, 0
    self.elapsed, self.lit, self.flash, self.clock = 0, 0, 0, 0
    self.motion = self.survey
    self.anim:play(self.survey, 0)
    for _, pad in ipairs(self.pads) do
        pad.lit = false
        pad.heart:seek(0)
    end
    self:publish()
    self:follow(0)
end

function hollow:update(dt)
    if game.pressed("restart") then self:reset() return end
    local dx, dy, wheel = game.pointer_delta()
    self.yaw = self.yaw + axis("look.left", "look.right")*dt*2.6 - dx*.006
    self.pitch = clamp(self.pitch + axis("look.down", "look.up")*dt*1.35 + dy*.005, .13, 1.12)
    self.zoom = clamp(self.zoom + axis("far", "near")*dt*3 - wheel*.36, 2.85, 4.85)
    if game.pressed("center") then self.yaw, self.pitch, self.zoom = self.facing, .31, 3.92 end

    self:follow(dt)
end

function hollow:follow(dt)
    -- Smooth translation independently of orbit input. Follow only part of the jump arc.
    local follow = 1 - math.exp(-14*dt)
    self.cx = self.cx + (self.x - self.cx)*follow
    self.cz = self.cz + (self.z - self.cz)*follow
    self.cy = self.cy + (self.y - self.cy)*(1 - math.exp(-7*dt))
    local arm = self.zoom*cos(self.pitch) - .21
    pose(self.camera, self.cx - sin(self.yaw)*arm, .64 + self.cy*.66 + self.zoom*sin(self.pitch),
         self.cz - cos(self.yaw)*arm, self.yaw + math.pi, -self.pitch)
end

function hollow:fixed_update(dt)
    if game.pressed("restart") then return end
    local front, left = axis("forward", "back"), axis("left", "right")
    local speed = (game.down("sprint") and 4.6 or 2.45) / math.max(1, length(front, left))
    local sx, sz = sin(self.yaw), cos(self.yaw)
    local tx, tz = speed*(front*sx + left*sz), speed*(front*sz - left*sx)
    local response = 1 - math.exp(-dt * (self.grounded and 16 or 6))
    self.vx = self.vx + (tx - self.vx)*response
    self.vz = self.vz + (tz - self.vz)*response
    if length(self.vx, self.vz) > .08 then
        local turn = math.atan(self.vx, self.vz) - self.facing
        self.facing = self.facing + clamp(math.atan(sin(turn), cos(turn)), -dt*11, dt*11)
    end

    -- Buffer early jumps and allow a short grace period when running off a ledge.
    self.buffer = game.pressed("jump") and .13 or math.max(0, self.buffer - dt)
    self.grace = self.grounded and .09 or math.max(0, self.grace - dt)
    if self.buffer > 0 and self.grace > 0 then
        self.vy, self.buffer, self.grace = 5.7, 0, 0
    end
    self.vy = self.vy - dt*15
    local x, y, z = self.x + self.vx*dt, self.y + self.vy*dt, self.z + self.vz*dt
    local radius = length(x, z)
    if radius > 8.1 then x, z = x*8.1/radius, z*8.1/radius end
    local floor = 0
    -- Circular plinths have a solid side and a walkable top at the node's height.
    for _, pad in ipairs(self.pads) do
        local px, pz = x - pad.x, z - pad.z
        local r = length(px, pz)
        if r < 1.17 then
            if math.max(y, self.y) + .015 >= pad.y then
                floor = pad.y
            else
                if r < .0001 then px, pz, r = 0, 1, 1 end
                x, z = pad.x + px*1.17/r, pad.z + pz*1.17/r
            end
        end
    end
    self.grounded = self.vy <= 0 and y <= floor
    y = math.max(y, floor)
    if self.grounded then self.vy = 0 end
    self.x, self.y, self.z = x, y, z
    self.clock = self.clock + dt
    if self.lit < 3 and (self.elapsed > 0 or front ~= 0 or left ~= 0 or self.buffer > 0 or y > 0) then
        self.elapsed = self.elapsed + dt
    end
    self.flash = math.max(0, self.flash - dt)
    for _, pad in ipairs(self.pads) do
        if not pad.lit and y > pad.y + .4 and length(x-pad.x, z-pad.z) < .86 then
            pad.lit = true
            pad.heart:play()
            self.lit, self.flash = self.lit + 1, .8
            if self.lit == 3 then self.best = math.min(self.best or self.elapsed, self.elapsed) end
        end
    end
    local pace = length(self.vx, self.vz)
    local clip = (not self.grounded or pace > 3) and self.run or (pace > .15 and self.walk or self.survey)
    if clip ~= self.motion then
        self.anim:crossfade(clip, .14)
        self.motion = clip
    end
    self:publish()
end

function hollow:publish()
    game.set_local_pose(self.pivot, self.x, self.y, self.z)
    pose(self.actor, 0, 0, 0, self.facing, -self.vy*.042)
    -- The companion points to the nearest unlit ring. Only turn the head toward goals ahead.
    local dx, dz, distance = sin(self.facing), cos(self.facing), math.huge
    for _, pad in ipairs(self.pads) do
        local x, z = pad.x - self.x, pad.z - self.z
        local r = length(x, z)
        if not pad.lit and r < distance then
            distance = r
            if r > .01 then dx, dz = x/r, z/r end
        end
    end
    game.set_local_pose(self.firefly, dx*1.16, 1.03 + .12*sin(self.clock*3.7), dz*1.16)
    self.aim:weight(.44 * math.max(0, dx*sin(self.facing) + dz*cos(self.facing)))

    local hint = "WASD move   Space jump   RMB orbit   Shift sprint"
    if self.lit == 3 then
        hint = string.format("All lit!   %.2fs   Best %.2fs   R replay", self.elapsed, self.best)
    elseif self.flash > 0 then
        hint = "Lantern lit!   Follow the firefly"
    elseif distance < 1.9 then
        hint = "Jump into the crystal!   Space"
    elseif self.elapsed > 0 then
        hint = string.format("Follow the firefly   %.1f m   C recenter   R restart", distance)
    end
    game.set_status(string.format("%d/3   %s", self.lit, hint))
end

return hollow
