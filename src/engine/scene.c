// Scene: objects with a class hierarchy, properties, per-object geometry and chunked
// batching for fast rendering. Classes beyond Node/Node3D come from the game.
// Saving and loading are in prefab.c.
#include "internal.h"

// ----------------------------------------------------------------------------
// Class registry
// ----------------------------------------------------------------------------
static const PropDesc propsNode[] = {
    { "name", "Name", PT_STRING, (int)offsetof(Object, name), 0, 0, 0, NULL, 0, 0 }
};
static const PropDesc propsNode3D[] = {
    { "position", "Position", PT_VEC3, (int)offsetof(Object, pos), -1e6f, 1e6f, 0.1f, NULL, 0, 0 },
    { "rotation", "Rotation (deg)", PT_VEC3, (int)offsetof(Object, rot), -1e6f, 1e6f, 1.0f, NULL, 0, 0 },
    { "scale", "Scale", PT_VEC3, (int)offsetof(Object, scale), -1e6f, 1e6f, 0.01f, NULL, 0, 0 },
    { "visible", "Visible", PT_BOOL, (int)offsetof(Object, visible), 0, 0, 0, NULL, 0, 0 },
};

static const ClassInfo nodeClass = {
    .name = "Node", .icon = "node", .parent = -1, .props = propsNode, .propCount = 1, .creatable = true,
    .desc = "Base of every object. Has a name and can hold children."
};
static const ClassInfo node3dClass = {
    .name = "Node3D", .label = "Group", .icon = "node3d", .parent = CLS_NODE, .props = propsNode3D, .propCount = 4,
    .creatable = true, .hasTransform = true,
    .desc = "Object with a 3D transform. Children inherit its transform. Use it to group objects."
};

static const int modelClassComps[] = { COMP_MODEL };
static const ClassInfo modelClass = {
    .name = "Model", .icon = "model", .parent = CLS_NODE3D, .components = modelClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Shows a model file (glTF or OBJ). Drop a file on the viewport to import one."
};

static const int shapeClassComps[] = { COMP_SHAPE };
static const ClassInfo shapeClass = {
    .name = "Shape", .icon = "shape", .parent = CLS_NODE3D, .components = shapeClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A primitive mesh: box, sphere, cylinder, cone or pyramid. Combine shapes under a Group and save it as a prefab."
};

static const int lightClassComps[] = { COMP_LIGHT };
static const ClassInfo lightClass = {
    .name = "Light", .icon = "light", .parent = CLS_NODE3D, .components = lightClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A point light, or a spot light shining along the node's -Y axis."
};

static const int procClassComps[] = { COMP_PROC_MESH };
static const ClassInfo procClass = {
    .name = "ProceduralMesh", .label = "Procedural", .icon = "procedural", .parent = CLS_NODE3D,
    .components = procClassComps, .componentCount = 1, .creatable = true, .hasTransform = true,
    .desc = "A mesh made by a Lua build script, with parameters you set in the Inspector."
};

extern const ClassInfo Engine_TerrainClass, Engine_PathClass, Engine_EnvironmentClass, Engine_WaterClass;   // world.c
static const ClassInfo *classes[MAX_CLASSES] = { &nodeClass, &node3dClass, &modelClass, &shapeClass, &lightClass, &procClass,
                                                 &Engine_TerrainClass, &Engine_PathClass, &Engine_EnvironmentClass, &Engine_WaterClass };
static int classCount = CLS_ENGINE_COUNT;

int Scene_RegisterClass(const ClassInfo *ci)
{
    if (classCount >= MAX_CLASSES || !ci || ci->parent < 0 || ci->parent >= classCount) return -1;
    classes[classCount] = ci;
    return classCount++;
}

const ClassInfo *Scene_Class(int cls) { return (cls >= 0 && cls < classCount) ? classes[cls] : classes[CLS_NODE]; }
int Scene_ClassCount(void) { return classCount; }

int Scene_ClassByName(const char *n)
{
    for (int c = 0; c < classCount; c++) if (strcmp(classes[c]->name, n) == 0) return c;
    return -1;
}

bool Scene_IsA(int cls, int base)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (c == base) return true;
    return false;
}

const char *Scene_ClassIcon(int cls)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (classes[c]->icon) return classes[c]->icon;
    return "node";
}

bool Scene_ClassHasComp(int cls, int type)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent)
        for (int i = 0; i < classes[c]->componentCount; i++) if (classes[c]->components[i] == type) return true;
    return false;
}

static const ClassInfo *PickBoxClass(int cls)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (classes[c]->usePickBox) return classes[c];
    return NULL;
}

// The fixed pick box of the object's class or of one of its components (class first)
static bool PickBox(const Object *o, BoundingBox *out);

