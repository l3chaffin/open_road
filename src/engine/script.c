// Scripting: Lua 5.5 scripts on nodes (the Script component), run during play sessions, and
// build scripts (the ProceduralMesh component), which make geometry in the editor and the game.
//
// Each script file runs once per session in its own environment table (globals it defines stay
// in that table; reads fall back to the shared globals). Each scripted node gets a `self` table
// with self.node, and the file's on_start / on_update / on_stop / on_reload functions are called
// with it. Changed files are re-run into a fresh environment while playing; `self` tables keep
// their fields, so a reload keeps the game state.
//
// Build scripts run in a second Lua state that lives as long as the program. Their build(node,
// mesh) function is called whenever a node's geometry is rebuilt; it can read nodes but not
// change them. A changed build file is run again and every node that uses it is rebuilt.
#include "internal.h"
#include <stdarg.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#define MAX_SCRIPT_FILES 128
#define MAX_SCRIPT_FNS   64
#define NODE_MT SCRIPT_NODE_MT
#define VEC3_MT SCRIPT_VEC3_MT
#define MESH_MT "engine.Mesh"

// A parameter declared in a file's params table (build scripts and node scripts)
typedef struct ParamDecl {
    char label[32];
    float min, max, step;
    bool runtime;               // live state: not saved, not shown in the Inspector
    ProcParam def;              // key, type and default value
} ParamDecl;

typedef struct ScriptFile {
    char path[OBJ_NAME];
    // edit time: compile check (no code runs)
    long checkedTime;           // file time of the last compile check
    double checkedAt;           // when the time was last read
    bool exists;
    char compileError[256];
    // play sessions
    int env;                    // registry ref of the environment table, LUA_NOREF if not loaded this session
    bool loadFailed;            // tried this session and failed
    long loadedTime;            // file time when last run
    char runError[256];         // latest error from this file (kept after the session ends)
    // build scripts (in the build state)
    int buildEnv;               // registry ref of the environment table, LUA_NOREF if never run
    bool buildTried, hasBuild, declsKnown;
    long buildTime;             // file time when last run
    double buildCheckedAt;
    int buildVersion;           // goes up each time the file is run again: geometry is rebuilt
    char buildError[256];       // the latest error (cleared when the file is run again)
    int declCount;
    ParamDecl decl[PROC_MAX_PARAMS];
} ScriptFile;

typedef struct Instance {
    bool used, started, failed;
    int file;                   // index into files
    int self;                   // registry ref of the self table
} Instance;

static lua_State *L = NULL;         // the play session's state
static lua_State *B = NULL;         // the build state (created on first use)
static bool inBuild = false;        // a build function is running: do not run files again
static ScriptFile files[MAX_SCRIPT_FILES];
static int fileCount = 0;
static Instance inst[MAX_OBJECTS];
static int instCount = 0;
static double startTime = 0, lastPoll = 0;
static bool inputOn = false;
static int budget = 0;
static char lastError[256] = "";
static double lastErrorTime = 0;

static struct { char table[32], name[32]; ScriptFn fn; } extraFns[MAX_SCRIPT_FNS];
static int extraCount = 0;
static void (*logFn)(int level, const char *text) = NULL;

const char *const Script_Extensions[1] = { ".lua" };

// ----------------------------------------------------------------------------
// Logging and errors
// ----------------------------------------------------------------------------
static void Say(int level, const char *fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    if (logFn) logFn(level, buf);
    else TraceLog(level, "SCRIPT: %s", buf);
}

static void ReportError(int f, const char *msg)
{
    snprintf(lastError, sizeof(lastError), "%s", msg);
    lastErrorTime = GetTime();
    if (f >= 0) snprintf(files[f].runError, sizeof(files[f].runError), "%s", msg);
    Say(LOG_ERROR, "%s", msg);
}

void Script_SetLogFunc(void (*fn)(int level, const char *text)) { logFn = fn; }

void Script_Log(int level, const char *text)
{
    if (level >= LOG_ERROR) ReportError(-1, text);
    else Say(level, "%s", text);
}

const char *Script_LastError(float *secondsAgo)
{
    if (secondsAgo) *secondsAgo = lastError[0] ? (float)(GetTime() - lastErrorTime) : 0;
    return lastError;
}

// ----------------------------------------------------------------------------
// Script files
// ----------------------------------------------------------------------------
static void FullPath(const char *path, char *out, int size) { snprintf(out, size, "%s/%.*s", Data_Dir(), OBJ_NAME, path); }

static long FileTime(const char *path)
{
    char full[DATA_PATH_MAX];
    FullPath(path, full, sizeof(full));
    return FileExists(full) ? GetFileModTime(full) : 0;
}

static int FileIndex(const char *path)
{
    for (int i = 0; i < fileCount; i++) if (strcmp(files[i].path, path) == 0) return i;
    if (fileCount >= MAX_SCRIPT_FILES) return -1;
    ScriptFile *f = &files[fileCount];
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
    FullPath(path, full, sizeof(full));
    if (!FileExists(full)) { snprintf(err, errSize, "%s: file not found", path); return false; }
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
    ScriptFile *sf = &files[f];
    if (GetTime() - sf->checkedAt < 1.0) return;
    sf->checkedAt = GetTime();
    long t = FileTime(sf->path);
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
    FullPath(path, full, sizeof(full));
    if (FileExists(full)) return false;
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
#define HOOK_LIMIT  20000       // x HOOK_STEP instructions per call (about 20 million)
static int budgetLimit = HOOK_LIMIT;    // world generators get more

static void CountHook(lua_State *S, lua_Debug *ar)
{
    (void)ar;
    if (++budget > budgetLimit) luaL_error(S, "script ran too long (an endless loop?)");
}

// Calls the function below nargs arguments in state S, keeping nres results; on error copies the message
static bool PCallR(lua_State *S, int nargs, int nres, char *err, int errSize)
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
static bool PCall(lua_State *S, int nargs, char *err, int errSize) { return PCallR(S, nargs, 0, err, errSize); }

// Runs a file in state S into a fresh environment table; returns its registry ref, or LUA_NOREF with err set
static int RunFileIn(lua_State *S, const char *path, char *err, int errSize)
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
    if (!PCall(S, 0, err, errSize)) { lua_pop(S, 1); return LUA_NOREF; }
    return luaL_ref(S, LUA_REGISTRYINDEX);
}

// Runs a file in the play session; returns its registry ref or LUA_NOREF
static int RunFile(int f)
{
    char err[256];
    ScriptFile *sf = &files[f];
    sf->loadedTime = FileTime(sf->path);
    int env = RunFileIn(L, sf->path, err, sizeof(err));
    if (env == LUA_NOREF) { ReportError(f, err); return LUA_NOREF; }
    sf->runError[0] = 0;
    return env;
}

// Calls fn(self, ...) for a node's instance; nargs extra values are on the stack
static void CallHook(int id, const char *fn, int nargs)
{
    Instance *in = &inst[id];
    ScriptFile *sf = &files[in->file];
    if (sf->env == LUA_NOREF || in->failed) { lua_pop(L, nargs); return; }
    lua_rawgeti(L, LUA_REGISTRYINDEX, sf->env);
    lua_getfield(L, -1, fn);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1 + nargs); return; }
    lua_insert(L, -1 - nargs);                        // fn, args...
    lua_rawgeti(L, LUA_REGISTRYINDEX, in->self);
    lua_insert(L, -1 - nargs);                        // fn, self, args...
    char err[256];
    if (!PCall(L, 1 + nargs, err, sizeof(err)))
    {
        in->failed = true;
        const Object *o = Scene_Get(id);
        char msg[512];
        bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
        snprintf(msg, sizeof(msg), "%.*s%s%.300s (in %s on '%s'; this node's script is paused until the file changes)",
                 OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, fn, o ? o->name : "?");
        ReportError(in->file, msg);
    }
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
// Lua API: vec3 and color
// ----------------------------------------------------------------------------
void Script_PushVec3(lua_State *S, Vector3 v)
{
    lua_createtable(S, 0, 3);
    lua_pushnumber(S, v.x); lua_setfield(S, -2, "x");
    lua_pushnumber(S, v.y); lua_setfield(S, -2, "y");
    lua_pushnumber(S, v.z); lua_setfield(S, -2, "z");
    luaL_setmetatable(S, VEC3_MT);
}

static float Field(lua_State *S, int idx, const char *name, int pos, float def, bool *ok)
{
    lua_getfield(S, idx, name);
    if (lua_isnil(S, -1)) { lua_pop(S, 1); lua_rawgeti(S, idx, pos); }
    float v = def;
    if (lua_isnumber(S, -1)) v = (float)lua_tonumber(S, -1);
    else if (!lua_isnil(S, -1)) *ok = false;
    lua_pop(S, 1);
    return v;
}

Vector3 Script_ToVec3(lua_State *S, int idx)
{
    idx = lua_absindex(S, idx);
    if (!lua_istable(S, idx)) luaL_error(S, "vec3 expected, got %s", luaL_typename(S, idx));
    bool ok = true;
    Vector3 v = { Field(S, idx, "x", 1, 0, &ok), Field(S, idx, "y", 2, 0, &ok), Field(S, idx, "z", 3, 0, &ok) };
    if (!ok) luaL_error(S, "vec3 fields must be numbers");
    return v;
}

static void PushColor(lua_State *S, Color c)
{
    lua_getglobal(S, "color");
    lua_pushinteger(S, c.r); lua_pushinteger(S, c.g); lua_pushinteger(S, c.b); lua_pushinteger(S, c.a);
    lua_call(S, 4, 1);
}

