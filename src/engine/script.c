// Scripting: Lua 5.5 scripts on nodes (the Script component), run during play sessions.
//
// Each script file runs once per session in its own environment table (globals it defines stay
// in that table; reads fall back to the shared globals). Each scripted node gets a `self` table
// with self.node, and the file's on_start / on_update / on_stop / on_reload functions are called
// with it. Changed files are re-run into a fresh environment while playing; `self` tables keep
// their fields, so a reload keeps the game state.
//
// This file holds the script files, protected calls and play sessions. The Lua API is in
// script_api.c and script_api_game.c; build scripts (ProceduralMesh) are in script_build.c.
#include "script_internal.h"
#include <stdarg.h>

#define MAX_SCRIPT_FNS 64

typedef struct Instance {
    bool used, started, failed;
    int file;                   // index into files
    int self;                   // registry ref of the self table
} Instance;

ScriptFile scriptFiles[MAX_SCRIPT_FILES];
static lua_State *L = NULL;         // the play session's state
static int fileCount = 0;
static Instance inst[MAX_OBJECTS];
static int instCount = 0;
static int instHigh = 0;            // slots below this may hold an instance (only those are cleared)
static double lastPoll = 0;
static int budget = 0;
static char lastError[256] = "";
static double lastErrorTime = 0;

int scriptHookOwner = -1;

static struct { char table[32], name[32]; ScriptFn fn; } extraFns[MAX_SCRIPT_FNS];
static int extraCount = 0;
static void (*logFn)(int level, const char *text) = NULL;

const char *const Script_Extensions[1] = { ".lua" };

// ----------------------------------------------------------------------------
// Logging and errors
// ----------------------------------------------------------------------------
void Script_Say(int level, const char *fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    if (logFn) logFn(level, buf);
    else TraceLog(level, "SCRIPT: %s", buf);
}

void Script_ReportError(int f, const char *msg)
{
    snprintf(lastError, sizeof(lastError), "%s", msg);
    lastErrorTime = GetTime();
    if (f >= 0) snprintf(scriptFiles[f].runError, sizeof(scriptFiles[f].runError), "%s", msg);
    Script_Say(LOG_ERROR, "%s", msg);
}

void Script_SetLogFunc(void (*fn)(int level, const char *text)) { logFn = fn; }

void Script_Log(int level, const char *text)
{
    if (level >= LOG_ERROR) Script_ReportError(-1, text);
    else Script_Say(level, "%s", text);
}

const char *Script_LastError(float *secondsAgo)
{
    if (secondsAgo) *secondsAgo = lastError[0] ? (float)(GetTime() - lastErrorTime) : 0;
    return lastError;
}

// ----------------------------------------------------------------------------
// Script files
// ----------------------------------------------------------------------------
void Script_FullPath(const char *path, char *out, int size) { snprintf(out, size, "%s/%.*s", Data_Dir(), OBJ_NAME, path); }

long Script_FileTime(const char *path)
{
    char full[DATA_PATH_MAX];
    Script_FullPath(path, full, sizeof(full));
    return Data_FileExists(full) ? GetFileModTime(full) : 0;
}

int Script_FileIndex(const char *path)
{
    for (int i = 0; i < fileCount; i++) if (strcmp(scriptFiles[i].path, path) == 0) return i;
    if (fileCount >= MAX_SCRIPT_FILES) return -1;
    ScriptFile *f = &scriptFiles[fileCount];
    memset(f, 0, sizeof(*f));
    snprintf(f->path, OBJ_NAME, "%s", path);
    f->env = LUA_NOREF;
    f->buildEnv = LUA_NOREF;
    f->checkedTime = -1;
    f->checkedAt = -10;
    return fileCount++;
}