// ----------------------------------------------------------------------------
// Component registry and per-object components
// ----------------------------------------------------------------------------
extern const ComponentInfo Engine_ModelComponent;      // resource.c
extern const ComponentInfo Engine_ScriptComponent;     // script.c
extern const ComponentInfo Engine_ShapeComponent;      // nodes.c
extern const ComponentInfo Engine_LightComponent;      // nodes.c
extern const ComponentInfo Engine_ProcMeshComponent;   // script.c
extern const ComponentInfo Engine_ColliderComponent;   // collision.c
extern const ComponentInfo Engine_PropComponent;       // nodes.c
extern const ComponentInfo Engine_AudioComponent;      // audio.c
extern const ComponentInfo Engine_RigidBodyComponent;  // physics.c
extern const ComponentInfo Engine_TerrainComponent, Engine_PathComponent, Engine_EnvironmentComponent, Engine_WaterComponent;   // world.c
static const ComponentInfo *compTypes[MAX_COMPONENT_TYPES] = { &Engine_ModelComponent, &Engine_ScriptComponent, &Engine_ShapeComponent, &Engine_LightComponent, &Engine_ProcMeshComponent, &Engine_ColliderComponent, &Engine_PropComponent,
                                                                &Engine_TerrainComponent, &Engine_PathComponent, &Engine_EnvironmentComponent, &Engine_WaterComponent, &Engine_AudioComponent, &Engine_RigidBodyComponent };
static int compTypeCount = COMP_ENGINE_COUNT;

int Comp_Register(const ComponentInfo *ci)
{
    if (compTypeCount >= MAX_COMPONENT_TYPES || !ci || !ci->name) return -1;
    if (Comp_ByName(ci->name) >= 0) { TraceLog(LOG_WARNING, "SCENE: component '%s' registered twice", ci->name); return -1; }
    compTypes[compTypeCount] = ci;
    return compTypeCount++;
}

const ComponentInfo *Comp_Info(int type) { return (type >= 0 && type < compTypeCount) ? compTypes[type] : NULL; }
int Comp_TypeCount(void) { return compTypeCount; }

int Comp_ByName(const char *n)
{
    for (int t = 0; t < compTypeCount; t++) if (strcmp(compTypes[t]->name, n) == 0) return t;
    return -1;
}

int Comp_Props(int type, void *data, PropDesc *out, int max)
{
    const ComponentInfo *ci = Comp_Info(type);
    if (!ci) return 0;
    int n = 0;
    for (int i = 0; i < ci->propCount && n < max; i++) out[n++] = ci->props[i];
    if (ci->dataProps && data && n < max) n += ci->dataProps(data, out + n, max - n);
    return n;
}

const char *Scene_NodeIcon(int id)
{
    const Object *o = Scene_Get(id);
    if (!o) return "node";
    if (o->cls == CLS_NODE || o->cls == CLS_NODE3D)
        for (int i = 0; i < o->compCount; i++)
        {
            const ComponentInfo *ci = Comp_Info(o->comps[i].type);
            if (ci && ci->icon) return ci->icon;
        }
    return Scene_ClassIcon(o->cls);
}

static bool PickBox(const Object *o, BoundingBox *out)
{
    const ClassInfo *pb = PickBoxClass(o->cls);
    if (pb) { *out = pb->pickBox; return true; }
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->usePickBox) { *out = ci->pickBox; return true; }
    }
    return false;
}

static int CompIndex(const Object *o, int type)
{
    for (int i = 0; i < o->compCount; i++) if (o->comps[i].type == type) return i;
    return -1;
}

void *Obj_Comp(const Object *o, int type)
{
    if (!o) return NULL;
    int i = CompIndex(o, type);
    return i >= 0 ? o->comps[i].data : NULL;
}

static size_t CompSize(int type) { const ComponentInfo *ci = Comp_Info(type); return (ci && ci->size > 0) ? (size_t)ci->size : 1; }

void *Obj_AddComp(Object *o, int type)
{
    const ComponentInfo *ci = Comp_Info(type);
    if (!o || !ci) return NULL;
    void *have = Obj_Comp(o, type);
    if (have) return have;
    if (o->compCount >= MAX_COMPONENTS) { TraceLog(LOG_WARNING, "SCENE: '%s' already has %d components", o->name, MAX_COMPONENTS); return NULL; }
    void *data = calloc(1, CompSize(type));
    if (!data) return NULL;
    if (ci->defaults) ci->defaults(data);
    o->comps[o->compCount++] = (Component){ type, data };
    return data;
}

bool Obj_CompRequired(const Object *o, int type) { return o && Scene_ClassHasComp(o->cls, type); }

bool Obj_RemoveComp(Object *o, int type)
{
    int i = o ? CompIndex(o, type) : -1;
    if (i < 0 || Obj_CompRequired(o, type)) return false;
    free(o->comps[i].data);
    memmove(&o->comps[i], &o->comps[i + 1], sizeof(Component)*(o->compCount - i - 1));
    o->compCount--;
    o->comps[o->compCount] = (Component){ 0 };
    return true;
}

