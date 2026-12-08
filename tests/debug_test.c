// Debug drawing and the profiler: shapes live for their seconds (0: one drawn frame), show in the
// rendered view, collider wireframes draw, the Lua draw and profiler tables work, zones nest and
// average, script hooks are timed per file, and the overlay draws.
#include "test.h"

#define W 320
#define H 240

static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }

static Image Frame(Camera3D cam, Env *env)
{
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, env, cam.target);
    DebugDraw_RenderText(cam, (Rectangle){ 0, 0, W, H });
    Image img = LoadImageFromScreen();
    EndDrawing();
    return img;
}

static int Differ(Image a, Image b, int tol)
{
    if (a.width != b.width || a.height != b.height) return a.width*a.height;
    int n = 0;
    for (int y = 0; y < a.height; y++)
        for (int x = 0; x < a.width; x++)
        {
            Color p = GetImageColor(a, x, y), q = GetImageColor(b, x, y);
            if (abs(p.r - q.r) > tol || abs(p.g - q.g) > tol || abs(p.b - q.b) > tol) n++;
        }
    return n;
}

int main(void)
{
    Test_Open("debug_test");
    Play_Init();
    Play_DefaultScene();
    Scene_Sync();

    // Lifetimes: a one-frame line goes after it was drawn and a tick passed; a 1 s sphere lasts about 1 s of ticks
    DebugDraw_Clear();
    DebugDraw_Line((Vector3){ 0, 1, 0 }, (Vector3){ 0, 3, 0 }, RED, 0);
    DebugDraw_Sphere((Vector3){ 0, 2, 0 }, 1, GREEN, 1.0f);
    DebugDraw_Text((Vector3){ 0, 3, 0 }, "label", WHITE, 0);
    CHECK(DebugDraw_Count() == 3, "count %d", DebugDraw_Count());
    DebugDraw_Tick(1.0f/60);
    CHECK(DebugDraw_Count() == 3, "nothing goes before it was drawn: %d", DebugDraw_Count());

    Camera3D cam = { { 6, 4, 10 }, { 0, 2, 0 }, { 0, 1, 0 }, 60, CAMERA_PERSPECTIVE };
    Env env = Play_SkyEnv(12.0f);
    Image withShapes = Frame(cam, &env);
    DebugDraw_Tick(1.0f/60);
    CHECK(DebugDraw_Count() == 1, "the one-frame line and text went after drawing: %d left", DebugDraw_Count());
    for (int i = 0; i < 55; i++) DebugDraw_Tick(1.0f/60);
    CHECK(DebugDraw_Count() == 1, "the 1 s sphere is still there after 0.95 s");
    for (int i = 0; i < 10; i++) DebugDraw_Tick(1.0f/60);
    CHECK(DebugDraw_Count() == 0, "the sphere went after 1 s: %d left", DebugDraw_Count());
    Image plain = Frame(cam, &env);
    int d = Differ(withShapes, plain, 40);
    CHECK(d > 30, "debug shapes show in the frame (%d pixels differ)", d);

    // Collider wireframes
    DebugDraw_Colliders(true);
    CHECK(DebugDraw_CollidersOn(), "colliders on");
    Image wires = Frame(cam, &env);
    d = Differ(wires, plain, 40);
    CHECK(d > 30, "collider wireframes show (%d pixels differ)", d);
    DebugDraw_Colliders(false);
    UnloadImage(withShapes); UnloadImage(plain); UnloadImage(wires);

    // Many shapes: the store fills up without crashing, and drawn ones make room
    for (int i = 0; i < 5000; i++) DebugDraw_Line((Vector3){ 0 }, (Vector3){ 1, 1, 1 }, WHITE, 0);
    CHECK(DebugDraw_Count() <= 4096 + 256, "capped: %d", DebugDraw_Count());
    Image tmp = Frame(cam, &env); UnloadImage(tmp);
    DebugDraw_Line((Vector3){ 0 }, (Vector3){ 1, 0, 0 }, WHITE, 0);
    DebugDraw_Tick(0);
    CHECK(DebugDraw_Count() == 1, "drawn shapes went, the new one stays: %d", DebugDraw_Count());
    DebugDraw_Clear();

    // Profiler zones: nesting, adding up within a frame, averages
    for (int f = 0; f < 30; f++)
    {
        Profile_Begin("_outer");
        Profile_Begin("_inner");
        WaitTime(0.002);
        Profile_End();
        Profile_Begin("_inner");        // the same zone twice in a frame adds up
        WaitTime(0.001);
        Profile_End();
        Profile_End();
        Profile_FrameEnd();
    }
    double inner = Profile_ZoneAvg("_inner"), outer = Profile_ZoneAvg("_outer");
    CHECK(inner > 2.0 && outer >= inner, "zone averages inner %.2f ms, outer %.2f ms", inner, outer);
    const ProfileZone *zones;
    int nz = Profile_Zones(&zones);
    int depthInner = -1;
    for (int i = 0; i < nz; i++) if (strcmp(zones[i].name, "_inner") == 0) depthInner = zones[i].depth;
    CHECK(depthInner == 1, "inner zone depth %d", depthInner);
    Profile_End(); Profile_End();       // unbalanced ends are ignored
    Profile_Begin("_open");             // a zone left open is closed at the frame's end
    Profile_FrameEnd();
    CHECK(Profile_ZoneAvg("_open") >= 0, "open zone closed");

    // Lua: draw and profiler tables, and per-script times
    MakeDirectory(Data_Path("scripts"));
    Write("scripts/_dbg.lua",
        "function on_update(self, dt)\n"
        "  draw.line(vec3(0, 0, 0), vec3(0, 5, 0))\n"
        "  draw.ray(vec3(1, 0, 0), vec3(0, 2, 0), color(255, 0, 0), 0.5)\n"
        "  draw.sphere(vec3(0, 2, 0), 0.5)\n"
        "  draw.box(vec3(0, 1, 0), vec3(1, 1, 1), color(0, 255, 0))\n"
        "  draw.point(vec3(2, 1, 0))\n"
        "  draw.text(vec3(0, 3, 0), 'hello ' .. 3)\n"
        "  profiler.begin('_lua_zone')\n"
        "  local s = 0; for i = 1, 200000 do s = s + i end\n"
        "  profiler.finish()\n"
        "end\n");
    int n = Scene_Create(CLS_NODE3D, Scene_Root());
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(n), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "scripts/_dbg.lua");
    Scene_Sync();
    Script_Begin();
    DebugDraw_Clear();
    Script_Update(1.0f/60, false);
    CHECK(DebugDraw_Count() == 8, "Lua debug shapes: %d (line, ray, sphere, box, 3 point lines, text)", DebugDraw_Count());
    for (int f = 0; f < 20; f++) { Script_Update(1.0f/60, false); Scene_Sync(); Profile_FrameEnd(); }
    CHECK(Profile_ZoneAvg("_lua_zone") > 0, "profiler zone from Lua: %.3f ms", Profile_ZoneAvg("_lua_zone"));
    CHECK(Profile_ZoneAvg("scripts") > 0 && Profile_ZoneAvg("physics") >= 0, "session zones: scripts %.3f ms", Profile_ZoneAvg("scripts"));
    const char *names[5]; double ms[5];
    int top = Profile_TopScripts(names, ms, 5);
    bool found = false;
    for (int i = 0; i < top; i++) { printf("  script %s %.3f ms\n", names[i], ms[i]); if (strstr(names[i], "_dbg.lua")) found = true; }
    CHECK(found, "the busy script is among the slowest");
    for (int i = 1; i < top; i++) CHECK(ms[i - 1] >= ms[i], "sorted slowest first");

    // The overlay draws (shown) and Play_Render runs with it
    Profile_Show(true);
    BeginDrawing();
    ClearBackground(BLACK);
    Profile_Draw((Rectangle){ 0, 0, W, H });
    EndDrawing();
    CHECK(Profile_Shown(), "shown");
    Profile_Show(false);
    Script_End();

    remove(TextFormat("%s/scripts/_dbg.lua", Data_Dir()));
    return Test_Close("debug_test");
}
