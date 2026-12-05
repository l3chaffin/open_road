// Prefab tests (engine) and the player/car scripts driven with fake keys (game)
#include "test.h"
#include "lua.h"
#include "lauxlib.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }
static int Alive(void) { int n = 0; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i)) n++; return n; }

// Fake keys for the test copies of the scripts (input2.down / input2.pressed)
static char down[64], pressed[64];
static int FakeDown(lua_State *L) { lua_pushboolean(L, strstr(down, TextFormat(",%s,", luaL_checkstring(L, 1))) != NULL); return 1; }
static int FakePressed(lua_State *L) { lua_pushboolean(L, strstr(pressed, TextFormat(",%s,", luaL_checkstring(L, 1))) != NULL); return 1; }

static void CopyScript(const char *from, const char *to)
{
    char *t = LoadFileText(TextFormat("%s/%s", DATA_DIR, from));
    char *r = TextReplaceAlloc(t, "input.", "input2.");
    SaveFileText(TextFormat("%s/%s", DATA_DIR, to), r);
    MemFree(r);
    UnloadFileText(t);
}

static void Run(GameSession *g, float secs) { for (int f = 0; f < (int)(secs*60); f++) { Game_Update(g, 1.0f/60, true); pressed[0] = 0; } }

int main(void)
{
    Test_Open("prefab_test");
    // Start from fresh default prefabs (an earlier failed run may have changed them)
    FilePathList old = LoadDirectoryFilesEx(DATA_DIR "/prefabs", ".prefab", false);
    for (unsigned int i = 0; i < old.count; i++) remove(old.paths[i]);
    UnloadDirectoryFiles(old);
    Game_Init();
    Script_SetLogFunc(LogCb);
    Script_AddFunction("input2", "down", FakeDown);
    Script_AddFunction("input2", "pressed", FakePressed);
    Classes_GenerateDefault();
    Scene_Sync();

    // ---- default world ----
    int wm = Find("Windmill"), sails = Find("Sails"), c1 = Find("Crate1"), c3 = Find("Crate3");
    CHECK(wm >= 0 && sails >= 0 && c1 >= 0 && c3 >= 0, "nodes");
    CHECK(strcmp(Scene_Get(wm)->prefab, "prefabs/windmill.prefab") == 0, "windmill prefab");
    CHECK(Scene_Get(sails)->prefabPart && Prefab_InstanceRoot(sails) == wm, "sails part");
    CHECK(Prefab_OverrideCount(c1) == 0, "crate1 overrides %d", Prefab_OverrideCount(c1));
    CHECK(Prefab_OverrideCount(c3) == 2, "crate3 overrides %d", Prefab_OverrideCount(c3));
    CHECK(Prefab_IsOverridden(c3, COMP_SCRIPT, NULL), "added script");
    int count = Alive();

    // ---- save and load ----
    const char *path = DATA_DIR "/_prefab_test.scene";
    CHECK(Scene_Save(path), "save");
    char *text = LoadFileText(path);
    CHECK(strstr(text, "prefab=\"prefabs/windmill.prefab\"") != NULL, "instance header");
    CHECK(strstr(text, "name = \"Sails\"") == NULL, "parts not saved");
    CHECK(strstr(text, "script = \"scripts/hop.lua\"") != NULL, "override saved");
    CHECK(strstr(text, "walk_speed") == NULL, "player props come from the prefab");
    CHECK(strstr(text, "wheel_spin") == NULL, "runtime props not saved");
    printf("scene file: %d bytes\n", (int)strlen(text));
    UnloadFileText(text);
    CHECK(Scene_Load(path), "load");
    CHECK(Alive() == count, "count after load %d vs %d", Alive(), count);
    c1 = Find("Crate1"); c3 = Find("Crate3"); sails = Find("Sails"); wm = Find("Windmill");
    CHECK(sails >= 0 && Prefab_InstanceRoot(sails) == wm, "sails after load");
    CHECK(!COLLIDER_DATA(Scene_Get(c3))->enabled && Obj_Comp(Scene_Get(c3), COMP_SCRIPT), "crate3 overrides after load");
    CHECK(fabsf(Scene_GroundHeight(0, 0) - World_Height(0, 0)) < 1e-4f, "ground");

    // ---- edit the prefab file: instances update, overrides stay ----
    char *orig = LoadFileText(DATA_DIR "/prefabs/crate.prefab");
    SaveFileText(DATA_DIR "/prefabs/crate.prefab", (char *)TextReplace(orig, "layer = 0", "layer = 3"));
    double tr = GetTime();
    int n = Prefab_ReloadAll();
    printf("reload took %.3f s\n", GetTime() - tr);
    printf("reloaded %d instances\n", n);
    CHECK(COLLIDER_DATA(Scene_Get(c1))->layer == 3, "crate1 took the new value");
    CHECK(!COLLIDER_DATA(Scene_Get(c3))->enabled && COLLIDER_DATA(Scene_Get(c3))->layer == 3, "crate3 kept its override");
    CHECK(Alive() == count && Scene_Capacity() <= count + 64, "count after reload %d (capacity %d) vs %d", Alive(), Scene_Capacity(), count);
    // ---- revert ----
    Vector3 pos3 = Scene_Get(c3)->pos;
    Prefab_Revert(c3);
    CHECK(COLLIDER_DATA(Scene_Get(c3))->enabled && COLLIDER_DATA(Scene_Get(c3))->layer == 3 && !Obj_Comp(Scene_Get(c3), COMP_SCRIPT), "revert");
    CHECK(Vector3Equals(Scene_Get(c3)->pos, pos3), "revert keeps the position");
    // ---- apply ----
    MODEL_DATA(Scene_Get(c1))->tint = (Color){ 200, 100, 50, 255 };
    { const PropDesc *pd = NULL; Obj_FindProp(Scene_Get(c1), "tint", &pd); CHECK(pd && Prefab_IsOverridden(c1, COMP_MODEL, pd), "tint override marked"); }
    CHECK(Prefab_Apply(c1), "apply");
    int c2 = Find("Crate2");
    CHECK(MODEL_DATA(Scene_Get(c2))->tint.g == 100, "apply reached crate2");
    CHECK(Prefab_OverrideCount(c1) == 0, "applied instance has no overrides");
    text = LoadFileText(DATA_DIR "/prefabs/crate.prefab");
    CHECK(strstr(text, "name = \"Crate\"") && strstr(text, "order=1]") && strstr(text, "tint = 200 100 50"), "applied file:\n%s", text);
    UnloadFileText(text);
    // ---- unpack ----
    sails = Find("Sails");
    Prefab_Unpack(wm);
    CHECK(!Scene_Get(sails)->prefabPart && !Scene_Get(wm)->prefab[0], "unpack");
    // ---- make a prefab from a group ----
    int grp = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(Scene_Get(grp)->name, OBJ_NAME, "Pair");
    Scene_Get(grp)->pos = (Vector3){ 5, 0, 5 };
    for (int k = 0; k < 2; k++) { int t = Scene_Create(CLS_SHAPE, grp); Scene_Get(t)->pos.x = k*3.0f; }
    CHECK(Prefab_MakeInstance(grp, "prefabs/_test_pair.prefab"), "make instance");
    int kids[8]; int nk = Scene_Children(grp, kids, 8);
    CHECK(nk == 2 && Scene_Get(kids[0])->prefabPart, "pair parts %d", nk);
    CHECK(Vector3Equals(Scene_Get(grp)->pos, (Vector3){ 5, 0, 5 }), "kept position");
    int inst2 = Prefab_Instantiate("prefabs/_test_pair.prefab", Scene_Root());
    CHECK(inst2 >= 0 && Scene_Children(inst2, kids, 8) == 2, "instantiate");
    // nested: a prefab containing an instance
    int outer = Scene_Create(CLS_NODE3D, Scene_Root());
    Scene_Get(inst2)->parent = outer;
    CHECK(Prefab_Save(outer, "prefabs/_test_outer.prefab"), "save outer");
    text = LoadFileText(DATA_DIR "/prefabs/_test_outer.prefab");
    CHECK(strstr(text, "prefab=\"prefabs/_test_pair.prefab\"") != NULL, "nested instance kept as instance");
    UnloadFileText(text);
    int o2 = Prefab_Instantiate("prefabs/_test_outer.prefab", Scene_Root());
    int all = 0; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_IsAncestor(o2, i)) all++;
    CHECK(all == 3, "nested flattened: %d", all);

    // restore the crate prefab
    SaveFileText(DATA_DIR "/prefabs/crate.prefab", orig);
    UnloadFileText(orig);
    remove(DATA_DIR "/prefabs/_test_pair.prefab"); remove(DATA_DIR "/prefabs/_test_outer.prefab"); remove(path);
    Prefab_ReloadAll();

    // ---- game: the scripted player and car ----
    Classes_GenerateDefault();
    Scene_Sync();
    CopyScript("scripts/player.lua", "scripts/_player_t.lua");
    CopyScript("scripts/car.lua", "scripts/_car_t.lua");
    int pl = Find("Player"), car = Find("Car");
    snprintf(SCRIPT_DATA(Scene_Get(pl))->path, OBJ_NAME, "scripts/_player_t.lua");
    snprintf(SCRIPT_DATA(Scene_Get(car))->path, OBJ_NAME, "scripts/_car_t.lua");
    Scene_Sync();
    static GameSession g;
    Game_Begin(&g);
    g.timePaused = true;
    Run(&g, 0.5f);
    CHECK(g.follow == pl, "follows the player");
    Vector3 p0 = Scene_WorldPos(pl);
    snprintf(down, sizeof(down), ",w,");
    Run(&g, 2);
    Vector3 p1 = Scene_WorldPos(pl);
    float walked = Vector2Distance((Vector2){ p0.x, p0.z }, (Vector2){ p1.x, p1.z });
    printf("walked %.2f m, anim speed %.2f\n", walked, CHARACTER_DATA(Scene_Get(pl))->animSpeed);
    CHECK(walked > 5, "walk");
    CHECK(fabsf(p1.y - World_Height(p1.x, p1.z)) < 0.05f, "on the ground");
    down[0] = 0;
    snprintf(pressed, sizeof(pressed), ",space,");
    Run(&g, 0.25f);
    CHECK(Scene_WorldPos(pl).y > World_Height(Scene_WorldPos(pl).x, Scene_WorldPos(pl).z) + 0.3f && CHARACTER_DATA(Scene_Get(pl))->airborne, "jump");
    Run(&g, 1.5f);
    CHECK(!CHARACTER_DATA(Scene_Get(pl))->airborne, "landed");
    // walk back to the car: turn the camera toward it and hold W
    for (int t = 0; t < 600 && Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)) > 3.0f; t++)
    {
        Vector3 d = Vector3Subtract(Scene_WorldPos(car), Scene_WorldPos(pl));
        g.camYaw = atan2f(d.x, d.z);
        snprintf(down, sizeof(down), ",w,");
        Run(&g, 1.0f/60);
    }
    down[0] = 0;
    printf("distance to car %.2f\n", Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)));
    snprintf(pressed, sizeof(pressed), ",e,");
    Run(&g, 0.1f);
    CHECK(g.follow == car && !Scene_Get(pl)->visible && CAR_DATA(Scene_Get(car))->driven, "entered the car");
    Vector3 c0 = Scene_WorldPos(car);
    snprintf(down, sizeof(down), ",w,");
    Run(&g, 3);
    float speed = CAR_DATA(Scene_Get(car))->speed;
    Vector3 c1p = Scene_WorldPos(car);
    printf("car speed %.1f m/s after 3 s, moved %.1f m, wheel spin %.1f\n", speed, Vector3Distance(c0, c1p), CAR_DATA(Scene_Get(car))->wheelSpin);
    CHECK(speed > 12 && Vector3Distance(c0, c1p) > 15, "drive");
    snprintf(down, sizeof(down), ",w,a,");
    float yaw0 = Scene_Get(car)->rot.y;
    Run(&g, 1);
    printf("steer %.2f, yaw %.1f -> %.1f, body roll %.3f\n", CAR_DATA(Scene_Get(car))->steer, yaw0, Scene_Get(car)->rot.y, CAR_DATA(Scene_Get(car))->bodyRoll);
    CHECK(Scene_Get(car)->rot.y > yaw0 + 5, "steer left");
    snprintf(down, sizeof(down), ",s,");
    for (int t = 0; t < 600 && CAR_DATA(Scene_Get(car))->speed > 1; t++) Run(&g, 1.0f/60);
    down[0] = 0;
    Run(&g, 1);
    down[0] = 0;
    printf("speed after braking %.2f\n", CAR_DATA(Scene_Get(car))->speed);
    snprintf(pressed, sizeof(pressed), ",e,");
    Run(&g, 0.1f);
    CHECK(g.follow == pl && Scene_Get(pl)->visible && !CAR_DATA(Scene_Get(car))->driven, "got out");
    CHECK(Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)) < 3, "beside the car");
    snprintf(pressed, sizeof(pressed), ",e,");
    Run(&g, 0.1f);
    snprintf(pressed, sizeof(pressed), ",c,");
    Color before = CAR_DATA(Scene_Get(car))->paint;
    Run(&g, 0.1f);
    CHECK(!ColorIsEqual(before, CAR_DATA(Scene_Get(car))->paint), "paint");
    // Lua prefab API
    SaveFileText(DATA_DIR "/scripts/_inst_t.lua",
        "function on_start(self)\n"
        "  local c = scene.instantiate('prefabs/crate.prefab')\n"
        "  assert(c.prefab == 'prefabs/crate.prefab', 'prefab field')\n"
        "  assert(self.node.prefab == nil, 'not an instance')\n"
        "  c:set_world_position(vec3(10, scene.ground_height(10, 10) + 2, 10))\n"
        "  local p = c:world_position()\n"
        "  assert(math.abs(p.y - scene.ground_height(10, 10) - 2) < 0.01, 'set_world_position ' .. tostring(p))\n"
        "  log('instantiated', c.name)\n"
        "end\n");
    int tn = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(tn), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_inst_t.lua");
    int before2 = Alive();
    Run(&g, 0.1f);
    CHECK(Alive() == before2 + 1, "scene.instantiate");
    Game_End(&g);
    remove(DATA_DIR "/scripts/_player_t.lua"); remove(DATA_DIR "/scripts/_car_t.lua"); remove(DATA_DIR "/scripts/_inst_t.lua");

    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("prefab_test");
}