void Obj_Release(Object *o)
{
    for (int i = 0; i < o->compCount; i++) free(o->comps[i].data);
    o->compCount = 0;
    memset(o->comps, 0, sizeof(o->comps));
}

void Obj_CopyInto(Object *dst, const Object *src)
{
    if (dst == src) return;
    // Copy the data first: dst may share component data with src (after a plain struct copy)
    Object tmp;
    memcpy(&tmp, src, sizeof(Object));
    for (int i = 0; i < src->compCount; i++)
    {
        size_t n = CompSize(src->comps[i].type);
        tmp.comps[i].data = malloc(n);
        memcpy(tmp.comps[i].data, src->comps[i].data, n);
    }
    Obj_Release(dst);
    memcpy(dst, &tmp, sizeof(Object));
}

bool Obj_Equal(const Object *a, const Object *b)
{
    if (memcmp(a, b, offsetof(Object, compCount)) != 0 || a->compCount != b->compCount) return false;
    for (int i = 0; i < a->compCount; i++)
    {
        if (a->comps[i].type != b->comps[i].type) return false;
        if (memcmp(a->comps[i].data, b->comps[i].data, CompSize(a->comps[i].type)) != 0) return false;
    }
    return true;
}

static const PropDesc *FindIn(const PropDesc *props, int n, const char *key)
{
    for (int i = 0; i < n; i++) if (strcmp(props[i].key, key) == 0) return &props[i];
    return NULL;
}

void *Obj_FindProp(const Object *o, const char *key, const PropDesc **out)
{
    const PropDesc *p = NULL;
    for (int c = o->cls; c >= 0 && c < classCount; c = classes[c]->parent)
        if ((p = FindIn(classes[c]->props, classes[c]->propCount, key))) { if (out) *out = p; return (char *)o + p->offset; }
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (!ci) continue;
        if ((p = FindIn(ci->props, ci->propCount, key))) { if (out) *out = p; return (char *)o->comps[i].data + p->offset; }
        if (ci->dataProps)
        {
            static PropDesc found;          // per-data descriptors are made on demand: keep a copy
            PropDesc dp[MAX_PROPS];
            int n = ci->dataProps(o->comps[i].data, dp, MAX_PROPS);
            if ((p = FindIn(dp, n, key))) { found = *p; if (out) *out = &found; return (char *)o->comps[i].data + p->offset; }
        }
    }
    return NULL;
}

// Component hooks combined over all of an object's components
static bool ObjBuilds(const Object *o)
{
    for (int i = 0; i < o->compCount; i++) { const ComponentInfo *ci = Comp_Info(o->comps[i].type); if (ci && ci->build) return true; }
    return false;
}

// ----------------------------------------------------------------------------
// World settings supplied by the game
// ----------------------------------------------------------------------------
static float (*groundFunc)(float, float) = NULL;
static float worldHalf = 300.0f;
static void (*syncCallback)(void) = NULL;

void Scene_SetGroundFunc(float (*height)(float x, float z)) { groundFunc = height; }
float Scene_GroundHeight(float x, float z)
{
    if (groundFunc) return groundFunc(x, z);
    float h;
    return Terrain_HeightAt(x, z, &h) ? h : 0.0f;     // world.c
}
void Scene_SetExtent(float half) { worldHalf = fmaxf(half, 1.0f); }
float Scene_Extent(void) { return worldHalf; }
void Scene_SetSyncCallback(void (*fn)(void)) { syncCallback = fn; }

// ----------------------------------------------------------------------------
// Storage
// ----------------------------------------------------------------------------
typedef struct ObjCache {
    ObjGeometry geo;
    BoundingBox bounds;
    bool hasGeom, keyValid;
    unsigned long long key;     // hash of the class and all component data
    Matrix world;
    float snapAccum;
    int stamp;
    bool effVisible;
    int chunk;
    bool inChunk, chunkCast;
    Matrix chunkWorld;
    // Moving objects are drawn on their own, so a chunk is not rebuilt every frame
    Matrix lastWorld;
    bool worldSeen, movedLast;  // movedLast: it moved in the sync before
    int movedAt;                // frameStamp of the last sync that moved it (after moving in the one before too)
    bool dynamic, dynCast;
    Mesh dynMesh;               // uploaded copy of geo.mesh while dynamic
} ObjCache;

#define DYNAMIC_SYNCS 60        // an object that has not moved for this many syncs goes back into its chunk

static Object objs[MAX_OBJECTS];
static ObjCache cache[MAX_OBJECTS];
static int objCount = 0;
static float nextOrder = 1;
static int frameStamp = 1;

#define CH_N 12
typedef struct Chunk { Mesh cast, nocast; bool dirty; } Chunk;
static Chunk chunks[CH_N*CH_N];
static int chunkRebuilds = 0;

int Scene_Capacity(void) { return objCount; }
Object *Scene_Slot(int id) { return (id >= 0 && id < objCount) ? &objs[id] : NULL; }
Object *Scene_Get(int id) { return (id >= 0 && id < objCount && objs[id].alive) ? &objs[id] : NULL; }
int Scene_ChunkRebuilds(void) { return chunkRebuilds; }

