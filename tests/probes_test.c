// Light probes: the grid, baking (an open volume over a red sunlit floor picks up red light from
// below; a volume inside a closed room is much darker than the open sky, darker still with a second
// bounce), the .probes files and the Baked Data path, sampling (CPU and Lua), the edge fade, and the
// rendered frame (a floor inside the room is darker with its probes than with the sky's ambient).
#include "test.h"
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

#define W 320
#define H 240

static int Box(int parent, Vector3 pos, Vector3 size, Color c)
{
    int id = Scene_Create(CLS_SHAPE, parent);
    Object *o = Scene_Get(id);
    o->pos = pos;
    ShapeData *s = SHAPE_DATA(o);
    s->size = size;
    s->color = c;
    return id;
}

static int Volume(int parent, const char *name, Vector3 pos, Vector3 size, float spacing, int bounces)
{
    int id = Scene_Create(CLS_PROBE_VOLUME, parent);
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    ProbeVolumeData *d = PROBE_VOLUME_DATA(o);
    d->size = size;
    d->spacing = spacing;
    d->bounces = bounces;
    return id;
}

static float Lum(Vector3 c) { return 0.2126f*c.x + 0.7152f*c.y + 0.0722f*c.z; }
static float LumPx(Color c) { return 0.299f*c.r + 0.587f*c.g + 0.114f*c.b; }

static float CenterLum(Camera3D cam, Env *env)
{
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, env, cam.target);
    Image img = LoadImageFromScreen();
    EndDrawing();
    float s = 0; int n = 0;
    for (int y = H/2 - 10; y <= H/2 + 10; y++)
        for (int x = W/2 - 10; x <= W/2 + 10; x++) { s += LumPx(GetImageColor(img, x, y)); n++; }
    UnloadImage(img);
    return s/n;
}

