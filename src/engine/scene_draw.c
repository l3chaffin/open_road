// Scene: world settings from the game, chunked batching, Scene_Sync, drawing (culled to the pass) and picking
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
// Chunks: static geometry batched by area and material (moving objects are drawn on their own)
// ----------------------------------------------------------------------------
#define CH_N 12
#define MAX_CHUNK_MATS 64           // materials one object or chunk can batch (more: the extra ones use the default)
#define SMALL_CASTER 1.0f        // world units: objects smaller than this make the small casters' batches
#define CASTER_TEXELS 4.0f       // a caster under this many texels of a shadow map is left out of it
// One draw call: its material, whether it casts shadows, whether all of its objects are small
// casters (left out of coarse shadow maps), and its world bounds (for culling)
typedef struct Batch { int mat; bool cast, small; Mesh mesh; BoundingBox box; } Batch;
typedef struct Chunk { Batch *batch; int count; bool dirty; } Chunk;
static Chunk chunks[CH_N*CH_N];
static int chunkRebuilds = 0;

int Scene_ChunkRebuilds(void) { return chunkRebuilds; }

static void FreeChunk(Chunk *ch)
{
    for (int k = 0; k < ch->count; k++) if (ch->batch[k].mesh.vertexCount) UnloadMesh(ch->batch[k].mesh);
    free(ch->batch);
    ch->batch = NULL;
    ch->count = 0;
}

void Scene_ClearChunks(void)
{
    Inst_FreeAll();
    for (int c = 0; c < CH_N*CH_N; c++)
    {
        FreeChunk(&chunks[c]);
        chunks[c].dirty = true;
    }
}

int Scene_BatchCount(void)
{
    int n = 0;
    for (int c = 0; c < CH_N*CH_N; c++) n += chunks[c].count;
    return n;
}

// The world box around a local box under the transform m
static BoundingBox WorldBox(BoundingBox b, Matrix m)
{
    Vector3 c = Vector3Transform(Vector3Scale(Vector3Add(b.min, b.max), 0.5f), m);
    Vector3 e = Vector3Scale(Vector3Subtract(b.max, b.min), 0.5f);
    Vector3 w = { fabsf(m.m0)*e.x + fabsf(m.m4)*e.y + fabsf(m.m8)*e.z,
                  fabsf(m.m1)*e.x + fabsf(m.m5)*e.y + fabsf(m.m9)*e.z,
                  fabsf(m.m2)*e.x + fabsf(m.m6)*e.y + fabsf(m.m10)*e.z };
    return (BoundingBox){ Vector3Subtract(c, w), Vector3Add(c, w) };
}

BoundingBox Scene_WorldBox(BoundingBox b, Matrix m) { return WorldBox(b, m); }

static float BoxSize(BoundingBox b) { Vector3 d = Vector3Subtract(b.max, b.min); return fmaxf(d.x, fmaxf(d.y, d.z)); }

// A chunked object's batch group: 0 casts no shadow, 1 casts one, 2 casts one but is a small caster
static int CastGroup(const ObjCache *c)
{
    if (!c->chunkCast) return 0;
    return BoxSize(WorldBox(c->bounds, c->chunkWorld)) < SMALL_CASTER ? 2 : 1;
}

// Whether a shadow map leaves out casters of this size (always false in the main pass)
static bool TooSmallToCast(float size)
{
    float texel = Render_ShadowTexel();
    return texel > 0 && size < CASTER_TEXELS*texel;
}

bool Scene_TooSmallToCast(float size) { return TooSmallToCast(size); }

static int ChunkOf(Matrix w)
{
    float size = 2*worldHalf/CH_N;
    int cx = (int)((w.m12 + worldHalf)/size), cz = (int)((w.m14 + worldHalf)/size);
    cx = cx < 0 ? 0 : (cx >= CH_N ? CH_N - 1 : cx);
    cz = cz < 0 ? 0 : (cz >= CH_N ? CH_N - 1 : cz);
    return cz*CH_N + cx;
}