static void ApplyClassDefaults(Object *o, int cls)
{
    if (cls < 0 || cls >= classCount) return;
    ApplyClassDefaults(o, classes[cls]->parent);
    if (classes[cls]->defaults) classes[cls]->defaults(o);
}

// Class components, base class first
static void AddClassComponents(Object *o, int cls)
{
    if (cls < 0 || cls >= classCount) return;
    AddClassComponents(o, classes[cls]->parent);
    for (int i = 0; i < classes[cls]->componentCount; i++) Obj_AddComp(o, classes[cls]->components[i]);
}

static void ApplyDefaults(Object *o)
{
    o->visible = true;
    o->scale = (Vector3){ 1, 1, 1 };
    snprintf(o->name, OBJ_NAME, "%s", Scene_Class(o->cls)->name);
    AddClassComponents(o, o->cls);
    ApplyClassDefaults(o, o->cls);
}

void Obj_Init(Object *o, int cls)
{
    memset(o, 0, sizeof(Object));
    o->id = -1; o->cls = (cls >= 0 && cls < classCount) ? cls : CLS_NODE; o->parent = -1; o->alive = true;
    ApplyDefaults(o);
}

static void ResetCache(int id)
{
    MB_Free(&cache[id].geo.mesh);
    memset(&cache[id], 0, sizeof(ObjCache));
}

// Grows the slot range to include id and returns the slot, emptied
static Object *EmptySlot(int id)
{
    while (objCount <= id) { memset(&objs[objCount], 0, sizeof(Object)); memset(&cache[objCount], 0, sizeof(ObjCache)); objCount++; }
    Obj_Release(&objs[id]);
    memset(&objs[id], 0, sizeof(Object));
    return &objs[id];
}

int Scene_Create(int cls, int parent)
{
    if (objCount >= MAX_OBJECTS || cls < 0 || cls >= classCount) return -1;
    int id = objCount;
    Object *o = EmptySlot(id);
    o->id = id; o->cls = cls; o->parent = parent; o->alive = true; o->order = nextOrder++;
    ApplyDefaults(o);
    ResetCache(id);
    return id;
}

void Scene_SetSlot(int id, const Object *src)
{
    if (id < 0 || id >= MAX_OBJECTS) return;
    if (id >= objCount) EmptySlot(id);
    Obj_CopyInto(&objs[id], src);
    if (src->order >= nextOrder) nextOrder = src->order + 1;
}

int Scene_Root(void)
{
    for (int i = 0; i < objCount; i++) if (objs[i].alive && objs[i].parent < 0) return i;
    return -1;
}

int Scene_FindClass(int cls)
{
    for (int i = 0; i < objCount; i++) if (objs[i].alive && objs[i].cls == cls) return i;
    return -1;
}

int Scene_FindComp(int type)
{
    for (int i = 0; i < objCount; i++) if (objs[i].alive && Obj_Comp(&objs[i], type)) return i;
    return -1;
}

static int CmpOrder(const void *a, const void *b)
{
    float oa = objs[*(const int *)a].order, ob = objs[*(const int *)b].order;
    return (oa > ob) - (oa < ob);
}

int Scene_Children(int id, int *out, int max)
{
    int n = 0;
    for (int i = 0; i < objCount && n < max; i++) if (objs[i].alive && objs[i].parent == id && i != id) out[n++] = i;
    qsort(out, n, sizeof(int), CmpOrder);
    return n;
}

bool Scene_IsAncestor(int ancestor, int id)
{
    int guard = 0;
    for (int p = Scene_Get(id) ? objs[id].parent : -1; p >= 0 && guard < 256; p = objs[p].parent, guard++)
        if (p == ancestor) return true;
    return false;
}

void Scene_UniqueName(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return;
    char base[OBJ_NAME];
    snprintf(base, OBJ_NAME, "%s", o->name);
    int len = (int)strlen(base);
    while (len > 0 && base[len - 1] >= '0' && base[len - 1] <= '9') base[--len] = 0;
    if (len == 0) snprintf(base, OBJ_NAME, "%s", Scene_Class(o->cls)->name);
    for (int n = 1; n < 100000; n++)
    {
        bool clash = false;
        for (int i = 0; i < objCount; i++)
            if (i != id && objs[i].alive && objs[i].parent == o->parent && strcmp(objs[i].name, o->name) == 0) { clash = true; break; }
        if (!clash) return;
        snprintf(o->name, OBJ_NAME, "%.40s%d", base, n + 1);
    }
}

// The file the scene was loaded from (relative to the data folder) and how many times it was cleared
static char scenePath[OBJ_NAME] = "";
static int sceneGeneration = 0;

const char *Scene_Path(void) { return scenePath; }
void Scene_SetPath(const char *rel) { snprintf(scenePath, sizeof(scenePath), "%s", rel ? rel : ""); }
int Scene_Generation(void) { return sceneGeneration; }

