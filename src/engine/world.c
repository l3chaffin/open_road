// World: noise, the terrain and path caches, and World_Update. The Terrain, Path, Water and
// WorldEnvironment components are in world_components.c (see world_internal.h for the other files).
//
// Terrain and paths are not batched like other geometry: they are large, and they depend on each
// other and on Lua files, so World_Update (called by Scene_Sync after transforms) keeps a cache
// for each and rebuilds it in this order when something it depends on changed:
//   1. terrain base heights   height(node, x, z) of the terrain's file, on its grid
//   2. path samples           the curve through the path's children; heights follow step 1
//   3. terrain surface        step 1 flattened toward the paths, then colors and the mesh
//   4. road meshes            laid on the surface from step 3
// Each cache keeps a key (a hash of everything it was built from) and is rebuilt when the key
// changes. The meshes are drawn by the components' draw hooks; water and clouds are drawn after
// the opaque scene by Scene_DrawTransparent.
#include "world_internal.h"

// ----------------------------------------------------------------------------
// Noise
// ----------------------------------------------------------------------------
float Noise_Value(float x, float z)
{
    int ix = (int)floorf(x), iz = (int)floorf(z);
    float fx = x - ix, fz = z - iz;
    float a = Hash2(ix, iz), b = Hash2(ix + 1, iz), c = Hash2(ix, iz + 1), d = Hash2(ix + 1, iz + 1);
    float ux = fx*fx*(3 - 2*fx), uz = fz*fz*(3 - 2*fz);
    return Lerp(Lerp(a, b, ux), Lerp(c, d, ux), uz)*2.0f - 1.0f;
}

float Noise_Fbm(float x, float z, int octaves)
{
    if (octaves < 1) octaves = 1;
    if (octaves > 12) octaves = 12;
    float sum = 0, amp = 1, f = 1, norm = 0;
    for (int i = 0; i < octaves; i++)
    {
        sum += amp*Noise_Value(x*f + i*17.3f, z*f - i*9.1f);
        norm += amp;
        amp *= 0.5f; f *= 2.03f;
    }
    return sum/norm;
}

