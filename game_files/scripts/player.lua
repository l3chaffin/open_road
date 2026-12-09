-- player.lua: the player. WASD walks (relative to the camera), Shift runs, Space jumps.
-- E gets into a car that is close by, and out again once it is slow.
-- Guns: the Weapons child (weapons.lua) holds them; while it raises them this script turns the
-- player to the aim and points the arms. Damage: other scripts add to pending_damage and set
-- hit_point / hit_force (see weapons.lua); at 0 health the player falls and gets up again at the
-- start after a few seconds. Health comes back slowly after a while without being hurt.
-- On the Player node of prefabs/player.prefab. The body is made of Shape nodes under pivots
-- (HipL, KneeL, ShoulderL, ElbowL, Spine, Head...) that this script turns to animate the walk.
-- A car is any scripted node with a `driven` property (see car.lua).
-- With a CharacterController on the node it walks with character.move (slopes, steps, platforms,
-- pushing crates); without one it follows the ground and pushes out of colliders itself.

params = {
    { "walk_speed", 4.5, min = 1, max = 20 },
    { "run_speed", 9.0, min = 1, max = 40 },
    { "jump_velocity", 7.5, min = 0, max = 30 },
    { "max_health", 100, min = 1, max = 1000 },
    { "airborne", false, runtime = true },     -- set here every frame, for other scripts
    { "is_player", true, runtime = true },     -- how enemies find the player
    { "health", 100.0, runtime = true },
    { "pending_damage", 0.0, runtime = true }, -- the damage contract (weapons.lua)
    { "hit_point", vec3(), runtime = true },
    { "hit_force", vec3(), runtime = true },
}

local GRAVITY = 20
local CAR_RANGE = 3.8
local RESPAWN_TIME = 4          -- seconds lying down before getting up at the start
local REGEN_DELAY, REGEN_RATE = 5, 10   -- health per second after REGEN_DELAY seconds unhurt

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
    -- Holding a gun up: the right arm points along the aim, the left one too for two-handed guns
    local wp = self.weapons
    if wp and wp.raise and self.grounded then
        local up = math.rad(wp.aim_pitch)
        local arm = -(math.pi / 2 + up)
        turn(j.ShoulderR, arm, 0.05); turn(j.ElbowR, 0)
        if wp.two_handed then
            turn(j.ShoulderL, arm + 0.1, -0.55); turn(j.ElbowL, -0.5)
        end
        turn(j.Spine, 0)
        turn(j.Head, -up * 0.5)
    end
end

local function walk(self, dt)
    local n = self.node
    local yaw = game.camera_yaw()
    local f = vec3(math.sin(yaw), 0, math.cos(yaw))
    local r = vec3(-math.cos(yaw), 0, math.sin(yaw))
    -- actions from project.ini [input]: keys, or the gamepad's left stick (partly pushed walks slower)
    local move = f * input.axis("back", "forward") + r * input.axis("left", "right")
    if move:length() > 1 then move = move:normalized() end

    local wp = self.weapons
    local speed = input.action("run") and math.max(n.run_speed, n.walk_speed + 0.1) or n.walk_speed
    if wp and wp.aiming then speed = n.walk_speed * 0.6 end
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

    -- Face the way we move, or the aim while a gun is up
    local hs = math.sqrt(self.vel.x * self.vel.x + self.vel.z * self.vel.z)
    if wp and wp.raise then
        self.yaw = self.yaw + wrap(game.camera_yaw() - self.yaw) * smooth(25, dt)
    elseif hs > 0.4 then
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
    self.weapons = n:find("Weapons")
    self.spawn, self.spawn_yaw = self.pos, self.yaw
    n.health = n.max_health
    self.hurt_t, self.flash, self.safe_t = 99, 0, 0
    game.follow(n, 6)
end

