// Functions shared between engine files that are not part of the public API (engine.h).
#ifndef ENGINE_INTERNAL_H
#define ENGINE_INTERNAL_H
#include "engine.h"

// A transform that mirrors (negative determinant) turns counter-clockwise triangles clockwise:
// baking must reverse their order, drawing must cull the other faces
static inline bool Mat_Mirrors(Matrix m)
{
    return m.m0*(m.m5*m.m10 - m.m6*m.m9) - m.m4*(m.m1*m.m10 - m.m2*m.m9) + m.m8*(m.m1*m.m6 - m.m2*m.m5) < 0;
}

// render.c: mesh builder memory
void MB_Fit(MeshBuilder *b);            // frees the unused room (for builders kept around)
Mesh MB_BuildGpuOnly(MeshBuilder *b);   // like MB_Build, but keeps no CPU copy (vertices etc. are NULL)
// Appends only src's triangles of material mat (a batch of one material); returns how many triangles
int MB_AppendBuilderMat(MeshBuilder *b, const MeshBuilder *src, Matrix xf, int mat);
// The distinct materials of b's triangles, in first-use order (at most max); returns how many
int MB_Materials(const MeshBuilder *b, int *out, int max);
// A tangent (xyz, handedness w) through xf, for a vertex appended through it (mirror: Mat_Mirrors(xf))
Vector4 MB_TransformTangent(Vector4 t, Matrix xf, bool mirror);

// collision.c: the colliders of visible nodes, in world space (Scene_Sync)
void Collision_Gather(void);

// world.c
bool World_Update(void);        // Scene_Sync, after transforms: terrain and paths; true if the ground changed
void World_Clear(void);         // Scene_Clear: frees every cached terrain and path

// script.c: calls hook (e.g. "on_collision") on the script of node id with the other node (nil if
// other < 0) and, if point is given, point, normal and speed. Does nothing outside a play session or
// if the node has no running script.
void Script_CallContactHook(int id, const char *hook, int other, const Vector3 *point, const Vector3 *normal, float speed);
// script.c: calls hook (e.g. "on_animation_end") on the script of node id with one string argument
void Script_CallHookString(int id, const char *hook, const char *arg);

// script_build.c: Lua files with a params table, used by components other than ProceduralMesh
void Script_SyncParams(const char *path, ProcParam *params, int *count);
int Script_ParamProps(const char *path, const ProcParam *params, int count, size_t base, PropDesc *out, int max);
int Script_FileVersion(const char *path);           // changes each time the file is run again (it was saved)
bool Script_HasFunction(const char *path, const char *fn);
const char *Script_FileError(const char *path);     // the latest error running the file, "" if none
// Calls height(node, x, z) of the file for every point of an n x n grid starting at (x0, z0)
bool Script_EvalHeights(int id, const char *path, int n, float x0, float z0, float step, float *out);
// Calls ground_color(node, x, z, h, slope, path) of the file for every point of the grid
bool Script_EvalColors(int id, const char *path, int n, float x0, float z0, float step,
                       const float *h, const float *slope, const float *pathDist, Color *out);

// script.c: metatables of the Lua values the engine makes (registry names)
#define SCRIPT_NODE_MT  "engine.Node"
#define SCRIPT_VEC3_MT  "engine.Vec3"
#define SCRIPT_COLOR_MT "engine.Color"
struct lua_State *Script_State(void);              // the play session's Lua state, NULL outside a session
void Script_Log(int level, const char *text);      // to the script log (Script_SetLogFunc); errors also show on the HUD

// animation.c: adds the "anim" table to a play session's Lua state
void Anim_OpenLua(struct lua_State *S);

// particles.c: the "particles" table of a play session's Lua state; its textures (Render_Shutdown frees them)
void Particles_OpenLua(struct lua_State *S);
void Particles_FreeTextures(void);

// save.c: adds the "save" table to a play session's Lua state
void Save_OpenLua(struct lua_State *S);

// ui_draw.c
enum { UIVAR_NONE, UIVAR_NUM, UIVAR_BOOL, UIVAR_TEXT };
int UiVar_Type(const char *name);
void Ui_ApplyRequests(void);    // window changes asked for by UI values ($fullscreen), outside drawing

// script_api_ui.c: the play session's UI layouts (Script_Begin / Update / End)
void UiRun_OpenLua(struct lua_State *S);    // the "ui" table
void UiRun_Begin(void);                     // closes all, clears the values, opens the UICanvas layouts
void UiRun_Update(float dt, bool input);    // layout scripts' on_update; input: widgets may take input
void UiRun_End(void);

// script.c: calls on_ui(self, event, widget, layout) on every running node script
void Script_BroadcastUi(const char *event, const char *widget, const char *layout);

#endif
