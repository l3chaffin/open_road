// Engine public API: math helpers, mesh building, renderer, scene objects and the game-module interface.
// Nothing in src/engine may include game or editor headers.
#ifndef ENGINE_H
#define ENGINE_H

#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>

// Data files live in game_files/, relative to the folder holding the executables
#define DATA_DIR        "game_files"
#define SHOT_DIR        DATA_DIR "/screenshots"

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
static inline float Hash2(int x, int y)
{
    unsigned int h = (unsigned int)x*374761393u + (unsigned int)y*668265263u;
    h = (h ^ (h >> 13))*1274126177u;
    return (float)((h ^ (h >> 16)) & 0xffffff)/16777215.0f;
}
static inline float SmoothStep01(float e0, float e1, float x)
{
    float t = Clamp((x - e0)/(e1 - e0), 0.0f, 1.0f);
    return t*t*(3.0f - 2.0f*t);
}
static inline Color LerpColor(Color a, Color b, float t)
{
    t = Clamp(t, 0.0f, 1.0f);
    return (Color){ (unsigned char)(a.r + (b.r - a.r)*t), (unsigned char)(a.g + (b.g - a.g)*t),
                    (unsigned char)(a.b + (b.b - a.b)*t), (unsigned char)(a.a + (b.a - a.a)*t) };
}
static inline float RandF(float a, float b) { return a + (b - a)*((float)rand()/(float)RAND_MAX); }

// Mouse movement in physical pixels. With FLAG_WINDOW_HIGHDPI raylib reports scaled units,
// which would make camera look slower on high-DPI displays.
static inline Vector2 MouseLookDelta(void)
{
    Vector2 d = GetMouseDelta(), s = GetWindowScaleDPI();
    return (Vector2){ d.x*s.x, d.y*s.y };
}

static inline float AngleWrap(float a)
{
    while (a > PI) a -= 2*PI;
    while (a < -PI) a += 2*PI;
    return a;
}
static inline Matrix TRS(Vector3 t, Vector3 eulerXYZ, Vector3 s)
{
    Matrix m = MatrixMultiply(MatrixScale(s.x, s.y, s.z), MatrixRotateXYZ(eulerXYZ));
    return MatrixMultiply(m, MatrixTranslate(t.x, t.y, t.z));
}
// Rotation in YXZ order (degrees): applied Z, then X, then Y
static inline Matrix RotYXZ(Vector3 deg)
{
    return MatrixMultiply(MatrixMultiply(MatrixRotateZ(deg.z*DEG2RAD), MatrixRotateX(deg.x*DEG2RAD)), MatrixRotateY(deg.y*DEG2RAD));
}
// Inverse of RotYXZ for a pure rotation matrix
static inline Vector3 EulerYXZFromMatrix(Matrix m)
{
    Vector3 e;
    float sx = -m.m9;
    if (sx > 0.9999f || sx < -0.9999f)
    {
        e.x = (sx > 0 ? PI/2 : -PI/2);
        e.y = atan2f(-m.m2, m.m0);
        e.z = 0;
    }
    else
    {
        e.x = asinf(sx);
        e.y = atan2f(m.m8, m.m10);
        e.z = atan2f(m.m1, m.m5);
    }
    return (Vector3){ e.x*RAD2DEG, e.y*RAD2DEG, e.z*RAD2DEG };
}

// Deterministic per-object random numbers
typedef struct Rng { unsigned int s; } Rng;
static inline float RngF(Rng *r, float a, float b)
{
    r->s = r->s*1664525u + 1013904223u;
    return a + (b - a)*((float)(r->s >> 8)/16777216.0f);
}
static inline int RngI(Rng *r, int n) { int v = (int)RngF(r, 0, (float)n); return v >= n ? n - 1 : v; }

// ----------------------------------------------------------------------------
// Mesh builder (render.c)
// ----------------------------------------------------------------------------
typedef struct MeshBuilder {
    float *pos, *nrm, *uv;
    unsigned char *col;
    int count, cap;
} MeshBuilder;

