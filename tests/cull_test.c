// Culling test: the engine follows OpenGL conventions (counter-clockwise triangles face the viewer,
// back faces are culled in the 3D passes). Every mesh the engine makes must wind its triangles to
// agree with its normals: the primitives, Shape kinds, terrain, roads, the sample models, prefabs and
// build scripts, and meshes baked or drawn through mirrored (negative scale) transforms. Then a
// rendered frame checks that culling is on, that mirrored nodes still show, and that particles do.
#include "test.h"
#include "scene_internal.h"
#include "world_internal.h"

static int warnings = 0;
static void LogCb(int level, const char *t)
{
    printf("  [%d] %s\n", level, t);
    if (level == LOG_WARNING && strstr(t, "clockwise")) warnings++;
}

// Triangles whose winding (a, b, c counter-clockwise) disagrees with their vertex normals
static int BadTris(const float *pos, const float *nrm, int count)
{
    if (!pos || !nrm) return 0;
    int bad = 0;
    for (int k = 0; k + 2 < count; k += 3)
    {
        Vector3 a = { pos[k*3], pos[k*3 + 1], pos[k*3 + 2] }, b = { pos[k*3 + 3], pos[k*3 + 4], pos[k*3 + 5] }, c = { pos[k*3 + 6], pos[k*3 + 7], pos[k*3 + 8] };
        Vector3 f = Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a));
        float len = Vector3Length(f);
        if (len <= 1e-4f*Vector3Distance(a, b)*Vector3Distance(a, c)) continue;     // (nearly) degenerate: a sphere's pole, a cone's tip
        Vector3 n = { nrm[k*3] + nrm[k*3 + 3] + nrm[k*3 + 6], nrm[k*3 + 1] + nrm[k*3 + 4] + nrm[k*3 + 7], nrm[k*3 + 2] + nrm[k*3 + 5] + nrm[k*3 + 8] };
        if (Vector3DotProduct(f, n) <= 0) bad++;
    }
    return bad;
}

// A GPU-only mesh (no CPU copy: terrain, roads) is read back from its buffers; -1 if it cannot be checked
static int BadMesh(Mesh m)
{
    if (m.indices) return -1;
    if (m.vertices) return BadTris(m.vertices, m.normals, m.vertexCount);
    MeshBuilder b;
    if (!MB_ReadBack(m, &b)) return -1;
    int bad = BadTris(b.pos, b.nrm, b.count);
    MB_Free(&b);
    return bad;
}
static int BadBuilder(const MeshBuilder *b) { return BadTris(b->pos, b->nrm, b->count); }

// Every node's built geometry (local space)
static void CheckSceneGeometry(const char *what)
{
    for (int i = 0; i < sceneObjCount; i++)
    {
        const Object *o = Scene_Get(i);
        if (!o || !sceneCache[i].hasGeom) continue;
        int bad = BadBuilder(Scene_Geometry(i));
        CHECK(bad == 0, "%s: node '%s' has %d of %d triangles wound against their normals", what, o->name, bad, Scene_Geometry(i)->count/3);
    }
}

