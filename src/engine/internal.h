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

// A raylib Transform (a bone's local pose) as a matrix: scale, then rotation, then translation
static inline Matrix Transform_ToMatrix(Transform t)
{
    return MatrixMultiply(MatrixMultiply(MatrixScale(t.scale.x, t.scale.y, t.scale.z), QuaternionToMatrix(t.rotation)),
                          MatrixTranslate(t.translation.x, t.translation.y, t.translation.z));
}

// 64-bit FNV-1a hash of n bytes, continuing from hash (start with HASH_SEED). Used for cache keys:
// a cached mesh or texture is rebuilt when the key of what it was made from changes.
#define HASH_SEED 14695981039346656037ull
static inline unsigned long long Hash_Bytes(unsigned long long hash, const void *data, size_t n)
{
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < n; i++) { hash ^= bytes[i]; hash *= 1099511628211ull; }
    return hash;
}

// The property named key among n property descriptions, NULL if none
static inline const PropDesc *Props_Find(const PropDesc *props, int n, const char *key)
{
    for (int i = 0; i < n; i++) if (strcmp(props[i].key, key) == 0) return &props[i];
    return NULL;
}

// scene_text.c: a property's value from its text in a file ("1 2 3", "true", "\"path\"")
void Text_ReadProp(void *field, const PropDesc *p, const char *val);

// project.c: file paths
bool Path_IsAbsolute(const char *path);         // "/x", "\x" or a drive letter ("C:...")
// path made absolute (against the current folder), with '/' separators, no "." or ".." parts and
// no trailing '/' (except a drive's root, "C:/")
void Path_Normalize(const char *path, char *out, int size);

// render.c: mesh builder memory
void MB_Fit(MeshBuilder *b);            // frees the unused room (for builders kept around)
// Like MB_Build, but keeps no CPU copy (vertices etc. are NULL), and the GPU copy is smaller: normals and
// tangents packed in 4 bytes each, UVs left out if all 0 and colors if all white
Mesh MB_BuildGpuOnly(MeshBuilder *b);
bool MB_ReadBack(Mesh m, MeshBuilder *out);     // a GPU-only mesh's positions and normals, for checks (tests)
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
// the same with two string arguments (b may be NULL: one argument)
void Script_CallHookStrings(int id, const char *hook, const char *a, const char *b);
// script_build.c: the build state (build scripts, params) stays between sessions
void Script_CollectBuildGarbage(void);           // a full GC of it (Script_End)
size_t Script_BuildStateBytes(void);             // its size after a full GC, 0 without one
void Script_FreeBuildState(void);                // closes it; files run again in a new one when needed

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

// ragdoll.c: the "ragdoll" table of a play session's Lua state; the session's ragdolls (Script_Begin / Update / End)
void Ragdoll_OpenLua(struct lua_State *S);
void Ragdoll_Begin(void);
void Ragdoll_Update(float dt);
void Ragdoll_End(void);
// ragdoll.c: the legs of node id's skeleton, by the names a ragdoll uses (thigh / UpLeg..., then the
// chain below it). legL, legR: a thigh bone's name ("": found by name); hips likewise (the bone above
// both thighs; -1 if none). foot[s] is -1 for a leg that ends at its shin. False: no two legs.
bool Skel_Legs(int id, const char *legL, const char *legR, const char *hips, int *pelvis, int thigh[2], int shin[2], int foot[2]);

// animation.c: foot IK over an Animator's pose (foot_ik.c sets it each frame while a session plays).
// It runs after the clips and layers, before a ragdoll's driven pose: the pelvis bone moves, each
// leg bends so its ankle reaches its animated place plus offset, and each foot bone keeps its
// animated rotation turned from straight up to normal.
typedef struct AnimLegIK {
    int hip, knee, foot;        // bones; foot -1: the leg ends at end, a point that moves with the knee bone
    Vector3 end;                // foot < 0: the ankle in the knee bone's bind frame
    Vector3 offset;             // world space: how far the ankle moves from its animated place
    Vector3 normal;             // world space: the ground under the foot (zero: the foot is not turned)
} AnimLegIK;
typedef struct AnimFootIK {
    int pelvis;                 // bone moved by pelvisOffset with everything below it, -1: none
    Vector3 pelvisOffset;       // world space
    int legCount;               // 0..2
    AnimLegIK leg[2];
} AnimFootIK;
void Anim_SetFootIK(int id, const AnimFootIK *ik);  // NULL: off. Needs an Animator on a skinned model.
bool Anim_HasFootIK(int id);
// The point local (in bone's bind frame) of the pose before foot IK, in world space; false if no such bone
bool Anim_AnimatedPoint(int id, int bone, Vector3 local, Vector3 *world);