void MB_Init(MeshBuilder *b);
void MB_Free(MeshBuilder *b);
void MB_Vertex(MeshBuilder *b, Vector3 p, Vector3 n, Color c);
void MB_Tri(MeshBuilder *b, Vector3 a, Vector3 bb, Vector3 c, Vector3 na, Vector3 nb, Vector3 nc, Color ca, Color cb, Color cc);
void MB_Append(MeshBuilder *b, Mesh src, Matrix xf, Color c);
void MB_AppendBuilder(MeshBuilder *b, const MeshBuilder *src, Matrix xf);
Mesh MB_Build(MeshBuilder *b);      // uploads, builder becomes empty

typedef struct Prims {
    Mesh cube, sphere, sphereLo, cyl, cylHi, cone, cone4, torus, sphereTiny, cylTiny;
} Prims;
extern Prims prim;

Mesh GenCapsule(float radius, float length, int slices, int rings);
Mesh GenBoxMesh(void);
Mesh GenSphereMesh(int rings, int slices);
Mesh GenCylMesh(int slices, bool caps);
Mesh GenConeMesh(int slices);
Mesh GenTorusMesh(float major, float minor, int seg, int sides);

// ----------------------------------------------------------------------------
// Renderer (render.c)
// ----------------------------------------------------------------------------
#define MAX_LIGHTS 12
typedef struct PointLight {
    Vector3 pos;
    Vector3 color;      // already scaled by intensity
    Vector3 dir;        // spot direction (normalized)
    float cosCone;      // < -1.5 means omni light
    float range;
} PointLight;

typedef struct Env {
    Vector3 sunDir;         // direction light travels (from sun to ground)
    Vector3 toSun;          // true sun direction (for the sun disc)
    Vector3 sunColor;
    Vector3 ambSky, ambGround;
    Vector3 skyTop, skyHorizon;
    Vector3 fogColor;
    float fogDensity;
    float night;            // 0 = day, 1 = full night
    float time;
    PointLight lights[MAX_LIGHTS];
    int lightCount;
} Env;

void Render_Init(void);
void Render_Shutdown(void);
void Render_SetViewport(Rectangle r);     // 3D main pass renders into this screen rectangle
void Render_ClearViewport(void);
void Window_FitToMonitor(void);          // shrink a high-DPI window that would not fit the monitor
void Render_ShadowBegin(Vector3 center, Vector3 sunDir);
void Render_ShadowEnd(void);
bool Render_InShadowPass(void);
void Render_MainBegin(Camera3D cam, const Env *env);
void Render_MainEnd(void);
void SetMat(float spec, float shine, float refl, Vector3 emissive);
void SetMatDefault(void);
void SetWater(bool on);
void SetFogScale(float s);
void DrawPart(Mesh m, Matrix xf, Color c);

// ----------------------------------------------------------------------------
// Scene objects (scene.c)
//
// Every object (node) has the engine fields below and a list of components.
// A component is a block of game data of any size with its own properties and hooks
// (geometry, ground snapping, shadows). The game registers component types with
// Comp_Register and classes with Scene_RegisterClass. A class is a template: it names
// the components each new object of that class starts with. The engine defines the
// basic node classes Node, Node3D, Model, Shape and Light (with their components); game
// objects are built from these as prefabs, with game components added where needed.
// ----------------------------------------------------------------------------
#define MAX_OBJECTS          8192
#define MAX_CLASSES          64
#define MAX_COMPONENT_TYPES  64
#define MAX_COMPONENTS       8      // per object
#define OBJ_NAME             48

enum { CLS_NODE, CLS_NODE3D, CLS_MODEL, CLS_SHAPE, CLS_LIGHT, CLS_PROC_MESH, CLS_ENGINE_COUNT };   // game classes are numbered from CLS_ENGINE_COUNT
enum { COMP_MODEL, COMP_SCRIPT, COMP_SHAPE, COMP_LIGHT, COMP_PROC_MESH, COMP_COLLIDER, COMP_ENGINE_COUNT };       // game components are numbered from COMP_ENGINE_COUNT

