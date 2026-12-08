// Reflection probes: baking (a probe next to a red sunlit wall sees red that way and the sky the other),
// the .refl files and the Baked Data path, sampling (CPU and Lua), roughness, box projection, the box's
// fade and nesting (the smaller box wins), and the rendered frame (a mirror floor reflects the red wall
// with the probe and the sky without it).
#include "test.h"
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

#define W 320
#define H 240

static int Box(int parent, Vector3 pos, Vector3 size, Color c, const char *mat)
{
    int id = Scene_Create(CLS_SHAPE, parent);
    Object *o = Scene_Get(id);
    o->pos = pos;
    ShapeData *s = SHAPE_DATA(o);
    s->size = size;
    s->color = c;
    if (mat) snprintf(s->material, OBJ_NAME, "%s", mat);
    return id;
}

static int Probe(int parent, const char *name, Vector3 pos, Vector3 size)
{
    int id = Scene_Create(CLS_REFLECTION_PROBE, parent);
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    REFLECTION_PROBE_DATA(o)->size = size;
    return id;
}

static float Lum(Vector3 c) { return 0.2126f*c.x + 0.7152f*c.y + 0.0722f*c.z; }

// The average color around the frame's center
static Vector3 CenterColor(Camera3D cam, Env *env)
{
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, env, cam.target);
    Image img = LoadImageFromScreen();
    EndDrawing();
    Vector3 s = { 0 }; int n = 0;
    for (int y = H/2 - 6; y <= H/2 + 6; y++)
        for (int x = W/2 - 6; x <= W/2 + 6; x++) { Color c = GetImageColor(img, x, y); s = Vector3Add(s, (Vector3){ c.r, c.g, c.b }); n++; }
    UnloadImage(img);
    return Vector3Scale(s, 1.0f/n);
}

