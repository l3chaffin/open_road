// Scene: world settings from the game, chunked batching, Scene_Sync, drawing and picking
#include "scene_internal.h"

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
    return Terrain_HeightAt(x, z, &h) ? h : 0.0f;     // world_terrain.c
}
void Scene_SetExtent(float half) { worldHalf = fmaxf(half, 1.0f); }
float Scene_Extent(void) { return worldHalf; }
void Scene_SetSyncCallback(void (*fn)(void)) { syncCallback = fn; }

// ----------------------------------------------------------------------------
// Chunks: static geometry batched by area (moving objects are drawn on their own)
// ----------------------------------------------------------------------------
#define CH_N 12
typedef struct Chunk { Mesh cast, nocast; bool dirty; } Chunk;
static Chunk chunks[CH_N*CH_N];
static int chunkRebuilds = 0;

int Scene_ChunkRebuilds(void) { return chunkRebuilds; }

void Scene_ClearChunks(void)
{
    for (int c = 0; c < CH_N*CH_N; c++)
    {
        if (chunks[c].cast.vertexCount) UnloadMesh(chunks[c].cast);
        if (chunks[c].nocast.vertexCount) UnloadMesh(chunks[c].nocast);
        memset(&chunks[c], 0, sizeof(Chunk));
        chunks[c].dirty = true;
    }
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
    Object *o = &sceneObjs[i];
    ObjCache *c = &sceneCache[i];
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
    if (moved && c->movedLast) c->movedAt = sceneFrameStamp;
    c->movedLast = moved;
    c->lastWorld = c->world;
    c->worldSeen = true;
    bool geomChanged = false;
    if (Obj_Builds(o))
    {
        unsigned long long key = Scene_GeometryKey(o);
        if (!c->keyValid || c->key != key)
        {
            Scene_BuildGeometry(i);
            c->key = key; c->keyValid = true;
            geomChanged = true;
        }
    }
    else if (c->hasGeom || c->keyValid)     // the last building component was removed
    {
        MB_Free(&c->geo.mesh); c->hasGeom = false; c->keyValid = false; c->geo.glowCount = 0;
        geomChanged = true;
    }
    bool want = c->hasGeom && c->effVisible && !Scene_DrawsGeometry(o);
    if (!want)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        DropDynamic(c);
        return;
    }
    bool cast = Scene_CastsShadow(o);
    if (c->movedAt && sceneFrameStamp - c->movedAt < DYNAMIC_SYNCS)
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
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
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
    sceneFrameStamp++;
    for (int i = 0; i < sceneObjCount; i++) if (sceneObjs[i].alive) Scene_ComputeWorld(i, 0);
    if (World_Update())                         // the terrain changed: snapped nodes move with it
    {
        sceneFrameStamp++;
        for (int i = 0; i < sceneObjCount; i++) if (sceneObjs[i].alive) Scene_ComputeWorld(i, 0);
    }
    for (int i = 0; i < sceneObjCount; i++) UpdateObjectChunk(i);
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
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
        if (!c->geo.glowCount || !sceneObjs[i].alive || !c->effVisible) continue;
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
    for (int i = 0; i < sceneObjCount; i++)          // moving objects
    {
        const ObjCache *c = &sceneCache[i];
        if (c->dynamic && c->dynMesh.vertexCount && (c->dynCast || !shadow)) DrawPart(c->dynMesh, c->world, WHITE);
    }
    DrawGlowParts(camPos, glow);
    // Per-frame draw hooks (things that move every frame and so are not batched)
    for (int i = 0; i < sceneObjCount; i++)
    {
        const Object *o = &sceneObjs[i];
        if (!o->alive || !sceneCache[i].effVisible) continue;
        for (int k = 0; k < o->compCount; k++)
        {
            const ComponentInfo *ci = Comp_Info(o->comps[k].type);
            if (ci && ci->draw) { SetMatDefault(); ci->draw(o, o->comps[k].data, sceneCache[i].world); }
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
    for (int i = 0; i < sceneObjCount; i++)
    {
        Object *o = &sceneObjs[i];
        if (!o->alive || !sceneCache[i].effVisible) continue;
        BoundingBox pbIgnored;
        bool glowOnly = !sceneCache[i].hasGeom && sceneCache[i].geo.glowCount > 0;      // picked by its bounds
        bool boxOnly = Scene_PickBox(o, &pbIgnored) || glowOnly;
        if (!boxOnly && !sceneCache[i].hasGeom) continue;
        Matrix inv = MatrixInvert(sceneCache[i].world);
        Vector3 lo = Vector3Transform(ray.position, inv);
        Vector3 ld = { ray.direction.x*inv.m0 + ray.direction.y*inv.m4 + ray.direction.z*inv.m8,
                       ray.direction.x*inv.m1 + ray.direction.y*inv.m5 + ray.direction.z*inv.m9,
                       ray.direction.x*inv.m2 + ray.direction.y*inv.m6 + ray.direction.z*inv.m10 };
        float t;
        if (!RayBox(lo, ld, Scene_LocalBounds(i), &t) || t >= bestT) continue;
        if (boxOnly) { best = i; bestT = t; continue; }
        if (RayMesh(&sceneCache[i].geo.mesh, lo, ld, &bestT)) best = i;
    }
    if (idOut) *idOut = best;
    if (distOut) *distOut = bestT;
    return best >= 0;
}

