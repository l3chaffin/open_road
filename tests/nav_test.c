// Nav test: baking a NavVolume (walls, steps, a bridge over the ground, moving bodies left out), paths
// around walls, the nearest point, straight lines, random points, blocked areas, the saved file, the
// raised scene limits, and the Lua nav table with nav.agent.
#include "test.h"

static char logText[16384];
static int errors;
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    if (level >= LOG_ERROR) errors++;
    size_t n = strlen(logText);
    snprintf(logText + n, sizeof(logText) - n, "%s\n", t);
}

static bool Near(float a, float b, float e) { return fabsf(a - b) < e; }

static double LogNum(const char *key)
{
    const char *p = strstr(logText, key);
    return p ? strtod(p + strlen(key), NULL) : -999;
}

static int Box(const char *name, Vector3 pos, Vector3 size)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    ColliderData *c = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
    c->kind = COLLIDER_BOX;
    c->size = size;
    return id;
}

static void Fresh(void)
{
    Script_End();
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
}

static void Run(int n) { for (int i = 0; i < n; i++) { Script_Update(1.0f/60, false); Scene_Sync(); } }

// The closest the segment comes to the box (on the x/z plane)
static float BoxClearance(Vector3 a, Vector3 b, Vector3 lo, Vector3 hi)
{
    float best = 1e30f;
    for (int k = 0; k <= 400; k++)
    {
        Vector3 p = Vector3Lerp(a, b, k/400.0f);
        float dx = fmaxf(fmaxf(lo.x - p.x, p.x - hi.x), 0), dz = fmaxf(fmaxf(lo.z - p.z, p.z - hi.z), 0);
        best = fminf(best, sqrtf(dx*dx + dz*dz));
    }
    return best;
}

static float PathLength(const Vector3 *p, int n)
{
    float len = 0;
    for (int i = 1; i < n; i++) len += Vector3Distance(p[i - 1], p[i]);
    return len;
}

