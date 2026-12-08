// Instance test: repeated models drawn as GPU instances (grouping by file and tint, still and moving
// members, picking), their simpler copies by distance and culling, and that an instanced frame looks
// the same as a batched one.
#include "test.h"
#include "scene_internal.h"

static int AddModel(const char *path, Vector3 pos, Color tint)
{
    int id = Scene_Create(CLS_MODEL, Scene_Root());
    Object *o = Scene_Get(id);
    o->pos = pos;
    ModelData *md = MODEL_DATA(o);
    snprintf(md->path, OBJ_NAME, "%s", path);
    md->tint = tint;
    md->snap = false;
    return id;
}

static void Fresh(void)
{
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
}

// A frame from cam; returns the color at the view's center
static Color Frame(Camera3D cam)
{
    Env env = Play_SkyEnv(12);
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, 320, 240 }, &env, cam.target);
    Image img = LoadImageFromScreen();
    EndDrawing();
    Color c = GetImageColor(img, img.width/2, img.height/2);
    UnloadImage(img);
    return c;
}

static bool Same(Color a, Color b) { return abs(a.r - b.r) < 6 && abs(a.g - b.g) < 6 && abs(a.b - b.b) < 6; }

int main(void)
{
    Test_Open("instance_test");
    Play_Init();
    const char *crate = "models/crate.glb", *mill = "models/windmill.glb";
    Camera3D cam = { { 0, 1.2f, 6 }, { 0, 0.5f, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };

    // ---- a batched frame to compare with: two crates are too few to instance ----
    Fresh();
    int center = AddModel(crate, (Vector3){ 0, 0, 0 }, WHITE);
    AddModel(crate, (Vector3){ 30, 0, -30 }, WHITE);
    Scene_Sync();
    int groups, inst, drawn;
    Scene_InstanceStats(&groups, &inst, &drawn);
    CHECK(groups == 0 && inst == 0 && Scene_VertexCount() > 0, "two copies stay batched (%d groups, %d vertices)", groups, Scene_VertexCount());
    Color batched = Frame(cam);

    // ---- enough copies: one group, nothing batched ----
    for (int i = 0; i < 10; i++) AddModel(crate, (Vector3){ -12.0f + i*2.5f, 0, -8 }, WHITE);
    Scene_Sync();
    Scene_InstanceStats(&groups, &inst, &drawn);
    CHECK(groups == 1 && inst == 12, "instanced (%d groups, %d instances)", groups, inst);
    CHECK(Scene_VertexCount() == 0 && Scene_BatchCount() == 0, "out of the batches (%d vertices)", Scene_VertexCount());
    Color instanced = Frame(cam);
    Scene_InstanceStats(NULL, NULL, &drawn);
    CHECK(drawn > 0 && drawn <= 12, "drawn (%d)", drawn);
    CHECK(Render_CanInstance(), "the built-in shaders draw instances");
    CHECK(Same(batched, instanced) && !Same(instanced, BLACK), "an instance looks like the batched copy (%d %d %d vs %d %d %d)",
          instanced.r, instanced.g, instanced.b, batched.r, batched.g, batched.b);

    // ---- tints group apart; picking still finds instances ----
    AddModel(crate, (Vector3){ 0, 0, 20 }, RED);
    AddModel(crate, (Vector3){ 2, 0, 20 }, RED);
    Scene_Sync();
    Scene_InstanceStats(&groups, &inst, NULL);
    CHECK(groups == 1 && inst == 12 && Scene_VertexCount() > 0, "two red copies are batched on their own (%d groups)", groups);
    int hit = -1; float dist;
    CHECK(Scene_RayPick((Ray){ { 0, 0.3f, 5 }, { 0, 0, -1 } }, &hit, &dist) && hit == center, "picking an instance (hit %d)", hit);
    AddModel(crate, (Vector3){ 4, 0, 20 }, RED);
    Scene_Sync();
    Scene_InstanceStats(&groups, &inst, NULL);
    CHECK(groups == 2 && inst == 15, "a third red copy makes its own group (%d groups, %d instances)", groups, inst);

    // ---- moving members stay instances ----
    for (int f = 0; f < 5; f++) { Scene_Get(center)->pos.x = f*0.1f; Scene_Sync(); }
    Scene_InstanceStats(&groups, &inst, NULL);
    CHECK(inst == 15 && sceneCache[center].instanced && !sceneCache[center].dynamic, "a moving copy is still an instance");
    Frame(cam);
    Scene_InstanceStats(NULL, NULL, &drawn);
    CHECK(drawn > 0, "drawn while moving (%d)", drawn);

    // ---- simpler copies and culling by distance ----
    Fresh();
    for (int i = 0; i < 4; i++) AddModel(mill, (Vector3){ i*12.0f, 0, 0 }, WHITE);
    Scene_Sync();
    Frame(cam);
    int t0 = Inst_LodTriangles(mill, 0), t1 = Inst_LodTriangles(mill, 1), t2 = Inst_LodTriangles(mill, 2);
    CHECK(t0 > 0 && t1 > 0 && t1 < t0 && (t2 == 0 || t2 < t1), "simpler copies (%d, %d, %d triangles)", t0, t1, t2);
    Fresh();
    for (int i = 0; i < 4; i++) AddModel(crate, (Vector3){ i*3.0f, 0, 0 }, WHITE);
    Scene_Sync();
    Camera3D far = { { 0, 30, 1000 }, { 0, 0, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };   // a crate is far under a pixel there
    Frame(far);
    Scene_InstanceStats(NULL, NULL, &drawn);
    CHECK(drawn == 0, "too small to see from 1 km: not drawn (%d)", drawn);
    Scene_SetLodBias(0);
    Frame(far);
    Scene_InstanceStats(NULL, NULL, &drawn);
    CHECK(drawn == 4, "LOD bias 0 draws them all (%d)", drawn);
    Scene_SetLodBias(1);
    MODEL_DATA(Scene_Get(1))->lod = false;
    Scene_Sync();
    Scene_InstanceStats(&groups, &inst, NULL);
    CHECK(groups == 1 && inst == 3, "LOD off is a group of its own (too small: batched) (%d groups, %d instances)", groups, inst);

    Scene_Clear();
    Scene_InstanceStats(&groups, &inst, NULL);
    CHECK(groups == 0 && inst == 0, "cleared with the scene");
    return Test_Close("instance_test");
}
