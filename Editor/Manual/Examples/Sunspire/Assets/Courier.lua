local game = require("foundation")
local sin, cos, pi = math.sin, math.cos, math.pi
local function clamp(v, a, b) return math.max(a, math.min(v, b)) end
local function pose(node,x,y,z,yaw,pitch)
    local s,c,a,b = sin(yaw*.5),cos(yaw*.5),sin(pitch*.5),cos(pitch*.5)
    game.set_local_pose(node,x,y,z,c*a,s*b,-s*a,c*b)
end

local courier = {fields={}}
for _,key in ipairs({"camera","silk","chest","hipL","hipR","kneeL","kneeR","footL","footR",
                      "armL","armR","elbowL","elbowR"}) do courier.fields[key]={type="Node"} end

function courier:start()
    game.bind_axis("strafe",{negative="A",positive="D",axis="GamepadLeftX"},"Strafe")
    game.bind_axis("walk",{negative="W",positive="S",axis="GamepadLeftY"},"Move")
    game.bind_axis("turn",{negative="LeftArrow",positive="RightArrow",axis="GamepadRightX"},"Orbit")
    game.bind_axis("look",{negative="UpArrow",positive="DownArrow",axis="GamepadRightY"},"Tilt")
    game.bind_action("run",{"LeftShift","GamepadL3"},"Sprint")
    game.bind_action("jump",{"Space","GamepadFaceDown"},"Jump")
    game.bind_action("gust",{"F","GamepadFaceLeft"},"Gust")
    game.bind_action("center",{"C","GamepadFaceUp"},"Face forward")
    game.bind_action("reset",{"R","GamepadBack"},"Return to the sundial")
    self.cape=game.cape(self.silk, 11)
    local x,_,z=game.position(self.node)
    self.spawnX,self.spawnZ=x,z
    self:reset()
end

function courier:reset()
    self.x,self.z,self.y=self.spawnX,self.spawnZ,0
    self.vx,self.vz,self.vy,self.phase,self.clock=0,0,0,0,0
    self.facing,self.yaw,self.pitch,self.zoom=0,0,.16,4.08
    self.cape:reset()
    self:animate(0)
    self:follow()
end

function courier:follow()
    local arm=self.zoom*cos(self.pitch)
    pose(self.camera,self.x+arm*sin(self.yaw)+.52*cos(self.yaw),1.045+self.y*.7+self.zoom*sin(self.pitch),
         self.z+arm*cos(self.yaw)-.52*sin(self.yaw),self.yaw,-self.pitch)
end

function courier:update(dt)
    local dx,dy,wheel=game.pointer_delta()
    self.yaw=self.yaw-dx*.005-game.axis("turn")*dt*2.2
    self.pitch=clamp(self.pitch+dy*.005+game.axis("look")*dt*1.3,.025,1.18)
    self.zoom=clamp(self.zoom-wheel*.32,2.95,4.7)
    if game.pressed("center") then self.yaw,self.pitch=self.facing,.16 end
    self:follow()
end

function courier:animate(speed)
    local weight=math.min(1,speed*1.5)
    local run=clamp((speed-1.65)/2.65,0,1)
    local air=math.min(1,self.y*5)
    local step=self.phase
    pose(self.node,self.x,self.y,self.z,self.facing,0)
    local height=.876-(.050+.034*run)*weight*cos(step)^2+.006*sin(self.clock*3)*(1-weight)
    pose(self.chest,0,height,0,-.105*weight*cos(step),.03*weight+.14*run)
    -- Solve a two-link leg against a ground contact, then lift the returning foot.
    for i,side in ipairs({"L","R"}) do
        local sign=i==1 and -1 or 1
        local a=step+pi*(i-1)
        local f=(a/(2*pi))%1
        local stride=.324+.106*run
        local t=clamp((f-.5)*2,0,1)
        local swing=sin(pi*t)
        local forward=stride*(f<.5 and 1-4*f or -cos(pi*t))*weight
        local lift=(.15+.15*run)*swing^2*weight
        forward=forward*(1-air)+sign*.22*air
        lift=lift*(1-air)+(.18+sign*.086)*air
        local h=height-.124-lift
        local bend=math.acos(clamp(math.sqrt(h*h+forward*forward)/.76,0,1))
        local thigh=math.atan(forward,h)+bend
        pose(self["hip"..side],sign*.127,height,0,0,thigh)
        pose(self["knee"..side],0,-.38,0,0,-2*bend)
        pose(self["foot"..side],0,-.38,0,0,2*bend-thigh-.22*swing*weight)
        pose(self["arm"..side],sign*.31,.48,0,0,-forward*1.63-.14-.18*run)
        pose(self["elbow"..side],0,-.305,0,0,.26+.57*run+.29*air)
    end
end

function courier:fixed_update(dt)
    if game.pressed("reset") then self:reset() return end
    self.clock=self.clock+dt
    local x,z=game.axis("strafe"),game.axis("walk")
    local pace=(game.down("run") and 4.3 or 1.65)/math.max(1,math.sqrt(x*x+z*z))
    local s,c=sin(self.yaw),cos(self.yaw)
    local k=1-math.exp(-dt*(self.y>0 and 5 or 13))
    self.vx=self.vx+((x*c+z*s)*pace-self.vx)*k
    self.vz=self.vz+((z*c-x*s)*pace-self.vz)*k
    local nx,nz=self.x+self.vx*dt,self.z+self.vz*dt
    -- Keep a clear orbit inside the circular colonnade.
    local factor=math.max(1,math.sqrt(nx*nx+nz*nz)/9.85)
    nx,nz=nx/factor,nz/factor
    local speed=math.sqrt((nx-self.x)^2+(nz-self.z)^2)/dt
    if speed>.04 then
        local turn=math.atan(self.x-nx,self.z-nz)-self.facing
        self.facing=self.facing+clamp(math.atan(sin(turn),cos(turn)),-dt*8,dt*8)
    end
    self.x,self.z=nx,nz
    if game.pressed("jump") and self.y==0 then self.vy=5.1 end
    self.vy=self.vy-15*dt
    self.y=math.max(0,self.y+self.vy*dt)
    if self.y==0 then self.vy=0 end
    local stride=.324+.106*clamp((speed-1.65)/2.65,0,1)
    self.phase=self.phase+dt*speed*pi/(2*stride)
    self:animate(speed)
    local gust=game.down("gust")
    local breeze=.47*sin(self.clock*2.3)+.25*sin(self.clock*4.7)
    local gustX, gustZ = gust and 8 or 0, gust and 6 or .8
    local right, back = cos(self.facing), sin(self.facing)
    self.cape:set_wind(breeze + gustX*right + gustZ*back, (gust and 3 or .15) + .4*sin(self.clock*3),
                       gustZ*right - gustX*back)
    self:follow()
    game.set_status("Sunspire    WASD move    Shift sprint    Space jump    F wind    RMB orbit    C center    R reset")
end

return courier