int main(void)
{
    Test_Open("nav_test");
    Script_SetLogFunc(LogCb);

    // ---- the raised limits: more nodes than the old 8192 ----
    Fresh();
    int last = -1;
    for (int i = 0; i < 10000; i++) last = Scene_Create(CLS_NODE3D, Scene_Root());
    CHECK(last >= 10000 && Scene_Get(last), "10000 nodes fit (last id %d)", last);
    CHECK(MAX_COMPONENTS >= 12 && MAX_PREFABS >= 256, "component and prefab limits");
    Scene_Sync();
    Script_Begin();
    Run(2);
    Script_End();

    // ---- baking ----
    Fresh();
    int vol = Scene_Create(CLS_NAV_VOLUME, Scene_Root());
    snprintf(Scene_Get(vol)->name, OBJ_NAME, "Nav");
    Scene_Get(vol)->pos = (Vector3){ 0, 2, 0 };
    NavVolumeData *nd = NAV_VOLUME_DATA(Scene_Get(vol));
    CHECK(nd && Near(nd->cell, 0.25f, 1e-4f) && Near(nd->agentRadius, 0.35f, 1e-4f), "defaults");
    nd->size = (Vector3){ 20, 8, 20 };
    Box("Wall", (Vector3){ 0, 1, 0 }, (Vector3){ 1, 2, 12 });               // splits the middle, open at both ends
    Box("Bridge", (Vector3){ -6, 3, 6 }, (Vector3){ 4, 0.2f, 2 });         // a slab high over the ground
    Box("Block", (Vector3){ 6, 0.75f, -7 }, (Vector3){ 3, 1.5f, 3 });       // too high to step on: its own area
    int crate = Box("Crate", (Vector3){ -5, 0.5f, -5 }, (Vector3){ 1, 1, 1 });
    RigidBodyData *rb = (RigidBodyData *)Obj_AddComp(Scene_Get(crate), COMP_RIGIDBODY);
    rb->type = BODY_DYNAMIC;
    NavBakeStats st;
    char err[256];
    bool baked = Nav_Bake(-1, &st, err, sizeof(err));
    CHECK(baked, "baked: %s", err);
    CHECK(st.volumes == 1 && st.cells > 4000, "stats (%d volumes, %d cells, %d regions)", st.volumes, st.cells, st.regions);
    CHECK(st.regions >= 3, "the ground, the bridge and the block are separate areas (%d)", st.regions);
    CHECK(strcmp(nd->data, "nav/scene_Nav.nav") == 0 && FileExists(Data_Path(nd->data)), "file written (%s)", nd->data);
    char desc[512];
    Comp_Info(COMP_NAV_VOLUME)->describe(Scene_Get(vol), nd, desc, sizeof(desc));
    CHECK(strstr(desc, "Baked:") && !strstr(desc, "bake again"), "describe: %s", desc);
    CHECK(Nav_Covers((Vector3){ 0, 0, 0 }) && !Nav_Covers((Vector3){ 30, 0, 0 }), "covers");

    // ---- nearest, layers, moving bodies ----
    Vector3 p;
    CHECK(Nav_Nearest((Vector3){ 0, 0, 0 }, 3, &p) && fabsf(p.x) >= 0.84f, "nearest is clear of the wall (%.2f %.2f %.2f)", p.x, p.y, p.z);
    CHECK(Nav_Nearest((Vector3){ -6, 3.2f, 6 }, 0.5f, &p) && Near(p.y, 3.1f, 0.02f), "on the bridge (y %.2f)", p.y);
    CHECK(Nav_Nearest((Vector3){ -6, 0.2f, 6 }, 0.5f, &p) && Near(p.y, 0, 0.02f), "under the bridge (y %.2f)", p.y);
    CHECK(Nav_Nearest((Vector3){ -5, 0, -5 }, 0.1f, &p) && Near(p.y, 0, 0.02f), "a dynamic crate leaves the ground walkable");
    CHECK(Nav_Nearest((Vector3){ 6, 1.5f, -7 }, 0.3f, &p) && Near(p.y, 1.5f, 0.02f), "on the block (y %.2f)", p.y);

    // ---- paths ----
    Vector3 path[256];
    int n = Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 5, 0, 0 }, path, 256);
    CHECK(n >= 3, "a path around the wall (%d points)", n);
    float clearance = 1e30f;
    for (int i = 1; i < n; i++) clearance = fminf(clearance, BoxClearance(path[i - 1], path[i], (Vector3){ -0.5f, 0, -6 }, (Vector3){ 0.5f, 0, 6 }));
    CHECK(clearance >= 0.35f - 0.02f, "it keeps the agent radius from the wall (%.3f)", clearance);
    float len = PathLength(path, n);
    CHECK(len > 15 && len < 19, "and is short (%.2f m)", len);
    CHECK(Near(path[0].x, -5, 0.01f) && Near(path[n - 1].x, 5, 0.01f), "from start to goal");
    CHECK(Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 6, 1.5f, -7 }, path, 256) == 0, "no path up a block too high to step on");
    CHECK(Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ -6, 3.1f, 6 }, path, 256) == 0, "nor onto the bridge");
    n = Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ -5, 0, -8 }, path, 256);
    CHECK(n == 2, "a clear way is one straight line (%d points)", n);
    // stairs up to the block: now it connects
    for (int s = 0; s < 5; s++) Box("Step", (Vector3){ 2.5f + s*0.5f, 0.15f*(s + 1), -7 }, (Vector3){ 0.5f, 0.3f*(s + 1), 3 });
    CHECK(Nav_Bake(vol, &st, err, sizeof(err)), "baked again: %s", err);
    n = Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 6.5f, 1.5f, -7 }, path, 256);
    CHECK(n >= 2 && Near(path[n - 1].y, 1.5f, 0.02f), "up the stairs (%d points, ends at y %.2f)", n, n ? path[n - 1].y : 0);

    // ---- straight lines ----
    Vector3 stop;
    CHECK(!Nav_LineClear((Vector3){ -5, 0, 0 }, (Vector3){ 5, 0, 0 }, &stop) && stop.x < -0.5f, "the wall stops a line (x %.2f)", stop.x);
    CHECK(Nav_LineClear((Vector3){ -5, 0, -8.5f }, (Vector3){ 1, 0, -8.5f }, &stop) && Near(stop.x, 1, 0.01f), "an open line");

    // ---- random points ----
    bool allNear = true;
    int found = 0;
    for (int i = 0; i < 20; i++)
        if (Nav_RandomPoint((Vector3){ -5, 0, 2 }, 3, &p)) { found++; allNear &= Vector3Distance(p, (Vector3){ -5, 0, 2 }) <= 3.01f; }
    CHECK(found == 20 && allNear, "random points (%d)", found);

    // ---- blocking ----
    Scene_Sync();
    Script_Begin();
    int closed = Nav_SetBlocked((BoundingBox){ { -1.5f, -1, 6 }, { 1.5f, 2, 10 } }, true) + Nav_SetBlocked((BoundingBox){ { -1.5f, -1, -10 }, { 1.5f, 2, -6 } }, true);
    CHECK(closed > 50, "blocked cells (%d)", closed);
    CHECK(Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 5, 0, 0 }, path, 256) == 0, "both ends shut: no path");
    Nav_SetBlocked((BoundingBox){ { -1.5f, -1, 6 }, { 1.5f, 2, 10 } }, false);
    n = Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 5, 0, 0 }, path, 256);
    CHECK(n >= 3 && path[1].z > 5, "the north end open again (%d points)", n);
    Vector3 lines[4096];
    CHECK(Nav_DebugLines(vol, lines, 4096) > 100, "debug lines");
    Script_End();
    CHECK(Nav_FindPath((Vector3){ -5, 0, 0 }, (Vector3){ 5, 0, -0.5f }, path, 256) >= 3 && path[1].z < -5, "the session's end opens everything (shortest way is south again)");

    // ---- Lua ----
    SaveFileText(Data_Path("scripts/nav_t.lua"),
        "function on_start(self)\n"
        "  local p = nav.path(vec3(-5, 0, 0), vec3(5, 0, 0))\n"
        "  log('PATH n=' .. #p .. ' last=' .. p[#p].x)\n"
        "  log('NEAR y=' .. nav.nearest(vec3(-6, 3.3, 6)).y)\n"
        "  local ok, stop = nav.line_clear(vec3(-5, 0, 0), vec3(5, 0, 0))\n"
        "  log('LINE ok=' .. tostring(ok) .. ' covers=' .. tostring(nav.covers(vec3(0, 0, 9))))\n"
        "  log('RAND ok=' .. tostring(nav.random_point(vec3(-5, 0, 2), 2) ~= nil))\n"
        "  self.agent = nav.agent(scene.find('Walker'), { speed = 6 })\n"
        "  self.agent:move_to(vec3(5, 0, 2))\n"
        "  self.hero = nav.agent(scene.find('Hero'), { speed = 6 })\n"
        "  self.hero:move_to(vec3(5, 0, -2))\n"
        "  self.t = 0\n"
        "end\n"
        "function on_update(self, dt)\n"
        "  self.t = self.t + dt\n"
        "  if self.t > 4 and not self.done then\n"
        "    self.done = true\n"
        "    local w, h = scene.find('Walker'):world_position(), scene.find('Hero'):world_position()\n"
        "    log('AGENT arrived=' .. tostring(self.agent:arrived()) .. ' x=' .. w.x .. ' z=' .. w.z)\n"
        "    log('HERO arrived=' .. tostring(self.hero:arrived()) .. ' hx=' .. h.x .. ' hz=' .. h.z)\n"
        "  end\n"
        "end\n");
    int walker = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(Scene_Get(walker)->name, OBJ_NAME, "Walker");
    Scene_Get(walker)->pos = (Vector3){ -5, 0, 2 };
    int hero = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(Scene_Get(hero)->name, OBJ_NAME, "Hero");
    Scene_Get(hero)->pos = (Vector3){ -5, 0, -2 };
    Obj_AddComp(Scene_Get(hero), COMP_CHARACTER);
    int runner = Scene_Create(CLS_NODE, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(runner), COMP_SCRIPT))->path, OBJ_NAME, "scripts/nav_t.lua");
    logText[0] = 0;
    Scene_Sync();
    Script_Begin();
    Run(300);
    CHECK(LogNum("PATH n=") >= 3 && Near((float)LogNum(" last="), 5, 0.01f), "lua path");
    CHECK(Near((float)LogNum("NEAR y="), 3.1f, 0.02f), "lua nearest (%.3f)", LogNum("NEAR y="));
    CHECK(strstr(logText, "LINE ok=false covers=true") && strstr(logText, "RAND ok=true"), "lua line, covers, random");
    CHECK(strstr(logText, "AGENT arrived=true") && Near((float)LogNum(" x="), 5, 0.3f) && Near((float)LogNum(" z="), 2, 0.3f),
          "agent walked around the wall (%.2f, %.2f)", LogNum(" x="), LogNum(" z="));
    CHECK(strstr(logText, "HERO arrived=true") && Near((float)LogNum(" hx="), 5, 0.3f) && Near((float)LogNum(" hz="), -2, 0.3f),
          "character agent too (%.2f, %.2f)", LogNum(" hx="), LogNum(" hz="));
    Script_End();
    remove(Data_Path("scripts/nav_t.lua"));
    remove(Data_Path(nd->data));

    Nav_FreeAll();
    CHECK(errors == 0, "no errors logged (%d)", errors);
    return Test_Close("nav_test");
}
