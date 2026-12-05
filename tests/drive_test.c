// Drive test: the scripted player and car (prefabs/player.prefab, car.prefab) driven with fake
// keys - walking, jumping, the walk cycle, getting in, driving, steering, braking, getting out,
// paint and headlights. Also script parameters (saved, runtime ones not) and the HUD hook.
#include "test.h"
#include "lua.h"
#include "lauxlib.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

// A script parameter (or any property) of a node, by key
static void *Prop(int id, const char *key) { const PropDesc *p; return Scene_Get(id) ? Obj_FindProp(Scene_Get(id), key, &p) : NULL; }
static float F(int id, const char *key) { float *f = (float *)Prop(id, key); return f ? *f : -999; }
static bool B(int id, const char *key) { bool *b = (bool *)Prop(id, key); return b && *b; }

// Fake input actions for the test copies of the scripts (input2.action / action_pressed / action_value / axis)
static char down[64], pressed[64];
static bool IsDown(lua_State *L, int i) { return strstr(down, TextFormat(",%s,", luaL_checkstring(L, i))) != NULL; }
static int FakeDown(lua_State *L) { lua_pushboolean(L, IsDown(L, 1)); return 1; }
static int FakeValue(lua_State *L) { lua_pushnumber(L, IsDown(L, 1) ? 1 : 0); return 1; }
static int FakeAxis(lua_State *L) { lua_pushnumber(L, (IsDown(L, 2) ? 1 : 0) - (IsDown(L, 1) ? 1 : 0)); return 1; }
static int FakePressed(lua_State *L) { lua_pushboolean(L, strstr(pressed, TextFormat(",%s,", luaL_checkstring(L, 1))) != NULL); return 1; }

static void CopyScript(const char *from, const char *to)
{
    char *t = LoadFileText(Data_Path(from));
    char *r = TextReplaceAlloc(t, "input.", "input2.");
    SaveFileText(Data_Path(to), r);
    MemFree(r);
    UnloadFileText(t);
}

static void Run(PlaySession *s, float secs)
{
    for (int f = 0; f < (int)(secs*60); f++) { Play_Update(s, 1.0f/60, true); pressed[0] = 0; }
}

