// Prefab tests: instances and overrides, save/load, editing and reloading the prefab file,
// revert, apply, unpack, making prefabs (nested too) and the Lua prefab API
#include "test.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }
static int Alive(void) { int n = 0; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i)) n++; return n; }

int main(void)
{
    Test_Open("prefab_test");
    Play_Init();
    Script_SetLogFunc(LogCb);
    Play_DefaultScene();

    // ---- sample world ----
    int wm = Find("Windmill"), sails = Find("Sails"), c1 = Find("Crate1"), c3 = Find("Crate3");
    CHECK(wm >= 0 && sails >= 0 && c1 >= 0 && c3 >= 0, "nodes");
    CHECK(strcmp(Scene_Get(wm)->prefab, "prefabs/windmill.prefab") == 0, "windmill prefab");
    CHECK(Scene_Get(sails)->prefabPart && Prefab_InstanceRoot(sails) == wm, "sails part");
    CHECK(Prefab_OverrideCount(c1) == 0, "crate1 overrides %d", Prefab_OverrideCount(c1));
    CHECK(Prefab_OverrideCount(c3) == 2, "crate3 overrides %d", Prefab_OverrideCount(c3));
    CHECK(Prefab_IsOverridden(c3, COMP_SCRIPT, NULL), "added script");
    int count = Alive();

    // ---- save and load ----
    char path[DATA_PATH_MAX];
    snprintf(path, sizeof(path), "%s", Data_Path("_prefab_test.scene"));
    CHECK(Scene_Save(path), "save");
    char *text = LoadFileText(path);
    CHECK(strstr(text, "prefab=\"prefabs/windmill.prefab\"") != NULL, "instance header");
    CHECK(strstr(text, "name = \"Sails\"") == NULL, "parts not saved");
    CHECK(strstr(text, "script = \"scripts/hop.lua\"") != NULL, "override saved");
    printf("scene file: %d bytes\n", (int)strlen(text));
    UnloadFileText(text);
    CHECK(Scene_Load(path), "load");
    CHECK(Alive() == count, "count after load %d vs %d", Alive(), count);
    c1 = Find("Crate1"); c3 = Find("Crate3"); sails = Find("Sails"); wm = Find("Windmill");
    CHECK(sails >= 0 && Prefab_InstanceRoot(sails) == wm, "sails after load");
    CHECK(!COLLIDER_DATA(Scene_Get(c3))->enabled && Obj_Comp(Scene_Get(c3), COMP_SCRIPT), "crate3 overrides after load");

    // ---- edit the prefab file: instances update, overrides stay ----
    char *orig = LoadFileText(Data_Path("prefabs/crate.prefab"));
    SaveFileText(Data_Path("prefabs/crate.prefab"), (char *)TextReplace(orig, "layer = 0", "layer = 3"));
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
    text = LoadFileText(Data_Path("prefabs/crate.prefab"));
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
    text = LoadFileText(Data_Path("prefabs/_test_outer.prefab"));
    CHECK(strstr(text, "prefab=\"prefabs/_test_pair.prefab\"") != NULL, "nested instance kept as instance");
    UnloadFileText(text);
    int o2 = Prefab_Instantiate("prefabs/_test_outer.prefab", Scene_Root());
    int all = 0; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_IsAncestor(o2, i)) all++;
    CHECK(all == 3, "nested flattened: %d", all);

    // restore the crate prefab
    SaveFileText(Data_Path("prefabs/crate.prefab"), orig);
    UnloadFileText(orig);
    remove(Data_Path("prefabs/_test_pair.prefab")); remove(Data_Path("prefabs/_test_outer.prefab")); remove(path);
    Prefab_ReloadAll();

    // ---- edit a prefab file as a scene of its own (the editor's prefab tabs) ----
    Play_DefaultScene();
    count = Alive();
    int cap = Scene_Capacity();
    Object *keep = (Object *)calloc(cap, sizeof(Object));       // the scene put away, as the editor does
    for (int i = 0; i < cap; i++) Obj_CopyInto(&keep[i], Scene_Slot(i));
    PrefabOverrides *po = Prefab_CaptureOverrides();            // against the prefab as it is now
    orig = LoadFileText(Data_Path("prefabs/crate.prefab"));
    CHECK(Scene_Load(Data_Path("prefabs/crate.prefab")), "prefab loads as a scene");
    int proot = Scene_Root();
    CHECK(proot >= 0 && !Scene_Get(proot)->prefab[0] && !Scene_Get(proot)->prefabPart, "prefab root is a plain scene root");
    CHECK(strcmp(Scene_Path(), "prefabs/crate.prefab") == 0, "scene path %s", Scene_Path());
    COLLIDER_DATA(Scene_Get(proot))->layer = 5;
    Scene_Get(proot)->pos = (Vector3){ 3, 0, 0 };               // not saved: the root's transform is each instance's own
    CHECK(Prefab_Save(proot, "prefabs/crate.prefab"), "save the prefab scene");
    Prefab_ReloadAll();         // the prefab tab rereads the files (its change poll): the old crate is forgotten
    int gen0 = Prefab_Generation();
    Scene_Clear();
    for (int i = 0; i < cap; i++) { Scene_SetSlot(i, &keep[i]); Obj_Release(&keep[i]); }
    free(keep);
    n = Prefab_RebuildFrom(po);
    CHECK(Prefab_Generation() > gen0, "generation goes up");
    c1 = Find("Crate1"); c3 = Find("Crate3");
    CHECK(n > 0 && c1 >= 0 && COLLIDER_DATA(Scene_Get(c1))->layer == 5, "instance took the prefab scene's edit");
    CHECK(c3 >= 0 && !COLLIDER_DATA(Scene_Get(c3))->enabled, "override kept");
    CHECK(Alive() == count, "count after prefab edit %d vs %d", Alive(), count);
    text = LoadFileText(Data_Path("prefabs/crate.prefab"));
    CHECK(strstr(text, "position = 0 0 0") != NULL, "root position not saved");
    UnloadFileText(text);
    SaveFileText(Data_Path("prefabs/crate.prefab"), orig);
    UnloadFileText(orig);
    Prefab_ReloadAll();

    // ---- Lua prefab API ----
    Play_DefaultScene();
    SaveFileText(Data_Path("scripts/_inst_t.lua"),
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
    static PlaySession s;
    Play_Begin(&s);
    for (int f = 0; f < 6; f++) Play_Update(&s, 1.0f/60, false);
    CHECK(Alive() == before2 + 1, "scene.instantiate");
    Play_End(&s);
    remove(Data_Path("scripts/_inst_t.lua"));

    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("prefab_test");
}