typedef struct Component {
    int type;                   // component type id from Comp_Register
    void *data;                 // ComponentInfo.size bytes, owned by the object
} Component;

// An Object owns its component data. Copying the struct with = or memcpy shares that
// data; use Obj_CopyInto for an independent copy and Obj_Release to free one.
typedef struct Object {
    int id, cls, parent;        // slot index, class id, parent id (-1 = root)
    float order;                // sort key among siblings (scene-tree order)
    bool alive;                 // false = deleted slot
    char name[OBJ_NAME];
    // Node3D
    bool visible;
    Vector3 pos, rot, scale;    // local transform; rot is in degrees
    // Prefabs (prefab.c)
    char prefab[OBJ_NAME];      // instance root: the .prefab file it was made from; "" otherwise
    bool prefabPart;            // made by the instance above it (comes from the prefab file, not saved as a node)
    int prefabSrc;              // instance root and parts: index of the matching node in the prefab
    // Components, in the order they were added
    int compCount;
    Component comps[MAX_COMPONENTS];
} Object;

// PT_FILE is a char[OBJ_NAME] path relative to DATA_DIR; its enumNames list the accepted
// extensions (e.g. ".glb"), and the editor offers the matching files under DATA_DIR
typedef enum { PT_FLOAT, PT_INT, PT_BOOL, PT_VEC3, PT_COLOR, PT_ENUM, PT_STRING, PT_FILE } PropType;

typedef struct PropDesc {
    const char *key;            // serialization key
    const char *label;          // inspector label
    PropType type;
    int offset;                 // byte offset into the component data (class props: into Object)
    float min, max, step;
    const char *const *enumNames;   // PT_ENUM: choices; PT_FILE: accepted extensions
    int enumCount;
    int flags;                  // PROP_RUNTIME...
} PropDesc;

// A runtime property is state that changes while the game plays (a speed, a steering angle).
// Scripts read and write it like any property, but it is not saved and the Inspector hides it.
#define PROP_RUNTIME 1
// A per-data property (ComponentInfo.dataProps), such as a build script's parameter. Its key and
// offset can differ between two copies of the same component, so compare them by key.
#define PROP_PARAM   2
#define MAX_PROPS    48     // most properties one component can have (fixed and per-data together)

// Property for field f of component data struct T. PT_STRING fields are char[OBJ_NAME].
#define PROP_OFFSET(T, f) (int)offsetof(T, f)

// Glowing part of an object's geometry (drawn separately with an emissive material)
#define MAX_GLOW 6
typedef struct GlowPart {
    Matrix local;
    Color color;
    Vector3 emissive;           // emissive at full glow; scaled by the glow level passed to Scene_Draw
    float spec, shine, refl;
    Mesh mesh;                  // shared mesh (prim.cube for Geo_AddGlow); not owned
} GlowPart;

typedef struct ObjGeometry {
    MeshBuilder mesh;           // local space, batched with other static objects
    GlowPart glow[MAX_GLOW];
    int glowCount;
} ObjGeometry;

void Geo_AddGlow(ObjGeometry *g, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl);   // a cube
void Geo_AddGlowMesh(ObjGeometry *g, Mesh mesh, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl);

