// Scene test: the default world has what it should, and save -> load -> save gives the same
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
    Game_Init();
    Classes_GenerateDefault();
    Scene_Sync();
    Stats def = GetStats();
    Print("default", def);
    CHECK(def.objects > 1000 && def.instances > 100, "the default world is mostly prefab instances");
    CHECK(def.vertices > 0 && def.obstacles > 50 && def.lights >= 20, "geometry, collision and street lamps");
    CHECK(Scene_FindComp(COMP_CHARACTER) >= 0 && Scene_FindComp(COMP_CAR) >= 0, "player and car");

    const char *a = DATA_DIR "/_scene_a.scene", *b = DATA_DIR "/_scene_b.scene";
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
