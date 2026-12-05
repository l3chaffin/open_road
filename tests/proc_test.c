// ProceduralMesh test: build scripts, their parameters (Inspector list, save/load, prefab
// overrides, hot reload), errors, play scripts changing parameters, and the rock/flowers prefabs.
#include "test.h"

static char logText[4096];
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    size_t n = strlen(logText);
    snprintf(logText + n, sizeof(logText) - n, "%s\n", t);
}

static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

static int Verts(int id) { (void)id; Scene_Sync(); return Scene_VertexCount(); }

static int *IntProp(int id, const char *key) { const PropDesc *p; int *v = (int *)Obj_FindProp(Scene_Get(id), key, &p); return (v && p->type == PT_INT) ? v : NULL; }

static int MakeProc(const char *name, const char *script)
{
    int id = Scene_Create(CLS_PROC_MESH, Scene_Root());
    snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", name);
    snprintf(PROC_MESH_DATA(Scene_Get(id))->path, OBJ_NAME, "%s", script);
    return id;
}

static const char *boxes =
    "params = {\n"
    "    { 'color', color(10, 20, 30) },\n"
    "    { 'count', 2, min = 1, max = 9 },\n"
    "    { 'size', 0.5, label = 'Box Size' },\n"
    "    { 'hollow', false },\n"
    "    { 'offset', vec3(0, 1, 0) },\n"
    "}\n"
    "function build(node, mesh)\n"
    "    for k = 1, node.count do\n"
    "        mesh:shape('Box', node.offset + vec3(k * 2, 0, 0), vec3(node.size, node.size, node.size), node.color)\n"
    "    end\n"
    "    log('rnd', random(5):float(), hash(3, 4))\n"
    "end\n";