// A component type. All hooks are optional (NULL).
typedef struct ComponentInfo {
    const char *name;           // unique; used in scene files and the editor
    const char *desc;
    int size;                   // sizeof the data struct
    const PropDesc *props;      // offsets into the data struct (PROP_OFFSET)
    int propCount;
    bool addable;               // can be added to any node from the editor's Add Component menu
    void (*defaults)(void *data);                       // data starts zeroed
    // Static geometry in the object's local space. Every component of an object adds to the same geometry.
    void (*build)(const Object *o, const void *data, ObjGeometry *g);
    bool (*snapsToGround)(const void *data);            // the object snaps if any component says so
    bool (*castsShadow)(const void *data);              // the object casts no shadow if any component says no
    void (*describe)(const Object *o, const void *data, char *buf, int size);   // read-only inspector lines
    // For geometry that also depends on something outside the data, such as a file: return a number
    // that changes when that thing changes, and the geometry is rebuilt.
    int (*buildVersion)(const void *data);
    // Drawn every frame by Scene_Draw (also in the shadow pass), for things that move or animate
    // and so cannot be batched. world is the node's world transform.
    void (*draw)(const Object *o, const void *data, Matrix world);
    // Select the node with this fixed local box (for nodes drawn by a draw hook, which have no geometry to pick)
    bool usePickBox;
    BoundingBox pickBox;
    const char *icon;           // editor icon for a node of a plain class (Node, Node3D) with this component; NULL: none
    // Properties that depend on the data itself, listed after props (the ProceduralMesh component's
    // script parameters). Fills out with up to max descriptors with the PROP_PARAM flag and returns
    // how many. It may bring data up to date first (e.g. add a parameter the script now declares).
    int (*dataProps)(void *data, PropDesc *out, int max);
} ComponentInfo;

int Comp_Register(const ComponentInfo *ci);      // returns the type id (0, 1, 2...); ci must stay valid
const ComponentInfo *Comp_Info(int type);        // NULL if unknown
int Comp_TypeCount(void);
int Comp_ByName(const char *name);               // -1 if unknown
// Every property of a component: its props, then its dataProps for this data. Returns how many (at most max).
int Comp_Props(int type, void *data, PropDesc *out, int max);

void *Obj_Comp(const Object *o, int type);       // the object's data for this type, or NULL
void *Obj_AddComp(Object *o, int type);          // adds with defaults (returns the existing data if present); NULL if full
bool Obj_RemoveComp(Object *o, int type);        // false if missing or required by the object's class
bool Obj_CompRequired(const Object *o, int type);    // the object's class (or a base class) lists this type
void Obj_CopyInto(Object *dst, const Object *src);   // deep copy; dst's own component data is freed first
void Obj_Release(Object *o);                     // frees the component data (the object keeps its other fields)
void Obj_Init(Object *o, int cls);               // an off-scene object of class cls with its defaults (free with Obj_Release)
bool Obj_Equal(const Object *a, const Object *b);    // engine fields and component data are identical
// Address of the property named key (class props first, then components), or NULL; *out gets its PropDesc.
// For a per-data property (PROP_PARAM), *out stays valid only until the next call.
void *Obj_FindProp(const Object *o, const char *key, const PropDesc **out);

// Typed access to a component: OBJ_COMP(o, COMP_TREE, TreeData)->height
#define OBJ_COMP(o, type, T) ((T *)Obj_Comp((o), (type)))

typedef struct ClassInfo {
    const char *name;
    const char *label;          // short name for create buttons (NULL: use name)
    const char *icon;           // editor icon name (NULL: inherit from the parent class)
    int parent;                 // parent class id, -1 for the root class
    const PropDesc *props;      // fields of Object itself (engine classes); game data belongs in components
    int propCount;
    const int *components;      // component types every new object gets (base classes' first); not removable
    int componentCount;
    bool creatable;             // can be added from the editor
    bool singleton;             // only one per scene, cannot be deleted
    bool hasTransform;
    const char *desc;
    bool usePickBox;            // select with a fixed box (objects the game draws itself); see also ComponentInfo.pickBox
    BoundingBox pickBox;
    // Optional. Runs for every class in the chain, base class first, after the components were added
    // with their own defaults. Use it to give this class different component values.
    void (*defaults)(Object *o);
    // Optional, not inherited: read-only lines shown in this class's inspector section
    void (*describe)(const Object *o, char *buf, int size);
} ClassInfo;

int Scene_RegisterClass(const ClassInfo *ci);    // returns the class id; ci must stay valid
const ClassInfo *Scene_Class(int cls);
int Scene_ClassCount(void);
int Scene_ClassByName(const char *name);         // -1 if unknown
const char *Scene_ClassIcon(int cls);            // resolved through the parent chain
const char *Scene_NodeIcon(int id);              // the first component icon of a Node/Node3D, else its class icon
bool Scene_IsA(int cls, int base);
bool Scene_ClassHasComp(int cls, int type);      // cls or a base class lists the component type

