// Scene test: a big world (the sample world plus a grid of prefab instances) has what it
// should, and save -> load -> save gives the same
// world (same nodes, prefab instances, geometry, obstacles and lights); a loaded world saves
// to the same file every time.
#include "test.h"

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
    remove(a);
    remove(b);
    return Test_Close("scene_test");
}