static Color ToColor(lua_State *S, int idx)
{
    idx = lua_absindex(S, idx);
    if (!lua_istable(S, idx)) luaL_error(S, "color expected, got %s", luaL_typename(S, idx));
    bool ok = true;
    float c[4] = { Field(S, idx, "r", 1, 0, &ok), Field(S, idx, "g", 2, 0, &ok), Field(S, idx, "b", 3, 0, &ok), Field(S, idx, "a", 4, 255, &ok) };
    if (!ok) luaL_error(S, "color fields must be numbers");
    unsigned char u[4];
    for (int i = 0; i < 4; i++) u[i] = (unsigned char)Clamp(c[i], 0, 255);
    return (Color){ u[0], u[1], u[2], u[3] };
}

// vec3 and color helpers are plain Lua, run when a session starts (the VEC3_MT and COLOR_MT metatables are passed in)
static const char *prelude =
    "local V, C = ...\n"
    "V.__index = V\n"
    "function vec3(x, y, z) return setmetatable({ x = x or 0, y = y or 0, z = z or 0 }, V) end\n"
    "V.__add = function(a, b) return vec3(a.x + b.x, a.y + b.y, a.z + b.z) end\n"
    "V.__sub = function(a, b) return vec3(a.x - b.x, a.y - b.y, a.z - b.z) end\n"
    "V.__unm = function(a) return vec3(-a.x, -a.y, -a.z) end\n"
    "V.__mul = function(a, b)\n"
    "    if type(a) == 'number' then return vec3(a * b.x, a * b.y, a * b.z) end\n"
    "    return vec3(a.x * b, a.y * b, a.z * b)\n"
    "end\n"
    "V.__div = function(a, b) return vec3(a.x / b, a.y / b, a.z / b) end\n"
    "V.__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end\n"
    "V.__tostring = function(a) return string.format('vec3(%g, %g, %g)', a.x, a.y, a.z) end\n"
    "function V.length(a) return math.sqrt(a.x * a.x + a.y * a.y + a.z * a.z) end\n"
    "function V.distance(a, b) return (a - b):length() end\n"
    "function V.dot(a, b) return a.x * b.x + a.y * b.y + a.z * b.z end\n"
    "function V.normalized(a) local l = a:length(); if l == 0 then return vec3() end; return a / l end\n"
    "function V.lerp(a, b, t) return a + (b - a) * t end\n"
    "C.__tostring = function(c) return string.format('color(%d, %d, %d, %d)', c.r, c.g, c.b, c.a) end\n"
    "function color(r, g, b, a) return setmetatable({ r = r or 0, g = g or 0, b = b or 0, a = a or 255 }, C) end\n"
    // random(seed): the same seed always gives the same numbers (the engine's Rng, seeded like the C code)
    "local R = {}\n"
    "R.__index = R\n"
    "function random(seed)\n"
    "    local s = math.floor(tonumber(seed) or 0) & 0xffffffff\n"
    "    return setmetatable({ s = (s * 2654435761 + 12345) & 0xffffffff }, R)\n"
    "end\n"
    "function R:float(a, b)\n"
    "    self.s = (self.s * 1664525 + 1013904223) & 0xffffffff\n"
    "    local t = (self.s >> 8) / 16777216\n"
    "    if a == nil then return t end\n"
    "    if b == nil then return a * t end\n"
    "    return a + (b - a) * t\n"
    "end\n"
    "function R:int(a, b)\n"
    "    local v = a + math.floor(self:float() * (b - a + 1))\n"
    "    return v > b and b or v\n"
    "end\n";

// ----------------------------------------------------------------------------
// Lua API: nodes
// ----------------------------------------------------------------------------
typedef struct NodeRef { int id; } NodeRef;

void Script_PushNode(lua_State *S, int id)
{
    if (!Scene_Get(id)) { lua_pushnil(S); return; }
    NodeRef *r = (NodeRef *)lua_newuserdatauv(S, sizeof(NodeRef), 0);
    r->id = id;
    luaL_setmetatable(S, NODE_MT);
}

int Script_ToNode(lua_State *S, int idx)
{
    NodeRef *r = (NodeRef *)luaL_checkudata(S, idx, NODE_MT);
    if (!Scene_Get(r->id)) luaL_error(S, "node %d was deleted", r->id);
    return r->id;
}

static Object *CheckNode(lua_State *S, int idx) { return Scene_Get(Script_ToNode(S, idx)); }

static void PushProp(lua_State *S, const PropDesc *p, const void *v)
{
    switch (p->type)
    {
        case PT_FLOAT: lua_pushnumber(S, *(const float *)v); break;
        case PT_INT: lua_pushinteger(S, *(const int *)v); break;
        case PT_BOOL: lua_pushboolean(S, *(const bool *)v); break;
        case PT_VEC3: Script_PushVec3(S, *(const Vector3 *)v); break;
        case PT_COLOR: PushColor(S, *(const Color *)v); break;
        case PT_ENUM:
        {
            int e = *(const int *)v;
            if (p->enumNames && e >= 0 && e < p->enumCount) lua_pushstring(S, p->enumNames[e]);
            else lua_pushinteger(S, e);
        } break;
        case PT_STRING: case PT_FILE: lua_pushstring(S, (const char *)v); break;
    }
}

static float ClampProp(const PropDesc *p, float v) { return p->max > p->min ? Clamp(v, p->min, p->max) : v; }

static void WriteProp(lua_State *S, const PropDesc *p, void *v, int idx)
{
    switch (p->type)
    {
        case PT_FLOAT: *(float *)v = ClampProp(p, (float)luaL_checknumber(S, idx)); break;
        case PT_INT: *(int *)v = (int)ClampProp(p, (float)luaL_checkinteger(S, idx)); break;
        case PT_BOOL: *(bool *)v = lua_toboolean(S, idx); break;
        case PT_VEC3: *(Vector3 *)v = Script_ToVec3(S, idx); break;
        case PT_COLOR: *(Color *)v = ToColor(S, idx); break;
        case PT_ENUM:
            if (lua_type(S, idx) == LUA_TSTRING)
            {
                const char *s = lua_tostring(S, idx);
                for (int i = 0; i < p->enumCount; i++) if (strcmp(p->enumNames[i], s) == 0) { *(int *)v = i; return; }
                luaL_error(S, "'%s' is not a choice for %s", s, p->key);
            }
            else
            {
                lua_Integer e = luaL_checkinteger(S, idx);
                if (e < 0 || e >= p->enumCount) luaL_error(S, "%s must be 0 to %d", p->key, p->enumCount - 1);
                *(int *)v = (int)e;
            } break;
        case PT_STRING: case PT_FILE: snprintf((char *)v, OBJ_NAME, "%s", luaL_checkstring(S, idx)); break;
    }
}

static int NodeIndex(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    const char *key = luaL_checkstring(S, 2);
    lua_pushvalue(S, 2);                              // methods first (upvalue 1)
    if (lua_rawget(S, lua_upvalueindex(1)) != LUA_TNIL) return 1;
    lua_pop(S, 1);
    if (strcmp(key, "id") == 0) { lua_pushinteger(S, o->id); return 1; }
    if (strcmp(key, "class") == 0) { lua_pushstring(S, Scene_Class(o->cls)->name); return 1; }
    if (strcmp(key, "parent") == 0) { Script_PushNode(S, o->parent); return 1; }
    if (strcmp(key, "prefab") == 0)                   // the instance's .prefab file, or nil
    {
        int r = Prefab_InstanceRoot(o->id);
        if (r == o->id) lua_pushstring(S, o->prefab); else lua_pushnil(S);
        return 1;
    }
    const PropDesc *p = NULL;
    void *v = Obj_FindProp(o, key, &p);
    if (!v) { lua_pushnil(S); return 1; }
    PushProp(S, p, v);
    return 1;
}

static int NodeNewIndex(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    const char *key = luaL_checkstring(S, 2);
    if (strcmp(key, "parent") == 0)
    {
        int p = Script_ToNode(S, 3);
        if (p == o->id || Scene_IsAncestor(o->id, p)) luaL_error(S, "a node cannot be its own ancestor");
        o->parent = p;
        return 0;
    }
    const PropDesc *p = NULL;
    void *v = Obj_FindProp(o, key, &p);
    if (!v) luaL_error(S, "'%s' (%s) has no property '%s'", o->name, Scene_Class(o->cls)->name, key);
    WriteProp(S, p, v, 3);
    return 0;
}

static int NodeEq(lua_State *S)
{
    NodeRef *a = (NodeRef *)luaL_testudata(S, 1, NODE_MT), *b = (NodeRef *)luaL_testudata(S, 2, NODE_MT);
    lua_pushboolean(S, a && b && a->id == b->id);
    return 1;
}

static int NodeToString(lua_State *S)
{
    NodeRef *r = (NodeRef *)luaL_checkudata(S, 1, NODE_MT);
    const Object *o = Scene_Get(r->id);
    if (o) lua_pushfstring(S, "node %d '%s' (%s)", r->id, o->name, Scene_Class(o->cls)->name);
    else lua_pushfstring(S, "node %d (deleted)", r->id);
    return 1;
}

static int CompArg(lua_State *S, int idx)
{
    const char *n = luaL_checkstring(S, idx);
    int t = Comp_ByName(n);
    if (t < 0) luaL_error(S, "no component type named '%s'", n);
    return t;
}

static int NodeHas(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_Comp(o, CompArg(S, 2)) != NULL); return 1; }
static int NodeAdd(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_AddComp(o, CompArg(S, 2)) != NULL); return 1; }
static int NodeRemove(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_RemoveComp(o, CompArg(S, 2))); return 1; }
static int NodeExists(lua_State *S) { NodeRef *r = (NodeRef *)luaL_checkudata(S, 1, NODE_MT); lua_pushboolean(S, Scene_Get(r->id) != NULL); return 1; }
static int NodeWorldPos(lua_State *S) { Object *o = CheckNode(S, 1); Script_PushVec3(S, Scene_WorldPos(o->id)); return 1; }
static int NodeSetWorldPos(lua_State *S) { Object *o = CheckNode(S, 1); Scene_SetWorldPos(o->id, Script_ToVec3(S, 2)); return 0; }