void Scene_SetGroundFunc(float (*height)(float x, float z));   // used for ground snapping
float Scene_GroundHeight(float x, float z);
void Scene_SetExtent(float half);                // world spans [-half, half] on X and Z (batching grid)
float Scene_Extent(void);
void Scene_SetSyncCallback(void (*fn)(void));    // runs at the end of Scene_Sync

int Scene_Capacity(void);                        // number of id slots in use
Object *Scene_Get(int id);                       // NULL if dead / invalid
Object *Scene_Slot(int id);                      // raw slot (may be dead)
int Scene_Create(int cls, int parent);           // new object with its class's components and defaults
void Scene_SetSlot(int id, const Object *o);     // deep copy into slot id (used by undo/redo)
int Scene_Root(void);
int Scene_FindClass(int cls);
int Scene_FindComp(int type);                    // first live object with this component, or -1
int Scene_Children(int id, int *out, int max);   // sorted by order
bool Scene_IsAncestor(int ancestor, int id);
void Scene_Clear(void);
bool Scene_Save(const char *path);               // prefab.c: instances are saved as their prefab path plus overrides
bool Scene_Load(const char *path);               // replaces the scene; ids are renumbered 0..n-1 in file order
void Scene_Sync(void);                           // recompute transforms, rebuild changed geometry
Matrix Scene_World(int id);
Vector3 Scene_WorldPos(int id);
void Scene_SetWorldPos(int id, Vector3 p);       // sets the local position so the world position becomes p (snapping included)
bool Scene_EffectiveVisible(int id);
bool Scene_SnapsToGround(int id);
BoundingBox Scene_LocalBounds(int id);
BoundingBox Scene_SubtreeBounds(int id);         // id and its visible descendants, in id's local space (a prefab instance as a whole)
bool Scene_HasGeometry(int id);
void Scene_Draw(Vector3 camPos, float glow);     // glow 0..1 scales emissive parts
bool Scene_RayPick(Ray r, int *idOut, float *distOut);
int Scene_ChunkRebuilds(void);
int Scene_VertexCount(void);
void Scene_UniqueName(int id);

// ----------------------------------------------------------------------------
// Prefabs (prefab.c): a node and its children saved as a .prefab file (scene format) and placed
// as instances. An instance root stores the file's path; its children ("parts") come from the
// file and are not saved as nodes. The scene saves only what differs from the prefab (the
// overrides), so editing the prefab file updates every instance that did not change that value.
// ----------------------------------------------------------------------------
#define MAX_PREFABS 64
extern const char *const Prefab_Extensions[1];      // ".prefab"

int Prefab_Instantiate(const char *path, int parent);   // new instance under parent; returns its root id, or -1
bool Prefab_Save(int id, const char *path);      // write id and its subtree as a prefab file (path relative to DATA_DIR)
bool Prefab_MakeInstance(int id, const char *path);     // Prefab_Save, then id becomes an instance of the file (its children become parts)
int Prefab_InstanceRoot(int id);                 // the instance root id belongs to (itself for a root), or -1
bool Prefab_IsOverridden(int id, int compType, const PropDesc *p);   // compType -1: a class property
int Prefab_OverrideCount(int root);              // values of the instance that differ from the prefab
void Prefab_Revert(int root);                    // drop every override except the root's name and transform
bool Prefab_Apply(int root);                     // write the instance into its prefab file; every instance updates
void Prefab_Unpack(int root);                    // the instance becomes plain nodes
int Prefab_ReloadAll(void);                      // reread every prefab file and update all instances (keeping overrides); returns how many
int Prefab_PollChanges(void);                    // Prefab_ReloadAll if a prefab file changed on disk (checks once per second); returns how many
bool Prefab_Loaded(const char *path);            // the file could be read

