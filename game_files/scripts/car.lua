-- car.lua: drives a car. W/S throttle and brake, A/D steer, Space handbrake, H headlights,
-- C paint, while the car's `driven` property is true (player.lua sets it on E).
-- On the Car node of prefabs/car.prefab. Handling comes from its Car component; the
-- runtime properties set here (steer, wheel_spin, body_pitch...) tell the renderer how
-- to draw the wheels and the body.

local WHEELBASE, HALF_WB, TRACK_HALF, WHEEL_R = 2.70, 1.35, 0.79, 0.34
local GRAVITY = 20
local ROAD_EDGE = 6.3       -- meters from the road's center line: beyond it the car is off-road

local PAINTS = {
    color(190, 18, 28), color(20, 70, 185), color(240, 185, 20), color(15, 140, 85),
    color(235, 235, 238), color(22, 22, 26), color(240, 95, 20), color(110, 40, 160),
}

local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function smooth(rate, dt) return 1 - math.exp(-rate * dt) end
local ground = scene.ground_height

local function next_paint(c)
    for i, p in ipairs(PAINTS) do
        if p.r == c.r and p.g == c.g and p.b == c.b then return PAINTS[i % #PAINTS + 1] end
    end
    return PAINTS[1]
end

-- Ground under the four wheels: average height, and the pitch and roll it gives
local function wheel_contacts(x, z, yaw)
    local fx, fz = math.sin(yaw), math.cos(yaw)
    local lx, lz = math.cos(yaw), -math.sin(yaw)
    local fl = ground(x + fx * HALF_WB + lx * TRACK_HALF, z + fz * HALF_WB + lz * TRACK_HALF)
    local fr = ground(x + fx * HALF_WB - lx * TRACK_HALF, z + fz * HALF_WB - lz * TRACK_HALF)
    local rl = ground(x - fx * HALF_WB + lx * TRACK_HALF, z - fz * HALF_WB + lz * TRACK_HALF)
    local rr = ground(x - fx * HALF_WB - lx * TRACK_HALF, z - fz * HALF_WB - lz * TRACK_HALF)
    return (fl + fr + rl + rr) / 4,
           math.atan((fl + fr) / 2 - (rl + rr) / 2, WHEELBASE),
           math.atan((fl + rl) / 2 - (fr + rr) / 2, 2 * TRACK_HALF)
end

local function place(self)
    self.node:set_world_position(vec3(self.x, self.y, self.z))
    self.node.rotation = vec3(-math.deg(self.pitch), math.deg(self.yaw), math.deg(self.roll))
end

function on_start(self)
    local p = self.node:world_position()
    self.x, self.z = p.x, p.z
    self.yaw = math.rad(self.node.rotation.y)
    self.y, self.pitch, self.roll = wheel_contacts(self.x, self.z, self.yaw)
    self.vx, self.vz, self.vy = 0, 0, 0
    self.last_gy = self.y
    self.grounded = true
    self.acc_long, self.lat_acc = 0, 0
    self.pitch_vel, self.roll_vel, self.susp_vel = 0, 0, 0
    place(self)
end

function on_update(self, dt)
    local n = self.node
    local driven = n.driven
    local thr, brk, st, hand = 0, 0, 0, false
    if driven then
        if input.down("w") or input.down("up") then thr = 1 end
        if input.down("s") or input.down("down") then brk = 1 end
        if input.down("a") or input.down("left") then st = st + 1 end
        if input.down("d") or input.down("right") then st = st - 1 end
        hand = input.down("space")
        if input.pressed("h") then n.headlights = not n.headlights end
        if input.pressed("c") then n.paint = next_paint(n.paint) end
    end

    -- Steering: less lock at speed
    local fx, fz = math.sin(self.yaw), math.cos(self.yaw)
    local vf = self.vx * fx + self.vz * fz
    local max_steer = 0.58 / (1 + math.abs(vf) * 0.05)
    local steer = n.steer + (st * max_steer - n.steer) * smooth(7, dt)
    n.steer = steer

    -- Engine, brakes, drag, rolling resistance and slopes
    local offroad = game.road_distance(self.x, self.z) > ROAD_EDGE
    local a, braking = 0, false
    if self.grounded then
        local top = offroad and math.min(24, n.top_speed) or n.top_speed
        if thr > 0 then
            if vf < -0.5 then a = a + 20; braking = true
            else a = a + n.acceleration * clamp(1 - vf / top, 0, 1) + (vf > top and -4 or 0) end
        end
        if brk > 0 then
            if vf > 0.5 then a = a - 24; braking = true
            elseif vf > -11 then a = a - 8 end
        end
        if not driven then a = a - clamp(vf * 6, -18, 18) end            -- parked: stops by itself
        if hand then a = a - clamp(vf * 2, -9, 9); braking = true end
        a = a - vf * math.abs(vf) * 0.0030                               -- air drag
        local roll_res = offroad and 2.8 or 0.6
        if math.abs(vf) > 0.05 then a = a - roll_res * (vf > 0 and 1 or -1) end
        local grade = (ground(self.x + fx * HALF_WB, self.z + fz * HALF_WB) - ground(self.x - fx * HALF_WB, self.z - fz * HALF_WB)) / WHEELBASE
        if driven or math.abs(vf) > 0.3 then a = a - 9.8 * grade end
    end
    local nv = vf + a * dt
    if thr == 0 and vf > 0 and nv < 0 then nv = 0 end
    if brk == 0 and vf < 0 and nv > 0 then nv = 0 end
    self.vx, self.vz = self.vx + fx * (nv - vf), self.vz + fz * (nv - vf)
    self.acc_long = self.acc_long + ((nv - vf) / math.max(dt, 1e-4) - self.acc_long) * smooth(8, dt)

    -- Turning
    local yaw_rate = 0
    if self.grounded then
        yaw_rate = nv * math.tan(steer) / WHEELBASE
        if hand then yaw_rate = yaw_rate * 1.3 end
        self.yaw = self.yaw + yaw_rate * dt
    end
    self.lat_acc = self.lat_acc + (nv * yaw_rate - self.lat_acc) * smooth(6, dt)

    -- Tire grip removes sideways speed (less off-road, almost none with the handbrake)
    fx, fz = math.sin(self.yaw), math.cos(self.yaw)
    local rx, rz = -fz, fx
    vf = self.vx * fx + self.vz * fz
    local vs = self.vx * rx + self.vz * rz
    if self.grounded then
        local grip = hand and 1 or (offroad and n.grip * 0.55 or n.grip)
        vs = vs * math.exp(-grip * dt)
    end
    self.vx, self.vz = fx * vf + rx * vs, fz * vf + rz * vs
    n.speed = vf
    self.x, self.z = self.x + self.vx * dt, self.z + self.vz * dt

    -- Collisions: three spheres along the body, against every collider but the car's own
    for k = -1, 1 do
        local c = vec3(self.x + fx * k * 1.45, self.y + 0.8, self.z + fz * k * 1.45)
        local res, hit, normal = collision.push_sphere(c, 0.95, { ignore = n })
        self.x, self.z = self.x + res.x - c.x, self.z + res.z - c.z
        if hit then
            normal = vec3(normal.x, 0, normal.z):normalized()   -- the car is only pushed sideways
            local vn = self.vx * normal.x + self.vz * normal.z
            if vn < 0 then self.vx, self.vz = self.vx - normal.x * vn * 1.35, self.vz - normal.z * vn * 1.35 end
            self.vx, self.vz = self.vx * 0.85, self.vz * 0.85
            self.roll_vel = self.roll_vel + vn * 0.02
        end
    end

    -- Terrain: stick to it, or fly off crests at speed
    local gy, pitch_t, roll_t = wheel_contacts(self.x, self.z, self.yaw)
    if self.grounded then
        local gv = (gy - self.last_gy) / math.max(dt, 1e-4)
        if gv < self.vy - GRAVITY * dt * 3 and math.abs(vf) > 10 then
            self.grounded = false
            self.vy = self.vy - GRAVITY * dt
            self.y = self.y + self.vy * dt
        else
            self.y, self.vy = gy, gv
        end
        local k = smooth(12, dt)
        self.pitch = self.pitch + (pitch_t - self.pitch) * k
        self.roll = self.roll + (roll_t - self.roll) * k
    else
        self.vy = self.vy - GRAVITY * dt
        self.y = self.y + self.vy * dt
        self.pitch = self.pitch + (pitch_t * 0.3 - self.pitch) * smooth(1, dt)
        if self.y <= gy then
            local impact = -self.vy
            self.y, self.vy, self.grounded = gy, 0, true
            self.susp_vel = self.susp_vel - impact * 0.25
            self.pitch_vel = self.pitch_vel - impact * 0.08
        end
    end
    self.last_gy = gy

    -- Suspension sway (springs and dampers), drawn by the Car component
    local bp, br, sy = n.body_pitch, n.body_roll, n.susp_y
    local pitch_target = clamp(self.acc_long * 0.0045, -0.06, 0.05)
    local roll_target = clamp(self.lat_acc * 0.0040, -0.07, 0.07)
    self.pitch_vel = self.pitch_vel + ((pitch_target - bp) * 140 - self.pitch_vel * 13) * dt
    self.roll_vel = self.roll_vel + ((roll_target - br) * 140 - self.roll_vel * 13) * dt
    self.susp_vel = self.susp_vel + ((0 - sy) * 160 - self.susp_vel * 14) * dt
    n.body_pitch = bp + self.pitch_vel * dt
    n.body_roll = br + self.roll_vel * dt
    n.susp_y = clamp(sy + self.susp_vel * dt, -0.12, 0.12)
    n.wheel_spin = (n.wheel_spin + vf * dt / WHEEL_R) % (2 * math.pi * 100)
    n.braking = braking
    n.airborne = not self.grounded

    place(self)
end
