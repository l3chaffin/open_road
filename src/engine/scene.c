// Scene: objects with a class hierarchy, properties, per-object geometry and chunked
// batching for fast rendering. Classes beyond Node/Node3D come from the game.
// This file: storage, geometry, transforms (see scene_internal.h for the others).
// Saving and loading are in prefab.c.
#include "scene_internal.h"

// ----------------------------------------------------------------------------
// Storage
// ----------------------------------------------------------------------------


Object sceneObjs[MAX_OBJECTS];
ObjCache sceneCache[MAX_OBJECTS];
int sceneObjCount = 0;
static float nextOrder = 1;
int sceneFrameStamp = 1;

int Scene_Capacity(void) { return sceneObjCount; }
Object *Scene_Slot(int id) { return (id >= 0 && id < sceneObjCount) ? &sceneObjs[id] : NULL; }
Object *Scene_Get(int id) { return (id >= 0 && id < sceneObjCount && sceneObjs[id].alive) ? &sceneObjs[id] : NULL; }

static void ApplyClassDefaults(Object *o, int cls)
{
    if (cls < 0 || cls >= Scene_ClassCount()) return;
    ApplyClassDefaults(o, Scene_Class(cls)->parent);
    if (Scene_Class(cls)->defaults) Scene_Class(cls)->defaults(o);
}

// Class components, base class first
static void AddClassComponents(Object *o, int cls)
{
    if (cls < 0 || cls >= Scene_ClassCount()) return;
    AddClassComponents(o, Scene_Class(cls)->parent);
    for (int i = 0; i < Scene_Class(cls)->componentCount; i++) Obj_AddComp(o, Scene_Class(cls)->components[i]);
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
    o->id = -1; o->cls = (cls >= 0 && cls < Scene_ClassCount()) ? cls : CLS_NODE; o->parent = -1; o->alive = true;
    ApplyDefaults(o);
}

static void ResetCache(int id)
{
    Scene_FreeGeometry(&sceneCache[id]);
    memset(&sceneCache[id], 0, sizeof(ObjCache));
}

// Grows the slot range to include id and returns the slot, emptied
static Object *EmptySlot(int id)
{
    while (sceneObjCount <= id) { memset(&sceneObjs[sceneObjCount], 0, sizeof(Object)); memset(&sceneCache[sceneObjCount], 0, sizeof(ObjCache)); sceneObjCount++; }
    Obj_Release(&sceneObjs[id]);
    memset(&sceneObjs[id], 0, sizeof(Object));
    return &sceneObjs[id];
}

int Scene_Create(int cls, int parent)
{
    if (sceneObjCount >= MAX_OBJECTS || cls < 0 || cls >= Scene_ClassCount()) return -1;
    int id = sceneObjCount;
    Object *o = EmptySlot(id);
    o->id = id; o->cls = cls; o->parent = parent; o->alive = true; o->order = nextOrder++;
    ApplyDefaults(o);
    ResetCache(id);
    return id;
}

void Scene_SetSlot(int id, const Object *src)
{
    if (id < 0 || id >= MAX_OBJECTS) return;
    if (id >= sceneObjCount) EmptySlot(id);
    Obj_CopyInto(&sceneObjs[id], src);
    if (src->order >= nextOrder) nextOrder = src->order + 1;
}

int Scene_Root(void)
{
    for (int i = 0; i < sceneObjCount; i++) if (sceneObjs[i].alive && sceneObjs[i].parent < 0) return i;
    return -1;
}

int Scene_FindClass(int cls)
{
    for (int i = 0; i < sceneObjCount; i++) if (sceneObjs[i].alive && sceneObjs[i].cls == cls) return i;
    return -1;
}

int Scene_FindComp(int type)
{
    for (int i = 0; i < sceneObjCount; i++) if (sceneObjs[i].alive && Obj_Comp(&sceneObjs[i], type)) return i;
    return -1;
}

static int CmpOrder(const void *a, const void *b)
{
    float oa = sceneObjs[*(const int *)a].order, ob = sceneObjs[*(const int *)b].order;
    return (oa > ob) - (oa < ob);
}

int Scene_Children(int id, int *out, int max)
{
    int n = 0;
    for (int i = 0; i < sceneObjCount && n < max; i++) if (sceneObjs[i].alive && sceneObjs[i].parent == id && i != id) out[n++] = i;
    qsort(out, n, sizeof(int), CmpOrder);
    return n;
}