// Compiles the file into a function on top of the stack; on failure writes the message and pushes nothing
static bool LoadChunk(lua_State *S, const char *path, char *err, int errSize)
{
    char full[DATA_PATH_MAX], name[OBJ_NAME + 2];
    Script_FullPath(path, full, sizeof(full));
    if (!Data_FileExists(full)) { snprintf(err, errSize, "%s: file not found", path); return false; }
    int size = 0;
    unsigned char *text = LoadFileData(full, &size);
    if (!text) { snprintf(err, errSize, "%s: cannot read the file", path); return false; }
    snprintf(name, sizeof(name), "@%s", path);       // error messages say "scripts/x.lua:12: ..."
    int r = luaL_loadbuffer(S, (const char *)text, (size_t)size, name);
    UnloadFileData(text);
    if (r != LUA_OK) { snprintf(err, errSize, "%s", lua_tostring(S, -1)); lua_pop(S, 1); return false; }
    return true;
}

// Edit-time check: compile only (never runs anything), at most once a second per file
static void CheckFile(int f)
{
    ScriptFile *sf = &scriptFiles[f];
    if (GetTime() - sf->checkedAt < 1.0) return;
    sf->checkedAt = GetTime();
    long t = Script_FileTime(sf->path);
    sf->exists = t != 0;
    if (t == sf->checkedTime) return;
    sf->checkedTime = t;
    sf->compileError[0] = 0;
    if (t != sf->loadedTime) sf->runError[0] = 0;     // an edited file gets a fresh start
    if (!sf->exists) return;
    lua_State *S = luaL_newstate();
    if (!S) return;
    if (LoadChunk(S, sf->path, sf->compileError, sizeof(sf->compileError))) lua_pop(S, 1);
    lua_close(S);
}

static const char *scriptTemplate =
    "-- %s: runs while the game plays.\n"
    "-- self.node is the node this script is on; self is yours to store state in.\n"
    "\n"
    "function on_start(self)\n"
    "    log(\"hello from \" .. self.node.name)\n"
    "end\n"
    "\n"
    "function on_update(self, dt)\n"
    "end\n";

static const char *buildTemplate =
    "-- %s: builds this node's mesh, in the editor and in the game.\n"
    "-- Each entry of params becomes a property in the Inspector; read it as node.<name>.\n"
    "\n"
    "params = {\n"
    "    { \"color\", color(200, 160, 90) },\n"
    "    { \"size\", 1.0, min = 0.1, max = 10 },\n"
    "}\n"
    "\n"
    "function build(node, mesh)\n"
    "    local s = node.size\n"
    "    mesh:shape(\"Box\", vec3(0, s / 2, 0), vec3(s, s, s), node.color)\n"
    "end\n";