void Scene_Clear(void)
{
    scenePath[0] = 0;
    sceneGeneration++;
    for (int i = 0; i < objCount; i++)
    {
        MB_Free(&cache[i].geo.mesh);
        if (cache[i].dynMesh.vertexCount) UnloadMesh(cache[i].dynMesh);
        Obj_Release(&objs[i]);
    }
    memset(cache, 0, sizeof(cache));
    World_Clear();
    objCount = 0;
    nextOrder = 1;
    for (int c = 0; c < CH_N*CH_N; c++)
    {
        if (chunks[c].cast.vertexCount) UnloadMesh(chunks[c].cast);
        if (chunks[c].nocast.vertexCount) UnloadMesh(chunks[c].nocast);
        memset(&chunks[c], 0, sizeof(Chunk));
        chunks[c].dirty = true;
    }
}

// ----------------------------------------------------------------------------
// Per-object geometry (built by the class hook, local space)
// ----------------------------------------------------------------------------
void Geo_AddGlow(ObjGeometry *g, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl)
{
    Geo_AddGlowMesh(g, prim.cube, local, color, emissive, spec, shine, refl);
}

void Geo_AddGlowMesh(ObjGeometry *g, Mesh mesh, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl)
{
    if (g->glowCount < MAX_GLOW) g->glow[g->glowCount++] = (GlowPart){ local, color, emissive, spec, shine, refl, mesh };
}

static void BuildGeometry(int id)
{
    ObjCache *c = &cache[id];
    MB_Free(&c->geo.mesh);
    c->geo.glowCount = 0;
    const Object *o = &objs[id];
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->build) ci->build(o, o->comps[i].data, &c->geo);
    }
    MeshBuilder *b = &c->geo.mesh;
    MB_Fit(b);                  // kept for chunk rebuilds and picking: no unused room
    c->hasGeom = b->count > 0;
    BoundingBox bb = { { 1e9f, 1e9f, 1e9f }, { -1e9f, -1e9f, -1e9f } };
    for (int i = 0; i < b->count; i++)
    {
        Vector3 p = { b->pos[i*3], b->pos[i*3 + 1], b->pos[i*3 + 2] };
        bb.min = Vector3Min(bb.min, p); bb.max = Vector3Max(bb.max, p);
    }
    // Glowing parts count for the bounds too (an object may be nothing but a glowing part)
    for (int k = 0; k < c->geo.glowCount; k++)
    {
        const GlowPart *gp = &c->geo.glow[k];
        for (int i = 0; i < gp->mesh.vertexCount; i++)
        {
            Vector3 p = Vector3Transform((Vector3){ gp->mesh.vertices[i*3], gp->mesh.vertices[i*3 + 1], gp->mesh.vertices[i*3 + 2] }, gp->local);
            bb.min = Vector3Min(bb.min, p); bb.max = Vector3Max(bb.max, p);
        }
    }
    if (!c->hasGeom && !c->geo.glowCount) bb = (BoundingBox){ { -0.5f, 0, -0.5f }, { 0.5f, 1, 0.5f } };
    c->bounds = bb;
}

// Geometry is rebuilt when the class, the component list or any component data changes
// (not on transform changes). The key is a 64-bit FNV-1a hash of all of them.
static unsigned long long HashBytes(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

static unsigned long long GeometryKey(const Object *o)
{
    unsigned long long h = HashBytes(14695981039346656037ull, &o->cls, sizeof(o->cls));
    for (int i = 0; i < o->compCount; i++)
    {
        h = HashBytes(h, &o->comps[i].type, sizeof(int));
        h = HashBytes(h, o->comps[i].data, CompSize(o->comps[i].type));
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->buildVersion) { int v = ci->buildVersion(o->comps[i].data); h = HashBytes(h, &v, sizeof(v)); }
    }
    return h;
}

// ----------------------------------------------------------------------------
// Transforms
// ----------------------------------------------------------------------------
static bool Snaps(const Object *o)
{
    if (Physics_Owns(o->id)) return false;          // physics places it
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->snapsToGround && ci->snapsToGround(o->comps[i].data)) return true;
    }
    return false;
}

static bool CastsShadow(const Object *o)
{
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->castsShadow && !ci->castsShadow(o->comps[i].data)) return false;
    }
    return true;
}

bool Scene_SnapsToGround(int id) { Object *o = Scene_Get(id); return o ? Snaps(o) : false; }

