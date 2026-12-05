// Scripting tests: API, errors, endless loop guard, hot reload, on_stop
#include "test.h"

static char lastLog[512];
static void LogCb(int level, const char *t) { printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t); snprintf(lastLog, sizeof(lastLog), "%s", t); }

static void Write(const char *path, const char *text) { SaveFileText(TextFormat("%s/%s", DATA_DIR, path), (char *)text); }

static int Attach(const char *name, const char *script)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", name);
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(id), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "%s", script);
    return id;
}

int main(void)
{
    Test_Open("script_test");
    Game_Init();
    Classes_GenerateDefault();
    Scene_Sync();
    Script_SetLogFunc(LogCb);
    MakeDirectory(DATA_DIR "/scripts");

    Write("scripts/_api.lua",
        "function on_start(self)\n"
        "  local h = scene.find('House1')\n"
        "  assert(h and h.class == 'Node3D' and h.prefab == 'prefabs/house.prefab', 'house')\n"
        "  local w = h:find('Walls')\n"
        "  assert(w and w.class == 'Shape', 'walls')\n"
        "  w.color = color(10, 20, 30)\n"
        "  w.glow = 1000                       -- clamped to the property max\n"
        "  assert(w.shape == 'Box', 'enum name ' .. tostring(w.shape))\n"
        "  w.shape = 'Low-poly Sphere'\n"
        "  local p = self.node.position\n"
        "  self.node.position = p + vec3(1, 2, 3) * 2\n"
        "  assert(tostring(vec3(1,2,3)) == 'vec3(1, 2, 3)')\n"
        "  assert(vec3(3,4,0):length() == 5)\n"
        "  local n = scene.create('Light', self.node)\n"
        "  n.name = 'ScriptLamp'\n"
        "  n.intensity = 5\n"
        "  assert(scene.find('ScriptLamp') == n, 'find')\n"
        "  assert(#self.node:children() == 1, 'children')\n"
        "  assert(self.node:find('ScriptLamp') == n, 'node:find')\n"
        "  assert(n.parent == self.node, 'parent')\n"
        "  assert(n:has('Light') and not n:has('Shape'), 'has')\n"
        "  assert(self.node:add('Shape'), 'add')\n"
        "  assert(self.node:remove('Shape'), 'remove')\n"
        "  assert(#scene.all('Light') >= 20, 'all by class ' .. #scene.all('Light'))\n"
        "  assert(scene.ground_height(0, 0) ~= nil)\n"
        "  self.count = 0\n"
        "  log('api ok', 1, true, n)\n"
        "end\n"
        "function on_update(self, dt) self.count = self.count + 1; self.node.visible = (self.count % 2 == 0) end\n"
        "function on_stop(self) log('stopped after', self.count) end\n");
    Write("scripts/_err.lua", "function on_update(self, dt) local x = nil; x.y = 1 end\n");
    Write("scripts/_syntax.lua", "function on_start(self)\n  if then\nend\n");
    Write("scripts/_loop.lua", "function on_start(self) while true do end end\nfunction on_update(self) error('should not run') end\n");
    Write("scripts/_reload.lua", "value = 1\nfunction on_update(self, dt) self.node.name = 'R' .. value end\nfunction on_reload(self) log('reloaded with', value) end\n");
    Write("scripts/_bad.lua", "function on_start(self) self.node.no_such_prop = 3 end\n");

    int api = Attach("ApiNode", "scripts/_api.lua");
    int err = Attach("ErrNode", "scripts/_err.lua");
    Attach("SyntaxNode", "scripts/_syntax.lua");
    Attach("LoopNode", "scripts/_loop.lua");
    int rel = Attach("RelNode", "scripts/_reload.lua");
    Attach("BadNode", "scripts/_bad.lua");
    Attach("MissingNode", "scripts/_missing.lua");
    Vector3 p0 = Scene_Get(api)->pos;

    char d[512];
    const ComponentInfo *sc = Comp_Info(COMP_SCRIPT);
    sc->describe(Scene_Get(api), SCRIPT_DATA(Scene_Get(api)), d, sizeof(d)); printf("describe api: %s\n", d);

    printf("--- session 1\n");
    Script_Begin();
    double t0 = GetTime();
    for (int f = 0; f < 3; f++) { Script_Update(1.0f/60, false); Scene_Sync(); }
    printf("loop guard took %.2f s total\n", GetTime() - t0);
    CHECK(Script_InstanceCount() == 7 + 4, "instances %d (7 test nodes + the sample world's 4: player, car, sails, crate)", Script_InstanceCount());
    Object *a = Scene_Get(api);
    CHECK(fabsf(a->pos.x - (p0.x + 2)) < 1e-4f && fabsf(a->pos.y - (p0.y + 4)) < 1e-4f, "position %.2f %.2f", a->pos.x, a->pos.y);
    int h = -1; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Walls") == 0) { h = i; break; }
    CHECK(h >= 0 && SHAPE_DATA(Scene_Get(h))->color.r == 10 && SHAPE_DATA(Scene_Get(h))->color.b == 30, "walls color");
    CHECK(SHAPE_DATA(Scene_Get(h))->glow <= 20 && SHAPE_DATA(Scene_Get(h))->kind == SHAPE_LOW_SPHERE, "clamp glow=%.1f", SHAPE_DATA(Scene_Get(h))->glow);
    int lamp = -1; for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "ScriptLamp") == 0) lamp = i;
    CHECK(lamp >= 0 && LIGHT_DATA(Scene_Get(lamp))->intensity == 5, "created lamp");
    CHECK(strcmp(Scene_Get(rel)->name, "R1") == 0, "reload name %s", Scene_Get(rel)->name);
    sc->describe(Scene_Get(err), SCRIPT_DATA(Scene_Get(err)), d, sizeof(d)); printf("describe err: %s\n", d);
    CHECK(strstr(d, "Stopped by an error") != NULL, "err describe");
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (o && (strcmp(o->name, "SyntaxNode") == 0 || strcmp(o->name, "MissingNode") == 0)) { sc->describe(o, SCRIPT_DATA(o), d, sizeof(d)); printf("describe %s: %s\n", o->name, d); }
    }
    float age; printf("last error: %s\n", Script_LastError(&age));

    // hot reload
    WaitTime(1.1);
    Write("scripts/_reload.lua", "value = 2\nfunction on_update(self, dt) self.node.name = 'R' .. value end\nfunction on_reload(self) log('reloaded with', value) end\n");
    Write("scripts/_err.lua", "function on_update(self, dt) self.node.name = 'Fixed' end\n");
    WaitTime(1.1);
    Script_Update(1.0f/60, false); Scene_Sync();
    CHECK(strcmp(Scene_Get(rel)->name, "R2") == 0, "after reload %s", Scene_Get(rel)->name);
    CHECK(strcmp(Scene_Get(err)->name, "Fixed") == 0, "fixed script resumes: %s", Scene_Get(err)->name);

    // node deleted while running
    Scene_Get(err)->alive = false;
    Script_Update(1.0f/60, false);
    CHECK(Script_InstanceCount() == 6 + 4, "after delete %d", Script_InstanceCount());

    Script_End();
    CHECK(strstr(lastLog, "stopped after") != NULL, "on_stop: %s", lastLog);
    CHECK(!Script_Running(), "running");
    sc->describe(Scene_Get(api), SCRIPT_DATA(Scene_Get(api)), d, sizeof(d)); printf("describe api after: %s\n", d);

    printf("--- session 2 (fresh state)\n");
    Script_Begin();
    Script_Update(1.0f/60, false);
    Script_End();

    CHECK(Script_NewFile("scripts/_new.lua"), "new file");
    CHECK(!Script_NewFile("scripts/_new.lua"), "new file twice");

    const char *names[] = { "_api", "_err", "_syntax", "_loop", "_reload", "_bad", "_new" };
    for (int i = 0; i < 7; i++) remove(TextFormat("%s/scripts/%s.lua", DATA_DIR, names[i]));
    return Test_Close("script_test");
}