// ----------------------------------------------------------------------------
// Resources (resource.c): model files loaded once and shared by every node that uses them
//
// Paths are relative to DATA_DIR, e.g. "models/windmill.glb". glTF (.gltf, .glb) and OBJ are
// imported as one static mesh in local space. Material colors, vertex colors and texture
// colors (sampled once per vertex) are baked into vertex colors; the renderer uses no textures.
// ----------------------------------------------------------------------------
#define MAX_MODEL_RES 256

typedef struct ModelRes {
    char path[OBJ_NAME];        // as requested, relative to DATA_DIR
    bool ok;                    // false: missing or unreadable file (mesh is a placeholder box)
    MeshBuilder mesh;           // all meshes and nodes of the file, flattened, local space
    BoundingBox bounds;
    int meshCount, triangleCount;
    int version;                // goes up each time the file is reloaded
    long modTime;
} ModelRes;

const ModelRes *Res_Model(const char *path);     // loads on first use; never NULL
int Res_PollChanges(void);                       // reload files changed on disk (checks once per second); returns how many
int Res_ModelCount(void);
const ModelRes *Res_ModelAt(int i);
void Res_Clear(void);                            // free every cached model
// Files under DATA_DIR with one of the extensions (".glb"...), as paths relative to DATA_DIR, sorted; returns the count
int Res_ListFiles(const char *const *exts, int extCount, char out[][OBJ_NAME], int max);
extern const char *const Res_ModelExtensions[3];    // ".glb", ".gltf", ".obj"

// The engine's Model component (COMP_MODEL) and class (CLS_MODEL): a node that shows a model file
typedef struct ModelData {
    char path[OBJ_NAME];        // relative to DATA_DIR
    Color tint;                 // multiplies the model's colors
    bool snap, castShadow;
} ModelData;
#define MODEL_DATA(o) OBJ_COMP(o, COMP_MODEL, ModelData)

// ----------------------------------------------------------------------------
// Basic nodes (nodes.c): the Shape and Light components and classes, the building blocks of prefabs
// ----------------------------------------------------------------------------
// Shape: a primitive mesh of the given size, centered on the node. Shapes are batched like other
// static geometry, unless they glow: a glowing shape is drawn on its own with an emissive
// material, glow_color*glow at full glow (the glow level passed to Scene_Draw, e.g. at night).
typedef enum {
    SHAPE_BOX, SHAPE_SPHERE, SHAPE_LOW_SPHERE, SHAPE_CYLINDER, SHAPE_CONE, SHAPE_PYRAMID, SHAPE_KIND_COUNT,
    // Only for Shape_Mesh and build scripts: very low-poly meshes for small details (flower heads, stems)
    SHAPE_TINY_SPHERE = SHAPE_KIND_COUNT, SHAPE_TINY_CYLINDER, SHAPE_MESH_KIND_COUNT
} ShapeKind;
// The shared primitive mesh for kind, and in *xf the transform that makes it size s, centered on the origin
Mesh Shape_Mesh(int kind, Vector3 s, Matrix *xf);
typedef struct ShapeData {
    int kind;                   // ShapeKind
    Vector3 size;               // full extents in meters
    Color color;
    Color glowColor;
    float glow;                 // 0: no glow
    bool castShadow;
} ShapeData;
#define SHAPE_DATA(o) OBJ_COMP(o, COMP_SHAPE, ShapeData)

// Light: a point light at the node, or a spot light shining along the node's local -Y.
// Hosts add the scene's lights to an Env with Scene_AddLights.
typedef struct LightData {
    Color color;
    float intensity, range;
    float spotAngle;            // half-angle of the cone in degrees; 0 = shines in every direction
    bool nightOnly;             // scaled by the night factor passed to Scene_AddLights
} LightData;
#define LIGHT_DATA(o) OBJ_COMP(o, COMP_LIGHT, LightData)

// Adds the visible Light nodes nearest to center to env, until env has MAX_LIGHTS lights or none
// are left within maxDist. night (0..1) scales lights marked night_only. Returns how many were added.
int Scene_AddLights(Env *env, Vector3 center, float night, float maxDist);