// A frame from cam; returns the color at the view's center
static Color CenterPixel(Camera3D cam)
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
    Test_Open("cull_test");
    Play_Init();

    // Primitives
    const struct { const char *name; Mesh m; } prims[] = { { "cube", prim.cube }, { "sphere", prim.sphere }, { "sphereLo", prim.sphereLo },
        { "cyl", prim.cyl }, { "cylHi", prim.cylHi }, { "cone", prim.cone }, { "cone4", prim.cone4 }, { "torus", prim.torus },
        { "sphereTiny", prim.sphereTiny }, { "cylTiny", prim.cylTiny } };
    for (int i = 0; i < (int)(sizeof(prims)/sizeof(prims[0])); i++)
        CHECK(BadMesh(prims[i].m) == 0, "prim.%s: %d bad triangles", prims[i].name, BadMesh(prims[i].m));
    Mesh cap = GenCapsule(0.5f, 2, 12, 6);
    CHECK(BadMesh(cap) == 0, "capsule: %d bad triangles", BadMesh(cap));
    UnloadMesh(cap);

    // Baking through a mirrored transform keeps the winding counter-clockwise
    Matrix mirror = MatrixMultiply(MatrixScale(-1, 1, 2), MatrixRotateY(0.7f));
    MeshBuilder mb; MB_Init(&mb);
    MB_Append(&mb, prim.cube, mirror, WHITE);
    CHECK(mb.count > 0 && BadBuilder(&mb) == 0, "MB_Append mirrored: %d bad", BadBuilder(&mb));
    MeshBuilder mb2; MB_Init(&mb2);
    MB_AppendBuilder(&mb2, &mb, MatrixScale(1, -1, 1));
    CHECK(mb2.count == mb.count && BadBuilder(&mb2) == 0, "MB_AppendBuilder mirrored: %d bad", BadBuilder(&mb2));
    MB_Free(&mb); MB_Free(&mb2);

    // Shape kinds, the sample models, build scripts and prefabs
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    for (int k = 0; k < SHAPE_KIND_COUNT; k++)
    {
        int s = Scene_Create(CLS_SHAPE, root);
        SHAPE_DATA(Scene_Get(s))->kind = k;
        snprintf(Scene_Get(s)->name, OBJ_NAME, "Shape%d", k);
    }
    static char files[256][OBJ_NAME];
    int n = Res_ListFiles(Res_ModelExtensions, 3, files, 256);
    for (int i = 0; i < n; i++)
    {
        int m = Scene_Create(CLS_MODEL, root);
        snprintf(MODEL_DATA(Scene_Get(m))->path, OBJ_NAME, "%.*s", OBJ_NAME - 1, files[i]);
        snprintf(Scene_Get(m)->name, OBJ_NAME, "%.*s", OBJ_NAME - 1, files[i]);
    }
    CHECK(n >= 3, "sample models found (%d)", n);
    n = Res_ListFiles(ProcMesh_Extensions, 1, files, 256);
    int builds = 0;
    for (int i = 0; i < n; i++)
    {
        if (!Script_HasFunction(files[i], "build")) continue;
        int p = Scene_Create(CLS_PROC_MESH, root);
        snprintf(PROC_MESH_DATA(Scene_Get(p))->path, OBJ_NAME, "%.*s", OBJ_NAME - 1, files[i]);
        snprintf(Scene_Get(p)->name, OBJ_NAME, "%.*s", OBJ_NAME - 1, files[i]);
        builds++;
    }
    CHECK(builds >= 2, "sample build scripts found (%d)", builds);
    n = Res_ListFiles(Prefab_Extensions, 1, files, 256);
    for (int i = 0; i < n; i++) CHECK(Prefab_Instantiate(files[i], root) >= 0, "instantiate %s", files[i]);
    Scene_Sync();
    CheckSceneGeometry("samples");

    // Terrain and a road along a path, in a scene of their own
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    int ter = Scene_Create(CLS_TERRAIN, root);
    TerrainData *td = TERRAIN_DATA(Scene_Get(ter));
    snprintf(td->path, OBJ_NAME, "scripts/terrain.lua");
    td->size = 200; td->resolution = 60;
    int path = Scene_Create(CLS_PATH, root);
    PathData *pd = PATH_DATA(Scene_Get(path));
    pd->road = true; pd->closed = false;
    for (int i = 0; i < 5; i++) Scene_Get(Scene_Create(CLS_NODE3D, path))->pos = (Vector3){ -60.0f + i*30, 0, (i % 2) ? 4.0f : -4.0f };
    Scene_Sync();
    TerrainState *ts = World_TerrainOf(ter);
    PathState *ps = World_PathOf(path);
    CHECK(ts && ts->mesh.vertexCount > 0 && BadMesh(ts->mesh) == 0, "terrain: %d bad triangles", ts ? BadMesh(ts->mesh) : -1);
    CHECK(ps && ps->mesh.vertexCount > 0 && BadMesh(ps->mesh) == 0, "road: %d of %d triangles bad", ps ? BadMesh(ps->mesh) : -1, ps ? ps->mesh.triangleCount : 0);
    CheckSceneGeometry("world");

    // Rendering: a box in front of the camera shows; seen from inside, its faces are all back faces
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    Camera3D cam = { { 0, 1, 6 }, { 0, 1, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    Scene_Sync();
    Color sky = CenterPixel(cam);
    int box = Scene_Create(CLS_SHAPE, root);
    Object *bo = Scene_Get(box);
    bo->pos = (Vector3){ 0, 1, 0 };
    SHAPE_DATA(bo)->color = (Color){ 220, 30, 30, 255 };
    Scene_Sync();
    Color front = CenterPixel(cam);
    CHECK(!Same(front, sky), "a box in view shows (sky %d %d %d, box %d %d %d)", sky.r, sky.g, sky.b, front.r, front.g, front.b);
    bo->scale = (Vector3){ -1, 1, 1 };      // mirrored: drawn and batched with its faces still outward
    for (int f = 0; f < 3; f++) Scene_Sync();
    Color mirrored = CenterPixel(cam);
    CHECK(Same(mirrored, front), "a mirrored box looks the same (%d %d %d vs %d %d %d)", mirrored.r, mirrored.g, mirrored.b, front.r, front.g, front.b);
    for (int f = 0; f < DYNAMIC_SYNCS + 2; f++) { bo->pos.x = f % 2 ? 0.0f : 0.001f; Scene_Sync(); }    // a moving (unbatched) mirrored box
    mirrored = CenterPixel(cam);
    CHECK(Same(mirrored, front), "a moving mirrored box looks the same (%d %d %d)", mirrored.r, mirrored.g, mirrored.b);
    bo->scale = (Vector3){ 20, 20, 20 };    // the camera is inside it now
    for (int f = 0; f < 3; f++) Scene_Sync();
    Color inside = CenterPixel(cam);
    CHECK(Same(inside, sky), "back faces are culled (%d %d %d, sky %d %d %d)", inside.r, inside.g, inside.b, sky.r, sky.g, sky.b);

    // Particles (camera-facing quads) are not culled
    bo->alive = false;
    int pe = Scene_Create(CLS_PARTICLES, root);
    Scene_Get(pe)->pos = (Vector3){ 0, 1, 0 };
    ParticleData *pdata = PARTICLE_DATA(Scene_Get(pe));
    pdata->speed = 0; pdata->speedVar = 0; pdata->burst = 20; pdata->rate = 0; pdata->startSize = pdata->endSize = 1.5f;
    pdata->startAlpha = pdata->endAlpha = 1; pdata->lifetime = 100;
    Scene_Sync();
    Particles_Update(0.01f);
    Color part = CenterPixel(cam);
    CHECK(Particles_Count(pe) > 0 && !Same(part, sky), "particles show (%d %d %d)", part.r, part.g, part.b);

    // A build script whose triangles face away from their normals gets one warning per file version
    SaveFileText(Data_Path("scripts/_inside_out.lua"), (char *)
        "function build(node, mesh)\n"
        "  local up = vec3(0, 1, 0)\n"
        "  mesh:triangle(vec3(0, 0, 0), vec3(1, 0, 0), vec3(0, 0, 1), color(255, 255, 255), up, up, up)\n"   // clockwise seen from above
        "end\n");
    Script_SetLogFunc(LogCb);
    warnings = 0;
    for (int i = 0; i < 2; i++)
    {
        int bad = Scene_Create(CLS_PROC_MESH, root);
        snprintf(PROC_MESH_DATA(Scene_Get(bad))->path, OBJ_NAME, "scripts/_inside_out.lua");
    }
    Scene_Sync();
    CHECK(warnings == 1, "one winding warning for the file (%d)", warnings);

    return Test_Close("cull_test");
}
