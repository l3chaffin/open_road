-- player.lua: the player. WASD walks (relative to the camera), Shift runs, Space jumps.
-- E gets into a car that is close by, and out again once it is slow.
-- On the Player node of prefabs/player.prefab. The body is made of Shape nodes under pivots
-- (HipL, KneeL, ShoulderL, ElbowL, Spine, Head...) that this script turns to animate the walk.
-- A car is any scripted node with a `driven` property (see car.lua).
-- With a CharacterController on the node it walks with character.move (slopes, steps, platforms,
-- pushing crates); without one it follows the ground and pushes out of colliders itself.

params = {
    { "walk_speed", 4.5, min = 1, max = 20 },
    { "run_speed", 9.0, min = 1, max = 40 },
    { "jump_velocity", 7.5, min = 0, max = 30 },
    { "airborne", false, runtime = true },     -- set here every frame, for other scripts
}

local GRAVITY = 20
local CAR_RANGE = 3.8

local function smooth(rate, dt) return 1 - math.exp(-rate * dt) end
local function wrap(a) return (a + math.pi) % (2 * math.pi) - math.pi end
local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end

local function nearest_car(pos)
    local best, best_d = nil, CAR_RANGE
    for _, n in ipairs(scene.all("Script")) do
        if n.driven ~= nil and n.visible then
            local d = n:world_position():distance(pos)
            if d < best_d then best, best_d = n, d end
        end
    end
    return best
end

local function enter(self, car)
    self.car = car
    car.driven = true                   -- the car's script reads this and takes the keys
    self.node.visible = false
    game.follow(car, 8)
end

local function leave(self)
    local car = self.car
    self.car = nil
    car.driven = false
    local yaw = math.rad(car.rotation.y)
    local p = car:world_position() + vec3(math.cos(yaw), 0, -math.sin(yaw)) * 1.9    -- the driver's side
    self.pos = vec3(p.x, scene.ground_height(p.x, p.z), p.z)
    self.vel = vec3()
    self.yaw = yaw
    self.anim_speed = 0
    self.node.visible = true
    game.follow(self.node, 6)
end

-- Walk cycle: legs and arms swing with the speed; legs tuck in the air
local function animate(self, dt)
    local n, j = self.node, self.joints
    local walk = math.max(n.walk_speed, 0.1)
    local run = math.max(n.run_speed, walk + 0.1)
    local hs = math.sqrt(self.vel.x * self.vel.x + self.vel.z * self.vel.z)
    self.anim_speed = self.anim_speed + (hs - self.anim_speed) * smooth(10, dt)
    local spd = self.anim_speed
    if self.grounded then self.phase = self.phase + dt * spd * 1.75 end
    local t = time.now()
    local A = clamp(spd / walk, 0, 1) * 0.55 + clamp((spd - walk) / (run - walk), 0, 1) * 0.35
    local s, c = math.sin(self.phase), math.cos(self.phase)
    local still = 1 - clamp(spd, 0, 1)
    local hipL, hipR = s * A, -s * A
    local kneeL, kneeR = 0.08 + math.max(0, c) * A * 1.5, 0.08 + math.max(0, -c) * A * 1.5
    local armL, armR = -s * A * 0.9, s * A * 0.9
    local elbow = 0.25 + A * 0.9
    local lean = A * 0.18
    local bob = -math.abs(s) * 0.05 * A + still * math.sin(t * 2) * 0.006
    local idle = still * math.sin(t * 1.6) * 0.04
    if not self.grounded then
        hipL, hipR, kneeL, kneeR = 0.55, -0.15, 0.9, 0.5
        armL, armR, elbow, lean, bob, idle = 0.5, -0.3, 0.8, 0.1, 0, 0
    end
    local function turn(node, x, z) if node then node.rotation = vec3(math.deg(x), 0, math.deg(z or 0)) end end
    -- A positive angle about X swings a hanging limb backward: forward swings are negative
    turn(j.HipL, -hipL, 0.03); turn(j.HipR, -hipR, -0.03)
    turn(j.KneeL, kneeL); turn(j.KneeR, kneeR)
    turn(j.ShoulderL, -(armL + idle), -0.1); turn(j.ShoulderR, -(armR - idle), 0.1)
    turn(j.ElbowL, -elbow); turn(j.ElbowR, -elbow)
    turn(j.Spine, lean)
    turn(j.Head, -lean * 0.6)
    if j.Body then j.Body.position = vec3(0, bob, 0) end
end