void Scene_DropDynamic(ObjCache *c)
{
    for (int k = 0; k < c->dynCount; k++) if (c->dynMesh[k].vertexCount) UnloadMesh(c->dynMesh[k]);
    free(c->dynMesh); free(c->dynMat);
    c->dynMesh = NULL; c->dynMat = NULL; c->dynCount = 0;
    c->dynamic = false;
}
static void DropDynamic(ObjCache *c) { Scene_DropDynamic(c); }

static bool IsBlend(int mat) { return Mat_Get(mat)->alphaMode == MAT_BLEND; }

// The materials of g, only the blended ones (blend) or only the others
static int MaterialsOf(const MeshBuilder *g, int *out, bool blend)
{
    int all[MAX_CHUNK_MATS], n = MB_Materials(g, all, MAX_CHUNK_MATS), k = 0;
    for (int i = 0; i < n; i++) if (IsBlend(all[i]) == blend) out[k++] = all[i];
    return k;
}

void Scene_DropBlend(ObjCache *c)
{
    for (int k = 0; k < c->blendCount; k++) if (c->blendMesh[k].vertexCount) UnloadMesh(c->blendMesh[k]);
    free(c->blendMesh); free(c->blendMat);
    c->blendMesh = NULL; c->blendMat = NULL; c->blendCount = 0;
    c->blendBuilt = false;
}

// Tangents only matter to a normal map: without one the GPU copy leaves them out (16 of its 52 bytes
// a vertex), and the shader gets raylib's default tangent with the flat 1x1 normal map, which keeps
// the vertex normal
static Mesh UploadForMaterial(MeshBuilder *b, int mat)
{
    const MaterialRes *m = Mat_Get(mat);
    if (!m || !m->normalTex.id) { free(b->tan); b->tan = NULL; }
    return MB_BuildGpuOnly(b);
}

// Uploads one mesh per material of g in mats (local space) into *meshOut / *matOut
static int UploadParts(const MeshBuilder *g, const int *mats, int n, Mesh **meshOut, int **matOut)
{
    *meshOut = (Mesh *)calloc(n > 0 ? n : 1, sizeof(Mesh));
    *matOut = (int *)calloc(n > 0 ? n : 1, sizeof(int));
    if (!*meshOut || !*matOut) { free(*meshOut); free(*matOut); *meshOut = NULL; *matOut = NULL; return 0; }
    for (int k = 0; k < n; k++)
    {
        MeshBuilder b; MB_Init(&b);
        MB_AppendBuilderMat(&b, g, MatrixIdentity(), mats[k]);
        (*meshOut)[k] = UploadForMaterial(&b, mats[k]);
        (*matOut)[k] = mats[k];
    }
    return n;
}

static void BuildBlend(ObjCache *c)
{
    Scene_DropBlend(c);
    int mats[MAX_CHUNK_MATS];
    const MeshBuilder *g = Scene_Geometry((int)(c - sceneCache));
    int n = MaterialsOf(g, mats, true);
    if (n > 0) c->blendCount = UploadParts(g, mats, n, &c->blendMesh, &c->blendMat);
    c->blendBuilt = true;
}

int Scene_UploadOpaqueParts(const MeshBuilder *g, Mesh **mesh, int **mat)
{
    int mats[MAX_CHUNK_MATS];
    return UploadParts(g, mats, MaterialsOf(g, mats, false), mesh, mat);
}

// An object's geometry as one uploaded mesh per material (drawn at its world transform)
static void BuildDynamic(ObjCache *c)
{
    int mats[MAX_CHUNK_MATS];
    const MeshBuilder *g = Scene_Geometry((int)(c - sceneCache));
    int n = MaterialsOf(g, mats, false);
    c->dynCount = UploadParts(g, mats, n, &c->dynMesh, &c->dynMat);
    c->dynamic = true;
}