static void ComputeWorld(int id, int depth)
{
    ObjCache *c = &cache[id];
    if (c->stamp == frameStamp) return;
    Object *o = &objs[id];
    Matrix pw = MatrixIdentity();
    float pAccum = 0;
    bool pVis = true;
    if (o->parent >= 0 && o->parent < objCount && objs[o->parent].alive && depth < 128)
    {
        ComputeWorld(o->parent, depth + 1);
        pw = cache[o->parent].world;
        pAccum = cache[o->parent].snapAccum;
        pVis = cache[o->parent].effVisible;
    }
    bool hasT = Scene_Class(o->cls)->hasTransform;
    Matrix local = MatrixIdentity();
    if (hasT) local = MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), RotYXZ(o->rot)), MatrixTranslate(o->pos.x, o->pos.y, o->pos.z));
    Matrix w = MatrixMultiply(local, pw);
    c->snapAccum = pAccum;
    if (Snaps(o))
    {
        float h = Scene_GroundHeight(w.m12, w.m14);
        w.m13 += h - pAccum;
        c->snapAccum = h;
    }
    c->world = w;
    c->effVisible = pVis && (!hasT || o->visible);
    c->stamp = frameStamp;
}

Matrix Scene_World(int id) { return (id >= 0 && id < objCount) ? cache[id].world : MatrixIdentity(); }
Vector3 Scene_WorldPos(int id) { Matrix w = Scene_World(id); return (Vector3){ w.m12, w.m13, w.m14 }; }
void Scene_SetWorldPos(int id, Vector3 p)
{
    Object *o = Scene_Get(id);
    if (!o) return;
    Matrix pw = MatrixIdentity();
    float pAccum = 0;
    if (Scene_Get(o->parent)) { pw = cache[o->parent].world; pAccum = cache[o->parent].snapAccum; }
    Vector3 unsnapped = p;
    float h = 0;
    bool snaps = Snaps(o);
    if (snaps) { h = Scene_GroundHeight(p.x, p.z); unsnapped.y -= h - pAccum; }
    o->pos = Vector3Transform(unsnapped, MatrixInvert(pw));
    // Keep the cached world position current until the next Scene_Sync
    cache[id].world.m12 = p.x; cache[id].world.m13 = p.y; cache[id].world.m14 = p.z;
    if (snaps) cache[id].snapAccum = h;
}

bool Scene_EffectiveVisible(int id) { return (id >= 0 && id < objCount) ? cache[id].effVisible : false; }
bool Scene_HasGeometry(int id) { return (id >= 0 && id < objCount) ? cache[id].hasGeom : false; }

BoundingBox Scene_LocalBounds(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return (BoundingBox){ 0 };
    BoundingBox pb;
    if (PickBox(o, &pb)) return pb;
    if (cache[id].hasGeom || cache[id].geo.glowCount) return cache[id].bounds;
    return (BoundingBox){ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
}

// Something to see or pick: geometry, a glowing part or a fixed pick box
static bool HasOwnBounds(int id)
{
    BoundingBox pb;
    return cache[id].hasGeom || cache[id].geo.glowCount || PickBox(&objs[id], &pb);
}

BoundingBox Scene_SubtreeBounds(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return (BoundingBox){ 0 };
    Matrix toLocal = MatrixInvert(cache[id].world);
    BoundingBox bb = { { 1e9f, 1e9f, 1e9f }, { -1e9f, -1e9f, -1e9f } };
    bool any = false;
    for (int i = 0; i < objCount; i++)
    {
        if (!objs[i].alive || !cache[i].effVisible || (i != id && !Scene_IsAncestor(id, i)) || !HasOwnBounds(i)) continue;
        BoundingBox b = Scene_LocalBounds(i);
        Matrix m = MatrixMultiply(cache[i].world, toLocal);
        for (int k = 0; k < 8; k++)
        {
            Vector3 p = Vector3Transform((Vector3){ (k & 1) ? b.max.x : b.min.x, (k & 2) ? b.max.y : b.min.y, (k & 4) ? b.max.z : b.min.z }, m);
            bb.min = Vector3Min(bb.min, p); bb.max = Vector3Max(bb.max, p);
        }
        any = true;
    }
    return any ? bb : Scene_LocalBounds(id);
}

static int ChunkOf(Matrix w)
{
    float size = 2*worldHalf/CH_N;
    int cx = (int)((w.m12 + worldHalf)/size), cz = (int)((w.m14 + worldHalf)/size);
    cx = cx < 0 ? 0 : (cx >= CH_N ? CH_N - 1 : cx);
    cz = cz < 0 ? 0 : (cz >= CH_N ? CH_N - 1 : cz);
    return cz*CH_N + cx;
}

static void DropDynamic(ObjCache *c)
{
    if (c->dynMesh.vertexCount) UnloadMesh(c->dynMesh);
    memset(&c->dynMesh, 0, sizeof(Mesh));
    c->dynamic = false;
}

static void UpdateObjectChunk(int i)
{
    Object *o = &objs[i];
    ObjCache *c = &cache[i];
    if (!o->alive)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        if (c->hasGeom || c->keyValid) { MB_Free(&c->geo.mesh); c->hasGeom = false; c->keyValid = false; c->geo.glowCount = 0; }
        DropDynamic(c);
        c->worldSeen = false;
        return;
    }
    // Moving? Two syncs in a row: a single jump (a terrain change under it, a teleport) only rebuilds its chunk.
    // (The first sync only records where it is.)
    bool moved = c->worldSeen && memcmp(&c->world, &c->lastWorld, sizeof(Matrix)) != 0;
    if (moved && c->movedLast) c->movedAt = frameStamp;
    c->movedLast = moved;
    c->lastWorld = c->world;
    c->worldSeen = true;
    bool geomChanged = false;
    if (ObjBuilds(o))
    {
        unsigned long long key = GeometryKey(o);
        if (!c->keyValid || c->key != key)
        {
            BuildGeometry(i);
            c->key = key; c->keyValid = true;
            geomChanged = true;
        }
    }
    else if (c->hasGeom || c->keyValid)     // the last building component was removed
    {
        MB_Free(&c->geo.mesh); c->hasGeom = false; c->keyValid = false; c->geo.glowCount = 0;
        geomChanged = true;
    }
    bool want = c->hasGeom && c->effVisible;
    if (!want)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        DropDynamic(c);
        return;
    }
    bool cast = CastsShadow(o);
    if (c->movedAt && frameStamp - c->movedAt < DYNAMIC_SYNCS)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        if (!c->dynamic || geomChanged)
        {
            DropDynamic(c);
            MeshBuilder b; MB_Init(&b);
            MB_AppendBuilder(&b, &c->geo.mesh, MatrixIdentity());
            c->dynMesh = MB_Build(&b);
            c->dynamic = true;
        }
        c->dynCast = cast;
        return;
    }
    if (c->dynamic) DropDynamic(c);         // still again: back into its chunk
    int ch = ChunkOf(c->world);
    if (!c->inChunk || geomChanged || ch != c->chunk || memcmp(&c->world, &c->chunkWorld, sizeof(Matrix)) != 0 || cast != c->chunkCast)
    {
        if (c->inChunk) chunks[c->chunk].dirty = true;
        chunks[ch].dirty = true;
        c->chunk = ch; c->inChunk = true; c->chunkWorld = c->world; c->chunkCast = cast;
    }
}