static bool NewFileFrom(const char *path, const char *tmpl)
{
    char full[DATA_PATH_MAX];
    Script_FullPath(path, full, sizeof(full));
    if (Data_FileExists(full)) return false;
    const char *dir = GetDirectoryPath(full);
    if (dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    char text[1024];
    snprintf(text, sizeof(text), tmpl, GetFileName(path));
    return SaveFileText(full, text);
}

bool Script_NewFile(const char *path) { return NewFileFrom(path, scriptTemplate); }
bool Script_NewBuildFile(const char *path) { return NewFileFrom(path, buildTemplate); }

// ----------------------------------------------------------------------------
// Protected calls with a runaway-loop guard
// ----------------------------------------------------------------------------
#define HOOK_STEP   1000

int scriptBudgetLimit = HOOK_LIMIT;    // world generators get more

static void CountHook(lua_State *S, lua_Debug *ar)
{
    (void)ar;
    if (++budget > scriptBudgetLimit) luaL_error(S, "script ran too long (an endless loop?)");
}

// Calls the function below nargs arguments in state S, keeping nres results; on error copies the message
bool Script_PCallR(lua_State *S, int nargs, int nres, char *err, int errSize)
{
    budget = 0;
    lua_sethook(S, CountHook, LUA_MASKCOUNT, HOOK_STEP);
    int r = lua_pcall(S, nargs, nres, 0);
    lua_sethook(S, NULL, 0, 0);
    if (r == LUA_OK) return true;
    const char *m = lua_tostring(S, -1);
    snprintf(err, errSize, "%s", m ? m : "error (not a string)");
    lua_pop(S, 1);
    return false;
}
bool Script_PCall(lua_State *S, int nargs, char *err, int errSize) { return Script_PCallR(S, nargs, 0, err, errSize); }

// Runs a file in state S into a fresh environment table; returns its registry ref, or LUA_NOREF with err set
int Script_RunFileIn(lua_State *S, const char *path, char *err, int errSize)
{
    if (!LoadChunk(S, path, err, errSize)) return LUA_NOREF;
    lua_newtable(S);                                  // env
    lua_newtable(S);                                  // its metatable: unknown names come from the globals
    lua_pushglobaltable(S);
    lua_setfield(S, -2, "__index");
    lua_setmetatable(S, -2);
    lua_pushvalue(S, -1);
    lua_setupvalue(S, -3, 1);                         // the chunk's _ENV = env
    lua_insert(S, -2);                                // env, chunk
    if (!Script_PCall(S, 0, err, errSize)) { lua_pop(S, 1); return LUA_NOREF; }
    return luaL_ref(S, LUA_REGISTRYINDEX);
}

// Runs a file in the play session; returns its registry ref or LUA_NOREF
static int RunFile(int f)
{
    char err[256];
    ScriptFile *sf = &scriptFiles[f];
    sf->loadedTime = Script_FileTime(sf->path);
    int env = Script_RunFileIn(L, sf->path, err, sizeof(err));
    if (env == LUA_NOREF) { Script_ReportError(f, err); return LUA_NOREF; }
    sf->runError[0] = 0;
    return env;
}

// Calls fn(self, ...) for a node's instance; nargs extra values are on the stack
static void CallHook(int id, const char *fn, int nargs)
{
    Instance *in = &inst[id];
    ScriptFile *sf = &scriptFiles[in->file];
    if (sf->env == LUA_NOREF || in->failed) { lua_pop(L, nargs); return; }
    lua_rawgeti(L, LUA_REGISTRYINDEX, sf->env);
    lua_getfield(L, -1, fn);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1 + nargs); return; }
    lua_insert(L, -1 - nargs);                        // fn, args...
    lua_rawgeti(L, LUA_REGISTRYINDEX, in->self);
    lua_insert(L, -1 - nargs);                        // fn, self, args...
    char err[256];
    int prevOwner = scriptHookOwner;
    scriptHookOwner = id;                             // tasks started in the hook belong to the node
    double t0 = GetTime();
    bool ok = Script_PCall(L, 1 + nargs, err, sizeof(err));
    Profile_ScriptTime(in->file, (GetTime() - t0)*1000.0);
    scriptHookOwner = prevOwner;
    if (!ok)
    {
        in->failed = true;
        const Object *o = Scene_Get(id);
        char msg[1024];
        bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
        snprintf(msg, sizeof(msg), "%.*s%s%.300s (in %s on '%s'; this node's script is paused until the file changes)",
                 OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, fn, o ? o->name : "?");
        Script_ReportError(in->file, msg);
    }
}

bool Script_InstanceAlive(int id)
{
    return L && id >= 0 && id < MAX_OBJECTS && inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id);
}

int Script_InstanceFile(int id) { return (id >= 0 && id < MAX_OBJECTS && inst[id].used) ? inst[id].file : -1; }

void Script_CallHookString(int id, const char *hook, const char *arg)
{
    if (!L || id < 0 || id >= MAX_OBJECTS || !inst[id].used || !inst[id].started || inst[id].failed || !Scene_Get(id)) return;
    lua_pushstring(L, arg);
    CallHook(id, hook, 1);
    lua_settop(L, 0);
}

void Script_CallHookStrings(int id, const char *hook, const char *a, const char *b)
{
    if (!L || id < 0 || id >= MAX_OBJECTS || !inst[id].used || !inst[id].started || inst[id].failed || !Scene_Get(id)) return;
    lua_pushstring(L, a);
    if (b) lua_pushstring(L, b);
    CallHook(id, hook, b ? 2 : 1);
    lua_settop(L, 0);
}

void Script_BroadcastUi(const char *event, const char *widget, const char *layout)
{
    if (!L) return;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id))
        {
            lua_pushstring(L, event);
            lua_pushstring(L, widget);
            lua_pushstring(L, layout);
            CallHook(id, "on_ui", 3);
        }
    lua_settop(L, 0);
}

