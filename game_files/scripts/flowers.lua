-- flowers.lua: a cluster of small flowers on the ground around the node.
-- Each seed gives a different layout. Used by prefabs/flowers.prefab (a ProceduralMesh node).

params = {
    { "color", color(240, 60, 70), label = "Flower Color" },
    { "count", 7, min = 1, max = 40 },
    { "radius", 1.5, min = 0.2, max = 6 },
    { "seed", 0, min = 0, max = 99999 },
}

local STEM, MIDDLE = color(60, 140, 50), color(250, 200, 40)

function build(node, mesh)
    local r = random(node.seed)
    for k = 1, node.count do
        local a, d = r:float(0, 2 * math.pi), math.sqrt(r:float()) * node.radius
        local x, z = math.cos(a) * d, math.sin(a) * d
        local s = r:float(0.12, 0.2) * 0.8          -- size of the head
        local h = r:float(0.26, 0.4)                -- height of the stem
        local tilt = vec3(math.deg(r:float(-0.4, 0.4)), math.deg(r:float(0, 6)), math.deg(r:float(-0.4, 0.4)))
        -- "Tiny" shapes have very few triangles: right for hundreds of small parts
        mesh:shape("Tiny Cylinder", vec3(x, (h - 0.05) / 2, z), vec3(0.03, h + 0.05, 0.03), STEM)
        mesh:shape("Tiny Sphere", vec3(x, h, z), vec3(2 * s, 0.5 * s, 2 * s), node.color, tilt)
        mesh:shape("Tiny Sphere", vec3(x, h + 0.02, z), vec3(0.7 * s, 0.4 * s, 0.7 * s), MIDDLE)
    end
end