int main(void)
{
    Test_Open("reflections_test");
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    Env env = Play_SkyEnv(12.0f);
    char err[256];

    remove(Data_Path("reflections/_bad.refl"));
    CHECK(!Reflections_Bake(&env, -1, NULL, err, sizeof(err)), "nothing to bake");
    printf("  no probes: %s\n", err);

    // A mirror floor with a red wall on its +x side, a probe over it; a small probe nested in the big one
    MakeDirectory(Data_Path("materials"));
    SaveFileText(Data_Path("materials/_mirror.mat"), "base_color = 255 255 255 255\nmetallic = 1\nroughness = 0.05\n");
    Box(root, (Vector3){ 0, -0.5f, 0 }, (Vector3){ 40, 1, 40 }, WHITE, "materials/_mirror.mat");
    Box(root, (Vector3){ 6.25f, 3, 0 }, (Vector3){ 0.5f, 6, 12 }, (Color){ 230, 40, 30, 255 }, NULL);
    int big = Probe(root, "Big", (Vector3){ 0, 2, 0 }, (Vector3){ 12, 6, 12 });
    int small = Probe(root, "Small", (Vector3){ -3, 2, -3 }, (Vector3){ 3, 3, 3 });
    Scene_Sync();
    CHECK(fabsf(Scene_WorldPos(big).y - 2) < 1e-4f, "probes do not snap to the ground");

    ReflectionBakeStats st;
    bool ok = Reflections_Bake(&env, -1, &st, err, sizeof(err));
    CHECK(ok, "bake: %s", err);
    printf("  baked %d probes in %.2f s\n", st.probes, st.seconds);
    CHECK(st.probes == 2, "stats %d probes", st.probes);
    const char *bigFile = REFLECTION_PROBE_DATA(Scene_Get(big))->data, *smallFile = REFLECTION_PROBE_DATA(Scene_Get(small))->data;
    CHECK(strncmp(bigFile, "reflections/", 12) == 0 && Data_FileExists(Data_Path(bigFile)), "big file '%s'", bigFile);
    CHECK(Data_FileExists(Data_Path(smallFile)) && strcmp(bigFile, smallFile) != 0, "small file '%s'", smallFile);

    // What the big probe sees from its center: the red wall toward +x, the sky toward -x and up
    Vector3 c = { 0, 2, 0 }, px = { 1, 0, 0 }, nx = { -1, 0, 0 }, up = { 0, 1, 0 };
    Vector3 wall, away, sky, wallRough;
    CHECK(Reflections_Sample(c, px, 0, &wall) && Reflections_Sample(c, nx, 0, &away) && Reflections_Sample(c, up, 0, &sky), "samples");
    printf("  +x %.3f %.3f %.3f  -x %.3f %.3f %.3f  up %.3f %.3f %.3f\n", wall.x, wall.y, wall.z, away.x, away.y, away.z, sky.x, sky.y, sky.z);
    CHECK(wall.x > 2*wall.y && wall.x > 2*wall.z, "the red wall reflects red");
    CHECK(away.z > away.x && sky.z > sky.x, "the sky reflects blue");
    // Rough reflections blur the wall into the sky around it
    CHECK(Reflections_Sample(c, px, 1, &wallRough), "rough sample");
    printf("  +x rough %.3f %.3f %.3f\n", wallRough.x, wallRough.y, wallRough.z);
    CHECK(wallRough.x/(wallRough.z + 1e-4f) < wall.x/(wall.z + 1e-4f), "a rough reflection is less red than a mirror's");
    // Mirror levels follow the direction smoothly (no seams across the octahedral map's fold)
    Vector3 down1, down2;
    Reflections_Sample(c, Vector3Normalize((Vector3){ 0.01f, -1, 0.01f }), 0, &down1);
    Reflections_Sample(c, Vector3Normalize((Vector3){ -0.01f, -1, -0.01f }), 0, &down2);
    CHECK(Vector3Distance(down1, down2) < 0.1f*Lum(down1) + 1e-3f, "no seam straight down (%.3f vs %.3f)", Lum(down1), Lum(down2));

    // Box projection: from (4, 1, -4) this ray meets the box's +x face at the red wall's middle, but from
    // the capture point the same direction passes the wall's end: only the projected lookup sees red
    Vector3 p = { 4, 1, -4 }, d = Vector3Normalize((Vector3){ 0.5f, 0, 1 }), withProj, noProj;
    Reflections_Sample(p, d, 0, &withProj);
    REFLECTION_PROBE_DATA(Scene_Get(big))->boxProjection = false;
    Reflections_Sample(p, d, 0, &noProj);
    REFLECTION_PROBE_DATA(Scene_Get(big))->boxProjection = true;
    printf("  off center: projected %.3f %.3f %.3f  infinite %.3f %.3f %.3f\n", withProj.x, withProj.y, withProj.z, noProj.x, noProj.y, noProj.z);
    CHECK(withProj.x > 2*withProj.z, "projected onto the box: the red wall");
    CHECK(noProj.z > noProj.x, "infinitely far: the sky past the wall");
    Vector3 cp, cn;
    Reflections_Sample(c, d, 0, &cp);
    REFLECTION_PROBE_DATA(Scene_Get(big))->boxProjection = false;
    Reflections_Sample(c, d, 0, &cn);
    REFLECTION_PROBE_DATA(Scene_Get(big))->boxProjection = true;
    CHECK(Vector3Distance(cp, cn) < 1e-4f, "at the capture point both agree");

    // Outside every box: nothing; the smaller box wins inside it
    Vector3 tmp;
    CHECK(!Reflections_Sample((Vector3){ 30, 2, 0 }, px, 0, &tmp), "outside: none");
    Vector3 inSmall, smallOwn;
    Reflections_Sample((Vector3){ -3, 2, -3 }, px, 0, &inSmall);
    REFLECTION_PROBE_DATA(Scene_Get(big))->intensity = 0;          // the small one alone
    Reflections_Sample((Vector3){ -3, 2, -3 }, px, 0, &smallOwn);
    REFLECTION_PROBE_DATA(Scene_Get(big))->intensity = 1;
    CHECK(Vector3Distance(inSmall, smallOwn) < 1e-3f, "the small box's center is all small probe");

    // Intensity scales it
    Vector3 half;
    REFLECTION_PROBE_DATA(Scene_Get(big))->intensity = 0.5f;
    Reflections_Sample(c, px, 0, &half);
    REFLECTION_PROBE_DATA(Scene_Get(big))->intensity = 1;
    CHECK(fabsf(Lum(half)*2 - Lum(wall)) < 1e-3f*Lum(wall) + 1e-5f, "intensity 0.5: %.4f vs %.4f", Lum(half), Lum(wall));

    // Bake one only; a node that is no probe
    ok = Reflections_Bake(&env, small, &st, err, sizeof(err));
    CHECK(ok && st.probes == 1, "bake only one: %s", err);
    CHECK(!Reflections_Bake(&env, root, &st, err, sizeof(err)), "a node that is no probe");

    // Rendered: looking at the mirror floor in front of the wall, it reflects red with the probe
    Camera3D cam = { { -4, 3, 0 }, { 2, 0, 0 }, { 0, 1, 0 }, 60, CAMERA_PERSPECTIVE };
    Vector3 with = CenterColor(cam, &env);
    CHECK(Render_ReflectionCount() == 2, "the renderer got both probes: %d", Render_ReflectionCount());
    char keep[OBJ_NAME];
    snprintf(keep, sizeof(keep), "%s", bigFile);
    REFLECTION_PROBE_DATA(Scene_Get(big))->data[0] = 0;
    Vector3 without = CenterColor(cam, &env);
    CHECK(Render_ReflectionCount() == 1, "one probe left: %d", Render_ReflectionCount());
    printf("  mirror floor: %.0f %.0f %.0f with the probe, %.0f %.0f %.0f without\n", with.x, with.y, with.z, without.x, without.y, without.z);
    CHECK(with.x - with.z > without.x - without.z + 30, "the floor reflects the red wall with the probe");
    snprintf(REFLECTION_PROBE_DATA(Scene_Get(big))->data, OBJ_NAME, "%s", keep);

    // A broken file is refused
    MakeDirectory(Data_Path("reflections"));
    SaveFileText(Data_Path("reflections/_bad.refl"), "not a reflection file");
    snprintf(REFLECTION_PROBE_DATA(Scene_Get(small))->data, OBJ_NAME, "reflections/_bad.refl");
    REFLECTION_PROBE_DATA(Scene_Get(big))->data[0] = 0;
    CHECK(!Reflections_Sample((Vector3){ -3, 2, -3 }, px, 0, &tmp), "a broken file gives no reflection");
    snprintf(REFLECTION_PROBE_DATA(Scene_Get(big))->data, OBJ_NAME, "%s", keep);
    remove(Data_Path("reflections/_bad.refl"));

    // Lua: reflections.sample
    Script_Begin();
    lua_State *L = Script_State();
    CHECK(luaL_dostring(L, "local c = reflections.sample(vec3(0, 2, 0), vec3(1, 0, 0)); _G.r = c and c.x or -1; _G.none = reflections.sample(vec3(500, 0, 500), vec3(0, 1, 0), 0.5) == nil") == LUA_OK, "lua: %s", lua_tostring(L, -1));
    lua_getglobal(L, "r"); double r = lua_tonumber(L, -1); lua_pop(L, 1);
    lua_getglobal(L, "none"); bool none = lua_toboolean(L, -1); lua_pop(L, 1);
    CHECK(fabs(r - wall.x) < 0.01*wall.x + 1e-4, "reflections.sample %.3f (C %.3f)", r, wall.x);
    CHECK(none, "reflections.sample outside is nil");
    Script_End();

    // The component describes its state
    char desc[512];
    const ComponentInfo *ci = Comp_Info(COMP_REFLECTION_PROBE);
    ci->describe(Scene_Get(big), REFLECTION_PROBE_DATA(Scene_Get(big)), desc, sizeof(desc));
    printf("  describe: %s\n", desc);
    CHECK(strstr(desc, "Baked") != NULL, "describe says baked");
    Scene_Get(big)->pos.x += 3;
    Scene_Sync();
    ci->describe(Scene_Get(big), REFLECTION_PROBE_DATA(Scene_Get(big)), desc, sizeof(desc));
    CHECK(strstr(desc, "bake again") != NULL, "describe sees the probe moved: %s", desc);

    // Saved and loaded with the scene
    CHECK(Scene_Save(Data_Path("_refl.scene")), "save");
    CHECK(Scene_Load(Data_Path("_refl.scene")), "load");
    int found = Scene_FindComp(COMP_REFLECTION_PROBE);
    CHECK(found >= 0 && REFLECTION_PROBE_DATA(Scene_Get(found))->data[0] && REFLECTION_PROBE_DATA(Scene_Get(found))->boxProjection, "the probe and its data path survive a save");
    remove(Data_Path("_refl.scene"));
    remove(Data_Path("materials/_mirror.mat"));

    Reflections_FreeAll();
    CHECK(Reflections_LoadedCount() == 0, "freed");
    return Test_Close("reflections_test");
}
