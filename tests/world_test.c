// World test: Terrain (heights and colors from a Lua file, ground snapping), Path (curve, terrain
// following, flattening, queries from C and Lua), WorldEnvironment read by the play session,
// saving and loading them, and the world generator scripts/world.lua.
#include "test.h"
#include "lua.h"
#include "lauxlib.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }
static int CountPrefix(const char *prefix)
{
    int n = 0;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        if (o && strncmp(o->name, prefix, strlen(prefix)) == 0 && o->name[strlen(prefix)] >= '0' && o->name[strlen(prefix)] <= '9') n++;
    }
    return n;
}

int main(void)
{
    Test_Open("world_test");
    Script_SetLogFunc(LogCb);
    Play_Init();

    // ---- a terrain from a small height script ----
    SaveFileText(Data_Path("scripts/_hills.lua"),
        "params = { { \"amp\", 4.0 } }\n"
        "function height(node, x, z) return node.amp * math.sin(x * 0.1) + 0.05 * z end\n");
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int ter = Scene_Create(CLS_TERRAIN, root);
    TerrainData *td = TERRAIN_DATA(Scene_Get(ter));
    snprintf(td->path, OBJ_NAME, "scripts/_hills.lua");
    td->size = 200; td->resolution = 100;
    int tree = Prefab_Instantiate("prefabs/pine_tree.prefab", root);
    CHECK(tree >= 0, "a prefab that snaps to the ground");
    Scene_Get(tree)->pos = (Vector3){ 15.7f, 0, 20 };
    Scene_Sync();
    float h = Scene_GroundHeight(15.7f, 20);
    float want = 4*sinf(1.57f) + 1;
    CHECK(fabsf(h - want) < 0.15f, "ground height %.3f, expected about %.3f", h, want);
    CHECK(fabsf(Scene_WorldPos(tree).y - h) < 0.01f, "the tree stands on the terrain (%.3f)", Scene_WorldPos(tree).y);
    CHECK(Scene_GroundHeight(500, 500) == 0, "no ground outside the terrain");
    Vector3 n = Scene_GroundNormal(0, 20);
    CHECK(n.x < -0.2f && n.y > 0.8f, "the ground normal leans away from the slope (%.2f %.2f %.2f)", n.x, n.y, n.z);
    // A parameter change rebuilds the terrain and moves what stands on it
    const PropDesc *pd;
    float *amp = (float *)Obj_FindProp(Scene_Get(ter), "amp", &pd);
    CHECK(amp && *amp == 4 && (pd->flags & PROP_PARAM), "the script's parameter is a property");
    if (amp) *amp = 8;
    Scene_Sync();
    CHECK(fabsf(Scene_WorldPos(tree).y - (8*sinf(1.57f) + 1)) < 0.2f, "after amp = 8 the tree is at %.2f", Scene_WorldPos(tree).y);

    // ---- a path that follows and flattens the terrain ----
    int path = Scene_Create(CLS_PATH, root);
    PathData *pdat = PATH_DATA(Scene_Get(path));
    pdat->closed = false;
    for (int i = 0; i < 4; i++) Scene_Get(Scene_Create(CLS_NODE3D, path))->pos = (Vector3){ -60.0f + i*40, 0, -40 };
    Scene_Sync();
    float len = Path_Length(path);
    CHECK(fabsf(len - 120) < 1, "path length %.2f (four points 40 m apart)", len);
    Vector3 p, t;
    CHECK(Path_PointAt(path, 60, &p, &t) && fabsf(p.x) < 0.6f && fabsf(p.z + 40) < 0.1f && t.x > 0.99f, "point 60 m along: %.2f %.2f, direction %.2f", p.x, p.z, t.x);
    float roadH = p.y, ground = Scene_GroundHeight(p.x, p.z);
    CHECK(fabsf(ground - roadH) < 0.3f, "the terrain is flattened to the road (%.2f vs %.2f)", ground, roadH);
    Vector3 q; float s;
    float d = Path_Closest(path, (Vector3){ 10, 0, -30 }, &q, &s);
    CHECK(fabsf(d - 10) < 0.05f && fabsf(s - 70) < 0.6f, "closest: %.2f m away, %.2f m along", d, s);
    float nd;
    CHECK(Path_Nearest((Vector3){ 0, 0, 0 }, &nd) == path && fabsf(nd - 40) < 0.05f, "nearest path %.2f m away", nd);
    // The smoothed height ignores the hills' bumps (8 m sine waves): far flatter than the terrain
    float lo = 1e9f, hi = -1e9f;
    for (float a = 20; a < 100; a += 2) { Path_PointAt(path, a, &p, NULL); lo = fminf(lo, p.y); hi = fmaxf(hi, p.y); }
    CHECK(hi - lo < 6, "the road is smoothed (heights %.2f .. %.2f)", lo, hi);
    pdat->minHeight = 50;
    Scene_Sync();
    Path_PointAt(path, 60, &p, NULL);
    CHECK(fabsf(p.y - 50) < 0.01f && Scene_GroundHeight(p.x, p.z) > 49.5f, "min_height raises the road and the ground under it (%.2f)", p.y);

    // ---- the same from Lua (in a generator, which has the full scene API) ----
    SaveFileText(Data_Path("scripts/_query.lua"),
        "function generate()\n"
        "  local path = scene.all('Path')[1]\n"
        "  local d, q, s = path:path_closest(vec3(10, 0, -30))\n"
        "  assert(math.abs(d - 10) < 0.05, 'closest ' .. d)\n"
        "  local p, t = path:path_point(60)\n"
        "  assert(math.abs(p.y - 50) < 0.01 and t.x > 0.99, 'path_point')\n"
        "  assert(math.abs(path:path_length() - 120) < 1, 'path_length')\n"
        "  local near, nd = scene.nearest_path(vec3(0, 0, 0))\n"
        "  assert(near == path and math.abs(nd - 40) < 0.05, 'nearest_path')\n"
        "  assert(scene.ground_normal(0, 0).y > 0.5, 'ground_normal')\n"
        "  local a, b = noise(1.5, 2.5), fbm(1.5, 2.5)\n"
        "  assert(a >= -1 and a <= 1 and b >= -1 and b <= 1 and fbm(1.5, 2.5, 2) ~= b, 'noise')\n"
        "  local env = scene.create('WorldEnvironment', nil, 'Env')\n"
        "  env.start_hour = 9.5\n"
        "  env.time_flows = false\n"
        "end\n");
    CHECK(Script_RunGenerator("scripts/_query.lua"), "the Lua path and noise functions");

    // ---- the environment drives the play session ----
    static PlaySession ps;
    Play_Begin(&ps);
    CHECK(fabsf(ps.timeOfDay - 9.5f) < 0.01f && ps.timePaused, "start hour %.2f from the WorldEnvironment", ps.timeOfDay);
    Play_End(&ps);
    CHECK(Scene_Environment() && Scene_Environment()->fogDensity > 0, "Scene_Environment");

    // ---- saved and loaded ----
    char file[DATA_PATH_MAX];
    snprintf(file, sizeof(file), "%s", Data_Path("_world_test.scene"));
    CHECK(Scene_Save(file), "save");
    char *text = LoadFileText(file);
    CHECK(text && strstr(text, "class=\"Terrain\"") && strstr(text, "amp = 8") && strstr(text, "min_height = 50"), "terrain and path values in the file");
    UnloadFileText(text);
    CHECK(Scene_Load(file), "load");
    Scene_Sync();
    path = Scene_FindClass(CLS_PATH);
    CHECK(path >= 0 && fabsf(Path_Length(path) - 120) < 1, "the path after loading");
    Path_PointAt(path, 60, &p, NULL);
    CHECK(fabsf(Scene_GroundHeight(p.x, p.z) - 50) < 0.5f, "the flattened terrain after loading");
    remove(file);

    // ---- a script error in height() is reported and leaves the terrain flat ----
    SaveFileText(Data_Path("scripts/_bad.lua"), "function height(node, x, z) return nil + 1 end\n");
    Scene_Clear();
    ter = Scene_Create(CLS_TERRAIN, -1);
    snprintf(TERRAIN_DATA(Scene_Get(ter))->path, OBJ_NAME, "scripts/_bad.lua");
    int before = errors;
    Scene_Sync();
    CHECK(errors == before + 1 && Scene_GroundHeight(3, 3) == 0, "one error, flat terrain (%d errors)", errors - before);
    errors = before;

    // ---- the world generator ----
    double t0 = GetTime();
    CHECK(Play_GenerateScene("scripts/world.lua"), "scripts/world.lua builds the world");
    double secs = GetTime() - t0;
    printf("generated in %.2f s: %d trees, %d rocks, %d flowers, %d bushes, %d houses, %d lamps\n", secs,
           CountPrefix("Tree"), CountPrefix("Rock"), CountPrefix("Flowers"), CountPrefix("Bush"), CountPrefix("House"), CountPrefix("StreetLamp"));
    CHECK(CountPrefix("Tree") == 520 && CountPrefix("Rock") == 160 && CountPrefix("Flowers") == 700 && CountPrefix("Bush") == 260, "scenery counts");
    CHECK(CountPrefix("House") > 8 && CountPrefix("StreetLamp") > 20 && CountPrefix("Crate") == 3 && Find("Windmill") >= 0, "houses, lamps, crates and windmill");
    CHECK(Find("EdgeNorth") >= 0 && COLLIDER_DATA(Scene_Get(Find("EdgeWest"))), "world edges");
    int car = Find("Car"), road = Find("Road"), player = Find("Player");
    CHECK(car >= 0 && road >= 0 && player >= 0, "car, road and player");
    if (car >= 0 && road >= 0)
    {
        float cd = Path_Closest(road, Scene_WorldPos(car), NULL, NULL);
        CHECK(cd > 1.5f && cd < 3, "the car is in the right lane (%.2f m from the center)", cd);
        Vector3 cp = Scene_WorldPos(car);
        CHECK(fabsf(cp.y - Scene_GroundHeight(cp.x, cp.z)) < 0.01f && cp.y > -0.6f, "the car is on the ground above the water (%.2f)", cp.y);
        CHECK(Vector3Distance(cp, Scene_WorldPos(player)) < 7, "the player is beside the car");
    }
    CHECK(Path_Length(road) > 900 && Path_Length(road) < 1300, "the road is about a kilometer long (%.0f m)", Path_Length(road));
    float hi2 = -1e9f;
    for (int i = -280; i <= 280; i += 40) hi2 = fmaxf(hi2, Scene_GroundHeight((float)i, 290));
    CHECK(hi2 > 30, "mountains at the edge (%.1f m)", hi2);
    CHECK(Scene_Environment() && fabsf(Scene_Environment()->startHour - 16.3f) < 0.01f, "the environment's start hour");
    // Generated twice: the same world
    Vector3 tree1 = Scene_WorldPos(Find("Tree1"));
    Play_GenerateScene("scripts/world.lua");
    CHECK(Vector3Distance(tree1, Scene_WorldPos(Find("Tree1"))) < 0.001f, "the generator is deterministic");

    remove(Data_Path("scripts/_hills.lua")); remove(Data_Path("scripts/_query.lua")); remove(Data_Path("scripts/_bad.lua"));
    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("world_test");
}