-- Damage other scripts left in pending_damage (and the push in hit_force)
local function take_damage(self, dt)
    local n = self.node
    self.hurt_t = self.hurt_t + dt
    self.flash = math.max(0, self.flash - dt * 2)
    self.safe_t = math.max(0, self.safe_t - dt)
    local dmg, push = n.pending_damage, n.hit_force
    if dmg > 0 or push:length() > 0 then
        n.pending_damage, n.hit_force = 0, vec3()
        if self.dead or self.car or self.safe_t > 0 then return end
        n.health = math.max(0, n.health - dmg)
        self.hurt_t, self.flash = 0, 1
        self.vel = self.vel + vec3(push.x, math.max(push.y, 0) + 2, push.z) * 0.12    -- knocked back
        self.grounded = false
        camera.shake(2.5, 0.25)
        if n.health <= 0 then
            self.dead, self.dead_t = true, 0
            game.set_follow_offset(vec3())
        end
    elseif not self.dead and self.hurt_t > REGEN_DELAY then
        n.health = math.min(n.max_health, n.health + REGEN_RATE * dt)
    end
end

-- Down: the body tips over, then the player gets up at the start
local function lie_down(self, dt)
    local n, j = self.node, self.joints
    self.dead_t = self.dead_t + dt
    local k = math.min(1, self.dead_t / 0.6)
    if j.Body then j.Body.rotation = vec3(-88 * k * k, 0, 0); j.Body.position = vec3(0, 0.15 * k, 0) end
    if n:has("CharacterController") then
        self.vel = vec3(self.vel.x * 0.9, self.vel.y - GRAVITY * dt, self.vel.z * 0.9)
        character.move(n, self.vel * dt)
        if character.grounded(n) and self.vel.y < 0 then self.vel.y = 0 end
    end
    if self.dead_t >= RESPAWN_TIME then
        self.dead = false
        n.health = n.max_health
        self.safe_t, self.hurt_t = 2, 99
        self.pos, self.yaw, self.vel = self.spawn, self.spawn_yaw, vec3()
        n:set_world_position(self.spawn)
        n.rotation = vec3(0, math.deg(self.yaw), 0)
        if j.Body then j.Body.rotation = vec3() end
    end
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
    take_damage(self, dt)
    if self.dead then lie_down(self, dt) return end
    game.set_fov((self.weapons and self.weapons.aiming) and 42 or 60)
    walk(self, dt)
end

function on_hud(self, w, h)
    if self.car then return end                       -- the car draws its own
    local n = self.node
    -- Red edges while hurt, and the health bar
    if self.flash > 0 then
        local a = math.floor(self.flash * 120)
        hud.rect(0, 0, w, 24, color(200, 0, 0, a)); hud.rect(0, h - 24, w, 24, color(200, 0, 0, a))
        hud.rect(0, 0, 24, h, color(200, 0, 0, a)); hud.rect(w - 24, 0, 24, h, color(200, 0, 0, a))
    end
    local frac = n.health / n.max_health
    hud.rect(20, h - 44, 260, 24, color(0, 0, 0, 150))
    hud.rect(23, h - 41, 254 * frac, 18, frac > 0.3 and color(90, 210, 90) or color(230, 70, 50))
    hud.text(string.format("%d", math.ceil(n.health)), 290, h - 44, 22)
    if self.dead then
        local msg = "YOU WERE DESTROYED"
        hud.text(msg, w / 2 - hud.text_width(msg, 40) / 2, h / 2 - 60, 40, color(255, 90, 70))
        return
    end
    local keys = "WASD move   Shift run   Space jump   E enter car"
    local guns = "LMB fire   RMB aim   R reload   1 / 2 / Q switch gun"
    hud.rect(10, 190, math.max(hud.text_width(keys, 16), hud.text_width(guns, 16)) + 28, 72, color(0, 0, 0, 115))
    hud.text("ON FOOT", 22, 196, 20, color(102, 191, 255))
    hud.text(keys, 22, 220, 16)
    hud.text(guns, 22, 240, 16)
    if nearest_car(self.pos) then
        local msg = "Press E to drive"
        local tw = hud.text_width(msg, 28)
        hud.rect(w / 2 - tw / 2 - 14, h - 130, tw + 28, 44, color(0, 0, 0, 128))
        hud.text(msg, w / 2 - tw / 2, h - 122, 28)
    end
end
