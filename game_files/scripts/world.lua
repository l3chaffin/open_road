-- world.lua: generates the Open Road world. The editor's "generate default scene" and
-- player.exe (with no scene file, or with --generate) run generate().
--
-- It builds the scene from engine nodes and prefabs:
--   WorldEnvironment   time of day, fog, clouds
--   Terrain            hills and edge mountains (scripts/terrain.lua)
--   Water              a lake level
--   Road               a closed Path through 64 points; it follows the terrain and flattens it
--   then the car and player at the start of the road, hostile robots up ahead, trees, rocks,
--   flowers, bushes, houses and street lamps along the road, a windmill, crates, and invisible
--   walls at the world's edges.
-- Every random choice comes from one seeded generator, so the world is the same every time.

local HALF = 300                -- the world spans -HALF..HALF on x and z
local ROAD_HALF = 5             -- half the road's width
local WATER = -3                -- water level
local rng = random(1234)

local function rand(a, b) return rng:float(a, b) end
local function pick(list) return list[rng:int(1, #list)] end
local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function mix(a, b, t)
    t = clamp(t, 0, 1)
    return color(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t)
end

local road                      -- the road's Path node
local blockers = {}             -- nodes with colliders placed so far: { x, z, reach }

local function road_distance(x, z) return road:path_closest(vec3(x, 0, z)) end

-- A spot away from the edges and the road, high enough and flat enough
local function free_spot(x, z, min_road, min_h, min_ny)
    if math.abs(x) > HALF - 15 or math.abs(z) > HALF - 15 then return false end
    if scene.ground_height(x, z) < min_h then return false end
    if scene.ground_normal(x, z).y < min_ny then return false end
    return road_distance(x, z) >= min_road
end

local function random_spot() return rand(-HALF + 20, HALF - 20), rand(-HALF + 20, HALF - 20) end

-- Remember a placed node that blocks movement (houses keep clear of it)
local function block(n)
    if not n.enabled then return end
    local s, sc = n.size, n.scale
    blockers[#blockers + 1] = { n.position.x, n.position.z, 0.5 * math.max(s.x, s.z) * math.max(sc.x, sc.z) }
end

local function near_blocker(x, z, margin)
    for _, b in ipairs(blockers) do
        local dx, dz = b[1] - x, b[2] - z
        if math.sqrt(dx * dx + dz * dz) < b[3] + margin then return true end
    end
    return false
end

local function place(prefab, parent, name, x, z, yaw)
    local n = scene.instantiate(prefab, parent, name)
    n.position = vec3(x, 0, z)                  -- prefabs snap to the ground: y is above it
    n.rotation = vec3(0, yaw or 0, 0)
    return n
end

-- The prefab's parts Leaves1, Leaves2... each a little lighter or darker than c
local function set_leaves(n, c, count, vary)
    for k = 1, count do
        local part = n:find("Leaves" .. k)
        if part then
            local v = mix(c, color(255, 255, 220), rand(0, vary))
            part.color = mix(v, color(0, 0, 0), rand(0, vary * 0.6))
        end
    end
end

-- A road point s meters along, its direction, and the direction to its right
local function road_frame(s)
    local p, t = road:path_point(s)
    return p, t, vec3(-t.z, 0, t.x)
end

-- ---------------------------------------------------------------------------------------------

local function make_land(world)
    local env = scene.create("WorldEnvironment", world, "Environment")
    env.start_hour = 16.3
    env.day_minutes = 12
    env.clouds = 40

    local terrain = scene.create("Terrain", world, "Terrain")
    terrain.script = "scripts/terrain.lua"
    terrain.size = 2 * HALF
    terrain.resolution = 240

    local water = scene.create("Water", world, "Water")
    water.position = vec3(0, WATER, 0)
    water.size = 2 * HALF

    road = scene.create("Path", world, "Road")
    road.closed = true
    road.width = 2 * ROAD_HALF
    road.min_height = WATER + 2.5
    road.smoothing = 16
    for i = 0, 63 do
        local t = 2 * math.pi * i / 64
        local r = 160 + 30 * math.sin(2 * t + 0.5) + 18 * math.sin(3 * t + 1.7) + 7 * math.sin(5 * t + 0.3)
        scene.create("Node3D", road, "Point" .. (i + 1)).position = vec3(r * math.cos(t), 0, r * math.sin(t))
    end
    scene.sync()                                -- builds the terrain and the road: heights from here on
end

-- The car in the right lane near the start of the road, the player beside it
local function spawn_car_and_player(world)
    local t0 = 2 * math.pi * 40 / 1100
    local r0 = 160 + 30 * math.sin(2 * t0 + 0.5) + 18 * math.sin(3 * t0 + 1.7) + 7 * math.sin(5 * t0 + 0.3)
    local _, _, s0 = road:path_closest(vec3(r0 * math.cos(t0), 0, r0 * math.sin(t0)))
    local p, t, right = road_frame(s0)
    local start = p - right * 2.2
    local yaw = math.atan(t.x, t.z)
    local car = place("prefabs/car.prefab", world, "Car", start.x, start.z, math.deg(yaw))
    block(car)
    local left = vec3(math.cos(yaw), 0, -math.sin(yaw))
    local pp = start + left * 4 - t * 3
    place("prefabs/player.prefab", world, "Player", pp.x, pp.z, math.deg(yaw))
    local rp = pp + left * 3 + t * 2                -- an animated robot pacing beside the road (scripts/robot.lua)
    place("prefabs/robot.prefab", world, "Robot", rp.x, rp.z, math.deg(yaw))
    -- Hostile robots up the road (scripts/bad_robot.lua), facing the player; no random numbers,
    -- so the rest of the world stays the same
    for i, o in ipairs({ { 6, 26 }, { 9, 30 }, { 3, 33 } }) do
        local bp = pp + left * o[1] + t * o[2]
        place("prefabs/bad_robot.prefab", world, "BadRobot" .. i, bp.x, bp.z, math.deg(yaw) + 180)
    end
    return start, t, yaw
end

local function scatter_trees(group)
    local palette = {
        color(70, 155, 60), color(130, 195, 60), color(235, 135, 40), color(210, 60, 50),
        color(245, 160, 200), color(245, 205, 60), color(160, 100, 185), color(80, 170, 70) }
    local n = 0
    for _ = 1, 20000 do
        if n >= 520 then break end
        local x, z = random_spot()
        if free_spot(x, z, ROAD_HALF + 6, WATER + 0.8, 0.82)
            and not (fbm(x * 0.012 + 9, z * 0.012 + 4) < -0.15 and rand() < 0.8) then   -- clearings
            local pine = scene.ground_height(x, z) > 16 or rand() < 0.35
            n = n + 1
            local o = place(pine and "prefabs/pine_tree.prefab" or "prefabs/broadleaf_tree.prefab", group, "Tree" .. n, x, z, rand(0, 360))
            local h = rand(0.8, 1.4)
            o.scale = vec3(h, h, h)
            if pine then set_leaves(o, mix(color(30, 105, 60), color(60, 140, 80), rand()), 3, 0.12)
            else set_leaves(o, pick(palette), 4, 0.18) end
            block(o)
        end
    end
end

local function scatter_rocks(group)
    local n = 0
    for _ = 1, 5000 do
        if n >= 160 then break end
        local x, z = random_spot()
        if free_spot(x, z, ROAD_HALF + 4, WATER - 2, 0.5) then
            local s = rand(0.6, 2.4)
            n = n + 1
            local o = place("prefabs/rock.prefab", group, "Rock" .. n, x, z)
            o.position = vec3(x, 0.15 * s, z)
            o.rotation = vec3(rand(-15, 15), rand(0, 360), rand(-15, 15))
            o.scale = vec3(s * rand(0.9, 1.3), s * rand(0.7, 1.0), s * rand(0.9, 1.2))
            o.color = mix(color(120, 116, 112), color(165, 105, 75), rand())     -- parameters of scripts/rock.lua
            o.seed = rng:int(0, 99999)                                        -- a different boulder
            if s <= 1 then o.enabled = false end                              -- small rocks do not block
            block(o)
        end
    end
end

local function scatter_flowers_and_bushes(flowers, bushes)
    local colors = { color(240, 60, 70), color(255, 215, 40), color(250, 250, 250), color(170, 90, 230),
                     color(70, 130, 245), color(255, 120, 190), color(255, 150, 40) }
    local n = 0
    for _ = 1, 20000 do
        if n >= 700 then break end
        local x, z = random_spot()
        if free_spot(x, z, ROAD_HALF + 2.5, WATER + 1, 0.85) then
            n = n + 1
            local o = place("prefabs/flowers.prefab", flowers, "Flowers" .. n, x, z)
            o.color = pick(colors)                      -- parameters of scripts/flowers.lua
            o.count = rng:int(4, 9)
            o.seed = rng:int(0, 99999)
        end
    end
    n = 0
    for _ = 1, 8000 do
        if n >= 260 then break end
        local x, z = random_spot()
        if free_spot(x, z, ROAD_HALF + 3.5, WATER + 0.8, 0.8) then
            n = n + 1
            local o = place("prefabs/bush.prefab", bushes, "Bush" .. n, x, z, rand(0, 360))
            local s = rand(0.8, 1.2)
            o.scale = vec3(s, s * rand(0.85, 1.1), s)
            set_leaves(o, mix(color(50, 130, 60), color(110, 170, 60), rand()), 3, 0.15)
        end
    end
end

local function place_houses(group)
    local walls = { color(80, 200, 200), color(250, 130, 110), color(250, 220, 90),
                    color(190, 160, 230), color(140, 220, 150), color(250, 250, 245) }
    local roofs = { color(190, 55, 45), color(60, 80, 150), color(120, 70, 50), color(40, 120, 110) }
    local length, n = road:path_length(), 0
    for _ = 1, 4000 do
        if n >= 14 then break end
        local p, _, right = road_frame(rand(0, length))
        local side = rng:int(0, 1) == 0 and -1 or 1
        local q = p + right * (side * rand(ROAD_HALF + 13, ROAD_HALF + 22))
        if free_spot(q.x, q.z, ROAD_HALF + 11, WATER + 1.5, 0.9) and not near_blocker(q.x, q.z, 7) then
            n = n + 1
            local face = -right * side                  -- the front door faces the road
            local o = place("prefabs/house.prefab", group, "House" .. n, q.x, q.z, math.deg(math.atan(face.x, face.z)))
            o.scale = vec3(rand(6, 9) / 7, rand(3.2, 4.2) / 3.6, rand(5, 7) / 6)     -- the prefab is 7 x 3.6 x 6 m
            o:find("Walls").color = pick(walls)
            o:find("Roof").color = pick(roofs)
            block(o)
        end
    end
end

local function place_street_lamps(group)
    local length, n = road:path_length(), 0
    for s = 0, length - 1, 34 do
        if n >= 64 then break end
        local p, _, right = road_frame(s)
        local side = n % 2 == 1 and 1 or -1
        local b = p + right * (side * (ROAD_HALF + 1.8))
        local arm = -right * side                       -- the arm reaches over the road
        n = n + 1
        block(place("prefabs/street_lamp.prefab", group, "StreetLamp" .. n, b.x, b.z, math.deg(math.atan(arm.x, arm.z))))
    end
end

-- A windmill on the highest flat spot near the road, its sails toward the road; crates by the car.
-- The top crate overrides its prefab: no collision, and a Script that makes it hop.
local function place_models(group, start, fwd, yaw)
    local length = road:path_length()
    local best, best_h
    local found = 0
    for _ = 1, 4000 do
        if found >= 40 then break end
        local p, _, right = road_frame(rand(0, length))
        local side = rng:int(0, 1) == 0 and -1 or 1
        local q = p + right * (side * rand(ROAD_HALF + 16, ROAD_HALF + 30))
        if free_spot(q.x, q.z, ROAD_HALF + 14, WATER + 2, 0.94) and not near_blocker(q.x, q.z, 9) then
            found = found + 1
            local h = scene.ground_height(q.x, q.z)
            if not best_h or h > best_h then best, best_h = q, h end
        end
    end
    if best then
        local _, rp = road:path_closest(best)
        block(place("prefabs/windmill.prefab", group, "Windmill", best.x, best.z, math.deg(math.atan(rp.x - best.x, rp.z - best.z))))
    end

    local left = vec3(math.cos(yaw), 0, -math.sin(yaw))
    for attempt = 0, 5 do
        local side = attempt % 2 == 1 and -1 or 1
        local c = start + left * (side * (ROAD_HALF + 3)) + fwd * (8 + (attempt // 2) * 6)
        if not near_blocker(c.x, c.z, 2.5) and scene.ground_height(c.x, c.z) >= WATER + 0.5 and road_distance(c.x, c.z) >= ROAD_HALF + 1.5 then
            local stack = { { -0.6, 0, 0 }, { 0.6, 0, 0.1 }, { 0, 1, 0 } }
            for k = 1, 3 do
                local s = stack[k]
                local p = c + left * s[1] + fwd * s[3]
                local o = place("prefabs/crate.prefab", group, "Crate" .. k, p.x, p.z, math.deg(yaw) + (k == 3 and 25 or (k - 1) * 6))
                o.position = vec3(p.x, s[2], p.z)
                if k == 3 then
                    o.enabled = false                   -- overrides: saved in the scene, not the prefab
                    o:add("Script")
                    o.script = "scripts/hop.lua"        -- hops when the player comes close
                end
            end
            break
        end
    end
end

-- Invisible walls just inside the terrain's edges: Node3D nodes with only a box Collider
local function place_world_edges(world)
    local g = scene.create("Node3D", world, "WorldEdges")
    local len = 2 * HALF + 20
    local names = { "EdgeNorth", "EdgeSouth", "EdgeEast", "EdgeWest" }
    for k = 1, 4 do
        local o = scene.create("Node3D", g, names[k])
        local s = k % 2 == 1 and 1 or -1
        if k <= 2 then o.position = vec3(0, 0, s * HALF) else o.position = vec3(s * HALF, 0, 0) end
        o:add("Collider")
        o.size = k <= 2 and vec3(len, 400, 10) or vec3(10, 400, len)
    end
end

function generate()
    local world = scene.create("Node3D", nil, "World")
    make_land(world)
    local start, fwd, yaw = spawn_car_and_player(world)
    local trees = scene.create("Node3D", world, "Trees")
    local rocks = scene.create("Node3D", world, "Rocks")
    local flowers = scene.create("Node3D", world, "Flowers")
    local bushes = scene.create("Node3D", world, "Bushes")
    local houses = scene.create("Node3D", world, "Houses")
    local lamps = scene.create("Node3D", world, "StreetLamps")
    local models = scene.create("Node3D", world, "Models")
    scatter_trees(trees)
    scatter_rocks(rocks)
    scatter_flowers_and_bushes(flowers, bushes)
    place_houses(houses)
    place_street_lamps(lamps)
    place_models(models, start, fwd, yaw)
    place_world_edges(world)
end