int main(void)
{
    Test_Open("proc_test");
    Script_SetLogFunc(LogCb);
    Scene_Clear();
    Scene_Create(CLS_NODE3D, -1);
    Write("scripts/_boxes.lua", boxes);

    // ---- parameters and geometry ----
    int a = MakeProc("A", "scripts/_boxes.lua");
    int v2 = Verts(a);
    CHECK(v2 > 0 && Scene_HasGeometry(a), "built (%d vertices)", v2);
    PropDesc props[MAX_PROPS];
    int np = Comp_Props(COMP_PROC_MESH, PROC_MESH_DATA(Scene_Get(a)), props, MAX_PROPS);
    CHECK(np == 7, "2 fixed + 5 parameters, got %d", np);
    CHECK(np == 7 && strcmp(props[2].key, "color") == 0 && props[2].type == PT_COLOR && (props[2].flags & PROP_PARAM), "color param");
    CHECK(np == 7 && props[3].type == PT_INT && props[3].min == 1 && props[3].max == 9 && strcmp(props[3].label, "Count") == 0, "count param");
    CHECK(np == 7 && props[4].type == PT_FLOAT && strcmp(props[4].label, "Box Size") == 0, "size param, label %s", np == 7 ? props[4].label : "-");
    CHECK(np == 7 && props[5].type == PT_BOOL && props[6].type == PT_VEC3, "bool and vec3 params");
    int *count = IntProp(a, "count");
    CHECK(count && *count == 2, "default value");
    *count = 4;
    CHECK(Verts(a) == v2*2, "a parameter change rebuilds: %d vs %d", Verts(a), v2*2);
    BoundingBox b = Scene_LocalBounds(a);
    CHECK(fabsf(b.max.x - 8.25f) < 0.01f && fabsf(b.min.y - 0.75f) < 0.01f, "geometry follows the params (max.x %.2f)", b.max.x);
    // random() and hash() match the engine's C versions
    Rng r = { 5u*2654435761u + 12345u };
    float c1 = RngF(&r, 0, 1);
    const char *rnd = strstr(logText, "rnd ");
    char *end = NULL;
    double lr = rnd ? strtod(rnd + 4, &end) : -1, lh = end ? strtod(end, NULL) : -1;
    CHECK(fabs(lr - c1) < 1e-6 && fabs(lh - Hash2(3, 4)) < 1e-6, "random/hash match C (Lua %f %f, C %f %f)", lr, lh, c1, Hash2(3, 4));

    // ---- save and load keep the values ----
    char path[DATA_PATH_MAX];
    snprintf(path, sizeof(path), "%s", Data_Path("_proc.scene"));
    CHECK(Scene_Save(path));
    char *text = LoadFileText(path);
    CHECK(text && strstr(text, "[component type=\"ProceduralMesh\"]") && strstr(text, "count = 4") && strstr(text, "offset = 0 1 0"), "saved params");
    UnloadFileText(text);
    CHECK(Scene_Load(path));
    a = Find("A");
    CHECK(a >= 0 && IntProp(a, "count") && *IntProp(a, "count") == 4 && Verts(a) == v2*2, "loaded params");

    // ---- prefab: instances override parameters, matched by name ----
    CHECK(Prefab_MakeInstance(a, "prefabs/_boxes.prefab"), "make prefab");
    int i2 = Prefab_Instantiate("prefabs/_boxes.prefab", Scene_Root());
    snprintf(Scene_Get(i2)->name, OBJ_NAME, "B");
    CHECK(i2 >= 0 && Prefab_OverrideCount(i2) == 0, "fresh instance matches");
    *IntProp(i2, "count") = 1;
    CHECK(Prefab_OverrideCount(i2) == 1, "one override, got %d", Prefab_OverrideCount(i2));
    const PropDesc *pd = NULL;
    Obj_FindProp(Scene_Get(i2), "count", &pd);
    PropDesc countDesc = *pd;
    CHECK(Prefab_IsOverridden(i2, COMP_PROC_MESH, &countDesc), "count marked overridden");
    CHECK(Scene_Save(path) && Scene_Load(path), "save/load with an override");
    i2 = Find("B");
    CHECK(i2 >= 0 && *IntProp(i2, "count") == 1 && Prefab_OverrideCount(i2) == 1, "override kept");
    Prefab_Revert(i2);
    CHECK(*IntProp(i2, "count") == 4, "revert gives the prefab's value");

    // ---- hot reload: a new parameter, the others keep their values ----
    *IntProp(Find("A"), "count") = 3;
    WaitTime(1.1);
    Write("scripts/_boxes.lua",
        "params = { { 'height', 2.0 }, { 'count', 2 }, { 'color', color(1, 2, 3) } }\n"
        "function build(node, mesh) for k = 1, node.count do mesh:shape('Box', vec3(k, 0, 0), vec3(1, node.height, 1), node.color) end end\n");
    WaitTime(1.1);
    a = Find("A");
    Scene_Sync();
    np = Comp_Props(COMP_PROC_MESH, PROC_MESH_DATA(Scene_Get(a)), props, MAX_PROPS);
    CHECK(np == 5 && strcmp(props[2].key, "height") == 0 && strcmp(props[3].key, "count") == 0, "new parameter list (%d)", np);
    CHECK(*IntProp(a, "count") == 3 && PROC_MESH_DATA(Scene_Get(a))->params[2].value.c.r == 10, "values kept by name");
    CHECK(fabsf(Scene_LocalBounds(a).max.y - 1) < 0.01f, "rebuilt with the new file");

    // ---- errors: reported once, nothing crashes ----
    Write("scripts/_err.lua", "params = { { 'n', 1 } }\nfunction build(node, mesh) local x = nil; x.y = 1 end\n");
    Write("scripts/_write.lua", "function build(node, mesh) node.name = 'changed' end\n");
    Write("scripts/_badparams.lua", "params = { { 'n', 'text' } }\nfunction build(node, mesh) end\n");
    Write("scripts/_syntax.lua", "function build(node, mesh\n");
    int e1 = MakeProc("E1", "scripts/_err.lua"), e2 = MakeProc("E2", "scripts/_err.lua");
    int w = MakeProc("W", "scripts/_write.lua");
    int bp = MakeProc("BP", "scripts/_badparams.lua");
    int sy = MakeProc("SY", "scripts/_syntax.lua");
    int miss = MakeProc("MISS", "scripts/_missing.lua");
    logText[0] = 0;
    Scene_Sync();
    int errs = 0;
    for (char *s = logText; (s = strstr(s, "_err.lua")) != NULL; s++) errs++;
    CHECK(errs == 1, "one error for two nodes, got %d", errs);
    CHECK(strstr(logText, "cannot change nodes") && strcmp(Scene_Get(w)->name, "W") == 0, "build cannot change nodes");
    CHECK(strstr(logText, "_badparams.lua: ") && strstr(logText, "default of 'n'"), "bad params reported");
    char d[512];
    const ComponentInfo *ci = Comp_Info(COMP_PROC_MESH);
    ci->describe(Scene_Get(e1), PROC_MESH_DATA(Scene_Get(e1)), d, sizeof(d));
    CHECK(strstr(d, "Build error") != NULL, "describe: %s", d);
    ci->describe(Scene_Get(sy), PROC_MESH_DATA(Scene_Get(sy)), d, sizeof(d));
    CHECK(strstr(d, "Build error") != NULL, "syntax error describe: %s", d);
    ci->describe(Scene_Get(miss), PROC_MESH_DATA(Scene_Get(miss)), d, sizeof(d));
    CHECK(strstr(d, "not found") != NULL, "missing describe: %s", d);
    CHECK(!Scene_HasGeometry(e1) && !Scene_HasGeometry(e2) && !Scene_HasGeometry(bp), "no geometry after errors");
    float age;
    CHECK(strlen(Script_LastError(&age)) > 0, "last error set");
    CHECK(Scene_Save(path) && Scene_Load(path), "a scene with broken scripts still saves and loads");

    // ---- play scripts read and write parameters: the mesh is rebuilt ----
    a = Find("A");
    Write("scripts/_grow.lua", "function on_start(self) self.node.count = self.node.count + 2 end\n");
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(a), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_grow.lua");
    int before = *IntProp(a, "count");
    Script_Begin();
    Script_Update(1.0f/60, false);
    Script_End();
    CHECK(*IntProp(a, "count") == before + 2, "a play script changed a parameter");

    // ---- the example game's rocks and flowers ----
    Scene_Clear();
    Scene_Create(CLS_NODE3D, -1);
    int r1 = Prefab_Instantiate("prefabs/rock.prefab", Scene_Root()), r2 = Prefab_Instantiate("prefabs/rock.prefab", Scene_Root());
    CHECK(r1 >= 0 && r2 >= 0 && IntProp(r1, "seed"), "rock prefab has a seed parameter");
    if (r1 >= 0 && r2 >= 0 && IntProp(r1, "seed"))
    {
        *IntProp(r2, "seed") = 777;
        Scene_Sync();
        BoundingBox b1 = Scene_LocalBounds(r1), b2 = Scene_LocalBounds(r2);
        CHECK(Scene_HasGeometry(r1) && b1.max.x > 0.6f && b1.max.x < 1.3f, "rock size (%.2f)", b1.max.x);
        CHECK(fabsf(b1.max.x - b2.max.x) + fabsf(b1.max.y - b2.max.y) > 0.001f, "another seed, another shape");
    }
    int f1 = Prefab_Instantiate("prefabs/flowers.prefab", Scene_Root());
    CHECK(f1 >= 0 && IntProp(f1, "count") && !PROC_MESH_DATA(Scene_Get(f1))->castShadow, "flowers prefab");
    if (f1 >= 0 && IntProp(f1, "count"))
    {
        int base = Verts(f1);
        *IntProp(f1, "count") += 3;
        int more = Verts(f1);
        CHECK(more > base, "more flowers, more vertices (%d -> %d)", base, more);
    }

    const char *tmp[] = { "_boxes", "_err", "_write", "_badparams", "_syntax", "_grow" };
    for (int i = 0; i < 6; i++) remove(TextFormat("%s/scripts/%s.lua", Data_Dir(), tmp[i]));
    remove(Data_Path("prefabs/_boxes.prefab"));
    remove(path);
    return Test_Close("proc_test");
}