unsigned long long World_Hash(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

// ----------------------------------------------------------------------------
// Caches
// ----------------------------------------------------------------------------


TerrainState worldTerrains[MAX_TERRAINS];
PathState worldPaths[MAX_PATHS];

static void FreeTerrain(TerrainState *t)
{
    free(t->base); free(t->h);
    if (t->mesh.vertexCount) UnloadMesh(t->mesh);
    memset(t, 0, sizeof(*t));
}

void World_FreePathMesh(PathState *p)
{
    if (p->mesh.vertexCount) UnloadMesh(p->mesh);
    memset(&p->mesh, 0, sizeof(Mesh));
}

static void FreePath(PathState *p)
{
    free(p->p); free(p->s);
    World_FreePathMesh(p);
    memset(p, 0, sizeof(*p));
}

void World_Clear(void)
{
    for (int i = 0; i < MAX_TERRAINS; i++) if (worldTerrains[i].used) FreeTerrain(&worldTerrains[i]);
    for (int i = 0; i < MAX_PATHS; i++) if (worldPaths[i].used) FreePath(&worldPaths[i]);
}

TerrainState *World_TerrainOf(int id) { for (int i = 0; i < MAX_TERRAINS; i++) if (worldTerrains[i].used && worldTerrains[i].id == id) return &worldTerrains[i]; return NULL; }
PathState *World_PathOf(int id) { for (int i = 0; i < MAX_PATHS; i++) if (worldPaths[i].used && worldPaths[i].id == id) return &worldPaths[i]; return NULL; }

// ----------------------------------------------------------------------------
// Update (Scene_Sync)
// ----------------------------------------------------------------------------
static bool Wanted(const Object *o, int type) { return o && Obj_Comp(o, type) && Scene_EffectiveVisible(o->id); }

bool World_Update(void)
{
    bool groundChanged = false;
    // Forget nodes that were deleted, hidden or lost the component
    for (int i = 0; i < MAX_TERRAINS; i++)
        if (worldTerrains[i].used && !Wanted(Scene_Get(worldTerrains[i].id), COMP_TERRAIN)) { FreeTerrain(&worldTerrains[i]); groundChanged = true; }
    for (int i = 0; i < MAX_PATHS; i++)
        if (worldPaths[i].used && !Wanted(Scene_Get(worldPaths[i].id), COMP_PATH)) FreePath(&worldPaths[i]);
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        Object *o = Scene_Get(id);
        if (Wanted(o, COMP_TERRAIN) && !World_TerrainOf(id))
            for (int i = 0; i < MAX_TERRAINS; i++) if (!worldTerrains[i].used) { worldTerrains[i].used = true; worldTerrains[i].id = id; worldTerrains[i].baseKey = worldTerrains[i].finalKey = 0; break; }
        if (Wanted(o, COMP_PATH) && !World_PathOf(id))
            for (int i = 0; i < MAX_PATHS; i++) if (!worldPaths[i].used) { worldPaths[i].used = true; worldPaths[i].id = id; worldPaths[i].key = worldPaths[i].meshKey = 0; break; }
    }

    // 1. Base heights
    unsigned long long baseAll = HASH0;
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        TerrainState *t = &worldTerrains[i];
        if (!t->used) continue;
        Object *o = Scene_Get(t->id);
        TerrainData *td = TERRAIN_DATA(o);
        td->resolution = td->resolution < 2 ? 2 : (td->resolution > 1024 ? 1024 : td->resolution);
        Script_SyncParams(td->path, td->params, &td->paramCount);
        Vector3 c = Scene_WorldPos(t->id);
        int version = td->path[0] ? Script_FileVersion(td->path) : 0;
        unsigned long long k = World_Hash(HASH0, td->path, sizeof(td->path));
        k = World_Hash(k, &td->size, sizeof(float)); k = World_Hash(k, &td->resolution, sizeof(int));
        k = World_Hash(k, td->params, sizeof(ProcParam)*td->paramCount); k = World_Hash(k, &c, sizeof(c)); k = World_Hash(k, &version, sizeof(int));
        if (k == 0) k = 1;
        if (k != t->baseKey) { World_BuildBase(t, o, td); t->baseKey = k; }
        baseAll = World_Hash(baseAll, &k, sizeof(k));
    }

    // 2. Path samples
    static Vector3 pts[4096];
    unsigned long long flatAll = HASH0;
    for (int i = 0; i < MAX_PATHS; i++)
    {
        PathState *ps = &worldPaths[i];
        if (!ps->used) continue;
        const PathData *d = PATH_DATA(Scene_Get(ps->id));
        int m = World_ControlPoints(ps->id, pts, 4096);
        unsigned long long k = World_Hash(HASH0, d, sizeof(PathData));
        k = World_Hash(k, pts, sizeof(Vector3)*m);
        if (d->followTerrain) k = World_Hash(k, &baseAll, sizeof(baseAll));
        if (k == 0) k = 1;
        if (k != ps->key) { World_Resample(ps, d, pts, m); ps->key = k; }
        if (ps->d.flatten) flatAll = World_Hash(flatAll, &k, sizeof(k));
    }

    // 3. Terrain surface
    unsigned long long surfAll = HASH0;
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        TerrainState *t = &worldTerrains[i];
        if (!t->used) continue;
        Object *o = Scene_Get(t->id);
        const TerrainData *td = TERRAIN_DATA(o);
        unsigned long long k = World_Hash(t->baseKey, &flatAll, sizeof(flatAll));
        k = World_Hash(k, &td->color, sizeof(Color));
        if (k == 0) k = 1;
        if (k != t->finalKey) { World_BuildSurface(t, o, td); t->finalKey = k; groundChanged = true; }
        surfAll = World_Hash(surfAll, &k, sizeof(k));
    }

    // 4. Road meshes
    for (int i = 0; i < MAX_PATHS; i++)
    {
        PathState *ps = &worldPaths[i];
        if (!ps->used) continue;
        unsigned long long k = ps->key;
        if (ps->d.followTerrain) k = World_Hash(k, &surfAll, sizeof(surfAll));
        if (k == 0) k = 1;
        if (k != ps->meshKey) { World_BuildRoad(ps); ps->meshKey = k; }
    }
    return groundChanged;
}

