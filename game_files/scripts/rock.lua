-- rock.lua: a faceted boulder, about 2 m across with its center at the node.
-- Each seed gives a different shape. Used by prefabs/rock.prefab (a ProceduralMesh node).

params = {
    { "color", color(130, 122, 115) },
    { "seed", 0, min = 0, max = 99999 },
}

local RINGS, AROUND = 5, 7          -- rings from top to bottom, points around each ring

function build(node, mesh)
    local seed, col = node.seed, node.color
    -- A sphere of points, each pushed in or out by a hash of the seed
    local p = {}
    for i = 0, RINGS do
        p[i] = {}
        local t = math.pi * i / RINGS
        for j = 0, AROUND - 1 do
            local a = 2 * math.pi * j / AROUND
            local k
            if i == 0 or i == RINGS then k = 0.9 + 0.2 * hash(seed, i)       -- the two poles
            else k = 0.78 + 0.4 * hash(i * 13 + seed, j * 7 + 3) end
            p[i][j] = vec3(math.sin(t) * math.cos(a) * k, math.cos(t) * k, math.sin(t) * math.sin(a) * k)
        end
    end
    -- Two triangles per square between rings, wound counter-clockwise seen from outside
    for i = 0, RINGS - 1 do
        for j = 0, AROUND - 1 do
            local a, b = p[i][j], p[i][(j + 1) % AROUND]
            local c, d = p[i + 1][j], p[i + 1][(j + 1) % AROUND]
            if i < RINGS - 1 then mesh:triangle(a, d, c, col) end     -- the bottom ring meets at a point
            if i > 0 then mesh:triangle(a, b, d, col) end             -- so does the top one
        end
    end
end
