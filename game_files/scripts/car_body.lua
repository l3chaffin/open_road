-- car_body.lua: builds a sedan body (paint, glass and black trim) lofted from cross sections.
-- On the Shell node of prefabs/car.prefab. Car space: +Z forward, +X left, Y up from the ground.
-- The wheels, lamps and mirrors are separate nodes; car.lua moves them.

params = {
    { "paint", color(190, 18, 28) },
}

local Z_REAR, Z_FRONT, HALF_WB, WHEEL_R = -2.32, 2.32, 1.35, 0.34
local GLASS, TRIM = color(22, 28, 38), color(26, 26, 30)

local function lerp(a, b, t) return a + (b - a) * t end
local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function smoothstep(e0, e1, x) local t = clamp((x - e0) / (e1 - e0), 0, 1) return t * t * (3 - 2 * t) end
local function spow(x, p) local a = math.abs(x) ^ p; return x < 0 and -a or a end
local function cross(a, b) return vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x) end

-- Height of the beltline (where the windows start) along the car
local function belt_top(z)
    if z > 0.85 then return lerp(0.99, 0.86, (z - 0.85) / (Z_FRONT - 0.85)) end    -- the hood slopes down
    if z > -1.35 then return lerp(1.03, 0.99, (z + 1.35) / 2.2) end
    return lerp(1.03, 1.05, (-1.35 - z) / (-1.35 - Z_REAR))                         -- trunk deck
end

-- Bottom of the body, with arches over the wheels
local function body_bottom(z)
    local b = 0.30
    if z > 1.9 then b = lerp(0.30, 0.42, (z - 1.9) / (Z_FRONT - 1.9)) end
    if z < -1.9 then b = lerp(0.30, 0.46, (-1.9 - z) / (-1.9 - Z_REAR)) end
    local ar = 0.45
    for w = -1, 1, 2 do
        local dz = z - w * HALF_WB
        if math.abs(dz) < ar then b = math.max(b, WHEEL_R + math.sqrt(ar * ar - dz * dz)) end
    end
    return b
end

-- Lower body section at z: center height, half height, half width (rounded at both ends)
local function section(z)
    local top, bot = belt_top(z), body_bottom(z)
    local u = math.max(clamp((z - 1.62) / (Z_FRONT - 1.62), 0, 1), clamp((-1.80 - z) / (-1.80 - Z_REAR), 0, 1))
    local hw = 0.92 * math.max(1 - u ^ 5, 0) ^ 0.2
    local v = math.max(clamp((z - 2.10) / (Z_FRONT - 2.10), 0, 1), clamp((-2.06 - z) / (-2.06 - Z_REAR), 0, 1))
    local k = math.sqrt(math.max(1 - v * v, 0))
    return (top + bot) / 2, (top - bot) / 2 * k, hw
end

local BODY_N, CABIN_N = 4.6, 3.0

local function lower_point(z, t)
    local mid, hh, hw = section(z)
    local xs, ys = spow(math.cos(t), 2 / BODY_N), spow(math.sin(t), 2 / BODY_N)
    return vec3(hw * (1 - 0.05 * math.max(ys, 0)) * xs, mid + hh * ys, z)
end

local function roof_height(z)
    local s
    if z >= -0.05 then s = 1 - smoothstep(-0.05, 0.88, z)
    elseif z <= -0.80 then s = smoothstep(-1.42, -0.80, z)
    else s = 1 end
    return (0.42 + 0.012 * math.sin(clamp((z + 1.42) / 2.3, 0, 1) * math.pi)) * s
end

local function cabin_point(z, t)
    local _, _, hw = section(z)
    local belt = belt_top(z)
    local y0, top = belt - 0.12, belt + roof_height(z) - 0.012
    local xs, ys = spow(math.cos(t), 2 / CABIN_N), math.abs(math.sin(t)) ^ (2 / CABIN_N)
    local wt = 0.64 * (0.92 + 0.08 * clamp((z + 1.4) / 1.0, 0, 1))
    return vec3(lerp(hw * 0.86, wt, ys) * xs, lerp(y0, top, ys), z)