local function walk(self, dt)
    local n = self.node
    local yaw = game.camera_yaw()
    local f = vec3(math.sin(yaw), 0, math.cos(yaw))
    local r = vec3(-math.cos(yaw), 0, math.sin(yaw))
    -- actions from project.ini [input]: keys, or the gamepad's left stick (partly pushed walks slower)
    local move = f * input.axis("back", "forward") + r * input.axis("left", "right")
    if move:length() > 1 then move = move:normalized() end

    local speed = input.action("run") and math.max(n.run_speed, n.walk_speed + 0.1) or n.walk_speed
    local k = smooth(self.grounded and 12 or 2, dt)
    self.vel.x = self.vel.x + (move.x * speed - self.vel.x) * k
    self.vel.z = self.vel.z + (move.z * speed - self.vel.z) * k
    if self.grounded and input.action_pressed("jump") then
        self.vel.y = n.jump_velocity
        self.grounded = false
    end
    self.vel.y = self.vel.y - GRAVITY * dt
    if n:has("CharacterController") then
        character.move(n, self.vel * dt)
        self.grounded = character.grounded(n)
        if self.grounded and self.vel.y < 0 then self.vel.y = 0 end
        if character.hit_ceiling(n) and self.vel.y > 0 then self.vel.y = 0 end   -- bumped our head
        self.pos = n:world_position()
    else
        self.pos = self.pos + self.vel * dt
        -- Follow the ground, down slopes too
        local gh = scene.ground_height(self.pos.x, self.pos.z)
        if self.pos.y <= gh or (self.grounded and self.vel.y <= 0 and self.pos.y - gh < 0.35) then
            self.pos.y = gh
            if self.vel.y < 0 then self.vel.y = 0 end
            self.grounded = true
        else
            self.grounded = false
        end
        -- Trees, rocks, houses, cars, crates: the scene's colliders. Standing on top of one is ground too.
        local pushed, hit, normal = collision.push_capsule(self.pos, 0.35, 1.8, { ignore = n })
        if hit and normal.y > 0.7 then
            if self.vel.y < 0 then self.vel.y = 0 end
            self.grounded = true
        elseif hit and normal.y < -0.7 and self.vel.y > 0 then
            self.vel.y = 0                                      -- bumped our head
        end
        self.pos = pushed
        n:set_world_position(self.pos)
    end

    -- Face the way we move
    local hs = math.sqrt(self.vel.x * self.vel.x + self.vel.z * self.vel.z)
    if hs > 0.4 then
        self.yaw = self.yaw + wrap(math.atan(self.vel.x, self.vel.z) - self.yaw) * smooth(12, dt)
    end

    n.rotation = vec3(0, math.deg(self.yaw), 0)
    n.airborne = not self.grounded
    animate(self, dt)
end

function on_start(self)
    local n = self.node
    local p = n:world_position()
    self.pos = vec3(p.x, scene.ground_height(p.x, p.z), p.z)
    self.vel = vec3()
    self.yaw = math.rad(n.rotation.y)
    self.grounded = true
    self.anim_speed, self.phase = 0, 0
    self.joints = {}
    for _, name in ipairs({ "Body", "HipL", "HipR", "KneeL", "KneeR", "ShoulderL", "ShoulderR", "ElbowL", "ElbowR", "Spine", "Head" }) do
        self.joints[name] = n:find(name)
    end
    game.follow(n, 6)
end

function on_update(self, dt)
    if self.car and not self.car:exists() then        -- the car was deleted while we drove it
        self.car = nil
        self.node.visible = true
        game.follow(self.node, 6)
    end
    if self.car then
        if input.action_pressed("interact") and math.abs(self.car.speed) < 5 then
            leave(self)
        else
            self.pos = self.car:world_position()    -- ride along (hidden)
            self.node:set_world_position(self.pos)
            return
        end
    elseif input.action_pressed("interact") then
        local car = nearest_car(self.pos)
        if car then enter(self, car) return end
    end
    game.set_fov(60)
    walk(self, dt)
end

function on_hud(self, w, h)
    if self.car then return end                       -- the car draws its own
    local keys = "WASD move   Shift run   Space jump   E enter car"
    hud.rect(10, 118, hud.text_width(keys, 16) + 28, 52, color(0, 0, 0, 115))
    hud.text("ON FOOT", 22, 124, 20, color(102, 191, 255))
    hud.text(keys, 22, 148, 16)
    if nearest_car(self.pos) then
        local msg = "Press E to drive"
        local tw = hud.text_width(msg, 28)
        hud.rect(w / 2 - tw / 2 - 14, h - 130, tw + 28, 44, color(0, 0, 0, 128))
        hud.text(msg, w / 2 - tw / 2, h - 122, 28)
    end
end