bool Scene_IsAncestor(int ancestor, int id)
{
    int guard = 0;
    for (int p = Scene_Get(id) ? sceneObjs[id].parent : -1; p >= 0 && guard < 256; p = sceneObjs[p].parent, guard++)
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
        for (int i = 0; i < sceneObjCount; i++)
            if (i != id && sceneObjs[i].alive && sceneObjs[i].parent == o->parent && strcmp(sceneObjs[i].name, o->name) == 0) { clash = true; break; }
        if (!clash) return;
        snprintf(o->name, OBJ_NAME, "%.*s%d", OBJ_NAME - 7, base, n + 1);     // room for the number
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
    for (int i = 0; i < sceneObjCount; i++)
    {
        Scene_FreeGeometry(&sceneCache[i]);
        Scene_DropDynamic(&sceneCache[i]);
        Scene_DropBlend(&sceneCache[i]);
        Obj_Release(&sceneObjs[i]);
    }
    // Only the slots in use: the rest are zeroed as the scene grows into them (EmptySlot), and
    // clearing all MAX_OBJECTS would touch (and keep) every page of the array
    memset(sceneCache, 0, sizeof(ObjCache)*(size_t)sceneObjCount);
    World_Clear();
    sceneObjCount = 0;
    nextOrder = 1;
    Scene_ClearChunks();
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
    if (g->glowCount >= MAX_GLOW) return;
    if (!g->glow) g->glow = (GlowPart *)malloc(sizeof(GlowPart)*MAX_GLOW);
    if (!g->glow) return;               // out of memory: the part is left out
    g->glow[g->glowCount++] = (GlowPart){ local, color, emissive, spec, shine, refl, mesh };
}

void Scene_FreeGeometry(ObjCache *c)
{
    MB_Free(&c->geo.mesh);
    free(c->geo.glow);
    c->geo.glow = NULL;
    c->geo.glowCount = 0;
}

void Scene_BuildGeometry(int id)
{
    ObjCache *c = &sceneCache[id];
    MB_Free(&c->geo.mesh);
    c->geoDropped = false;
    c->geo.glowCount = 0;
    const Object *o = &sceneObjs[id];
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->build) ci->build(o, o->comps[i].data, &c->geo);
    }
    MeshBuilder *b = &c->geo.mesh;
    MB_Fit(b);                  // kept for chunk rebuilds and picking: no unused room
    // Tangents only serve normal maps: without one among its materials, the kept copy drops them
    int mats[64], nm = MB_Materials(b, mats, 64);
    bool normalMapped = nm == 64;           // too many to tell: keep them
    for (int k = 0; k < nm && !normalMapped; k++) normalMapped = Mat_Get(mats[k])->normalTex.id != 0;
    if (!normalMapped) MB_DropTangents(b);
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
    if (!c->geo.glowCount) { free(c->geo.glow); c->geo.glow = NULL; }     // none this time: no room kept
    if (!c->hasGeom && !c->geo.glowCount) bb = (BoundingBox){ { -0.5f, 0, -0.5f }, { 0.5f, 1, 0.5f } };
    c->bounds = bb;
}

const MeshBuilder *Scene_Geometry(int id)
{
    if (sceneCache[id].geoDropped) Scene_BuildGeometry(id);
    return &sceneCache[id].geo.mesh;
}

// Geometry is rebuilt when the class, the component list or any component data changes
// (not on transform changes). The key is a 64-bit FNV-1a hash of all of them.
unsigned long long Scene_GeometryKey(const Object *o)
{
    unsigned long long h = Hash_Bytes(HASH_SEED, &o->cls, sizeof(o->cls));
    for (int i = 0; i < o->compCount; i++)
    {
        h = Hash_Bytes(h, &o->comps[i].type, sizeof(int));
        h = Hash_Bytes(h, o->comps[i].data, Comp_Size(o->comps[i].type));
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->buildVersion) { int v = ci->buildVersion(o->comps[i].data); h = Hash_Bytes(h, &v, sizeof(v)); }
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

bool Scene_CastsShadow(const Object *o)
{
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->castsShadow && !ci->castsShadow(o->comps[i].data)) return false;
    }
    return true;
}

bool Scene_SnapsToGround(int id) { Object *o = Scene_Get(id); return o ? Snaps(o) : false; }

// The component draws the built geometry itself (not batched)
bool Scene_DrawsGeometry(const Object *o)
{
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->drawsGeometry && ci->drawsGeometry(o, o->comps[i].data)) return true;
    }
    return false;
}

// The transform between the node and its parent that a component adds (a bone it is attached to)
static bool AttachOffset(const Object *o, Matrix *out)
{
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->attach && ci->attach(o, o->comps[i].data, out)) return true;
    }
    return false;
}