void Script_CallContactHook(int id, const char *hook, int other, const Vector3 *point, const Vector3 *normal, float speed)
{
    if (!L || id < 0 || id >= MAX_OBJECTS || !inst[id].used || !inst[id].started || inst[id].failed || !Scene_Get(id)) return;
    if (other >= 0 && Scene_Get(other)) Script_PushNode(L, other); else lua_pushnil(L);
    int n = 1;
    if (point)
    {
        Script_PushVec3(L, *point);
        Script_PushVec3(L, normal ? *normal : (Vector3){ 0, 1, 0 });
        lua_pushnumber(L, speed);
        n = 4;
    }
    CallHook(id, hook, n);
    lua_settop(L, 0);
}

// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
// The Lua API of a state
// ----------------------------------------------------------------------------
void Script_SetFuncs(lua_State *S, const char *table, const luaL_Reg *fns)
{
    if (lua_getglobal(S, table) != LUA_TTABLE) { lua_pop(S, 1); lua_newtable(S); lua_pushvalue(S, -1); lua_setglobal(S, table); }
    luaL_setfuncs(S, fns, 0);
    lua_pop(S, 1);
}

void Script_AddFunction(const char *table, const char *name, ScriptFn fn)
{
    if (extraCount >= MAX_SCRIPT_FNS) { TraceLog(LOG_WARNING, "SCRIPT: too many added functions"); return; }
    snprintf(extraFns[extraCount].table, 32, "%s", table);
    snprintf(extraFns[extraCount].name, 32, "%s", name);
    extraFns[extraCount++].fn = fn;
}

void Script_OpenApi(lua_State *S, bool build)
{
    luaL_openselectedlibs(S, LUA_GLIBK | LUA_COLIBK | LUA_MATHLIBK | LUA_STRLIBK | LUA_TABLIBK | LUA_UTF8LIBK, 0);
    Script_OpenNodeApi(S, build);
    if (build) { Script_OpenMeshApi(S); return; }
    Script_OpenSceneApi(S);
    Script_OpenGameApi(S);
    Save_OpenLua(S);
    Anim_OpenLua(S);
    Ragdoll_OpenLua(S);
    Particles_OpenLua(S);
    Probes_OpenLua(S);
    Reflections_OpenLua(S);
    Character_OpenLua(S);
    Camera_OpenLua(S);
    Nav_OpenLua(S);
    UiRun_OpenLua(S);
    Script_OpenTaskApi(S);
    Seq_OpenLua(S);                 // after the tasks: Lua sequences are task groups
    DebugDraw_OpenLua(S);
    for (int i = 0; i < extraCount; i++)
    {
        luaL_Reg r[2] = { { extraFns[i].name, extraFns[i].fn }, { NULL, NULL } };
        Script_SetFuncs(S, extraFns[i].table, r);
    }
}

// ----------------------------------------------------------------------------
// Sessions
// ----------------------------------------------------------------------------
bool Script_Running(void) { return L != NULL; }
lua_State *Script_State(void) { return L; }
int Script_InstanceCount(void) { return instCount; }

void Script_Begin(void)
{
    Script_End();
    L = luaL_newstate();
    if (!L) { TraceLog(LOG_ERROR, "SCRIPT: cannot create a Lua state"); return; }
    Time_Reset();
    scriptHookOwner = -1;
    Script_OpenApi(L, false);
    memset(inst, 0, sizeof(Instance)*(size_t)instHigh);
    instCount = instHigh = 0;
    for (int i = 0; i < fileCount; i++) { scriptFiles[i].env = LUA_NOREF; scriptFiles[i].loadFailed = false; }
    scriptStartTime = GetTime();
    lastPoll = scriptStartTime;
    lastError[0] = 0;
    scriptHudView = (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() };
    Input_Update();
    Audio_Begin();                  // the session's sounds
    Physics_Begin();                // bodies for the scene as it is now (synced)
    Camera_Begin();                 // a Camera with Active On Start shows
    Nav_ClearBlocked();             // every baked cell open
    Anim_Begin();                   // autoplay Animators start
    Ragdoll_Begin();                // after physics and animation: ragdolls with Start Limp go limp
    Particles_Begin();              // emitters with Play On Start start on their first update
    UiRun_Begin();                  // UICanvas layouts open (they may run their scripts)
}

