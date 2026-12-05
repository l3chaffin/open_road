-- player.lua: the player. WASD walks (relative to the camera), Shift runs, Space jumps.
-- E gets into a car that is close by, and out again once it is slow.
-- On the Player node of prefabs/player.prefab. Speeds come from its Character component.

local GRAVITY = 20

local function smooth(rate, dt) return 1 - math.exp(-rate * dt) end
local function wrap(a) return (a + math.pi) % (2 * math.pi) - math.pi end

local function nearest_car(pos)
    local best, best_d = nil, 3.8
    for _, car in ipairs(scene.all("Car")) do
        local d = car:world_position():distance(pos)
        if d < best_d and car.visible then best, best_d = car, d end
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
    self.node.visible = true
    game.follow(self.node, 6)
end

local function walk(self, dt)
    local n = self.node
    local yaw = game.camera_yaw()
    local f = vec3(math.sin(yaw), 0, math.cos(yaw))
    local r = vec3(-math.cos(yaw), 0, math.sin(yaw))
    local move = vec3()
    if input.down("w") or input.down("up") then move = move + f end
    if input.down("s") or input.down("down") then move = move - f end
    if input.down("d") or input.down("right") then move = move + r end
    if input.down("a") or input.down("left") then move = move - r end
    move = move:normalized()

    local speed = input.down("shift") and math.max(n.run_speed, n.walk_speed + 0.1) or n.walk_speed
    local k = smooth(self.grounded and 12 or 2, dt)
    self.vel.x = self.vel.x + (move.x * speed - self.vel.x) * k
    self.vel.z = self.vel.z + (move.z * speed - self.vel.z) * k
    if self.grounded and input.pressed("space") then
        self.vel.y = n.jump_velocity
        self.grounded = false
    end
    self.vel.y = self.vel.y - GRAVITY * dt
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

    -- Face the way we move
    local hs = math.sqrt(self.vel.x * self.vel.x + self.vel.z * self.vel.z)
    if hs > 0.4 then
        self.yaw = self.yaw + wrap(math.atan(self.vel.x, self.vel.z) - self.yaw) * smooth(12, dt)
    end

    n:set_world_position(self.pos)
    n.rotation = vec3(0, math.deg(self.yaw), 0)
    n.airborne = not self.grounded      -- the Character pose: legs tucked in the air
end

function on_start(self)
    local p = self.node:world_position()
    self.pos = vec3(p.x, scene.ground_height(p.x, p.z), p.z)
    self.vel = vec3()
    self.yaw = math.rad(self.node.rotation.y)
    self.grounded = true
    game.follow(self.node, 6)
end

function on_update(self, dt)
    if self.car and not self.car:exists() then        -- the car was deleted while we drove it
        self.car = nil
        self.node.visible = true
        game.follow(self.node, 6)
    end
    if self.car then
        if input.pressed("e") and math.abs(self.car.speed) < 5 then
            leave(self)
        else
            self.pos = self.car:world_position()    -- ride along (hidden)
            self.node:set_world_position(self.pos)
            return
        end
    elseif input.pressed("e") then
        local car = nearest_car(self.pos)
        if car then enter(self, car) return end
    end
    walk(self, dt)
end