int main(void)
{
    Test_Open("probes_test");
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    Env env = Play_SkyEnv(12.0f);

    // The grid
    {
        ProbeVolumeData d = { .size = { 10, 4, 6 }, .spacing = 2, .bounces = 1, .intensity = 1, .normalBias = 0.25f };
        int dims[3]; Vector3 o, st;
        CHECK(Probes_Grid((Vector3){ 1, 2, 3 }, &d, dims, &o, &st), "grid fits");
        CHECK(dims[0] == 6 && dims[1] == 3 && dims[2] == 4, "dims %d %d %d", dims[0], dims[1], dims[2]);
        CHECK(fabsf(o.x + 4) < 1e-5f && fabsf(o.y) < 1e-5f && fabsf(o.z) < 1e-5f, "origin %.2f %.2f %.2f", o.x, o.y, o.z);
        CHECK(fabsf(st.x - 2) < 1e-5f && fabsf(st.y - 2) < 1e-5f && fabsf(st.z - 2) < 1e-5f, "step");
        d.size = (Vector3){ 0.1f, 0.1f, 0.1f };
        Probes_Grid((Vector3){ 0 }, &d, dims, &o, &st);
        CHECK(dims[0] == 2 && dims[1] == 2 && dims[2] == 2, "at least 2 per axis");
        d.size = (Vector3){ 1000, 1000, 1000 }; d.spacing = 1;
        CHECK(!Probes_Grid((Vector3){ 0 }, &d, dims, &o, &st), "too many probes");
    }

    char err[256];
    CHECK(!Probes_Bake(&env, -1, NULL, err, sizeof(err)), "nothing to bake");
    printf("  no volumes: %s\n", err);

    // An open area: a large red floor in the sun
    Box(root, (Vector3){ 0, -0.5f, 0 }, (Vector3){ 60, 1, 60 }, (Color){ 230, 40, 30, 255 });
    int open = Volume(root, "Open", (Vector3){ 0, 2, 0 }, (Vector3){ 8, 3, 8 }, 2, 1);
    // A closed room (walls 0.5 thick) far from it, grey inside
    Color grey = { 180, 180, 180, 255 };
    Vector3 rc = { 40, 0, 0 };
    Box(root, (Vector3){ rc.x, 0.25f, rc.z }, (Vector3){ 11, 0.5f, 11 }, grey);          // floor
    Box(root, (Vector3){ rc.x, 6.75f, rc.z }, (Vector3){ 11, 0.5f, 11 }, grey);          // ceiling
    Box(root, (Vector3){ rc.x - 5.25f, 3.5f, rc.z }, (Vector3){ 0.5f, 6, 11 }, grey);
    Box(root, (Vector3){ rc.x + 5.25f, 3.5f, rc.z }, (Vector3){ 0.5f, 6, 11 }, grey);
    Box(root, (Vector3){ rc.x, 3.5f, rc.z - 5.25f }, (Vector3){ 11, 6, 0.5f }, grey);
    Box(root, (Vector3){ rc.x, 3.5f, rc.z + 5.25f }, (Vector3){ 11, 6, 0.5f }, grey);
    int room = Volume(root, "Room", (Vector3){ rc.x, 3.5f, rc.z }, (Vector3){ 8, 4, 8 }, 2, 1);
    Scene_Sync();
    CHECK(fabsf(Scene_WorldPos(room).y - 3.5f) < 1e-4f, "volumes do not snap to the ground");

    // Bake with one bounce
    ProbeBakeStats st;
    double t0 = GetTime();
    bool ok = Probes_Bake(&env, -1, &st, err, sizeof(err));
    CHECK(ok, "bake: %s", err);
    printf("  baked %d volumes, %d probes in %.2f s\n", st.volumes, st.probes, GetTime() - t0);
    CHECK(st.volumes == 2 && st.probes == 75 + 75, "stats %d volumes %d probes", st.volumes, st.probes);
    const char *openFile = PROBE_VOLUME_DATA(Scene_Get(open))->data, *roomFile = PROBE_VOLUME_DATA(Scene_Get(room))->data;
    CHECK(strncmp(openFile, "probes/", 7) == 0 && Data_FileExists(Data_Path(openFile)), "open file '%s'", openFile);
    CHECK(Data_FileExists(Data_Path(roomFile)) && strcmp(openFile, roomFile) != 0, "room file '%s'", roomFile);

    Vector3 up = { 0, 1, 0 }, down = { 0, -1, 0 };
    Vector3 openDown, openUp, roomAvg1;
    CHECK(Probes_Sample((Vector3){ 0, 2, 0 }, down, &openDown) && Probes_Sample((Vector3){ 0, 2, 0 }, up, &openUp), "open samples");
    printf("  open: down %.3f %.3f %.3f  up %.3f %.3f %.3f  sky %.3f %.3f %.3f\n", openDown.x, openDown.y, openDown.z, openUp.x, openUp.y, openUp.z, env.ambSky.x, env.ambSky.y, env.ambSky.z);
    CHECK(openDown.x > 1.5f*openDown.y && openDown.x > 1.5f*openDown.z, "light from the red floor is red");
    CHECK(openUp.z > openUp.x, "light from the sky is bluish");
    CHECK(fabsf(Lum(openUp) - Lum(env.ambSky)) < 0.35f*Lum(env.ambSky), "facing up in the open: about the sky's ambient (%.3f vs %.3f)", Lum(openUp), Lum(env.ambSky));
    CHECK(Probes_Sample((Vector3){ rc.x, 3.5f, rc.z }, (Vector3){ 0 }, &roomAvg1), "room sample");
    printf("  room (1 bounce): %.3f %.3f %.3f\n", roomAvg1.x, roomAvg1.y, roomAvg1.z);
    float skyAvg = 0.5f*(Lum(env.ambSky) + Lum(env.ambGround));
    CHECK(Lum(roomAvg1) < 0.75f*skyAvg, "a closed room is darker than the open air (%.3f vs %.3f)", Lum(roomAvg1), skyAvg);

    // Edge fade: half a cell outside still covered a little, far outside not at all
    Vector3 tmp;
    CHECK(Probes_Sample((Vector3){ 4.5f, 2, 0 }, up, &tmp), "just outside the edge: blended");
    CHECK(!Probes_Sample((Vector3){ 20, 2, 0 }, up, &tmp), "far outside: none");

    // Two bounces: the room's walls now take the dark first bounce, so the room gets darker
    PROBE_VOLUME_DATA(Scene_Get(room))->bounces = 2;
    PROBE_VOLUME_DATA(Scene_Get(open))->bounces = 2;
    ok = Probes_Bake(&env, -1, &st, err, sizeof(err));
    CHECK(ok, "bake 2 bounces: %s", err);
    WaitTime(1.1);                      // the loaded files are checked at most once a second
    Vector3 roomAvg2;
    CHECK(Probes_Sample((Vector3){ rc.x, 3.5f, rc.z }, (Vector3){ 0 }, &roomAvg2), "room sample 2");
    printf("  room (2 bounces): %.3f %.3f %.3f\n", roomAvg2.x, roomAvg2.y, roomAvg2.z);
    CHECK(Lum(roomAvg2) < Lum(roomAvg1), "the second bounce darkens the closed room (%.3f < %.3f)", Lum(roomAvg2), Lum(roomAvg1));

    // Bake one volume only
    ok = Probes_Bake(&env, open, &st, err, sizeof(err));
    CHECK(ok && st.volumes == 1, "bake only one: %s", err);
    CHECK(!Probes_Bake(&env, root, &st, err, sizeof(err)), "a node that is no volume");

    // Intensity scales the light
    Vector3 full, half;
    Probes_Sample((Vector3){ 0, 2, 0 }, up, &full);
    PROBE_VOLUME_DATA(Scene_Get(open))->intensity = 0.5f;
    Probes_Sample((Vector3){ 0, 2, 0 }, up, &half);
    CHECK(fabsf(Lum(half)*2 - Lum(full)) < 1e-4f, "intensity 0.5: %.4f vs %.4f", Lum(half), Lum(full));
    PROBE_VOLUME_DATA(Scene_Get(open))->intensity = 1.0f;

    // A broken file is refused
    SaveFileText(Data_Path("probes/_bad.probes"), "not a probe file");
    char keep[OBJ_NAME];
    snprintf(keep, sizeof(keep), "%s", PROBE_VOLUME_DATA(Scene_Get(room))->data);
    snprintf(PROBE_VOLUME_DATA(Scene_Get(room))->data, OBJ_NAME, "probes/_bad.probes");
    CHECK(!Probes_Sample((Vector3){ rc.x, 3.5f, rc.z }, (Vector3){ 0 }, &tmp), "a broken file gives no light");
    snprintf(PROBE_VOLUME_DATA(Scene_Get(room))->data, OBJ_NAME, "%s", keep);
    remove(Data_Path("probes/_bad.probes"));

    // Rendered: inside the room (lit by a dim lamp so something shows), looking down at the floor:
    // darker with the probes than with the sky's ambient everywhere
    int lamp = Scene_Create(CLS_LIGHT, root);
    Scene_Get(lamp)->pos = (Vector3){ rc.x, 5.5f, rc.z };
    Scene_Sync();
    Camera3D cam = { { rc.x - 3, 4.5f, rc.z - 3 }, { rc.x + 1, 0.5f, rc.z + 1 }, { 0, 1, 0 }, 60, CAMERA_PERSPECTIVE };
    float withProbes = CenterLum(cam, &env);
    CHECK(Render_ProbeCount() == 2, "the renderer got both volumes: %d", Render_ProbeCount());
    snprintf(PROBE_VOLUME_DATA(Scene_Get(room))->data, OBJ_NAME, "%s", "");
    float without = CenterLum(cam, &env);
    printf("  floor in the room: %.1f with probes, %.1f without\n", withProbes, without);
    CHECK(Render_ProbeCount() == 1, "one volume left: %d", Render_ProbeCount());
    CHECK(withProbes < without - 3, "the room's floor is darker with its probes (%.1f vs %.1f)", withProbes, without);
    snprintf(PROBE_VOLUME_DATA(Scene_Get(room))->data, OBJ_NAME, "%s", keep);

    // Lua: probes.sample
    Script_Begin();
    lua_State *L = Script_State();
    CHECK(luaL_dostring(L, "local c = probes.sample(vec3(0, 2, 0), vec3(0, -1, 0)); _G.r = c and c.x or -1; _G.none = probes.sample(vec3(500, 0, 500)) == nil") == LUA_OK, "lua: %s", lua_tostring(L, -1));
    lua_getglobal(L, "r"); double r = lua_tonumber(L, -1); lua_pop(L, 1);
    lua_getglobal(L, "none"); bool none = lua_toboolean(L, -1); lua_pop(L, 1);
    CHECK(fabs(r - openDown.x) < 0.2*openDown.x + 1e-3, "probes.sample %.3f (C %.3f)", r, openDown.x);
    CHECK(none, "probes.sample outside is nil");
    Script_End();

    // The component describes its state
    char d[512];
    const ComponentInfo *ci = Comp_Info(COMP_PROBE_VOLUME);
    ci->describe(Scene_Get(open), PROBE_VOLUME_DATA(Scene_Get(open)), d, sizeof(d));
    printf("  describe: %s\n", d);
    CHECK(strstr(d, "Baked") != NULL, "describe says baked");
    Scene_Get(open)->pos.x += 3;
    Scene_Sync();
    ci->describe(Scene_Get(open), PROBE_VOLUME_DATA(Scene_Get(open)), d, sizeof(d));
    CHECK(strstr(d, "bake again") != NULL, "describe sees the volume moved: %s", d);

    // Saved and loaded with the scene
    CHECK(Scene_Save(Data_Path("_probes.scene")), "save");
    CHECK(Scene_Load(Data_Path("_probes.scene")), "load");
    int found = Scene_FindComp(COMP_PROBE_VOLUME);
    CHECK(found >= 0 && PROBE_VOLUME_DATA(Scene_Get(found))->data[0] && PROBE_VOLUME_DATA(Scene_Get(found))->bounces == 2, "the volume and its data path survive a save");
    remove(Data_Path("_probes.scene"));

    Probes_FreeAll();
    CHECK(Probes_LoadedCount() == 0, "freed");
    return Test_Close("probes_test");
}
