-- car.lua: drives a car. W/S throttle and brake, A/D steer, Space handbrake, H headlights,
-- C paint, while the car's `driven` property is true (player.lua sets it on E).
-- On the Car node of prefabs/car.prefab. This script moves the car and animates its parts:
-- the wheels (WheelFL... steer, SpinFL... roll), the swaying Body, the lamps and the paint.

params = {
    { "top_speed", 50.0, min = 5, max = 120, label = "Top Speed (m/s)" },
    { "acceleration", 12.5, min = 1, max = 60 },
    { "grip", 9.0, min = 0.5, max = 30, label = "Tire Grip" },
    { "headlights", true, label = "Headlights On" },
    -- Live state, for other scripts (player.lua) and the HUD
    { "driven", false, runtime = true },
    { "speed", 0.0, runtime = true },          -- m/s along the car, negative in reverse
    { "steer", 0.0, runtime = true },          -- radians, positive to the left
    { "braking", false, runtime = true },
    { "airborne", false, runtime = true },
}

local WHEELBASE, HALF_WB, TRACK_HALF, WHEEL_R = 2.70, 1.35, 0.79, 0.34
local GRAVITY = 20
local BODY_PIVOT = 0.55     -- height of the Body node: the body sways around it

local PAINTS = {
    color(190, 18, 28), color(20, 70, 185), color(240, 185, 20), color(15, 140, 85),
    color(235, 235, 238), color(22, 22, 26), color(240, 95, 20), color(110, 40, 160),
}

local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function smooth(rate, dt) return 1 - math.exp(-rate * dt) end
local function wrap(a) return (a + math.pi) % (2 * math.pi) - math.pi end