end

-- A triangle counter-clockwise seen from the side its normals point to (OpenGL front face)
local function tri(mesh, a, b, c, col, na, nb, nc)
    if cross(b - a, c - a):dot(na + nb + nc) >= 0 then mesh:triangle(a, b, c, col, na, nb, nc)
    else mesh:triangle(a, c, b, col, na, nc, nb) end
end

-- A grid of points (rows along z, columns around), smooth normals pointing away from `center(z)`,
-- and one quad per cell colored by `pick(center, normal, t)`
local function loft(mesh, rows, cols, z0, z1, t0, t1, point, center, pick, closed)
    local P, N = {}, {}
    for i = 0, rows - 1 do
        P[i] = {}
        local z = lerp(z0, z1, i / (rows - 1))
        for k = 0, cols do P[i][k] = point(z, lerp(t0, t1, k / cols)) end
    end
    for i = 0, rows - 1 do
        N[i] = {}
        local ip, im = math.min(i + 1, rows - 1), math.max(i - 1, 0)
        for k = 0, cols do
            local kp, km
            if closed then kp, km = (k + 1) % cols, (k - 1) % cols else kp, km = math.min(k + 1, cols), math.max(k - 1, 0) end
            local n = cross(P[ip][k] - P[im][k], P[i][kp] - P[i][km]):normalized()
            local radial = P[i][k] - center(P[i][k].z)
            if i == 0 then radial.z = radial.z - 0.2 elseif i == rows - 1 then radial.z = radial.z + 0.2 end
            if n:dot(radial) < 0 then n = -n end
            if n:length() < 0.5 then n = radial:normalized() end
            N[i][k] = n
        end
    end
    for i = 0, rows - 2 do
        for k = 0, cols - 1 do
            local a, b, c, d = P[i][k], P[i + 1][k], P[i + 1][k + 1], P[i][k + 1]
            local na, nb, nc, nd = N[i][k], N[i + 1][k], N[i + 1][k + 1], N[i][k + 1]
            local col = pick((a + b + c + d) * 0.25, (na + nb + nc + nd):normalized(), lerp(t0, t1, (k + 0.5) / cols))
            tri(mesh, a, b, c, col, na, nb, nc)
            tri(mesh, a, c, d, col, na, nc, nd)
        end
    end
end

function build(node, mesh)
    local paint = node.paint
    -- Lower body: paint, with black underbody and wheel arches
    loft(mesh, 72, 36, Z_REAR, Z_FRONT, 0, 2 * math.pi, lower_point,
        function(z) local mid = section(z) return vec3(0, mid, z) end,
        function(c, n) return n.y < -0.55 and TRIM or paint end, true)
    -- Cabin: windshield, side and rear windows, B-pillar trim, painted roof and pillars
    loft(mesh, 56, 20, -1.42, 0.88, 0, math.pi, cabin_point,
        function(z) return vec3(0, belt_top(z) - 0.2, z) end,
        function(c, n, t)
            if c.y < belt_top(c.z) + 0.035 then return paint end
            local side = t < 0.62 or t > math.pi - 0.62
            if side then
                if math.abs(c.z + 0.30) < 0.05 then return TRIM end
                if c.z > -1.10 and c.z < 0.72 then return GLASS end
                return paint
            end
            if t > 0.78 and t < math.pi - 0.78 then
                if c.z > -0.03 and c.z < 0.86 then return GLASS end
                if c.z < -0.82 and c.z > -1.38 then return GLASS end
            end
            return paint
        end, false)
    -- Grille and bumpers
    mesh:shape("Box", vec3(0, 0.62, 2.27), vec3(0.62, 0.12, 0.06), TRIM)
    mesh:shape("Box", vec3(0, 0.40, 2.30), vec3(1.5, 0.1, 0.08), TRIM)
    mesh:shape("Box", vec3(0, 0.45, -2.30), vec3(1.5, 0.1, 0.08), TRIM)
end