static void UpdateObjectChunk(int i)
{
    Object *o = &sceneObjs[i];
    ObjCache *c = &sceneCache[i];
    if (!o->alive)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        if (c->hasGeom || c->keyValid || c->geo.glow) { Scene_FreeGeometry(c); c->hasGeom = false; c->keyValid = false; c->geoDropped = false; }
        DropDynamic(c);
        Scene_DropBlend(c);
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
        Scene_FreeGeometry(c); c->hasGeom = false; c->keyValid = false; c->geoDropped = false;
        geomChanged = true;
    }
    bool want = c->hasGeom && c->effVisible && !Scene_DrawsGeometry(o);
    c->instanced = false;
    if (!want)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        DropDynamic(c);
        Scene_DropBlend(c);
        return;
    }
    if (geomChanged || !c->blendBuilt) BuildBlend(c);
    if (Inst_Takes(i))                      // drawn with the other copies of its model (scene_instance.c)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        DropDynamic(c);
        c->instanced = true;
        return;
    }
    bool cast = Scene_CastsShadow(o);
    if (c->movedAt && sceneFrameStamp - c->movedAt < DYNAMIC_SYNCS)
    {
        if (c->inChunk) { chunks[c->chunk].dirty = true; c->inChunk = false; }
        if (!c->dynamic || geomChanged) { DropDynamic(c); BuildDynamic(c); }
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

static void MergeMats(int *into, int *n, const int *add, int addN)
{
    for (int k = 0; k < addN; k++)
    {
        bool seen = false;
        for (int q = 0; q < *n; q++) if (into[q] == add[k]) { seen = true; break; }
        if (seen) continue;
        if (*n < MAX_CHUNK_MATS) into[(*n)++] = add[k];
        else { static bool warned = false; if (!warned) TraceLog(LOG_WARNING, "SCENE: more than %d materials in one area: some are not drawn", MAX_CHUNK_MATS); warned = true; }
    }
}

// One batch per material and shadow group (CastGroup) of the objects in the chunk
static void RebuildChunk(int ch)
{
    int mats[3][MAX_CHUNK_MATS], nm[3] = { 0, 0, 0 };
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
        if (!c->inChunk || c->chunk != ch) continue;
        int om[MAX_CHUNK_MATS];
        int n = MaterialsOf(Scene_Geometry(i), om, false);  // blended parts are drawn on their own
        int g = CastGroup(c);
        MergeMats(mats[g], &nm[g], om, n);
    }
    FreeChunk(&chunks[ch]);
    chunks[ch].batch = (Batch *)calloc(nm[0] + nm[1] + nm[2] > 0 ? nm[0] + nm[1] + nm[2] : 1, sizeof(Batch));
    for (int g = 0; g < 3 && chunks[ch].batch; g++)
        for (int k = 0; k < nm[g]; k++)
        {
            MeshBuilder b; MB_Init(&b);
            BoundingBox box = { { 1e9f, 1e9f, 1e9f }, { -1e9f, -1e9f, -1e9f } };
            for (int i = 0; i < sceneObjCount; i++)
            {
                ObjCache *c = &sceneCache[i];
                if (!c->inChunk || c->chunk != ch || CastGroup(c) != g) continue;
                int before = b.count;
                MB_AppendBuilderMat(&b, Scene_Geometry(i), c->chunkWorld, mats[g][k]);
                if (b.count == before) continue;
                BoundingBox wb = WorldBox(c->bounds, c->chunkWorld);
                box.min = Vector3Min(box.min, wb.min); box.max = Vector3Max(box.max, wb.max);
            }
            if (b.count == 0) { MB_Free(&b); continue; }
            chunks[ch].batch[chunks[ch].count++] = (Batch){ mats[g][k], g > 0, g == 2, UploadForMaterial(&b, mats[g][k]), box };     // drawn only: no CPU copy
        }
    chunks[ch].dirty = false;
    chunkRebuilds++;
}