static int NodeChildren(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    static int ids[MAX_OBJECTS];
    int n = Scene_Children(o->id, ids, MAX_OBJECTS);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushNode(S, ids[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int NodeFind(lua_State *S)            // a descendant by name
{
    Object *o = CheckNode(S, 1);
    const char *name = luaL_checkstring(S, 2);
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *c = Scene_Get(i);
        if (c && strcmp(c->name, name) == 0 && Scene_IsAncestor(o->id, i)) { Script_PushNode(S, i); return 1; }
    }
    lua_pushnil(S);
    return 1;
}

static int NodeDestroy(lua_State *S)         // the node and everything below it
{
    Object *o = CheckNode(S, 1);
    int id = o->id;
    for (int i = 0; i < Scene_Capacity(); i++)
        if (Scene_Get(i) && i != id && Scene_IsAncestor(id, i)) Scene_Get(i)->alive = false;
    o->alive = false;
    return 0;
}

// ----------------------------------------------------------------------------
// Lua API: scene, input, time, log
// ----------------------------------------------------------------------------
static int SceneFind(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    for (int i = 0; i < Scene_Capacity(); i++) { Object *o = Scene_Get(i); if (o && strcmp(o->name, name) == 0) { Script_PushNode(S, i); return 1; } }
    lua_pushnil(S);
    return 1;
}

// scene.all(name): nodes of a class (or a class derived from it), or with a component of that name
static int SceneAll(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    int cls = Scene_ClassByName(name), comp = cls < 0 ? Comp_ByName(name) : -1;
    if (cls < 0 && comp < 0) luaL_error(S, "no class or component named '%s'", name);
    lua_newtable(S);
    int n = 0;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (!o || (cls >= 0 ? !Scene_IsA(o->cls, cls) : !Obj_Comp(o, comp))) continue;
        Script_PushNode(S, i);
        lua_rawseti(S, -2, ++n);
    }
    return 1;
}

static int SceneCreate(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    int cls = Scene_ClassByName(name);
    if (cls < 0) luaL_error(S, "no class named '%s'", name);
    int parent = lua_isnoneornil(S, 2) ? Scene_Root() : Script_ToNode(S, 2);
    int id = Scene_Create(cls, parent);
    if (id >= 0 && lua_isstring(S, 3)) snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", lua_tostring(S, 3));
    if (id < 0) luaL_error(S, "the scene is full (%d nodes)", MAX_OBJECTS);
    Scene_UniqueName(id);
    Script_PushNode(S, id);
    return 1;
}

static int SceneInstantiate(lua_State *S)
{
    const char *path = luaL_checkstring(S, 1);
    int parent = lua_isnoneornil(S, 2) ? Scene_Root() : Script_ToNode(S, 2);
    if (!Prefab_Loaded(path)) luaL_error(S, "could not load prefab '%s'", path);
    int id = Prefab_Instantiate(path, parent);
    if (id >= 0 && lua_isstring(S, 3)) snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", lua_tostring(S, 3));
    if (id < 0) luaL_error(S, "the scene is full (%d nodes)", MAX_OBJECTS);
    Scene_UniqueName(id);
    Script_PushNode(S, id);
    return 1;
}

static int SceneRoot(lua_State *S) { Script_PushNode(S, Scene_Root()); return 1; }
static int SceneGround(lua_State *S) { lua_pushnumber(S, Scene_GroundHeight((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int SceneGroundNormal(lua_State *S) { Script_PushVec3(S, Scene_GroundNormal((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int SceneSync(lua_State *S) { (void)S; Scene_Sync(); return 0; }

// scene.nearest_path(pos): the closest visible Path node and the horizontal distance to it, or nil
static int SceneNearestPath(lua_State *S)
{
    float d;
    int id = Path_Nearest(Script_ToVec3(S, 1), &d);
    if (id < 0) { lua_pushnil(S); return 1; }
    Script_PushNode(S, id);
    lua_pushnumber(S, d);
    return 2;
}

// node:path_length(), node:path_point(s) -> position, direction, node:path_closest(pos) -> distance, point, s
static int NodePathLength(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushnumber(S, Path_Length(o->id)); return 1; }
static int NodePathPoint(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    float s = (float)luaL_checknumber(S, 2);
    Vector3 p, t;
    if (!Path_PointAt(o->id, s, &p, &t)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, p);
    Script_PushVec3(S, t);
    return 2;
}
static int NodePathClosest(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    Vector3 q;
    float s, d = Path_Closest(o->id, Script_ToVec3(S, 2), &q, &s);
    if (d < 0) { lua_pushnil(S); return 1; }
    lua_pushnumber(S, d);
    Script_PushVec3(S, q);
    lua_pushnumber(S, s);
    return 3;
}

// noise(x, z) and fbm(x, z[, octaves]): Noise_Value and Noise_Fbm (5 octaves by default)
static int LuaNoise(lua_State *S) { lua_pushnumber(S, Noise_Value((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int LuaFbm(lua_State *S)
{
    lua_pushnumber(S, Noise_Fbm((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2), (int)luaL_optinteger(S, 3, 5)));
    return 1;
}

// ----------------------------------------------------------------------------
// Lua API: collision (collision.c). Options table: { ignore = node, layers = mask }
// ----------------------------------------------------------------------------
static void CollisionOpts(lua_State *S, int idx, unsigned *layers, int *ignore)
{
    *layers = 0; *ignore = -1;
    if (lua_isnoneornil(S, idx)) return;
    luaL_checktype(S, idx, LUA_TTABLE);
    if (lua_getfield(S, idx, "layers") != LUA_TNIL) *layers = (unsigned)luaL_checkinteger(S, -1);
    lua_pop(S, 1);
    if (lua_getfield(S, idx, "ignore") != LUA_TNIL) *ignore = Script_ToNode(S, -1);
    lua_pop(S, 1);
}

static float CheckPositive(lua_State *S, int idx, const char *what)
{
    float v = (float)luaL_checknumber(S, idx);
    if (!(v > 0)) luaL_error(S, "%s must be above 0", what);
    return v;
}

// collision.raycast(origin, direction, max_distance [, opts]): nil, or { node, point, normal, distance }
static int CollisionRaycast(lua_State *S)
{
    Ray r = { Script_ToVec3(S, 1), Script_ToVec3(S, 2) };
    float maxDist = CheckPositive(S, 3, "max_distance");
    unsigned layers; int ignore;
    CollisionOpts(S, 4, &layers, &ignore);
    CollisionHit h;
    if (!Collision_Raycast(r, maxDist, layers, ignore, &h)) { lua_pushnil(S); return 1; }
    lua_createtable(S, 0, 4);
    Script_PushNode(S, h.id); lua_setfield(S, -2, "node");
    Script_PushVec3(S, h.point); lua_setfield(S, -2, "point");
    Script_PushVec3(S, h.normal); lua_setfield(S, -2, "normal");
    lua_pushnumber(S, h.distance); lua_setfield(S, -2, "distance");
    return 1;
}

// collision.overlap_sphere(center, radius [, opts]): a list of the nodes whose colliders touch the sphere
static int CollisionOverlap(lua_State *S)
{
    Vector3 c = Script_ToVec3(S, 1);
    float r = CheckPositive(S, 2, "radius");
    unsigned layers; int ignore;
    CollisionOpts(S, 3, &layers, &ignore);
    static int ids[MAX_OBJECTS];
    int n = Collision_OverlapSphere(c, r, layers, ignore, ids, MAX_OBJECTS);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushNode(S, ids[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int PushResult(lua_State *S, Vector3 p, bool hit, Vector3 n)
{
    Script_PushVec3(S, p);
    lua_pushboolean(S, hit);
    Script_PushVec3(S, n);
    return 3;
}

// collision.push_sphere(center, radius [, opts]): the new center, whether it moved, the direction it moved
static int CollisionPushSphere(lua_State *S)
{
    Vector3 c = Script_ToVec3(S, 1);
    float r = CheckPositive(S, 2, "radius");
    unsigned layers; int ignore;
    CollisionOpts(S, 3, &layers, &ignore);
    bool hit; Vector3 n;
    Vector3 p = Collision_PushSphere(c, r, layers, ignore, &hit, &n);
    return PushResult(S, p, hit, n);
}

// collision.push_capsule(feet, radius, height [, opts]): the same for an upright capsule
static int CollisionPushCapsule(lua_State *S)
{
    Vector3 f = Script_ToVec3(S, 1);
    float r = CheckPositive(S, 2, "radius"), h = CheckPositive(S, 3, "height");
    unsigned layers; int ignore;
    CollisionOpts(S, 4, &layers, &ignore);
    bool hit; Vector3 n;
    Vector3 p = Collision_PushCapsule(f, r, h, layers, ignore, &hit, &n);
    return PushResult(S, p, hit, n);
}

// ----------------------------------------------------------------------------
// Lua API: input (keys, mouse, gamepads and actions; names as in engine.h). Everything reads as
// up / 0 while the host passes input = false to Script_Update (e.g. the editor has the mouse).
// ----------------------------------------------------------------------------
static Rectangle hudView;           // the view of the last Script_DrawHud: mouse positions are relative to it

static int KeyArg(lua_State *S, int *key2)          // *key2: the second key the name stands for, or 0
{
    *key2 = 0;
    const char *n = luaL_checkstring(S, 1);
    int k = Input_KeyByName(n);
    if (!k) return luaL_error(S, "unknown key '%s'", n);
    *key2 = Input_KeyByName2(n);
    return k;
}
static int InputDown(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, inputOn && (IsKeyDown(k) || (k2 && IsKeyDown(k2)))); return 1; }
static int InputPressed(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, inputOn && (IsKeyPressed(k) || (k2 && IsKeyPressed(k2)))); return 1; }
static int InputReleased(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, inputOn && (IsKeyReleased(k) || (k2 && IsKeyReleased(k2)))); return 1; }

static int MouseArg(lua_State *S)
{
    const char *n = luaL_optstring(S, 1, "left");
    int b = Input_MouseButtonByName(n);
    if (b < 0) return luaL_error(S, "unknown mouse button '%s'", n);
    return b;
}
static int InputMouseDown(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, inputOn && IsMouseButtonDown(b)); return 1; }
static int InputMousePressed(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, inputOn && IsMouseButtonPressed(b)); return 1; }
static int InputMouseReleased(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, inputOn && IsMouseButtonReleased(b)); return 1; }
static int InputMousePosition(lua_State *S)       // x, y in pixels from the HUD view's top left
{
    Vector2 m = GetMousePosition();
    lua_pushnumber(S, m.x - hudView.x);
    lua_pushnumber(S, m.y - hudView.y);
    return 2;
}
static int InputMouseDelta(lua_State *S)
{
    Vector2 d = inputOn ? GetMouseDelta() : (Vector2){ 0 };
    lua_pushnumber(S, d.x);
    lua_pushnumber(S, d.y);
    return 2;
}
static int InputWheel(lua_State *S) { lua_pushnumber(S, inputOn ? GetMouseWheelMove() : 0.0f); return 1; }

static int PadIndex(lua_State *S, int idx) { return (int)luaL_optinteger(S, idx, 0); }
static int PadButtonArg(lua_State *S)
{
    const char *n = luaL_checkstring(S, 1);
    int b = Input_PadButtonByName(n);
    if (!b) return luaL_error(S, "unknown gamepad button '%s'", n);
    return b;
}
static bool PadOk(int pad) { return inputOn && IsGamepadAvailable(pad); }
static int InputPadConnected(lua_State *S) { lua_pushboolean(S, IsGamepadAvailable(PadIndex(S, 1))); return 1; }
static int InputPadDown(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonDown(p, b)); return 1; }
static int InputPadPressed(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonPressed(p, b)); return 1; }
static int InputPadReleased(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonReleased(p, b)); return 1; }
static int InputPadAxis(lua_State *S)
{
    const char *n = luaL_checkstring(S, 1);
    int a = Input_PadAxisByName(n), p = PadIndex(S, 2);
    if (a < 0) return luaL_error(S, "unknown gamepad axis '%s'", n);
    lua_pushnumber(S, PadOk(p) ? Input_PadAxis(p, a) : 0.0f);
    return 1;
}

static int ActionArg(lua_State *S, int idx)
{
    const char *n = luaL_checkstring(S, idx);
    int a = Input_ActionIndex(n);
    if (a < 0) return luaL_error(S, "unknown action '%s' (add it to the [input] section of project.ini, or call input.bind)", n);
    return a;
}
static int InputAction(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, inputOn && Input_ActionDown(a)); return 1; }
static int InputActionPressed(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, inputOn && Input_ActionPressed(a)); return 1; }
static int InputActionReleased(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, inputOn && Input_ActionReleased(a)); return 1; }
static int InputActionValue(lua_State *S) { int a = ActionArg(S, 1); lua_pushnumber(S, inputOn ? Input_ActionValue(a) : 0.0f); return 1; }
static int InputAxis(lua_State *S)                 // input.axis(negative_action, positive_action): -1..1
{
    int neg = ActionArg(S, 1), pos = ActionArg(S, 2);
    lua_pushnumber(S, inputOn ? Input_ActionValue(pos) - Input_ActionValue(neg) : 0.0f);
    return 1;
}
static int InputBind(lua_State *S)                 // input.bind(action, "key:space, pad:a")
{
    const char *a = luaL_checkstring(S, 1), *b = luaL_checkstring(S, 2);
    if (!Input_Bind(a, b)) return luaL_error(S, "input.bind('%s', '%s'): a binding was not understood (or too many)", a, b);
    return 0;
}

// ----------------------------------------------------------------------------
// Lua API: physics (physics.c). Functions taking a node do nothing for nodes without a body.
// ----------------------------------------------------------------------------
static const Vector3 *OptPoint(lua_State *S, int idx, Vector3 *buf)
{
    if (lua_isnoneornil(S, idx)) return NULL;
    *buf = Script_ToVec3(S, idx);
    return buf;
}
static int PhysApplyImpulse(lua_State *S) { Vector3 p; Physics_ApplyImpulse(Script_ToNode(S, 1), Script_ToVec3(S, 2), OptPoint(S, 3, &p)); return 0; }
static int PhysApplyForce(lua_State *S) { Vector3 p; Physics_ApplyForce(Script_ToNode(S, 1), Script_ToVec3(S, 2), OptPoint(S, 3, &p)); return 0; }
static int PhysApplyTorque(lua_State *S) { Physics_ApplyTorque(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysApplyAngularImpulse(lua_State *S) { Physics_ApplyAngularImpulse(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysVelocity(lua_State *S) { Script_PushVec3(S, Physics_Velocity(Script_ToNode(S, 1))); return 1; }
static int PhysSetVelocity(lua_State *S) { Physics_SetVelocity(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysAngularVelocity(lua_State *S) { Script_PushVec3(S, Physics_AngularVelocity(Script_ToNode(S, 1))); return 1; }
static int PhysSetAngularVelocity(lua_State *S) { Physics_SetAngularVelocity(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysMass(lua_State *S) { lua_pushnumber(S, Physics_Mass(Script_ToNode(S, 1))); return 1; }
static int PhysWake(lua_State *S) { Physics_Wake(Script_ToNode(S, 1)); return 0; }
static int PhysIsAwake(lua_State *S) { lua_pushboolean(S, Physics_IsAwake(Script_ToNode(S, 1))); return 1; }
static int PhysHasBody(lua_State *S) { lua_pushboolean(S, Physics_HasBody(Script_ToNode(S, 1))); return 1; }
static int PhysGravity(lua_State *S) { Script_PushVec3(S, Physics_Gravity()); return 1; }
static int PhysSetGravity(lua_State *S) { Physics_SetGravity(Script_ToVec3(S, 1)); return 0; }
static int PhysBodyCount(lua_State *S) { lua_pushinteger(S, Physics_BodyCount()); return 1; }
static int PhysExplode(lua_State *S)               // physics.explode(center, radius, impulse)
{
    Physics_Explode(Script_ToVec3(S, 1), CheckPositive(S, 2, "radius"), (float)luaL_checknumber(S, 3));
    return 0;
}
// physics.raycast(origin, direction, max_distance [, layers]): nil, or { node, point, normal, distance }
// (no node when the ground is hit)
static int PhysRaycast(lua_State *S)
{
    Ray r = { Script_ToVec3(S, 1), Script_ToVec3(S, 2) };
    float maxDist = CheckPositive(S, 3, "max_distance");
    unsigned layers = (unsigned)luaL_optinteger(S, 4, 0);
    CollisionHit h;
    if (!Physics_Raycast(r, maxDist, layers, &h)) { lua_pushnil(S); return 1; }
    lua_createtable(S, 0, 4);
    if (h.id >= 0 && Scene_Get(h.id)) { Script_PushNode(S, h.id); lua_setfield(S, -2, "node"); }
    Script_PushVec3(S, h.point); lua_setfield(S, -2, "point");
    Script_PushVec3(S, h.normal); lua_setfield(S, -2, "normal");
    lua_pushnumber(S, h.distance); lua_setfield(S, -2, "distance");
    return 1;
}

// ----------------------------------------------------------------------------
// Lua API: audio (engine.h: Audio_*)
// ----------------------------------------------------------------------------
static int AudioPlay(lua_State *S) { lua_pushboolean(S, Audio_Play(Script_ToNode(S, 1))); return 1; }
static int AudioStop(lua_State *S) { Audio_Stop(Script_ToNode(S, 1)); return 0; }
static int AudioPause(lua_State *S) { Audio_Pause(Script_ToNode(S, 1)); return 0; }
static int AudioIsPlaying(lua_State *S) { lua_pushboolean(S, Audio_IsPlaying(Script_ToNode(S, 1))); return 1; }
static int AudioPlaySound(lua_State *S)            // audio.play_sound(path [, volume [, pitch]])
{
    const char *p = luaL_checkstring(S, 1);
    lua_pushboolean(S, Audio_PlayOneShot(p, (float)luaL_optnumber(S, 2, 1), (float)luaL_optnumber(S, 3, 1), NULL, 0));
    return 1;
}
static int AudioPlaySoundAt(lua_State *S)          // audio.play_sound_at(path, pos [, volume [, pitch [, range]]])
{
    const char *p = luaL_checkstring(S, 1);
    Vector3 at = Script_ToVec3(S, 2);
    lua_pushboolean(S, Audio_PlayOneShot(p, (float)luaL_optnumber(S, 3, 1), (float)luaL_optnumber(S, 4, 1), &at, (float)luaL_optnumber(S, 5, 30)));
    return 1;
}
static int AudioSetVolume(lua_State *S) { Audio_SetMasterVolume((float)luaL_checknumber(S, 1)); return 0; }
static int AudioReady(lua_State *S) { lua_pushboolean(S, Audio_Ready()); return 1; }
static int TimeNow(lua_State *S) { lua_pushnumber(S, GetTime() - startTime); return 1; }

static int LogText(lua_State *S, int level)
{
    int n = lua_gettop(S);                            // before luaL_buffinit, which may use a stack slot
    luaL_Buffer b;
    luaL_buffinit(S, &b);
    for (int i = 1; i <= n; i++) { if (i > 1) luaL_addchar(&b, ' '); luaL_tolstring(S, i, NULL); luaL_addvalue(&b); }
    luaL_pushresult(&b);
    lua_Debug ar;                                     // prefix with the calling script and line
    char where[128] = "";
    if (lua_getstack(S, 1, &ar) && lua_getinfo(S, "Sl", &ar) && ar.currentline > 0) snprintf(where, sizeof(where), "%s:%d: ", ar.short_src, ar.currentline);
    Say(level, "%s%s", where, lua_tostring(S, -1));
    return 0;
}
static int LogInfo(lua_State *S) { return LogText(S, LOG_INFO); }
static int LogWarn(lua_State *S) { return LogText(S, LOG_WARNING); }

// ----------------------------------------------------------------------------
// Lua API: hud (2D drawing, only inside on_hud; coordinates in pixels from the view's top left)
// ----------------------------------------------------------------------------
static bool hudOn = false;

static void HudCheck(lua_State *S) { if (!hudOn) luaL_error(S, "hud functions work only inside on_hud"); }
static Color HudColor(lua_State *S, int idx) { return lua_isnoneornil(S, idx) ? WHITE : ToColor(S, idx); }
static float HudX(lua_State *S, int idx) { return hudView.x + (float)luaL_checknumber(S, idx); }
static float HudY(lua_State *S, int idx) { return hudView.y + (float)luaL_checknumber(S, idx); }

static int HudText(lua_State *S)          // hud.text(text, x, y [, size [, color]])
{
    HudCheck(S);
    const char *t = luaL_checkstring(S, 1);
    int size = (int)luaL_optinteger(S, 4, 20);
    DrawText(t, (int)HudX(S, 2), (int)HudY(S, 3), size, HudColor(S, 5));
    return 0;
}
static int HudTextWidth(lua_State *S)     // hud.text_width(text [, size])
{
    lua_pushinteger(S, MeasureText(luaL_checkstring(S, 1), (int)luaL_optinteger(S, 2, 20)));
    return 1;
}
static int HudRect(lua_State *S)          // hud.rect(x, y, w, h [, color])
{
    HudCheck(S);
    DrawRectangleRec((Rectangle){ HudX(S, 1), HudY(S, 2), (float)luaL_checknumber(S, 3), (float)luaL_checknumber(S, 4) }, HudColor(S, 5));
    return 0;
}
static int HudRectLines(lua_State *S)     // hud.rect_lines(x, y, w, h [, color])
{
    HudCheck(S);
    DrawRectangleLinesEx((Rectangle){ HudX(S, 1), HudY(S, 2), (float)luaL_checknumber(S, 3), (float)luaL_checknumber(S, 4) }, 1, HudColor(S, 5));
    return 0;
}
static int HudCircle(lua_State *S)        // hud.circle(x, y, radius [, color])
{
    HudCheck(S);
    DrawCircleV((Vector2){ HudX(S, 1), HudY(S, 2) }, (float)luaL_checknumber(S, 3), HudColor(S, 4));
    return 0;
}
static int HudCircleLines(lua_State *S)   // hud.circle_lines(x, y, radius [, color])
{
    HudCheck(S);
    DrawCircleLinesV((Vector2){ HudX(S, 1), HudY(S, 2) }, (float)luaL_checknumber(S, 3), HudColor(S, 4));
    return 0;
}
static int HudLine(lua_State *S)          // hud.line(x1, y1, x2, y2 [, thickness [, color]])
{
    HudCheck(S);
    DrawLineEx((Vector2){ HudX(S, 1), HudY(S, 2) }, (Vector2){ HudX(S, 3), HudY(S, 4) }, (float)luaL_optnumber(S, 5, 1), HudColor(S, 6));
    return 0;
}

static int LuaHash(lua_State *S)          // hash(x, y): a number 0..1 that depends only on two integers
{
    double x = floor(luaL_checknumber(S, 1)), y = floor(luaL_checknumber(S, 2));
    lua_pushnumber(S, Hash2((int)(long long)fmod(x, 2147483647.0), (int)(long long)fmod(y, 2147483647.0)));
    return 1;
}

// ----------------------------------------------------------------------------
// Lua API for build scripts: the mesh, and nodes that can be read but not changed
// ----------------------------------------------------------------------------
typedef struct MeshRef { ObjGeometry *g; } MeshRef;

static ObjGeometry *CheckMesh(lua_State *S)
{
    MeshRef *m = (MeshRef *)luaL_checkudata(S, 1, MESH_MT);
    if (!m->g) luaL_error(S, "this mesh is finished: use a mesh only inside the build call it was given to");
    return m->g;
}

static Vector3 FaceNormal(Vector3 a, Vector3 b, Vector3 c) { return Vector3Normalize(Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a))); }

// mesh:triangle(a, b, c, color [, normal | na, nb, nc]): the normal defaults to the face's, with
// a, b, c counter-clockwise seen from outside; three normals (one per corner) give smooth shading
static int MeshTriangle(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    Vector3 a = Script_ToVec3(S, 2), b = Script_ToVec3(S, 3), c = Script_ToVec3(S, 4);
    Color col = ToColor(S, 5);
    if (!lua_isnoneornil(S, 7))
    {
        Vector3 na = Vector3Normalize(Script_ToVec3(S, 6)), nb = Vector3Normalize(Script_ToVec3(S, 7)), nc = Vector3Normalize(Script_ToVec3(S, 8));
        MB_Tri(&g->mesh, a, b, c, na, nb, nc, col, col, col);
        return 0;
    }
    Vector3 n = lua_isnoneornil(S, 6) ? FaceNormal(a, b, c) : Vector3Normalize(Script_ToVec3(S, 6));
    MB_Tri(&g->mesh, a, b, c, n, n, n, col, col, col);
    return 0;
}

// mesh:quad(a, b, c, d, color): two triangles, corners in order around the face
static int MeshQuad(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    Vector3 a = Script_ToVec3(S, 2), b = Script_ToVec3(S, 3), c = Script_ToVec3(S, 4), d = Script_ToVec3(S, 5);
    Color col = ToColor(S, 6);
    Vector3 n = FaceNormal(a, b, c);
    MB_Tri(&g->mesh, a, b, c, n, n, n, col, col, col);
    MB_Tri(&g->mesh, a, c, d, n, n, n, col, col, col);
    return 0;
}

static const char *const meshKinds[SHAPE_MESH_KIND_COUNT + 1] = { "Box", "Sphere", "Low-poly Sphere", "Cylinder", "Cone", "Pyramid", "Tiny Sphere", "Tiny Cylinder", NULL };

// mesh:shape(kind, center, size, color [, rotation]): a Shape node's mesh; rotation in degrees like a node's
static int MeshShape(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    int kind = luaL_checkoption(S, 2, NULL, meshKinds);
    Vector3 center = Script_ToVec3(S, 3), size = Script_ToVec3(S, 4);
    Color col = ToColor(S, 5);
    Vector3 rot = lua_isnoneornil(S, 6) ? (Vector3){ 0 } : Script_ToVec3(S, 6);
    Matrix xf;
    Mesh m = Shape_Mesh(kind, size, &xf);
    MB_Append(&g->mesh, m, MatrixMultiply(MatrixMultiply(xf, RotYXZ(rot)), MatrixTranslate(center.x, center.y, center.z)), col);
    return 0;
}

static int MeshVertexCount(lua_State *S) { lua_pushinteger(S, CheckMesh(S)->mesh.count); return 1; }

static int NodeNewIndexBuild(lua_State *S)
{
    return luaL_error(S, "build scripts cannot change nodes (tried to set '%s')", luaL_checkstring(S, 2));
}

static void SetFuncs(lua_State *S, const char *table, const luaL_Reg *fns)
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

// The API of a state: build = the build state (nodes are read-only, a mesh type, no scene/input/time
// and no functions added with Script_AddFunction, which may expect a running game)
static void OpenApi(lua_State *S, bool build)
{
    luaL_openselectedlibs(S, LUA_GLIBK | LUA_COLIBK | LUA_MATHLIBK | LUA_STRLIBK | LUA_TABLIBK | LUA_UTF8LIBK, 0);
    // vec3 / color / random
    if (luaL_loadbuffer(S, prelude, strlen(prelude), "=prelude") != LUA_OK) TraceLog(LOG_FATAL, "SCRIPT: %s", lua_tostring(S, -1));
    luaL_newmetatable(S, VEC3_MT);
    luaL_newmetatable(S, SCRIPT_COLOR_MT);
    lua_call(S, 2, 0);
    // nodes
    luaL_newmetatable(S, NODE_MT);
    static const luaL_Reg methods[] = {
        { "has", NodeHas }, { "add", NodeAdd }, { "remove", NodeRemove }, { "children", NodeChildren }, { "find", NodeFind },
        { "destroy", NodeDestroy }, { "exists", NodeExists }, { "world_position", NodeWorldPos },
        { "set_world_position", NodeSetWorldPos }, { "path_length", NodePathLength }, { "path_point", NodePathPoint },
        { "path_closest", NodePathClosest }, { NULL, NULL } };
    static const luaL_Reg readMethods[] = { { "has", NodeHas }, { "children", NodeChildren }, { "find", NodeFind }, { "exists", NodeExists },
        { "path_length", NodePathLength }, { "path_point", NodePathPoint }, { "path_closest", NodePathClosest }, { NULL, NULL } };
    if (build) luaL_newlib(S, readMethods); else luaL_newlib(S, methods);
    lua_pushcclosure(S, NodeIndex, 1);
    lua_setfield(S, -2, "__index");
    lua_pushcfunction(S, build ? NodeNewIndexBuild : NodeNewIndex); lua_setfield(S, -2, "__newindex");
    lua_pushcfunction(S, NodeEq); lua_setfield(S, -2, "__eq");
    lua_pushcfunction(S, NodeToString); lua_setfield(S, -2, "__tostring");
    lua_pop(S, 1);
    lua_register(S, "log", LogInfo);
    lua_register(S, "print", LogInfo);
    lua_register(S, "warn", LogWarn);
    lua_register(S, "hash", LuaHash);
    lua_register(S, "noise", LuaNoise);
    lua_register(S, "fbm", LuaFbm);
    if (build)
    {
        luaL_newmetatable(S, MESH_MT);
        static const luaL_Reg meshFns[] = { { "triangle", MeshTriangle }, { "quad", MeshQuad }, { "shape", MeshShape }, { "vertex_count", MeshVertexCount }, { NULL, NULL } };
        luaL_newlib(S, meshFns);
        lua_setfield(S, -2, "__index");
        lua_pop(S, 1);
        return;
    }
    // modules
    static const luaL_Reg sceneFns[] = { { "find", SceneFind }, { "all", SceneAll }, { "create", SceneCreate }, { "instantiate", SceneInstantiate }, { "root", SceneRoot }, { "ground_height", SceneGround },
        { "ground_normal", SceneGroundNormal }, { "nearest_path", SceneNearestPath }, { "sync", SceneSync }, { NULL, NULL } };
    static const luaL_Reg inputFns[] = { { "down", InputDown }, { "pressed", InputPressed }, { "released", InputReleased },
        { "mouse_down", InputMouseDown }, { "mouse_pressed", InputMousePressed }, { "mouse_released", InputMouseReleased },
        { "mouse_position", InputMousePosition }, { "mouse_delta", InputMouseDelta }, { "wheel", InputWheel },
        { "pad_connected", InputPadConnected }, { "pad_down", InputPadDown }, { "pad_pressed", InputPadPressed },
        { "pad_released", InputPadReleased }, { "pad_axis", InputPadAxis }, { "action", InputAction },
        { "action_pressed", InputActionPressed }, { "action_released", InputActionReleased }, { "action_value", InputActionValue },
        { "axis", InputAxis }, { "bind", InputBind }, { NULL, NULL } };
    static const luaL_Reg audioFns[] = { { "play", AudioPlay }, { "stop", AudioStop }, { "pause", AudioPause }, { "is_playing", AudioIsPlaying },
        { "play_sound", AudioPlaySound }, { "play_sound_at", AudioPlaySoundAt }, { "set_volume", AudioSetVolume }, { "ready", AudioReady }, { NULL, NULL } };
    static const luaL_Reg timeFns[] = { { "now", TimeNow }, { NULL, NULL } };
    static const luaL_Reg collisionFns[] = { { "raycast", CollisionRaycast }, { "overlap_sphere", CollisionOverlap },
        { "push_sphere", CollisionPushSphere }, { "push_capsule", CollisionPushCapsule }, { NULL, NULL } };
    static const luaL_Reg hudFns[] = { { "text", HudText }, { "text_width", HudTextWidth }, { "rect", HudRect }, { "rect_lines", HudRectLines },
        { "circle", HudCircle }, { "circle_lines", HudCircleLines }, { "line", HudLine }, { NULL, NULL } };
    static const luaL_Reg physicsFns[] = { { "apply_impulse", PhysApplyImpulse }, { "apply_force", PhysApplyForce },
        { "apply_torque", PhysApplyTorque }, { "apply_angular_impulse", PhysApplyAngularImpulse }, { "velocity", PhysVelocity },
        { "set_velocity", PhysSetVelocity }, { "angular_velocity", PhysAngularVelocity }, { "set_angular_velocity", PhysSetAngularVelocity },
        { "mass", PhysMass }, { "wake", PhysWake }, { "is_awake", PhysIsAwake }, { "has_body", PhysHasBody }, { "raycast", PhysRaycast },
        { "gravity", PhysGravity }, { "set_gravity", PhysSetGravity }, { "explode", PhysExplode }, { "body_count", PhysBodyCount }, { NULL, NULL } };
    SetFuncs(S, "physics", physicsFns);
    SetFuncs(S, "hud", hudFns);
    SetFuncs(S, "collision", collisionFns);
    SetFuncs(S, "scene", sceneFns);
    SetFuncs(S, "input", inputFns);
    SetFuncs(S, "audio", audioFns);
    SetFuncs(S, "time", timeFns);
    Save_OpenLua(S);
    for (int i = 0; i < extraCount; i++)
    {
        luaL_Reg r[2] = { { extraFns[i].name, extraFns[i].fn }, { NULL, NULL } };
        SetFuncs(S, extraFns[i].table, r);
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
    OpenApi(L, false);
    memset(inst, 0, sizeof(inst));
    instCount = 0;
    for (int i = 0; i < fileCount; i++) { files[i].env = LUA_NOREF; files[i].loadFailed = false; }
    startTime = GetTime();
    lastPoll = startTime;
    lastError[0] = 0;
    hudView = (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() };
    Input_Update();
    Audio_Begin();                  // the session's sounds
    Physics_Begin();                // bodies for the scene as it is now (synced)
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
        ScriptFile *sf = &files[f];
        if ((sf->env == LUA_NOREF && !sf->loadFailed) || FileTime(sf->path) == sf->loadedTime) continue;
        int env = RunFile(f);
        if (env == LUA_NOREF) { if (sf->env == LUA_NOREF) sf->loadFailed = true; continue; }    // keep the old version running
        luaL_unref(L, LUA_REGISTRYINDEX, sf->env);
        sf->env = env;
        sf->loadFailed = false;
        Say(LOG_INFO, "Reloaded %s", sf->path);
        for (int id = 0; id < MAX_OBJECTS; id++)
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
    inputOn = input;
    Input_Update();
    ReloadChanged();
    int cap = Scene_Capacity();
    // Match instances to the scene: new scripted nodes, removed nodes, changed files
    for (int id = 0; id < cap; id++)          // slots are never reused, so ids only grow
    {
        const Object *o = Scene_Get(id);
        const ScriptData *sd = o ? SCRIPT_DATA(o) : NULL;
        Instance *in = &inst[id];
        if (!sd || !sd->path[0]) { if (in->used) DropInstance(id); continue; }
        int f = FileIndex(sd->path);
        if (in->used && in->file != f) DropInstance(id);
        if (in->used || f < 0) continue;
        ScriptFile *sf = &files[f];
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
    }
    // on_start for new instances, then on_update for all (nodes may be deleted by scripts on the way)
    for (int id = 0; id < cap; id++)
        if (inst[id].used && !inst[id].started && !inst[id].failed && Scene_Get(id)) { inst[id].started = true; CallHook(id, "on_start", 0); }
    for (int id = 0; id < cap; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id)) { lua_pushnumber(L, dt); CallHook(id, "on_update", 1); }
    lua_settop(L, 0);
    Physics_Update(dt);             // after the scripts: they may push bodies or move nodes; calls contact hooks
    Audio_Update();                 // after the scripts: autoplay of nodes they created, sounds of nodes they deleted
}

void Script_DrawHud(Rectangle view)
{
    if (!L) return;
    hudOn = true;
    hudView = view;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id))
        {
            lua_pushnumber(L, view.width);
            lua_pushnumber(L, view.height);
            CallHook(id, "on_hud", 2);
        }
    hudOn = false;
    lua_settop(L, 0);
}

void Script_End(void)
{
    if (!L) return;
    for (int id = 0; id < MAX_OBJECTS; id++)
        if (inst[id].used && inst[id].started && !inst[id].failed && Scene_Get(id)) CallHook(id, "on_stop", 0);
    Audio_End();
    Physics_End();
    lua_close(L);
    L = NULL;
    memset(inst, 0, sizeof(inst));
    instCount = 0;
    for (int i = 0; i < fileCount; i++) files[i].env = LUA_NOREF;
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
    int f = FileIndex(sd->path);
    if (f < 0) { snprintf(buf, size, "Too many script files (%d).", MAX_SCRIPT_FILES); return; }
    CheckFile(f);
    const ScriptFile *sf = &files[f];
    const Instance *in = &inst[o->id];
    if (!sf->exists) snprintf(buf, size, "File not found:\n%s", sd->path);
    else if (sf->compileError[0]) snprintf(buf, size, "Syntax error:\n%s", sf->compileError);
    else if (L && in->used && in->failed) snprintf(buf, size, "Stopped by an error:\n%s", sf->runError);
    else if (L && in->used) snprintf(buf, size, "Running.");
    else if (sf->runError[0]) snprintf(buf, size, "Last run stopped with an error:\n%s", sf->runError);
    else if (sf->buildError[0]) snprintf(buf, size, "Its params could not be read (the top level of the file runs in the editor, without scene, input or game):\n%s", sf->buildError);
    else snprintf(buf, size, "Runs while the game plays.");
}

static int ScriptDataProps(void *data, PropDesc *out, int max);

const ComponentInfo Engine_ScriptComponent = {
    .name = "Script", .desc = "Runs a Lua script on this node while the game plays. The script's params table adds properties.",
    .size = sizeof(ScriptData), .props = propsScript, .propCount = 1, .addable = true,
    .describe = ScriptDescribe, .dataProps = ScriptDataProps,
};

// ----------------------------------------------------------------------------
// Build scripts and the ProceduralMesh component
// ----------------------------------------------------------------------------
const char *const ProcMesh_Extensions[1] = { ".lua" };

static void BuildError(int f, const char *msg)
{
    snprintf(files[f].buildError, sizeof(files[f].buildError), "%.*s", (int)sizeof(files[f].buildError) - 1, msg);
    snprintf(lastError, sizeof(lastError), "%.*s", (int)sizeof(lastError) - 1, msg);
    lastErrorTime = GetTime();
    Say(LOG_ERROR, "%s", msg);
}

// Parsed by ParseParams (a protected call: malformed entries raise Lua errors)
static ParamDecl parsedDecl[PROC_MAX_PARAMS];
static int parsedCount;

// ParseParams(params): fills parsedDecl from a file's params table
static int ParseParams(lua_State *S)
{
    parsedCount = 0;
    if (lua_isnil(S, 1)) return 0;
    luaL_argexpected(S, lua_istable(S, 1), 1, "table");
    int n = (int)lua_rawlen(S, 1);
    if (n > PROC_MAX_PARAMS) luaL_error(S, "params has %d entries; at most %d are allowed", n, PROC_MAX_PARAMS);
    for (int i = 1; i <= n; i++)
    {
        lua_settop(S, 1);
        lua_rawgeti(S, 1, i);
        ParamDecl *d = &parsedDecl[parsedCount];
        memset(d, 0, sizeof(*d));
        if (!lua_istable(S, 2)) luaL_error(S, "params entry %d must look like { \"name\", default }", i);
        lua_rawgeti(S, 2, 1);
        const char *key = lua_type(S, 3) == LUA_TSTRING ? lua_tostring(S, 3) : NULL;
        if (!key || !key[0] || strlen(key) >= PROC_PARAM_KEY) luaL_error(S, "params entry %d needs a name of 1 to %d characters first", i, PROC_PARAM_KEY - 1);
        for (int k = 0; k < parsedCount; k++) if (strcmp(parsedDecl[k].def.key, key) == 0) luaL_error(S, "params has '%s' twice", key);
        snprintf(d->def.key, PROC_PARAM_KEY, "%s", key);
        lua_rawgeti(S, 2, 2);               // 4: the default, which decides the type
        int t = lua_type(S, 4);
        if (t == LUA_TBOOLEAN) { d->def.type = PT_BOOL; d->def.value.b = lua_toboolean(S, 4); }
        else if (t == LUA_TNUMBER && lua_isinteger(S, 4)) { d->def.type = PT_INT; d->def.value.i = (int)lua_tointeger(S, 4); }
        else if (t == LUA_TNUMBER) { d->def.type = PT_FLOAT; d->def.value.f = (float)lua_tonumber(S, 4); }
        else if (t == LUA_TTABLE && lua_getfield(S, 4, "r") != LUA_TNIL) { d->def.type = PT_COLOR; d->def.value.c = ToColor(S, 4); }
        else if (t == LUA_TTABLE && lua_getfield(S, 4, "x") != LUA_TNIL) { d->def.type = PT_VEC3; d->def.value.v = Script_ToVec3(S, 4); }
        else luaL_error(S, "the default of '%s' must be a number, true/false, vec3(...) or color(...)", key);
        bool isInt = d->def.type == PT_INT;
        lua_getfield(S, 2, "min"); d->min = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : -1e6f;
        lua_getfield(S, 2, "max"); d->max = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : 1e6f;
        lua_getfield(S, 2, "step"); d->step = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : (isInt ? 1 : 0.05f);
        lua_getfield(S, 2, "runtime"); d->runtime = lua_toboolean(S, -1);
        lua_getfield(S, 2, "label");
        if (lua_type(S, -1) == LUA_TSTRING) snprintf(d->label, sizeof(d->label), "%s", lua_tostring(S, -1));
        else                                // "flower_color" -> "Flower color"
        {
            memcpy(d->label, d->def.key, PROC_PARAM_KEY);       // the key fits: PROC_PARAM_KEY < sizeof(label)
            for (char *c = d->label; *c; c++) if (*c == '_') *c = ' ';
            if (d->label[0] >= 'a' && d->label[0] <= 'z') d->label[0] -= 32;
        }
        parsedCount++;
    }
    return 0;
}

// Reads the params table of a file just run in the build state. Returns false (with err) if it is malformed.
static bool ReadDecls(int f, char *err, int errSize)
{
    ScriptFile *sf = &files[f];
    lua_pushcfunction(B, ParseParams);
    lua_rawgeti(B, LUA_REGISTRYINDEX, sf->buildEnv);
    lua_getfield(B, -1, "params");
    lua_remove(B, -2);
    char msg[256];
    if (!PCall(B, 1, msg, sizeof(msg))) { snprintf(err, errSize, "%.*s: %.200s", OBJ_NAME, sf->path, msg); return false; }
    memcpy(sf->decl, parsedDecl, sizeof(ParamDecl)*parsedCount);
    sf->declCount = parsedCount;
    sf->declsKnown = true;
    return true;
}

// The file's index, after running it in the build state if it is new or changed on disk
// (checked at most once a second). -1 for an empty path or too many files.
// quiet (node scripts, run only to read their params): a file that never mentions params is not
// run, and errors are kept for the Inspector instead of being reported.
static int BuildFile(const char *path, bool quiet)
{
    if (!path[0]) return -1;
    int f = FileIndex(path);
    if (f < 0 || inBuild) return f;
    ScriptFile *sf = &files[f];
    double now = GetTime();
    if (sf->buildTried && now - sf->buildCheckedAt < 1.0) return f;
    sf->buildCheckedAt = now;
    long t = FileTime(path);
    if (sf->buildTried && t == sf->buildTime) return f;
    sf->buildTried = true;
    sf->buildTime = t;
    sf->buildVersion++;
    sf->buildError[0] = 0;
    if (quiet && t)
    {
        char full[DATA_PATH_MAX];
        FullPath(path, full, sizeof(full));
        char *text = LoadFileText(full);
        bool mentions = text && strstr(text, "params") != NULL;
        UnloadFileText(text);
        if (!mentions) { sf->declCount = 0; sf->declsKnown = true; sf->hasBuild = false; return f; }
    }
    if (!B)
    {
        B = luaL_newstate();
        if (!B) { TraceLog(LOG_ERROR, "SCRIPT: cannot create the build state"); return f; }
        OpenApi(B, true);
    }
    char err[256];
    int env = RunFileIn(B, path, err, sizeof(err));
    if (env == LUA_NOREF)                                       // keeps the last good version
    {
        if (quiet) snprintf(sf->buildError, sizeof(sf->buildError), "%s", err);
        else BuildError(f, err);
        return f;
    }
    if (sf->buildEnv != LUA_NOREF) luaL_unref(B, LUA_REGISTRYINDEX, sf->buildEnv);
    sf->buildEnv = env;
    if (!ReadDecls(f, err, sizeof(err)))
    {
        if (quiet) snprintf(sf->buildError, sizeof(sf->buildError), "%s", err);
        else BuildError(f, err);
    }
    lua_rawgeti(B, LUA_REGISTRYINDEX, env);
    lua_getfield(B, -1, "build");
    sf->hasBuild = lua_isfunction(B, -1);
    lua_pop(B, 2);
    return f;
}

// Brings a parameter list in line with what its file declares: same names in the same order,
// keeping the values of names it already had (numbers convert between int and float)
static void SyncParams(const char *path, ProcParam *params, int *count, bool quiet)
{
    if (!path[0]) { *count = 0; return; }
    int f = BuildFile(path, quiet);
    if (f < 0 || !files[f].declsKnown) return;          // unknown (missing or broken file): keep what we have
    const ScriptFile *sf = &files[f];
    bool same = *count == sf->declCount;
    for (int i = 0; i < sf->declCount && same; i++)
        same = params[i].type == sf->decl[i].def.type && strcmp(params[i].key, sf->decl[i].def.key) == 0;
    if (same) return;
    ProcParam np[PROC_MAX_PARAMS];
    memset(np, 0, sizeof(np));
    for (int i = 0; i < sf->declCount; i++)
    {
        np[i] = sf->decl[i].def;
        for (int j = 0; j < *count; j++)
        {
            const ProcParam *old = &params[j];
            if (strcmp(old->key, np[i].key) != 0) continue;
            if (old->type == np[i].type) np[i].value = old->value;
            else if (old->type == PT_INT && np[i].type == PT_FLOAT) np[i].value.f = (float)old->value.i;
            else if (old->type == PT_FLOAT && np[i].type == PT_INT) np[i].value.i = (int)roundf(old->value.f);
        }
    }
    memcpy(params, np, sizeof(np));
    *count = sf->declCount;
}

// Property descriptors for a parameter list stored at offset base of the component data
static int ParamProps(const char *path, const ProcParam *params, int count, size_t base, PropDesc *out, int max)
{
    int f = path[0] ? FileIndex(path) : -1;
    const ScriptFile *sf = f >= 0 ? &files[f] : NULL;
    int n = 0;
    for (int i = 0; i < count && n < max; i++)
    {
        const ProcParam *p = &params[i];
        const ParamDecl *dc = (sf && sf->declsKnown && i < sf->declCount && strcmp(sf->decl[i].def.key, p->key) == 0) ? &sf->decl[i] : NULL;
        bool isInt = p->type == PT_INT;
        out[n++] = (PropDesc){ p->key, dc ? dc->label : p->key, (PropType)p->type,
                               (int)(base + i*sizeof(ProcParam) + offsetof(ProcParam, value)),
                               dc ? dc->min : -1e6f, dc ? dc->max : 1e6f, dc ? dc->step : (isInt ? 1 : 0.05f), NULL, 0,
                               PROP_PARAM | (dc && dc->runtime ? PROP_RUNTIME : 0) };
    }
    return n;
}

static int ProcDataProps(void *data, PropDesc *out, int max)
{
    ProcMeshData *d = (ProcMeshData *)data;
    SyncParams(d->path, d->params, &d->paramCount, false);
    return ParamProps(d->path, d->params, d->paramCount, offsetof(ProcMeshData, params), out, max);
}

static int ScriptDataProps(void *data, PropDesc *out, int max)
{
    ScriptData *d = (ScriptData *)data;
    SyncParams(d->path, d->params, &d->paramCount, true);
    return ParamProps(d->path, d->params, d->paramCount, offsetof(ScriptData, params), out, max);
}

static void ProcBuild(const Object *o, const void *data, ObjGeometry *g)
{
    ProcMeshData *d = (ProcMeshData *)data;       // the scene owns it: SyncParams may update it
    SyncParams(d->path, d->params, &d->paramCount, false);
    int f = BuildFile(d->path, false);
    if (f < 0 || !B) return;
    ScriptFile *sf = &files[f];
    if (sf->buildEnv == LUA_NOREF || !sf->hasBuild) return;
    lua_rawgeti(B, LUA_REGISTRYINDEX, sf->buildEnv);
    lua_getfield(B, -1, "build");
    lua_remove(B, -2);
    Script_PushNode(B, o->id);
    MeshRef *m = (MeshRef *)lua_newuserdatauv(B, sizeof(MeshRef), 0);
    m->g = g;
    luaL_setmetatable(B, MESH_MT);
    char err[256];
    inBuild = true;
    bool ok = PCall(B, 2, err, sizeof(err));
    inBuild = false;
    m->g = NULL;                    // a mesh kept by the script cannot write here later
    lua_settop(B, 0);
    if (!ok && !sf->buildError[0])  // the first error per version of the file (not one per node)
    {
        char msg[512];
        bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
        snprintf(msg, sizeof(msg), "%.*s%s%.300s (in build on '%s')", OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, o->name);
        BuildError(f, msg);
    }
}

static int ProcVersion(const void *data)
{
    int f = BuildFile(((const ProcMeshData *)data)->path, false);
    return f < 0 ? 0 : files[f].buildVersion*131 + f;
}

static bool ProcCastsShadow(const void *data) { return ((const ProcMeshData *)data)->castShadow; }
static void ProcDefaults(void *data) { ((ProcMeshData *)data)->castShadow = true; }

static void ProcDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const ProcMeshData *d = (const ProcMeshData *)data;
    if (!d->path[0]) { snprintf(buf, size, "No build script chosen.\nClick ... to create or pick one."); return; }
    int f = BuildFile(d->path, false);
    if (f < 0) { snprintf(buf, size, "Too many script files (%d).", MAX_SCRIPT_FILES); return; }
    const ScriptFile *sf = &files[f];
    if (sf->buildTime == 0) snprintf(buf, size, "File not found:\n%s", d->path);
    else if (sf->buildError[0]) snprintf(buf, size, "Build error:\n%s", sf->buildError);
    else if (!sf->hasBuild) snprintf(buf, size, "The file has no build(node, mesh) function.");
    else snprintf(buf, size, "Built by build() in %s.\nRebuilt when a value changes or the file is saved.", GetFileName(d->path));
}

static const PropDesc propsProc[] = {
    { "script", "Build Script", PT_FILE, PROP_OFFSET(ProcMeshData, path), 0, 0, 0, ProcMesh_Extensions, 1, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(ProcMeshData, castShadow), 0, 0, 0, NULL, 0, 0 },
};

const ComponentInfo Engine_ProcMeshComponent = {
    .name = "ProceduralMesh", .desc = "Geometry made by the build(node, mesh) function of a Lua file, with parameters declared by the file.",
    .size = sizeof(ProcMeshData), .props = propsProc, .propCount = 2, .addable = true,
    .defaults = ProcDefaults, .build = ProcBuild, .buildVersion = ProcVersion, .castsShadow = ProcCastsShadow,
    .describe = ProcDescribe, .dataProps = ProcDataProps, .icon = "procedural",
};

// ----------------------------------------------------------------------------
// Files with params used by other components (the Terrain's height script, world.c)
// ----------------------------------------------------------------------------
void Script_SyncParams(const char *path, ProcParam *params, int *count) { SyncParams(path, params, count, false); }
int Script_ParamProps(const char *path, const ProcParam *params, int count, size_t base, PropDesc *out, int max)
{
    return ParamProps(path, params, count, base, out, max);
}
int Script_FileVersion(const char *path) { int f = BuildFile(path, false); return f < 0 ? 0 : files[f].buildVersion*131 + f; }
const char *Script_FileError(const char *path) { int f = BuildFile(path, false); return f < 0 ? "" : files[f].buildError; }

bool Script_HasFunction(const char *path, const char *fn)
{
    int f = BuildFile(path, false);
    if (f < 0 || !B || files[f].buildEnv == LUA_NOREF) return false;
    lua_rawgeti(B, LUA_REGISTRYINDEX, files[f].buildEnv);
    lua_getfield(B, -1, fn);
    bool has = lua_isfunction(B, -1);
    lua_pop(B, 2);
    return has;
}

// Pushes the file's function fn and the node; returns the file index, or -1 (nothing pushed)
static int PushGridFunction(int id, const char *path, const char *fn)
{
    int f = BuildFile(path, false);
    if (f < 0 || !B || files[f].buildEnv == LUA_NOREF) return -1;
    lua_settop(B, 0);
    lua_rawgeti(B, LUA_REGISTRYINDEX, files[f].buildEnv);
    lua_getfield(B, -1, fn);
    lua_remove(B, -2);
    if (!lua_isfunction(B, -1)) { lua_settop(B, 0); return -1; }
    Script_PushNode(B, id);
    return f;
}

static void GridError(int f, int id, const char *fn, const char *err)
{
    ScriptFile *sf = &files[f];
    if (sf->buildError[0]) return;            // the first error per version of the file
    const Object *o = Scene_Get(id);
    char msg[512];
    bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
    snprintf(msg, sizeof(msg), "%.*s%s%.300s (in %s on '%s')", OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, fn, o ? o->name : "?");
    BuildError(f, msg);
}

bool Script_EvalHeights(int id, const char *path, int n, float x0, float z0, float step, float *out)
{
    int f = PushGridFunction(id, path, "height");     // 1: height, 2: node
    if (f < 0) return false;
    char err[256];
    bool ok = true;
    inBuild = true;
    for (int iz = 0; iz < n && ok; iz++)
        for (int ix = 0; ix < n && ok; ix++)
        {
            lua_pushvalue(B, 1); lua_pushvalue(B, 2);
            lua_pushnumber(B, x0 + ix*step); lua_pushnumber(B, z0 + iz*step);
            if (!PCallR(B, 3, 1, err, sizeof(err))) { ok = false; break; }
            int isNum = 0;
            float h = (float)lua_tonumberx(B, -1, &isNum);
            lua_pop(B, 1);
            if (!isNum || h != h) { snprintf(err, sizeof(err), "height() must return a number"); ok = false; break; }
            out[iz*n + ix] = h;
        }
    inBuild = false;
    lua_settop(B, 0);
    if (!ok) GridError(f, id, "height", err);
    return ok;
}

static float ColorField(lua_State *S, const char *name, int pos, float def)
{
    if (lua_getfield(S, -1, name) == LUA_TNIL) { lua_pop(S, 1); lua_rawgeti(S, -1, pos); }
    int isNum = 0;
    float v = (float)lua_tonumberx(S, -1, &isNum);
    lua_pop(S, 1);
    return isNum ? v : def;
}

bool Script_EvalColors(int id, const char *path, int n, float x0, float z0, float step,
                       const float *h, const float *slope, const float *pathDist, Color *out)
{
    int f = PushGridFunction(id, path, "ground_color");   // 1: ground_color, 2: node
    if (f < 0) return false;
    char err[256];
    bool ok = true;
    inBuild = true;
    for (int iz = 0; iz < n && ok; iz++)
        for (int ix = 0; ix < n && ok; ix++)
        {
            int i = iz*n + ix;
            lua_pushvalue(B, 1); lua_pushvalue(B, 2);
            lua_pushnumber(B, x0 + ix*step); lua_pushnumber(B, z0 + iz*step);
            lua_pushnumber(B, h[i]); lua_pushnumber(B, slope[i]); lua_pushnumber(B, pathDist[i]);
            if (!PCallR(B, 6, 1, err, sizeof(err))) { ok = false; break; }
            if (!lua_istable(B, -1)) { lua_pop(B, 1); snprintf(err, sizeof(err), "ground_color() must return a color"); ok = false; break; }
            float c[4] = { ColorField(B, "r", 1, 0), ColorField(B, "g", 2, 0), ColorField(B, "b", 3, 0), ColorField(B, "a", 4, 255) };
            lua_pop(B, 1);
            out[i] = (Color){ (unsigned char)Clamp(c[0], 0, 255), (unsigned char)Clamp(c[1], 0, 255), (unsigned char)Clamp(c[2], 0, 255), (unsigned char)Clamp(c[3], 0, 255) };
        }
    inBuild = false;
    lua_settop(B, 0);
    if (!ok) GridError(f, id, "ground_color", err);
    return ok;
}

// ----------------------------------------------------------------------------
// World generators
// ----------------------------------------------------------------------------
bool Script_RunGenerator(const char *path)
{
    lua_State *S = luaL_newstate();
    if (!S) return false;
    OpenApi(S, false);
    int saved = budgetLimit;
    budgetLimit = HOOK_LIMIT*50;
    char err[256];
    int env = RunFileIn(S, path, err, sizeof(err));
    bool ok = env != LUA_NOREF;
    if (ok)
    {
        lua_rawgeti(S, LUA_REGISTRYINDEX, env);
        lua_getfield(S, -1, "generate");
        lua_remove(S, -2);
        if (!lua_isfunction(S, -1)) { snprintf(err, sizeof(err), "%s has no generate() function", path); ok = false; }
        else ok = PCall(S, 0, err, sizeof(err));
    }
    budgetLimit = saved;
    lua_close(S);
    if (!ok) ReportError(-1, err);
    return ok;
}
