// Shared by the scripting files (script*.c) and nothing else:
//   script.c           script files, protected calls, play sessions, the Script component
//   script_api.c       Lua API shared by every state: vec3, color, nodes, log, noise; scene, collision
//   script_api_game.c  Lua API of play sessions only: input, physics, audio, time, hud
//   script_api_ui.c    UI layouts in play sessions: the open layouts, their actions, the "ui" table, UICanvas
//   script_build.c     build scripts (ProceduralMesh), params, grid functions, world generators
#ifndef SCRIPT_INTERNAL_H
#define SCRIPT_INTERNAL_H
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#define MAX_SCRIPT_FILES 512
#define NODE_MT SCRIPT_NODE_MT
#define VEC3_MT SCRIPT_VEC3_MT
#define MESH_MT "engine.Mesh"
#define HOOK_LIMIT 20000            // x 1000 instructions per protected call (about 20 million)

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
    bool windWarned;            // warned that its build function winds triangles against their normals (this version)
    int declCount;
    ParamDecl decl[PROC_MAX_PARAMS];
} ScriptFile;

// script.c
extern ScriptFile scriptFiles[MAX_SCRIPT_FILES];
extern int scriptBudgetLimit;       // instruction budget of a protected call, in HOOK_STEPs (world generators get more)
void Script_Say(int level, const char *fmt, ...);
void Script_ReportError(int f, const char *msg);    // to the log and the HUD; f >= 0: also the file's runError
void Script_FullPath(const char *path, char *out, int size);
long Script_FileTime(const char *path);
int Script_FileIndex(const char *path);             // -1 if there are too many files
// Calls the function below nargs arguments in state S, keeping nres results; on error copies the message
bool Script_PCallR(lua_State *S, int nargs, int nres, char *err, int errSize);
bool Script_PCall(lua_State *S, int nargs, char *err, int errSize);
// Runs a file in state S into a fresh environment table; returns its registry ref, or LUA_NOREF with err set
int Script_RunFileIn(lua_State *S, const char *path, char *err, int errSize);
// The API of a state: build = the build state (nodes are read-only, a mesh type, no scene/input/time
// and no functions added with Script_AddFunction, which may expect a running game)
void Script_OpenApi(lua_State *S, bool build);
void Script_SetFuncs(lua_State *S, const char *table, const luaL_Reg *fns);   // adds fns to global table (made if missing)

extern int scriptHookOwner;         // the node whose hook is running (a new task belongs to it), -1 if none
bool Script_InstanceAlive(int id);  // the node's script runs (started, not stopped by an error)
int Script_InstanceFile(int id);    // its script file's index, -1 if none

// script_tasks.c
void Script_OpenTaskApi(lua_State *S);              // tasks, timers, tweens, ease; the time scale functions
void Script_TasksUpdate(lua_State *S, float dt, float realDt);  // resume the tasks whose wait is over
void Script_TasksEnd(void);                         // the session state closes
void Time_Reset(void);                              // every scale back to 1, game time 0
float Time_Advance(float realDt);                   // once per update: the session's game dt

// script_api.c
Color Script_ToColor(lua_State *S, int idx);
float Script_CheckPositive(lua_State *S, int idx, const char *what);   // a number > 0, or a Lua error naming what
// A layers mask: a number (the mask itself), a layer name or names ("enemy player"), or a list of
// names and layer numbers ({ "enemy", 3 }); a Lua error for an unknown name
unsigned Script_CheckLayers(lua_State *S, int idx);
// A query's options table at idx (may be absent): layers (as above), ignore (a node), rotation (vec3)
void Script_QueryOpts(lua_State *S, int idx, unsigned *layers, int *ignore, Vector3 *rotation);
void Script_OpenNodeApi(lua_State *S, bool build);  // vec3, color, the node type, log/print/warn, hash, noise, fbm
void Script_OpenSceneApi(lua_State *S);             // scene, collision

// script_api_game.c
extern bool scriptInputOn;          // the host passes input to Script_Update: input functions read the devices
extern bool scriptHudOn;            // on_hud hooks are running: hud functions may draw
extern Rectangle scriptHudView;     // the view of the last Script_DrawHud: mouse positions are relative to it
extern double scriptStartTime;      // GetTime() when the session began (time.now)
void Script_OpenGameApi(lua_State *S);              // input, physics, audio, time, hud

// script_build.c
void Script_OpenMeshApi(lua_State *S);              // the mesh type of build scripts
int Script_NodeDataProps(void *data, PropDesc *out, int max);   // the Script component's params

#endif