// The node's world matrix, visibility and ground snap for this sync (sceneFrameStamp). Parents are
// computed first; a node already done this sync returns at once, so each node is computed once.
// depth stops a parent loop in a broken scene.
void Scene_ComputeWorld(int id, int depth)
{
    ObjCache *c = &sceneCache[id];
    if (c->stamp == sceneFrameStamp) return;
    Object *o = &sceneObjs[id];
    Matrix parentWorld = MatrixIdentity();
    float parentSnap = 0;           // the ground height the parent was lifted to (children are not lifted twice)
    bool parentVisible = true;
    bool hasParent = o->parent >= 0 && o->parent < sceneObjCount && sceneObjs[o->parent].alive && depth < 128;
    if (hasParent)
    {
        Scene_ComputeWorld(o->parent, depth + 1);
        const ObjCache *pc = &sceneCache[o->parent];
        parentWorld = pc->world;
        parentSnap = pc->snapAccum;
        parentVisible = pc->effVisible;
        Matrix attach;
        if (AttachOffset(o, &attach)) parentWorld = MatrixMultiply(attach, parentWorld);
    }
    bool hasTransform = Scene_Class(o->cls)->hasTransform;
    if (!hasTransform) c->local = MatrixIdentity();
    else if (!c->localValid || memcmp(&c->localPos, &o->pos, sizeof(Vector3)) != 0 ||
             memcmp(&c->localRot, &o->rot, sizeof(Vector3)) != 0 || memcmp(&c->localScale, &o->scale, sizeof(Vector3)) != 0)
    {
        c->local = MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), RotYXZ(o->rot)), MatrixTranslate(o->pos.x, o->pos.y, o->pos.z));
        c->localPos = o->pos; c->localRot = o->rot; c->localScale = o->scale;
    }
    c->localValid = hasTransform;
    Matrix world = hasParent ? MatrixMultiply(c->local, parentWorld) : c->local;
    c->snapAccum = parentSnap;
    if (Snaps(o))
    {
        float ground = Scene_GroundHeight(world.m12, world.m14);
        world.m13 += ground - parentSnap;
        c->snapAccum = ground;
    }
    c->world = world;
    c->effVisible = parentVisible && (!hasTransform || o->visible);
    c->stamp = sceneFrameStamp;
}

Matrix Scene_World(int id) { return (id >= 0 && id < sceneObjCount) ? sceneCache[id].world : MatrixIdentity(); }
Vector3 Scene_WorldPos(int id) { Matrix w = Scene_World(id); return (Vector3){ w.m12, w.m13, w.m14 }; }
void Scene_SetWorldPos(int id, Vector3 p)
{
    Object *o = Scene_Get(id);
    if (!o) return;
    Matrix pw = MatrixIdentity();
    float pAccum = 0;
    if (Scene_Get(o->parent))
    {
        pw = sceneCache[o->parent].world; pAccum = sceneCache[o->parent].snapAccum;
        Matrix off;
        if (AttachOffset(o, &off)) pw = MatrixMultiply(off, pw);
    }
    Vector3 unsnapped = p;
    float h = 0;
    bool snaps = Snaps(o);
    if (snaps) { h = Scene_GroundHeight(p.x, p.z); unsnapped.y -= h - pAccum; }
    o->pos = Vector3Transform(unsnapped, MatrixInvert(pw));
    // Keep the cached world position current until the next Scene_Sync
    sceneCache[id].world.m12 = p.x; sceneCache[id].world.m13 = p.y; sceneCache[id].world.m14 = p.z;
    if (snaps) sceneCache[id].snapAccum = h;
}

bool Scene_EffectiveVisible(int id) { return (id >= 0 && id < sceneObjCount) ? sceneCache[id].effVisible : false; }
bool Scene_HasGeometry(int id) { return (id >= 0 && id < sceneObjCount) ? sceneCache[id].hasGeom : false; }

BoundingBox Scene_LocalBounds(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return (BoundingBox){ 0 };
    BoundingBox pb;
    if (Scene_PickBox(o, &pb)) return pb;
    if (sceneCache[id].hasGeom || sceneCache[id].geo.glowCount) return sceneCache[id].bounds;
    return (BoundingBox){ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
}

// Something to see or pick: geometry, a glowing part or a fixed pick box
static bool HasOwnBounds(int id)
{
    BoundingBox pb;
    return sceneCache[id].hasGeom || sceneCache[id].geo.glowCount || Scene_PickBox(&sceneObjs[id], &pb);
}

BoundingBox Scene_SubtreeBounds(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return (BoundingBox){ 0 };
    Matrix toLocal = MatrixInvert(sceneCache[id].world);
    BoundingBox bb = { { 1e9f, 1e9f, 1e9f }, { -1e9f, -1e9f, -1e9f } };
    bool any = false;
    for (int i = 0; i < sceneObjCount; i++)
    {
        if (!sceneObjs[i].alive || !sceneCache[i].effVisible || (i != id && !Scene_IsAncestor(id, i)) || !HasOwnBounds(i)) continue;
        BoundingBox b = Scene_LocalBounds(i);
        Matrix m = MatrixMultiply(sceneCache[i].world, toLocal);
        for (int k = 0; k < 8; k++)
        {
            Vector3 p = Vector3Transform((Vector3){ (k & 1) ? b.max.x : b.min.x, (k & 2) ? b.max.y : b.min.y, (k & 4) ? b.max.z : b.min.z }, m);
            bb.min = Vector3Min(bb.min, p); bb.max = Vector3Max(bb.max, p);
        }
        any = true;
    }
    return any ? bb : Scene_LocalBounds(id);
}