// ----------------------------------------------------------------------------
// Collision (collision.c): the Collider component and queries against it
//
// A Collider is a box, sphere or upright cylinder attached to a node. It moves, turns and scales
// with the node. Scene_Sync gathers the colliders of visible nodes; the queries below test
// against what the last Scene_Sync gathered. The ground (Scene_GroundHeight) is not a collider.
// layers: a bit mask of the layers to test (bit n = layer n); 0 tests every layer.
// ignore: a node skipped together with everything below it (a mover's own collider); -1: none.
// ----------------------------------------------------------------------------
typedef enum { COLLIDER_BOX, COLLIDER_SPHERE, COLLIDER_CYLINDER, COLLIDER_KIND_COUNT } ColliderKind;
typedef struct ColliderData {
    int kind;                   // ColliderKind
    Vector3 center;             // offset from the node, in its local space
    // Box: full extents. Sphere: diameter size.x. Cylinder (along the node's local Y axis):
    // diameter size.x, height size.y. The node's scale applies (a sphere uses its largest axis).
    Vector3 size;
    int layer;                  // 0..31
    bool trigger;               // does not block: only found by Collision_OverlapSphere
    bool enabled;
} ColliderData;
#define COLLIDER_DATA(o) OBJ_COMP(o, COMP_COLLIDER, ColliderData)

typedef struct CollisionHit {
    int id;                     // the node the collider belongs to
    Vector3 point, normal;      // world space; normal points out of the collider
    float distance;             // along the ray
} CollisionHit;

// The first solid collider hit by the ray within maxDist (ray.direction need not be normalized).
// Colliders the ray starts inside are not hit.
bool Collision_Raycast(Ray ray, float maxDist, unsigned layers, int ignore, CollisionHit *hit);
// Nodes whose colliders touch the sphere, triggers included; returns how many (up to max in out)
int Collision_OverlapSphere(Vector3 center, float radius, unsigned layers, int ignore, int *out, int max);
// The sphere moved out of every solid collider it overlaps. *hit (may be NULL) says whether it was
// moved, *normal (may be NULL) the direction it was moved in (0 if it was not).
Vector3 Collision_PushSphere(Vector3 center, float radius, unsigned layers, int ignore, bool *hit, Vector3 *normal);
// The same for an upright capsule standing at feet (its lowest point), for characters. A normal
// with y above about 0.7 means it stands on something.
Vector3 Collision_PushCapsule(Vector3 feet, float radius, float height, unsigned layers, int ignore, bool *hit, Vector3 *normal);
int Collision_ColliderCount(void);           // colliders gathered by the last Scene_Sync (enabled, visible)
// The node's collider as line segments in world space, for drawing it: pairs of points in out
// (up to max points). Returns the number of points, 0 if the node has no collider.
int Collision_Wireframe(int id, Vector3 *out, int max);
// Sets the node's collider to enclose the node's geometry and its children's (Scene_SubtreeBounds).
// False if the node has no collider or nothing to enclose.
bool Collision_FitToGeometry(int id);

// ----------------------------------------------------------------------------
// Scripting (script.c): Lua 5.5 scripts attached to nodes with the Script component
//
// A play session (Script_Begin .. Script_End) has its own Lua state. Each node with a Script
// component gets a self table and the functions its file defines are called on it:
// on_start(self), on_update(self, dt), on_stop(self), on_reload(self). The Lua API (scene,
// node, vec3, color, input, time, log) is described in docs/scripting.html.
// The host calls Script_Begin when play starts, Script_Update every frame, then Scene_Sync.
// ----------------------------------------------------------------------------
struct lua_State;                                   // from lua.h
typedef int (*ScriptFn)(struct lua_State *L);       // a lua_CFunction