// foot_ik.c: the FootIK component's work in a play session (Script_Update / End)
void FootIK_Update(float dt);
void FootIK_End(void);

// particles.c: the "particles" table of a play session's Lua state; its textures (Render_Shutdown frees them)
void Particles_OpenLua(struct lua_State *S);
void Particles_FreeTextures(void);

// save.c: adds the "save" table to a play session's Lua state
void Save_OpenLua(struct lua_State *S);

// debug.c: the "draw" and "profiler" tables of a play session's Lua state
void DebugDraw_OpenLua(struct lua_State *S);

// render.c: light probe volumes for the lit shader (probes.c bakes and loads them)
typedef struct RenderProbe {
    unsigned int tex;           // Render_LoadTexture3D: dims[0] x dims[1] x (dims[2]*9), coefficient k in z slices k*dims[2]...
    Vector3 origin, step;       // world position of probe (0, 0, 0), and of the next probe along each axis
    int dims[3];
    float scale;                // multiplies the stored light (intensity, and the frame's pre-exposure)
    float bias;                 // meters the lookup moves along the surface normal
} RenderProbe;
unsigned int Render_LoadTexture3D(const float *rgb, int w, int h, int d);  // RGB floats in, RGB16F, linear filtering; 0 on failure
void Render_UnloadTexture3D(unsigned int id);
void Render_SetProbes(const RenderProbe *p, int n);    // used by the main passes from now on (n 0: none)
int Render_ProbeCount(void);
// Main passes into rt write linear light (no tone curve) over all of rt, ignoring Render_SetViewport
void Render_CaptureBegin(RenderTexture2D rt);
void Render_CaptureEnd(void);

// render.c: reflection probes for the lit shader (reflections.c bakes them and packs them into one
// atlas texture: a cell per probe, holding each roughness level as an octahedral map with a one-texel
// border, at Refl_Level[l] = { x, y, size without the border } inside the cell)
typedef struct RenderReflection {
    Vector2 cell;               // the probe's cell in the atlas, in pixels
    Vector3 boxMin, boxMax;     // where it applies
    Vector3 center;             // where it was captured (box projection)
    float blend;                // meters it fades in over
    float scale;                // intensity times the frame's pre-exposure
    bool boxProjection;
} RenderReflection;
extern const int Refl_Level[REFL_LEVELS][3];
// Used by the main passes from now on, smallest box first (n 0 or atlas 0: none)
void Render_SetReflections(unsigned int atlas, const RenderReflection *r, int n);
int Render_ReflectionCount(void);
// reflections.c: the "reflections" table of a play session's Lua state
void Reflections_OpenLua(struct lua_State *S);

// probes.c: the "probes" table of a play session's Lua state
void Probes_OpenLua(struct lua_State *S);
void Character_OpenLua(struct lua_State *S);    // character.c
void Camera_OpenLua(struct lua_State *S);       // camera.c
void Nav_OpenLua(struct lua_State *S);          // nav.c
void Seq_OpenLua(struct lua_State *S);          // sequence.c
// audio_mix.c: the bus mixer under audio.c (voice i of audio.c is mixer slot i)
void AudioMix_Init(void);                        // after the device opens: the mixed processor
void AudioMix_Shutdown(void);                    // before it closes
void AudioMix_Attach(int voice, AudioStream stream);
void AudioMix_Detach(int voice, AudioStream stream);
void AudioMix_SetVoice(int voice, int bus, float volume, float pan);
void AudioMix_Update(float dt);                  // bus volume fades
void AudioMix_OpenLua(struct lua_State *S);      // bus functions in the "audio" table

// ui_draw.c, ui_layout.c: a widget's text size in pixels (before UI scaling): its own, else the layout's, else 20
static inline float UiWidget_TextSize(const UiLayout *l, const UiWidget *w)
{
    return (float)(w->textSize > 0 ? w->textSize : (l->textSize > 0 ? l->textSize : 20));
}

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