static void DropInstance(int id)
{
    luaL_unref(L, LUA_REGISTRYINDEX, inst[id].self);
    memset(&inst[id], 0, sizeof(Instance));
    instCount--;
}

static void ReloadChanged(void)
{
    if (GetTime() - lastPoll < 1.0) return;
    lastPoll = GetTime();
    for (int f = 0; f < fileCount; f++)
    {
        ScriptFile *sf = &scriptFiles[f];
        if ((sf->env == LUA_NOREF && !sf->loadFailed) || Script_FileTime(sf->path) == sf->loadedTime) continue;
        int env = RunFile(f);
        if (env == LUA_NOREF) { if (sf->env == LUA_NOREF) sf->loadFailed = true; continue; }    // keep the old version running
        luaL_unref(L, LUA_REGISTRYINDEX, sf->env);
        sf->env = env;
        sf->loadFailed = false;
        Script_Say(LOG_INFO, "Reloaded %s", sf->path);
        for (int id = 0; id < instHigh; id++)
            if (inst[id].used && inst[id].file == f)
            {
                bool wasFailed = inst[id].failed;
                inst[id].failed = false;
                if (inst[id].started && !wasFailed) CallHook(id, "on_reload", 0);
                else inst[id].started = false;       // never started or stopped by an error: start again
            }
    }
}

void Script_Update(float dt, bool input)
{
    if (!L) return;
    scriptInputOn = input && !UiRun_CapturesInput();     // a menu has the keys
    Input_Update();
    ReloadChanged();
    Profile_Begin("ui");
    UiRun_Update(dt, input);        // layout scripts run even while a menu pauses the game
    Profile_End();
    if (UiRun_Paused()) { lua_settop(L, 0); return; }
    float realDt = dt;
    dt = Time_Advance(realDt);      // the session's game time (time scale, hit-stop)
    DebugDraw_Tick(dt);
    int cap = Scene_Capacity();
    // Match instances to the scene: new scripted nodes, removed nodes, changed files
    for (int id = 0; id < cap; id++)          // slots are never reused, so ids only grow
    {
        const Object *o = Scene_Get(id);
        const ScriptData *sd = o ? SCRIPT_DATA(o) : NULL;
        Instance *in = &inst[id];
        if (!sd || !sd->path[0]) { if (in->used) DropInstance(id); continue; }
        int f = Script_FileIndex(sd->path);
        if (in->used && in->file != f) DropInstance(id);
        if (in->used || f < 0) continue;
        ScriptFile *sf = &scriptFiles[f];
        if (sf->env == LUA_NOREF && !sf->loadFailed)
        {
            sf->env = RunFile(f);
            sf->loadFailed = sf->env == LUA_NOREF;
        }
        in->used = true;
        in->file = f;
        in->failed = sf->loadFailed;
        lua_newtable(L);
        Script_PushNode(L, id);
        lua_setfield(L, -2, "node");
        in->self = luaL_ref(L, LUA_REGISTRYINDEX);
        instCount++;
        if (id >= instHigh) instHigh = id + 1;
    }
    // on_start for new instances, then on_update for all (nodes may be deleted by scripts on the way)
    for (int id = 0; id < cap; id++)
        if (inst[id].used && !inst[id].started && !inst[id].failed && Scene_Get(id)) { inst[id].started = true; CallHook(id, "on_start", 0); }
    Profile_Begin("scripts");
    for (int id = 0; id < cap; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id)) { lua_pushnumber(L, dt*Time_NodeScale(id)); CallHook(id, "on_update", 1); }
    lua_settop(L, 0);
    Profile_End();
    Profile_Begin("tasks");
    Script_TasksUpdate(L, dt, realDt);
    lua_settop(L, 0);
    Profile_End();
    Profile_Begin("sequences");
    Seq_Update(dt, realDt);         // after the tasks: sequences they started this frame act at once
    lua_settop(L, 0);
    Profile_End();
    Profile_Begin("physics");
    Physics_Update(dt);             // after the scripts: they may push bodies or move nodes; calls contact hooks
    Ragdoll_Update(dt);             // after physics: limp ragdolls' bones follow their parts
    Profile_End();
    Audio_Update();                 // after the scripts: autoplay of nodes they created, sounds of nodes they deleted
    Profile_Begin("animation");
    Anim_Update(dt);                // after the scripts: clips they started; calls on_animation_end (each node at its own time scale)
    FootIK_Update(dt);              // after the animation and physics: feet onto the ground the bodies are on now
    Profile_End();
    Profile_Begin("particles");
    Particles_Update(dt);           // after the scripts: emitters they started, moved or created
    Profile_End();
}