int main(void)
{
    Test_Open("drive_test");
    Play_Init();
    Script_SetLogFunc(LogCb);
    Script_AddFunction("input2", "action", FakeDown);
    Script_AddFunction("input2", "action_value", FakeValue);
    Script_AddFunction("input2", "axis", FakeAxis);
    Script_AddFunction("input2", "action_pressed", FakePressed);
    Play_DefaultScene();
    int pl = Find("Player"), car = Find("Car");
    CHECK(pl >= 0 && car >= 0, "the sample world has the player and the car");
    if (testFails) return Test_Close("drive_test");

    // ---- script parameters ----
    const PropDesc *pd = NULL;
    CHECK(Obj_FindProp(Scene_Get(car), "top_speed", &pd) && (pd->flags & PROP_PARAM) && !(pd->flags & PROP_RUNTIME), "top_speed is a parameter");
    CHECK(Obj_FindProp(Scene_Get(car), "speed", &pd) && (pd->flags & PROP_RUNTIME), "speed is a runtime parameter");
    CHECK(F(pl, "walk_speed") == 4.5f && F(car, "grip") == 9, "values from the prefabs");
    *(float *)Prop(car, "grip") = 11;                   // an override, saved in the scene
    *(float *)Prop(car, "speed") = 3;                   // runtime: not saved
    char path[DATA_PATH_MAX];
    snprintf(path, sizeof(path), "%s", Data_Path("_drive_test.scene"));
    CHECK(Scene_Save(path), "save");
    char *text = LoadFileText(path);
    CHECK(text && strstr(text, "grip = 11") && !strstr(text, "speed = 3") && !strstr(text, "driven"), "parameter overrides saved, runtime ones not");
    UnloadFileText(text);
    CHECK(Scene_Load(path), "load");
    pl = Find("Player"); car = Find("Car");
    CHECK(F(car, "grip") == 11 && F(car, "speed") == 0, "after load: grip %.1f, speed %.1f", F(car, "grip"), F(car, "speed"));
    remove(path);

    // ---- walking ----
    CopyScript("scripts/player.lua", "scripts/_player_t.lua");
    CopyScript("scripts/car.lua", "scripts/_car_t.lua");
    snprintf(SCRIPT_DATA(Scene_Get(pl))->path, OBJ_NAME, "scripts/_player_t.lua");
    snprintf(SCRIPT_DATA(Scene_Get(car))->path, OBJ_NAME, "scripts/_car_t.lua");
    Scene_Sync();
    static PlaySession s;
    Play_Begin(&s);
    s.timePaused = true;
    Run(&s, 0.5f);
    CHECK(s.follow == pl, "the camera follows the player");
    int hipL = Find("HipL");
    Vector3 p0 = Scene_WorldPos(pl);
    snprintf(down, sizeof(down), ",forward,throttle,");
    float swing = 0;
    for (int t = 0; t < 120; t++) { Run(&s, 1.0f/60); swing = fmaxf(swing, fabsf(Scene_Get(hipL)->rot.x)); }
    Vector3 p1 = Scene_WorldPos(pl);
    float walked = Vector2Distance((Vector2){ p0.x, p0.z }, (Vector2){ p1.x, p1.z });
    printf("walked %.2f m, largest hip swing %.1f degrees\n", walked, swing);
    CHECK(walked > 5, "walk");
    CHECK(swing > 15, "the legs swing while walking");
    CHECK(fabsf(p1.y - Scene_GroundHeight(p1.x, p1.z)) < 0.05f, "on the ground");
    down[0] = 0;
    snprintf(pressed, sizeof(pressed), ",jump,");
    Run(&s, 0.25f);
    CHECK(Scene_WorldPos(pl).y > 0.3f && B(pl, "airborne"), "jump");
    Run(&s, 1.5f);
    CHECK(!B(pl, "airborne"), "landed");

    // ---- getting in: walk back to the car ----
    for (int t = 0; t < 600 && Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)) > 3.0f; t++)
    {
        Vector3 d = Vector3Subtract(Scene_WorldPos(car), Scene_WorldPos(pl));
        s.camYaw = atan2f(d.x, d.z);
        snprintf(down, sizeof(down), ",forward,throttle,");
        Run(&s, 1.0f/60);
    }
    down[0] = 0;
    printf("distance to car %.2f\n", Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)));
    snprintf(pressed, sizeof(pressed), ",interact,");
    Run(&s, 0.1f);
    CHECK(s.follow == car && !Scene_Get(pl)->visible && B(car, "driven"), "entered the car");

    // ---- driving ----
    Vector3 c0 = Scene_WorldPos(car);
    int spin = Find("SpinRL");
    float spin0 = Scene_Get(spin)->rot.x;
    snprintf(down, sizeof(down), ",forward,throttle,");
    Run(&s, 3);
    float speed = F(car, "speed");
    Vector3 c1 = Scene_WorldPos(car);
    printf("car speed %.1f m/s after 3 s, moved %.1f m\n", speed, Vector3Distance(c0, c1));
    CHECK(speed > 12 && Vector3Distance(c0, c1) > 15, "drive");
    CHECK(Scene_Get(spin)->rot.x != spin0, "the wheels roll");
    CHECK(s.fovTarget > 60, "the view widens with speed (%.1f)", s.fovTarget);
    snprintf(down, sizeof(down), ",forward,throttle,left,");
    float yaw0 = Scene_Get(car)->rot.y;
    Run(&s, 1);
    int wfl = Find("WheelFL");
    printf("steer %.2f, front wheel %.1f degrees, yaw %.1f -> %.1f\n", F(car, "steer"), Scene_Get(wfl)->rot.y, yaw0, Scene_Get(car)->rot.y);
    CHECK(Scene_Get(car)->rot.y > yaw0 + 5 && Scene_Get(wfl)->rot.y > 5, "steer left");
    snprintf(down, sizeof(down), ",back,brake,");
    bool sawBrake = false;
    for (int t = 0; t < 600 && F(car, "speed") > 1; t++) { Run(&s, 1.0f/60); sawBrake |= B(car, "braking"); }
    CHECK(sawBrake, "braking");
    int tail = Find("TaillightL");
    down[0] = 0;
    Run(&s, 1);
    CHECK(SHAPE_DATA(Scene_Get(tail))->color.r < 200, "taillights dim after braking");

    // ---- paint and headlights ----
    int shell = Find("Shell");
    Color before = *(Color *)Prop(shell, "paint");
    snprintf(pressed, sizeof(pressed), ",paint,");
    Run(&s, 0.1f);
    Color after = *(Color *)Prop(shell, "paint");
    CHECK(!ColorIsEqual(before, after) && ColorIsEqual(after, SHAPE_DATA(Scene_Get(Find("PaintMirrorL")))->color), "paint");
    snprintf(pressed, sizeof(pressed), ",headlights,");
    Run(&s, 0.1f);
    CHECK(!B(car, "headlights") && LIGHT_DATA(Scene_Get(Find("HeadLightL")))->intensity == 0, "headlights off");

    // ---- getting out ----
    snprintf(pressed, sizeof(pressed), ",interact,");
    Run(&s, 0.1f);
    CHECK(s.follow == pl && Scene_Get(pl)->visible && !B(car, "driven"), "got out");
    CHECK(Vector3Distance(Scene_WorldPos(pl), Scene_WorldPos(car)) < 3, "beside the car");

    // ---- the HUD hook runs (drawing needs a frame) ----
    BeginDrawing();
    Script_DrawHud((Rectangle){ 0, 0, 320, 240 });
    EndDrawing();
    Play_End(&s);
    remove(Data_Path("scripts/_player_t.lua")); remove(Data_Path("scripts/_car_t.lua"));
    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("drive_test");
}
