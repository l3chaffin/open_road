-- terrain.lua: rolling hills with a ring of mountains at the edge, for a Terrain node.
-- height(node, x, z) gives the shape and ground_color(...) the colors: grass, flower meadows,
-- sand and water near water_level, rock on steep slopes, snow up high and dirt beside roads.
-- x and z are world coordinates; the mountains ring the world's center (0, 0).

params = {
    { "hill_height", 24.0, min = 0, max = 200 },
    { "mountain_height", 55.0, min = 0, max = 400 },
    { "mountain_start", 225.0, min = 0, max = 5000, label = "Mountains From (m)" },
    { "mountain_end", 300.0, min = 1, max = 5000, label = "Mountains Full At (m)" },
    { "water_level", -3.0, min = -100, max = 100 },
    { "snow_height", 40.0, min = -100, max = 1000 },
    { "road_half_width", 5.0, min = 0, max = 50, label = "Road Half Width (dirt)" },
}

local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function smoothstep(e0, e1, x) local t = clamp((x - e0) / (e1 - e0), 0, 1) return t * t * (3 - 2 * t) end
local function mix(a, b, t)
    t = clamp(t, 0, 1)
    return color(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t)
end

function height(node, x, z)
    local h = fbm(x * 0.007, z * 0.007) * node.hill_height
    h = h + 7 * math.sin(x * 0.013 + 1.3) * math.cos(z * 0.011 - 0.7)
    h = h + fbm(x * 0.04 + 40, z * 0.04) * 2
    local edge = math.max(math.sqrt(x * x + z * z), math.max(math.abs(x), math.abs(z)) * 0.98)
    local m0 = node.mountain_start
    return h + smoothstep(m0, math.max(node.mountain_end, m0 + 1), edge) * (node.mountain_height + 25 * fbm(x * 0.02, z * 0.02))
end

local GRASS1, GRASS2, GRASS3 = color(72, 158, 48), color(132, 188, 52), color(40, 124, 74)
local PURPLE, YELLOW, PINK = color(165, 120, 215), color(238, 200, 60), color(240, 140, 185)
local SAND, WET_SAND, DEEP = color(232, 210, 160), color(200, 185, 140), color(70, 140, 140)
local ROCK1, ROCK2 = color(118, 108, 100), color(176, 92, 58)
local SNOW, DIRT = color(245, 248, 255), color(150, 128, 96)

-- h: height above the node; slope: 0 flat .. 1 vertical; road: meters to the nearest road
function ground_color(node, x, z, h, slope, road)
    local c = mix(GRASS1, GRASS2, fbm(x * 0.03 + 50, z * 0.03) * 0.5 + 0.5)
    c = mix(c, GRASS3, fbm(x * 0.05 - 20, z * 0.05 + 70) * 1.5)
    local m = fbm(x * 0.018 + 300, z * 0.018 - 100)            -- flower meadows
    if m > 0.25 then
        local sel = fbm(x * 0.006 - 77, z * 0.006 + 33)
        local mc = sel < -0.15 and PURPLE or (sel < 0.15 and YELLOW or PINK)
        c = mix(c, mc, math.min((m - 0.25) * 3, 1) * 0.75)
    end
    local wl = node.water_level
    if h < wl + 1.6 then c = mix(SAND, c, (h - (wl + 0.3)) / 1.3) end
    if h < wl then c = mix(WET_SAND, DEEP, (wl - h) / 4) end
    if slope > 0.26 then
        c = mix(c, mix(ROCK1, ROCK2, fbm(x * 0.05 + 11, z * 0.05 - 5) * 0.5 + 0.5), (slope - 0.26) * 3.5)
    end
    local snow = node.snow_height
    if h > snow then c = mix(c, SNOW, (h - snow) / 8) end
    local rw = node.road_half_width
    if road < rw + 3.5 then c = mix(DIRT, c, (road - (rw + 1)) / 2.5) end
    local j = (hash(x * 3.1, z * 2.7) - 0.5) * 16
    return color(clamp(c.r + j, 0, 255), clamp(c.g + j, 0, 255), clamp(c.b + j * 0.5, 0, 255))
end