// Static objects baked into a chunk drop their kept geometry (the GPU batch has it): a chunk rebuild,
// starting to move or a pick builds it again (Scene_Geometry), and the next sync drops it again.
// Keeping it all costs about 37 bytes a vertex: 75 MB for the sample scene. ch: only the objects of
// that chunk (right after it was rebuilt, so a full rebuild never holds every object's copy and
// every batch at once), -1: all of them.
static void DropBatchedGeometry(int ch)
{
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
        if (!sceneObjs[i].alive || (!c->inChunk && !c->instanced) || (ch >= 0 && (!c->inChunk || c->chunk != ch))) continue;
        if (c->dynamic || !c->hasGeom || c->geoDropped || !c->blendBuilt) continue;
        MB_Free(&c->geo.mesh);
        c->geoDropped = true;
    }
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
    Inst_Count();
    for (int i = 0; i < sceneObjCount; i++) UpdateObjectChunk(i);
    Inst_Finish();
    for (int ch = 0; ch < CH_N*CH_N; ch++) if (chunks[ch].dirty) { RebuildChunk(ch); DropBatchedGeometry(ch); }
    DropBatchedGeometry(-1);
    Collision_Gather();
    if (syncCallback) syncCallback();
}

int Scene_VertexCount(void)
{
    int n = 0;
    for (int c = 0; c < CH_N*CH_N; c++) for (int k = 0; k < chunks[c].count; k++) n += chunks[c].batch[k].mesh.vertexCount;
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

typedef struct BlendItem { int obj; float dist; } BlendItem;
static int FartherFirst(const void *a, const void *b)
{
    float d = ((const BlendItem *)b)->dist - ((const BlendItem *)a)->dist;
    return d > 0 ? 1 : (d < 0 ? -1 : 0);
}

void Scene_DrawBlended(Vector3 camPos)
{
    if (Render_InShadowPass()) return;              // blended parts cast no shadows
    static BlendItem items[MAX_OBJECTS];
    int n = 0;
    for (int i = 0; i < sceneObjCount; i++)
    {
        const ObjCache *c = &sceneCache[i];
        if (!c->blendCount || !sceneObjs[i].alive || !c->effVisible) continue;
        if (!Render_BoxVisible(WorldBox(c->bounds, c->world))) continue;
        Vector3 p = { c->world.m12, c->world.m13, c->world.m14 };
        items[n++] = (BlendItem){ i, Vector3DistanceSqr(p, camPos) };
    }
    if (n == 0) return;
    qsort(items, n, sizeof(BlendItem), FartherFirst);
    rlDrawRenderBatchActive();
    rlDisableDepthMask();                           // behind each other they all show
    for (int k = 0; k < n; k++)
    {
        const ObjCache *c = &sceneCache[items[k].obj];
        for (int q = 0; q < c->blendCount; q++) DrawPartMat(c->blendMesh[q], c->world, WHITE, c->blendMat[q]);
    }
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
}

void Scene_Draw(Vector3 camPos, float glow)
{
    bool shadow = Render_InShadowPass();
    Matrix I = MatrixIdentity();
    SetMat(0.12f, 20.0f, 0.0f, (Vector3){ 0 });
    for (int c = 0; c < CH_N*CH_N; c++)
        for (int k = 0; k < chunks[c].count; k++)
        {
            const Batch *b = &chunks[c].batch[k];
            if (shadow && (!b->cast || (b->small && TooSmallToCast(SMALL_CASTER)))) continue;
            if (!Render_BoxVisible(b->box)) continue;
            DrawPartMat(b->mesh, I, WHITE, b->mat);
        }
    Inst_Draw(camPos, shadow);                      // repeated models, still or moving
    for (int i = 0; i < sceneObjCount; i++)          // moving objects
    {
        const ObjCache *c = &sceneCache[i];
        if (!c->dynamic || (!c->dynCast && shadow)) continue;
        BoundingBox wb = WorldBox(c->bounds, c->world);
        if ((shadow && TooSmallToCast(BoxSize(wb))) || !Render_BoxVisible(wb)) continue;
        for (int k = 0; k < c->dynCount; k++) DrawPartMat(c->dynMesh[k], c->world, WHITE, c->dynMat[k]);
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
        if (RayMesh(Scene_Geometry(i), lo, ld, &bestT)) best = i;
    }
    if (idOut) *idOut = best;
    if (distOut) *distOut = bestT;
    return best >= 0;
}

