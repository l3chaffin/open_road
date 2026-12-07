// Scene test: a big world (the sample world plus a grid of prefab instances) has what it
// should, and save -> load -> save gives the same
// world (same nodes, prefab instances, geometry, obstacles and lights); a loaded world saves
// to the same file every time. Batched objects drop their kept geometry and build it again
// (the same) when a chunk rebuilds or a pick needs it.
#include "test.h"
#include "scene_internal.h"

static double Checksum(const MeshBuilder *b)
{
    double s = 0;
    for (int i = 0; i < b->count*3; i++) s += b->pos[i]*(1 + i % 7);
    return s;
}

typedef struct { int objects, instances, vertices, obstacles, lights; double checksum; } Stats;

static Stats GetStats(void)
{
    Stats s = { 0 };
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (!o) continue;
        s.objects++;
        if (o->prefab[0]) s.instances++;
        if (LIGHT_DATA(o)) { Vector3 p = Scene_WorldPos(i); s.checksum += p.x + p.y + p.z; s.lights++; }
        const ColliderData *c = COLLIDER_DATA(o);
        if (c && c->enabled) { Vector3 p = Scene_WorldPos(i); s.checksum += p.x + p.z*3 + (c->size.x + c->size.y + c->size.z)*7 + c->kind; }
    }
    s.obstacles = Collision_ColliderCount();
    s.vertices = Scene_VertexCount();
    return s;
}

static void Print(const char *tag, Stats s)
{
    printf("%-9s objects %d instances %d vertices %d obstacles %d lights %d checksum %.3f\n",
           tag, s.objects, s.instances, s.vertices, s.obstacles, s.lights, s.checksum);
}

static bool Same(Stats a, Stats b)
{
    return a.objects == b.objects && a.instances == b.instances && a.vertices == b.vertices &&
           a.obstacles == b.obstacles && a.lights == b.lights && fabs(a.checksum - b.checksum) < 0.01;
}