static void RebuildChunk(int ch)
{
    MeshBuilder bc, bn; MB_Init(&bc); MB_Init(&bn);
    for (int i = 0; i < objCount; i++)
    {
        ObjCache *c = &cache[i];
        if (!c->inChunk || c->chunk != ch) continue;
        MB_AppendBuilder(c->chunkCast ? &bc : &bn, &c->geo.mesh, c->chunkWorld);
    }
    if (chunks[ch].cast.vertexCount) UnloadMesh(chunks[ch].cast);
    if (chunks[ch].nocast.vertexCount) UnloadMesh(chunks[ch].nocast);
    chunks[ch].cast = MB_BuildGpuOnly(&bc);            // drawn only: no CPU copy
    chunks[ch].nocast = MB_BuildGpuOnly(&bn);
    chunks[ch].dirty = false;
    chunkRebuilds++;
}


void Scene_Sync(void)
{
    frameStamp++;
    for (int i = 0; i < objCount; i++) if (objs[i].alive) ComputeWorld(i, 0);
    if (World_Update())                         // the terrain changed: snapped nodes move with it
    {
        frameStamp++;
        for (int i = 0; i < objCount; i++) if (objs[i].alive) ComputeWorld(i, 0);
    }
    for (int i = 0; i < objCount; i++) UpdateObjectChunk(i);
    for (int ch = 0; ch < CH_N*CH_N; ch++) if (chunks[ch].dirty) RebuildChunk(ch);
    Collision_Gather();
    if (syncCallback) syncCallback();
}

int Scene_VertexCount(void)
{
    int n = 0;
    for (int c = 0; c < CH_N*CH_N; c++) n += chunks[c].cast.vertexCount + chunks[c].nocast.vertexCount;
    return n;
}

static void DrawGlowParts(Vector3 camPos, float glow)
{
    for (int i = 0; i < objCount; i++)
    {
        ObjCache *c = &cache[i];
        if (!c->geo.glowCount || !objs[i].alive || !c->effVisible) continue;
        if (Vector3Distance((Vector3){ c->world.m12, c->world.m13, c->world.m14 }, camPos) > 450) continue;
        for (int k = 0; k < c->geo.glowCount; k++)
        {
            GlowPart *g = &c->geo.glow[k];
            SetMat(g->spec, g->shine, g->refl, Vector3Scale(g->emissive, glow));
            DrawPart(g->mesh, MatrixMultiply(g->local, c->world), g->color);
        }
    }
}