typedef struct ScriptData {
    char path[OBJ_NAME];        // .lua file relative to DATA_DIR, e.g. "scripts/spin.lua"
} ScriptData;
#define SCRIPT_DATA(o) OBJ_COMP(o, COMP_SCRIPT, ScriptData)
extern const char *const Script_Extensions[1];      // ".lua"

void Script_Begin(void);                     // start a session (ends a running one first)
void Script_Update(float dt, bool input);    // start new scripts, call on_update, reload changed files; input = keys reach scripts
void Script_End(void);                       // call on_stop, close the Lua state
bool Script_Running(void);
int Script_InstanceCount(void);              // scripted nodes in the running session
// Add a C function to a Lua table (created if needed) in every session, e.g. ("game", "player_position", fn).
// Call at startup, before Script_Begin. Up to 64 functions.
void Script_AddFunction(const char *table, const char *name, ScriptFn fn);
void Script_SetLogFunc(void (*fn)(int level, const char *text));   // LOG_INFO, LOG_WARNING or LOG_ERROR; default TraceLog
const char *Script_LastError(float *secondsAgo);    // the latest script error, "" if none this session
bool Script_NewFile(const char *path);       // write a starter script; false if the file exists or cannot be written
bool Script_NewBuildFile(const char *path);  // write a starter build script (for ProceduralMesh)

// The ProceduralMesh component (COMP_PROC_MESH) and class (CLS_PROC_MESH): geometry made by the
// build(node, mesh) function of a Lua file, in the editor and in the game. The file's `params`
// table declares parameters; they are stored here, edited in the Inspector, saved like other
// properties and read in Lua as node.<name>. See docs/procedural.html.
#define PROC_MAX_PARAMS 8
#define PROC_PARAM_KEY  20
typedef struct ProcParam {
    char key[PROC_PARAM_KEY];
    int type;                   // PT_FLOAT, PT_INT, PT_BOOL, PT_VEC3 or PT_COLOR
    union { float f; int i; bool b; Vector3 v; Color c; } value;
} ProcParam;
typedef struct ProcMeshData {
    char path[OBJ_NAME];        // .lua file relative to DATA_DIR, e.g. "scripts/rock.lua"
    bool castShadow;
    int paramCount;
    ProcParam params[PROC_MAX_PARAMS];   // in the order the file declares them
} ProcMeshData;
#define PROC_MESH_DATA(o) OBJ_COMP(o, COMP_PROC_MESH, ProcMeshData)
extern const char *const ProcMesh_Extensions[1];    // ".lua" (the editor offers a build template for these)

// For ScriptFn functions: Lua values the engine uses
void Script_PushVec3(struct lua_State *L, Vector3 v);
Vector3 Script_ToVec3(struct lua_State *L, int idx);     // a vec3 or a table with x, y, z; raises a Lua error otherwise
void Script_PushNode(struct lua_State *L, int id);       // nil if id is not a live node
int Script_ToNode(struct lua_State *L, int idx);         // the node's id; raises a Lua error if it is not a live node

// ----------------------------------------------------------------------------
// Game module: what a game provides so the editor can host it (implemented by the game)
// ----------------------------------------------------------------------------
typedef struct GameModule {
    const char *name;                   // shown in window titles
    const char *exeName;                // standalone executable, launched by "Play in new window"
    const char *sceneFile;              // scene the editor opens and saves
    const char *focusClass;             // class or component name the editor camera starts on (NULL: scene root)
    void (*init)(void);                 // register classes and load world data (window already open)
    void (*shutdown)(void);
    void (*generateDefaultScene)(void);
    float (*defaultPreviewHour)(void);  // NULL if the game has no time of day
    void (*renderEditorView)(Camera3D cam, Rectangle view, float previewHour);
    // Play session inside the editor viewport
    void (*playBegin)(void);
    void (*playUpdate)(float dt, bool input);
    void (*playRender)(Rectangle view);
    bool (*playCursorLocked)(void);
    void (*playSetCursorLocked)(bool locked);
    void (*playEnd)(void);              // play stopped (may be NULL); the editor then restores the scene
} GameModule;

const GameModule *GameModule_Get(void);

#endif