local function next_paint(c)
    for i, p in ipairs(PAINTS) do
        if p.r == c.r and p.g == c.g and p.b == c.b then return PAINTS[i % #PAINTS + 1] end
    end
    return PAINTS[1]
end

-- Ground under the four wheels: average height, and the pitch and roll it gives
local function wheel_contacts(x, z, yaw)
    local ground = scene.ground_height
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

-- The car's part nodes, by name (any may be missing)
local function find_parts(n)
    local p = { wheels = {}, spins = {}, paint = {}, lamps = {}, tails = {}, lights = {} }
    for _, w in ipairs({ "FL", "FR", "RL", "RR" }) do
        p.wheels[w] = n:find("Wheel" .. w)
        p.spins[w] = n:find("Spin" .. w)
    end
    p.body = n:find("Body")
    p.shell = n:find("Shell")
    for _, s in ipairs({ "L", "R" }) do
        p.paint[#p.paint + 1] = n:find("PaintMirror" .. s)
        p.lamps[#p.lamps + 1] = n:find("Headlamp" .. s)
        p.tails[#p.tails + 1] = n:find("Taillight" .. s)
        p.lights[#p.lights + 1] = n:find("HeadLight" .. s)
    end
    return p
end

local function set_paint(self, c)
    if self.parts.shell then self.parts.shell.paint = c end
    for _, m in ipairs(self.parts.paint) do m.color = c end
end

-- Lamps: headlights (lamp glow + spot lights) and taillights (brighter when braking)
local function update_lamps(self)
    local n, p = self.node, self.parts
    local on = n.headlights
    if on ~= self.lamps_on then
        self.lamps_on = on
        for _, l in ipairs(p.lamps) do l.glow = on and 3 or 0 end
        for _, l in ipairs(p.lights) do l.intensity = on and 4 or 0 end
    end
    local brake = n.braking
    if brake ~= self.brake_on then
        self.brake_on = brake
        for _, t in ipairs(p.tails) do
            t.color = brake and color(255, 40, 30) or color(110, 12, 12)
            t.glow = brake and 4 or 1.5
        end
    end
end

-- Wheels steer and roll; the body sways on its springs
local function update_parts(self)
    local p, n = self.parts, self.node
    for w, wheel in pairs(p.wheels) do
        if w == "FL" or w == "FR" then wheel.rotation = vec3(0, math.deg(n.steer), 0) end
    end
    local spin = math.deg(self.wheel_spin)
    for _, s in pairs(p.spins) do s.rotation = vec3(spin, 0, 0) end
    if p.body then
        p.body.position = vec3(0, BODY_PIVOT + self.susp_y, 0)
        p.body.rotation = vec3(-math.deg(self.body_pitch), 0, math.deg(self.body_roll))
    end
end

-- While driven: the camera swings in behind the car when the mouse is left alone, and widens with speed
local function update_camera(self, dt, vf)
    if game.camera_idle() > 1.2 and math.abs(vf) > 1.5 then
        local want = vf >= 0 and self.yaw or self.yaw + math.pi
        local yaw = game.camera_yaw()
        game.set_camera_yaw(yaw + wrap(want - yaw) * smooth(2.5, dt))
        local pitch = game.camera_pitch()
        game.set_camera_pitch(pitch + (0.22 - pitch) * smooth(1.5, dt))
    end
    game.set_fov(60 + clamp(math.abs(vf) - 15, 0, 35) * 0.35)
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
    self.body_pitch, self.body_roll, self.susp_y, self.wheel_spin = 0, 0, 0, 0
    self.parts = find_parts(self.node)
    place(self)
end

function on_update(self, dt)
    local n = self.node
    local driven = n.driven
    local thr, brk, st, hand = 0, 0, 0, false
    if driven then
        -- actions from project.ini [input] (keys or gamepad; triggers and sticks give values between 0 and 1)
        thr = input.action_value("throttle")
        brk = input.action_value("brake")
        st = input.axis("right", "left")
        hand = input.action("handbrake")
        if input.action_pressed("headlights") then n.headlights = not n.headlights end
        if input.action_pressed("paint") and self.parts.shell then set_paint(self, next_paint(self.parts.shell.paint)) end
    end

    -- Steering: less lock at speed
    local fx, fz = math.sin(self.yaw), math.cos(self.yaw)
    local vf = self.vx * fx + self.vz * fz
    local max_steer = 0.58 / (1 + math.abs(vf) * 0.05)
    local steer = n.steer + (st * max_steer - n.steer) * smooth(7, dt)
    n.steer = steer

    -- Engine, brakes, drag, rolling resistance and slopes
    local ground = scene.ground_height
    local a, braking = 0, false
    if self.grounded then
        local top = n.top_speed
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
        if math.abs(vf) > 0.05 then a = a - 0.6 * (vf > 0 and 1 or -1) end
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

    -- Tire grip removes sideways speed (almost none with the handbrake)
    fx, fz = math.sin(self.yaw), math.cos(self.yaw)
    local rx, rz = -fz, fx
    vf = self.vx * fx + self.vz * fz
    local vs = self.vx * rx + self.vz * rz
    if self.grounded then vs = vs * math.exp(-(hand and 1 or n.grip) * dt) end
    self.vx, self.vz = fx * vf + rx * vs, fz * vf + rz * vs
    n.speed = vf
    self.x, self.z = self.x + self.vx * dt, self.z + self.vz * dt

    -- Collisions: three spheres along the body, against every collider but the car's own.
    -- Pushes that are mostly up (the ground, the top of something low) are not walls.
    for k = -1, 1 do
        local c = vec3(self.x + fx * k * 1.45, self.y + 1.0, self.z + fz * k * 1.45)
        local res, hit, normal = collision.push_sphere(c, 0.95, { ignore = n })
        if hit and math.abs(normal.y) < 0.7 then
            self.x, self.z = self.x + res.x - c.x, self.z + res.z - c.z
            normal = vec3(normal.x, 0, normal.z):normalized()   -- the car is only pushed sideways
            local vn = self.vx * normal.x + self.vz * normal.z
            if vn < 0 then self.vx, self.vz = self.vx - normal.x * vn * 1.35, self.vz - normal.z * vn * 1.35 end
            self.vx, self.vz = self.vx * 0.85, self.vz * 0.85
            self.roll_vel = self.roll_vel + vn * 0.02
        end
    end

    -- Ground: stick to it, or fly off crests at speed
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

    -- Suspension sway (springs and dampers)
    local pitch_target = clamp(self.acc_long * 0.0045, -0.06, 0.05)
    local roll_target = clamp(self.lat_acc * 0.0040, -0.07, 0.07)
    self.pitch_vel = self.pitch_vel + ((pitch_target - self.body_pitch) * 140 - self.pitch_vel * 13) * dt
    self.roll_vel = self.roll_vel + ((roll_target - self.body_roll) * 140 - self.roll_vel * 13) * dt
    self.susp_vel = self.susp_vel + ((0 - self.susp_y) * 160 - self.susp_vel * 14) * dt
    self.body_pitch = self.body_pitch + self.pitch_vel * dt
    self.body_roll = self.body_roll + self.roll_vel * dt
    self.susp_y = clamp(self.susp_y + self.susp_vel * dt, -0.12, 0.12)
    self.wheel_spin = (self.wheel_spin + vf * dt / WHEEL_R) % (2 * math.pi)
    n.braking = braking
    n.airborne = not self.grounded

    place(self)
    update_parts(self)
    update_lamps(self)
    if driven then update_camera(self, dt, vf) end
end

-- Speedometer and controls while driven
function on_hud(self, w, h)
    local n = self.node
    if not n.driven then return end
    local keys = { "W/S throttle/brake   A/D steer", "Space handbrake   H headlights   C paint", "E exit (when slow)" }
    local pw = hud.text_width(keys[2], 16) + 28
    hud.rect(10, 118, pw, 92, color(0, 0, 0, 115))
    hud.text("DRIVING", 22, 124, 20, color(255, 161, 0))
    for i, k in ipairs(keys) do hud.text(k, 22, 128 + i * 20, 16) end

    local cx, cy = w - 130, h - 120
    local speed = math.abs(n.speed)
    hud.circle(cx, cy, 95, color(0, 0, 0, 115))
    hud.circle_lines(cx, cy, 95, color(245, 245, 245, 153))
    for i = 0, 10 do
        local t = math.rad(135 + i * 27)
        hud.line(cx + math.cos(t) * 82, cy + math.sin(t) * 82, cx + math.cos(t) * 93, cy + math.sin(t) * 93, 2)
    end
    local ang = math.rad(135 + clamp(speed * 3.6 / 200, 0, 1) * 270)
    hud.line(cx, cy, cx + math.cos(ang) * 80, cy + math.sin(ang) * 80, 4, color(255, 90, 40))
    local kmh = tostring(math.floor(speed * 3.6 + 0.5))
    hud.text(kmh, cx - hud.text_width(kmh, 36) / 2, cy + 20, 36)
    hud.text("km/h", cx - 18, cy + 58, 16, color(200, 200, 200))
    -- Off the road: farther from the nearest road Path than its asphalt and shoulders reach
    local road, d = scene.nearest_path(n:world_position())
    if road and road.road and d > road.width / 2 + road.shoulder then
        hud.text("OFF-ROAD", cx - hud.text_width("OFF-ROAD", 20) / 2, cy - 130, 20, color(230, 190, 120))
    end
    if n.airborne then
        local msg = "AIRBORNE!"
        hud.text(msg, w / 2 - hud.text_width(msg, 34) / 2, 70, 34, color(255, 161, 0))
    end
end