void Scene_Draw(Vector3 camPos, float glow)
{
    bool shadow = Render_InShadowPass();
    Matrix I = MatrixIdentity();
    SetMat(0.12f, 20.0f, 0.0f, (Vector3){ 0 });
    for (int c = 0; c < CH_N*CH_N; c++)
    {
        DrawPart(chunks[c].cast, I, WHITE);
        if (!shadow) DrawPart(chunks[c].nocast, I, WHITE);
    }
    for (int i = 0; i < objCount; i++)          // moving objects
    {
        const ObjCache *c = &cache[i];
        if (c->dynamic && c->dynMesh.vertexCount && (c->dynCast || !shadow)) DrawPart(c->dynMesh, c->world, WHITE);
    }
    DrawGlowParts(camPos, glow);
    // Per-frame draw hooks (things that move every frame and so are not batched)
    for (int i = 0; i < objCount; i++)
    {
        const Object *o = &objs[i];
        if (!o->alive || !cache[i].effVisible) continue;
        for (int k = 0; k < o->compCount; k++)
        {
            const ComponentInfo *ci = Comp_Info(o->comps[k].type);
            if (ci && ci->draw) { SetMatDefault(); ci->draw(o, o->comps[k].data, cache[i].world); }
        }
    }
    SetMatDefault();
}

// ----------------------------------------------------------------------------
// Picking
// ----------------------------------------------------------------------------
static bool RayBox(Vector3 o, Vector3 d, BoundingBox b, float *tOut)
{
    float tmin = -1e30f, tmax = 1e30f;
    float oo[3] = { o.x, o.y, o.z }, dd[3] = { d.x, d.y, d.z }, mn[3] = { b.min.x, b.min.y, b.min.z }, mx[3] = { b.max.x, b.max.y, b.max.z };
    for (int a = 0; a < 3; a++)
    {
        if (fabsf(dd[a]) < 1e-9f) { if (oo[a] < mn[a] || oo[a] > mx[a]) return false; continue; }
        float t1 = (mn[a] - oo[a])/dd[a], t2 = (mx[a] - oo[a])/dd[a];
        if (t1 > t2) { float t = t1; t1 = t2; t2 = t; }
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
    }
    if (tmax < 0) return false;
    *tOut = tmin > 0 ? tmin : 0;
    return true;
}

static bool RayTri(Vector3 o, Vector3 d, Vector3 a, Vector3 b, Vector3 c, float *t)
{
    Vector3 e1 = Vector3Subtract(b, a), e2 = Vector3Subtract(c, a);
    Vector3 p = Vector3CrossProduct(d, e2);
    float det = Vector3DotProduct(e1, p);
    if (fabsf(det) < 1e-12f) return false;
    float inv = 1.0f/det;
    Vector3 s = Vector3Subtract(o, a);
    float u = Vector3DotProduct(s, p)*inv;
    if (u < 0 || u > 1) return false;
    Vector3 q = Vector3CrossProduct(s, e1);
    float v = Vector3DotProduct(d, q)*inv;
    if (v < 0 || u + v > 1) return false;
    float tt = Vector3DotProduct(e2, q)*inv;
    if (tt < 0) return false;
    *t = tt;
    return true;
}

static bool RayMesh(const MeshBuilder *g, Vector3 lo, Vector3 ld, float *bestT)
{
    bool hit = false;
    float t;
    for (int k = 0; k + 2 < g->count; k += 3)
    {
        Vector3 a = { g->pos[k*3], g->pos[k*3 + 1], g->pos[k*3 + 2] };
        Vector3 b = { g->pos[k*3 + 3], g->pos[k*3 + 4], g->pos[k*3 + 5] };
        Vector3 c = { g->pos[k*3 + 6], g->pos[k*3 + 7], g->pos[k*3 + 8] };
        if (RayTri(lo, ld, a, b, c, &t) && t < *bestT) { *bestT = t; hit = true; }
    }
    return hit;
}

bool Scene_RayPick(Ray ray, int *idOut, float *distOut)
{
    int best = -1; float bestT = 1e30f;
    for (int i = 0; i < objCount; i++)
    {
        Object *o = &objs[i];
        if (!o->alive || !cache[i].effVisible) continue;
        BoundingBox pbIgnored;
        bool glowOnly = !cache[i].hasGeom && cache[i].geo.glowCount > 0;      // picked by its bounds
        bool boxOnly = PickBox(o, &pbIgnored) || glowOnly;
        if (!boxOnly && !cache[i].hasGeom) continue;
        Matrix inv = MatrixInvert(cache[i].world);
        Vector3 lo = Vector3Transform(ray.position, inv);
        Vector3 ld = { ray.direction.x*inv.m0 + ray.direction.y*inv.m4 + ray.direction.z*inv.m8,
                       ray.direction.x*inv.m1 + ray.direction.y*inv.m5 + ray.direction.z*inv.m9,
                       ray.direction.x*inv.m2 + ray.direction.y*inv.m6 + ray.direction.z*inv.m10 };
        float t;
        if (!RayBox(lo, ld, Scene_LocalBounds(i), &t) || t >= bestT) continue;
        if (boxOnly) { best = i; bestT = t; continue; }
        if (RayMesh(&cache[i].geo.mesh, lo, ld, &bestT)) best = i;
    }
    if (idOut) *idOut = best;
    if (distOut) *distOut = bestT;
    return best >= 0;
}