int main(void)
{
    Test_Open("scene_test");
    Play_DefaultScene();
    // A big world: the sample plus a grid of scenery instances, some with overrides
    static const char *const kinds[] = { "prefabs/pine_tree.prefab", "prefabs/broadleaf_tree.prefab", "prefabs/bush.prefab",
                                         "prefabs/rock.prefab", "prefabs/house.prefab", "prefabs/street_lamp.prefab" };
    int grid = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(Scene_Get(grid)->name, OBJ_NAME, "Grid");
    for (int i = 0; i < 180; i++)
    {
        Object *o = Scene_Get(Prefab_Instantiate(kinds[i % 6], grid));
        if (!o) continue;
        o->pos = (Vector3){ -50.0f + (i % 15)*7, 0, -50.0f + (i/15)*8 };
        o->rot.y = (float)(i*37 % 360);
        if (i % 7 == 0) o->scale = (Vector3){ 1.3f, 1.3f, 1.3f };
        Scene_UniqueName(o->id);
    }
    Scene_Sync();
    Stats def = GetStats();
    Print("default", def);
    CHECK(def.objects > 1000 && def.instances > 150, "the world is mostly prefab instances");
    CHECK(def.vertices > 0 && def.obstacles > 50 && def.lights >= 20, "geometry, collision and street lamps");

    char a[DATA_PATH_MAX], b[DATA_PATH_MAX];
    snprintf(a, sizeof(a), "%s", Data_Path("_scene_a.scene"));
    snprintf(b, sizeof(b), "%s", Data_Path("_scene_b.scene"));
    CHECK(Scene_Save(a));
    CHECK(Scene_Load(a));
    Scene_Sync();
    Stats loaded = GetStats();
    Print("loaded", loaded);
    CHECK(Same(def, loaded), "loading the saved world changed it");

    // Saving the loaded world, loading that and saving again must write exactly the same text.
    // (Not the first file: node ids are renumbered on load, which closes the gaps in it.)
    CHECK(Scene_Save(a));
    CHECK(Scene_Load(a));
    Scene_Sync();
    CHECK(Scene_Save(b));
    char *ta = LoadFileText(a), *tb = LoadFileText(b);
    bool same = ta && tb && strcmp(ta, tb) == 0;
    if (ta && tb && !same)       // show the first line that differs
    {
        int line = 1, i = 0;
        while (ta[i] && ta[i] == tb[i]) { if (ta[i] == '\n') line++; i++; }
        while (i > 0 && ta[i - 1] != '\n') i--;
        printf("first difference at line %d:\n  first save:  %.*s\n  second save: %.*s\n", line,
               (int)strcspn(ta + i, "\n"), ta + i, (int)strcspn(tb + i, "\n"), tb + i);
    }
    CHECK(same, "saving a loaded world must write the same file");
    if (ta) printf("scene file: %d bytes\n", (int)strlen(ta));
    UnloadFileText(ta);
    UnloadFileText(tb);

    CHECK(Scene_Load(b));
    Scene_Sync();
    CHECK(Same(def, GetStats()), "reloaded world differs");

    // Kept geometry: every batched static object dropped its copy; the GPU batches still have it all
    int batched = 0, kept = 0, obj = -1;
    for (int i = 0; i < sceneObjCount; i++)
    {
        const ObjCache *c = &sceneCache[i];
        if (!sceneObjs[i].alive || !c->hasGeom || !c->inChunk || c->dynamic) continue;
        batched++;
        if (!c->geoDropped || c->geo.mesh.count) kept++;
        if (obj < 0 && c->bounds.max.y - c->bounds.min.y > 1.0f) obj = i;
    }
    CHECK(batched > 500 && kept == 0, "batched objects drop their kept geometry (%d of %d kept)", kept, batched);
    CHECK(obj >= 0, "a batched object to pick");
    if (obj >= 0)
    {
        // A pick builds it again; the next sync drops it again; each build is the same
        Vector3 top = Vector3Transform((Vector3){ 0, sceneCache[obj].bounds.max.y + 50, 0 }, sceneCache[obj].world);
        Vector3 mid = Vector3Transform(Vector3Scale(Vector3Add(sceneCache[obj].bounds.min, sceneCache[obj].bounds.max), 0.5f), sceneCache[obj].world);
        Ray down = { (Vector3){ mid.x, top.y, mid.z }, (Vector3){ 0, -1, 0 } };
        int hit = -1; float d = 0;
        CHECK(Scene_RayPick(down, &hit, &d) && hit >= 0, "a pick from above hits something (%d at %.1f)", hit, d);
        double first = Checksum(Scene_Geometry(obj));
        CHECK(!sceneCache[obj].geoDropped && Scene_Geometry(obj)->count > 0, "Scene_Geometry builds it again");
        Scene_Sync();
        CHECK(sceneCache[obj].geoDropped, "the next sync drops it again");
        double second = Checksum(Scene_Geometry(obj));
        CHECK(first == second, "the build is the same each time (%.3f, %.3f)", first, second);
        Scene_Sync();

        // A chunk rebuild builds its objects again: the batches come out the same
        int verts = Scene_VertexCount(), rebuilds = Scene_ChunkRebuilds();
        Object *o = Scene_Get(obj);
        Vector3 at = o->pos;
        o->pos.x += 0.5f; Scene_Sync(); Scene_Sync();      // single jumps (a still sync between): it stays batched
        o->pos = at; Scene_Sync(); Scene_Sync();
        CHECK(Scene_ChunkRebuilds() > rebuilds, "moving it rebuilt its chunk");
        CHECK(Scene_VertexCount() == verts, "the rebuilt batches have the same vertices (%d, %d)", Scene_VertexCount(), verts);
        CHECK(sceneCache[obj].geoDropped, "and dropped the copies again");
    }
    remove(a);
    remove(b);
    return Test_Close("scene_test");
}
