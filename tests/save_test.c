// Save test: the save table (text format, files) and switching scenes with game.load_scene
#include "test.h"

static int errors = 0, warnings = 0, saveOk = 0, aStopped = 0, bStarted = 0;
static void LogCb(int level, const char *t)
{
    printf("  [%d] %s\n", level, t);
    if (level >= LOG_ERROR) errors++;
    else if (level == LOG_WARNING) warnings++;
    if (strstr(t, ": save ok")) saveOk++;
    if (strstr(t, ": a stopped")) aStopped++;
    if (strstr(t, ": b started")) bStarted++;
}

static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

static int Attach(int parent, const char *name, const char *script)
{
    int id = Scene_Create(CLS_NODE3D, parent);
    snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", name);
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(id), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "%s", script);
    return id;
}

static void Run(PlaySession *s, int frames) { for (int f = 0; f < frames; f++) Play_Update(s, 1.0f/60, false); }

int main(void)
{
    Test_Open("save_test");
    Play_Init();
    Script_SetLogFunc(LogCb);
    MakeDirectory(Data_Path("scripts"));

    // --- The save table: the text format and the files ---
    Write("scripts/_save_t.lua",
        "function on_start(self)\n"
        "  local v = { coins = 12, name = 'Ann \"the\" Bold\\n', pos = vec3(1.5, -2, 3), tint = color(10, 20, 30, 40),\n"
        "    list = { 'a', 'b', 'c' }, [5] = true, [2.5] = 'half', ['two words'] = 1, flag = false, big = 1 << 40,\n"
        "    f = 1.0, tiny = 1e-300, nested = { deep = { deeper = {} } }, inf = math.huge, ['end'] = 'kw' }\n"
        "  local text = save.encode(v)\n"
        "  assert(text == save.encode(v), 'the same text each time')\n"
        "  local r = assert(save.decode(text))\n"
        "  assert(r.coins == 12 and math.type(r.coins) == 'integer', 'integer')\n"
        "  assert(math.type(r.f) == 'float', 'a float stays a float')\n"
        "  assert(r.big == 1 << 40 and r.tiny == 1e-300 and r.inf == math.huge, 'numbers')\n"
        "  assert(r.name == v.name, 'string')\n"
        "  assert(r.pos == v.pos and getmetatable(r.pos) == getmetatable(v.pos), 'vec3')\n"
        "  assert((r.pos + vec3(1, 1, 1)).x == 2.5, 'vec3 math works on a read vec3')\n"
        "  assert(tostring(r.tint) == 'color(10, 20, 30, 40)', 'color ' .. tostring(r.tint))\n"
        "  assert(#r.list == 3 and r.list[3] == 'c', 'array')\n"
        "  assert(r[5] == true and r[2.5] == 'half' and r['two words'] == 1 and r.flag == false and r['end'] == 'kw', 'keys')\n"
        "  assert(r.nested.deep.deeper and next(r.nested.deep.deeper) == nil, 'nested')\n"
        "  assert(not pcall(save.encode, { f = print }), 'a function')\n"
        "  assert(not pcall(save.encode, { n = self.node }), 'a node')\n"
        "  local t = {}; t.me = t\n"
        "  assert(not pcall(save.encode, t), 'a table that contains itself')\n"
        "  assert(not pcall(save.encode, { [{}] = 1 }), 'a table key')\n"
        "  assert(save.decode('{ a = 1') == nil, 'unclosed')\n"
        "  assert(save.decode('os.exit()') == nil, 'code')\n"
        "  assert(save.decode('{ a = (function() end)() }') == nil, 'a call')\n"
        "  assert(save.decode('{ 1, 2 } 3') == nil, 'text after the value')\n"
        "  assert(save.write('slot_1', v))\n"
        "  assert(save.exists('slot_1') and not save.exists('slot_2'), 'exists')\n"
        "  assert(assert(save.read('slot_1')).coins == 12, 'read')\n"
        "  assert(save.write('slot_2', { 1, 2 }))\n"
        "  assert(save.write('slot_2', { 3 }))\n"
        "  assert(save.read('slot_2')[1] == 3, 'overwrite')\n"
        "  local names = save.list()\n"
        "  assert(#names == 2 and names[1] == 'slot_1' and names[2] == 'slot_2', 'list')\n"
        "  assert(save.delete('slot_2') and not save.exists('slot_2'), 'delete')\n"
        "  local none, msg = save.read('slot_2')\n"
        "  assert(none == nil and msg, 'read a missing save')\n"
        "  assert(not pcall(save.write, '../evil', 1), 'a bad name')\n"
        "  assert(not pcall(save.write, 'x', nil), 'nil')\n"
        "  log('save ok')\n"
        "end\n");
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    Attach(root, "Saver", "scripts/_save_t.lua");
    static PlaySession s;
    Play_Begin(&s);
    Run(&s, 2);
    Play_End(&s);
    CHECK(saveOk == 1, "the save script ran to the end");
    char *text = Save_ReadText("slot_1");
    CHECK(text && strncmp(text, "-- open-road save 1\n{\n", 22) == 0, "a save file starts with its header: %.40s", text ? text : "(none)");
    CHECK(text && strstr(text, "pos = vec3(1.5, -2, 3),"), "vec3 is written as vec3(...)");
    free(text);
    CHECK(!Save_ValidName("") && !Save_ValidName("a/b") && !Save_ValidName("a.b") && Save_ValidName("Slot-2_b"), "save names");
    Write("saves/broken.sav", "-- open-road save 1\n{ coins = }\n");
    CHECK(Save_Exists("broken"), "a broken file exists");

    // --- Switching scenes: game.load_scene, game.reload_scene, game.state ---
    Write("scripts/_scene_a.lua",
        "function on_start(self)\n"
        "  assert(game.scene() == '_a.scene', 'scene a: ' .. game.scene())\n"
        "  assert(next(game.state) == nil, 'game.state starts empty')\n"
        "  game.state.visits = 1\n"
        "  game.state.pos = vec3(1, 2, 3)\n"
        "  game.state.items = { 'map' }\n"
        "  local v, msg = save.read('broken')\n"
        "  assert(v == nil and msg:find('damaged'), 'a damaged save: ' .. tostring(msg))\n"
        "end\n"
        "function on_update(self)\n"
        "  if self.sent then return end\n"
        "  self.sent = true\n"
        "  assert(not game.load_scene('_missing.scene'), 'a missing scene')\n"
        "  assert(game.load_scene('_b.scene'), 'load b')\n"
        "end\n"
        "function on_stop(self) log('a stopped') end\n");
    Write("scripts/_scene_b.lua",
        "function on_start(self)\n"
        "  assert(game.scene() == '_b.scene', 'scene b: ' .. game.scene())\n"
        "  assert(game.state.pos == vec3(1, 2, 3) and game.state.items[1] == 'map', 'game.state survives')\n"
        "  game.state.visits = game.state.visits + 1\n"
        "  self.frames = 0\n"
        "  log('b started')\n"
        "end\n"
        "function on_update(self)\n"
        "  self.frames = self.frames + 1\n"
        "  if self.frames == 3 and game.state.visits == 2 then assert(game.reload_scene(), 'reload') end\n"
        "end\n");
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    snprintf(Scene_Get(root)->name, OBJ_NAME, "WorldB");
    Attach(root, "B_Marker", "scripts/_scene_b.lua");
    CHECK(Scene_Save(Data_Path("_b.scene")), "save scene b");
    Play_DefaultScene();
    Attach(Scene_Root(), "A_Marker", "scripts/_scene_a.lua");
    CHECK(Scene_Save(Data_Path("_a.scene")), "save scene a");
    CHECK(Scene_Load(Data_Path("_a.scene")), "load scene a");
    CHECK(strcmp(Scene_Path(), "_a.scene") == 0, "Scene_Path after Scene_Load: '%s'", Scene_Path());
    int gen = Scene_Generation();

    Play_Begin(&s);
    s.timePaused = true;
    Run(&s, 3);
    CHECK(s.sceneLoads == 1, "one scene loaded (%d)", s.sceneLoads);
    CHECK(Find("B_Marker") >= 0 && Find("A_Marker") < 0 && Find("Windmill") < 0, "scene b replaced scene a");
    CHECK(strcmp(Scene_Path(), "_b.scene") == 0, "game.scene is b: '%s'", Scene_Path());
    CHECK(Scene_Generation() != gen, "Scene_Generation changed");
    CHECK(aStopped == 1, "on_stop ran in scene a (%d)", aStopped);
    CHECK(warnings >= 1, "loading a missing scene warns");
    Run(&s, 6);
    CHECK(s.sceneLoads == 2 && bStarted == 2, "game.reload_scene restarted scene b (loads %d, starts %d)", s.sceneLoads, bStarted);
    Play_End(&s);

    // A new session starts with an empty game.state (scene a's on_start checks it)
    CHECK(Scene_Load(Data_Path("_a.scene")), "load scene a again");
    Play_Begin(&s);
    s.timePaused = true;
    Play_Update(&s, 1.0f/60, false);
    Play_End(&s);
    Scene_Clear();
    CHECK(Scene_Path()[0] == 0, "Scene_Clear forgets the path");

    remove(Data_Path("_a.scene"));
    remove(Data_Path("_b.scene"));
    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("save_test");
}