void Script_DrawHud(Rectangle view)
{
    if (!L) return;
    scriptHudOn = true;
    scriptHudView = view;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id))
        {
            lua_pushnumber(L, view.width);
            lua_pushnumber(L, view.height);
            CallHook(id, "on_hud", 2);
        }
    scriptHudOn = false;
    lua_settop(L, 0);
}

void Script_End(void)
{
    if (!L) return;
    for (int id = 0; id < instHigh; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id)) CallHook(id, "on_stop", 0);
    UiRun_End();                    // on_close of layout scripts, while the state is still open
    Audio_End();
    Ragdoll_End();                  // before physics: gives back the characters it switched off
    Physics_End();
    Seq_StopAll();                  // before the camera ends: nothing to restore
    Camera_End();
    Nav_ClearBlocked();
    Scene_SetLodBias(1);            // scene.set_lod_bias lasts for the session
    FootIK_End();                   // before the animation's states go
    Anim_End();
    Particles_End();
    Script_TasksEnd();
    lua_close(L);
    L = NULL;
    Script_CollectBuildGarbage();   // what build scripts (procedural meshes) left while playing
    memset(inst, 0, sizeof(Instance)*(size_t)instHigh);
    instCount = instHigh = 0;
    for (int i = 0; i < fileCount; i++) scriptFiles[i].env = LUA_NOREF;
    Time_Reset();
    scriptHookOwner = -1;
}

// ----------------------------------------------------------------------------
// The Script component
// ----------------------------------------------------------------------------
static const PropDesc propsScript[] = {
    { "script", "Script File", PT_FILE, PROP_OFFSET(ScriptData, path), 0, 0, 0, Script_Extensions, 1, 0 },
};

static void ScriptDescribe(const Object *o, const void *data, char *buf, int size)
{
    const ScriptData *sd = (const ScriptData *)data;
    if (!sd->path[0]) { snprintf(buf, size, "No script chosen.\nClick ... to create or pick one."); return; }
    int f = Script_FileIndex(sd->path);
    if (f < 0) { snprintf(buf, size, "Too many script files (%d).", MAX_SCRIPT_FILES); return; }
    CheckFile(f);
    const ScriptFile *sf = &scriptFiles[f];
    const Instance *in = &inst[o->id];
    if (!sf->exists) snprintf(buf, size, "File not found:\n%s", sd->path);
    else if (sf->compileError[0]) snprintf(buf, size, "Syntax error:\n%s", sf->compileError);
    else if (L && in->used && in->failed) snprintf(buf, size, "Stopped by an error:\n%s", sf->runError);
    else if (L && in->used) snprintf(buf, size, "Running.");
    else if (sf->runError[0]) snprintf(buf, size, "Last run stopped with an error:\n%s", sf->runError);
    else if (sf->buildError[0]) snprintf(buf, size, "Its params could not be read (the top level of the file runs in the editor, without scene, input or game):\n%s", sf->buildError);
    else snprintf(buf, size, "Runs while the game plays.");
}


const ComponentInfo Engine_ScriptComponent = {
    .name = "Script", .desc = "Runs a Lua script on this node while the game plays. The script's params table adds properties.",
    .size = sizeof(ScriptData), .props = propsScript, .propCount = sizeof(propsScript)/sizeof(propsScript[0]), .addable = true,
    .describe = ScriptDescribe, .dataProps = Script_NodeDataProps,
};
