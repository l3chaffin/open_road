// World: terrain height queries and building terrain surfaces
#include "world_internal.h"

// ----------------------------------------------------------------------------
// Height queries (they match the mesh's triangles exactly)
// ----------------------------------------------------------------------------
static bool Inside(const TerrainState *t, float x, float z)
{
    float e = (t->n - 1)*t->step;
    return x >= t->x0 && z >= t->z0 && x <= t->x0 + e && z <= t->z0 + e;
}

static float GridAt(const TerrainState *t, const float *g, float x, float z)
{
    int n = t->n;
    float gx = Clamp((x - t->x0)/t->step, 0.0f, n - 1.001f), gz = Clamp((z - t->z0)/t->step, 0.0f, n - 1.001f);
    int ix = (int)gx, iz = (int)gz;
    float fx = gx - ix, fz = gz - iz;
    float h00 = g[iz*n + ix], h10 = g[iz*n + ix + 1], h01 = g[(iz + 1)*n + ix], h11 = g[(iz + 1)*n + ix + 1];
    if (fx >= fz) return h00 + fx*(h10 - h00) + fz*(h11 - h10);
    return h00 + fz*(h01 - h00) + fx*(h11 - h01);
}

bool Terrain_HeightAt(float x, float z, float *h)
{
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        const TerrainState *t = &worldTerrains[i];
        if (t->used && t->h && Inside(t, x, z)) { *h = GridAt(t, t->h, x, z); return true; }
    }
    return false;
}

// Before paths flattened it (paths follow these heights)
bool World_BaseHeightAt(float x, float z, float *h)
{
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        const TerrainState *t = &worldTerrains[i];
        if (t->used && t->base && Inside(t, x, z)) { *h = t->y0 + GridAt(t, t->base, x, z); return true; }
    }
    return false;
}

Vector3 Scene_GroundNormal(float x, float z)
{
    float e = 0.75f;
    float hl = Scene_GroundHeight(x - e, z), hr = Scene_GroundHeight(x + e, z);
    float hd = Scene_GroundHeight(x, z - e), hu = Scene_GroundHeight(x, z + e);
    return Vector3Normalize((Vector3){ hl - hr, 2*e, hd - hu });
}

Vector3 World_TerrainNormal(float x, float z)
{
    float e = 0.75f, hl, hr, hd, hu;
    if (!Terrain_HeightAt(x - e, z, &hl) || !Terrain_HeightAt(x + e, z, &hr) || !Terrain_HeightAt(x, z - e, &hd) || !Terrain_HeightAt(x, z + e, &hu))
        return (Vector3){ 0, 1, 0 };
    return Vector3Normalize((Vector3){ hl - hr, 2*e, hd - hu });
}

// ----------------------------------------------------------------------------
// Terrain
// ----------------------------------------------------------------------------
static Color DefaultColor(Color grass, float x, float z, float slope)
{
    float n1 = Noise_Fbm(x*0.03f + 50, z*0.03f, 4);
    Color c = LerpColor(LerpColor(grass, BLACK, 0.2f), LerpColor(grass, WHITE, 0.15f), n1*0.5f + 0.5f);
    if (slope > 0.26f) c = LerpColor(c, (Color){ 118, 108, 100, 255 }, (slope - 0.26f)*3.5f);
    float j = (Hash2((int)(x*3.1f), (int)(z*2.7f)) - 0.5f)*12.0f;
    c.r = (unsigned char)Clamp(c.r + j, 0, 255); c.g = (unsigned char)Clamp(c.g + j, 0, 255); c.b = (unsigned char)Clamp(c.b + j*0.5f, 0, 255);
    return c;
}

void World_BuildBase(TerrainState *t, const Object *o, const TerrainData *td)
{
    int n = td->resolution + 1;
    float size = fmaxf(td->size, 1.0f);
    Vector3 c = Scene_WorldPos(o->id);
    if (t->n != n) { free(t->base); free(t->h); t->base = NULL; t->h = NULL; }
    t->n = n;
    t->step = size/(n - 1);
    t->x0 = c.x - size*0.5f; t->z0 = c.z - size*0.5f; t->y0 = c.y;
    if (!t->base) t->base = (float *)malloc(sizeof(float)*n*n);
    if (!t->base) { TraceLog(LOG_WARNING, "TERRAIN: out of memory (%d x %d points)", n, n); return; }
    bool ok = td->path[0] && Script_HasFunction(td->path, "height") &&
              Script_EvalHeights(o->id, td->path, n, t->x0, t->z0, t->step, t->base);
    if (!ok) memset(t->base, 0, sizeof(float)*n*n);
}

// Flattens toward the worldPaths, then colors and the mesh
void World_BuildSurface(TerrainState *t, const Object *o, const TerrainData *td)
{
    int n = t->n, N = n*n;
    if (!t->base) return;               // World_BuildBase ran out of memory
    if (!t->h) t->h = (float *)malloc(sizeof(float)*N);
    float *dist = (float *)malloc(sizeof(float)*N), *ph = (float *)malloc(sizeof(float)*N), *w = (float *)calloc(N, sizeof(float));
    Vector3 *nrm = (Vector3 *)malloc(sizeof(Vector3)*N);
    Color *col = (Color *)malloc(sizeof(Color)*N);
    if (!t->h || !dist || !ph || !w || !nrm || !col)
    {
        TraceLog(LOG_WARNING, "TERRAIN: out of memory (%d x %d points)", n, n);
        free(dist); free(ph); free(w); free(nrm); free(col);
        return;
    }
    for (int i = 0; i < N; i++) { t->h[i] = t->y0 + t->base[i]; dist[i] = 1e6f; }
    for (int pi = 0; pi < MAX_PATHS; pi++)
    {
        const PathState *ps = &worldPaths[pi];
        if (!ps->used || !ps->d.flatten || ps->count < 2) continue;
        float full = World_FlattenFull(&ps->d), end = full + fmaxf(ps->d.falloff, 0.01f);
        for (int k = 0; k < World_Segments(ps); k++)
        {
            Vector3 a = ps->p[k], b = ps->p[(k + 1) % ps->count];
            int ix0 = (int)floorf((fminf(a.x, b.x) - end - t->x0)/t->step), ix1 = (int)ceilf((fmaxf(a.x, b.x) + end - t->x0)/t->step);
            int iz0 = (int)floorf((fminf(a.z, b.z) - end - t->z0)/t->step), iz1 = (int)ceilf((fmaxf(a.z, b.z) + end - t->z0)/t->step);
            if (ix0 < 0) ix0 = 0;
            if (iz0 < 0) iz0 = 0;
            if (ix1 > n - 1) ix1 = n - 1;
            if (iz1 > n - 1) iz1 = n - 1;
            for (int iz = iz0; iz <= iz1; iz++)
                for (int ix = ix0; ix <= ix1; ix++)
                {
                    int i = iz*n + ix;
                    float tt, d = World_SegClosest(ps, k, t->x0 + ix*t->step, t->z0 + iz*t->step, &tt);
                    if (d >= dist[i]) continue;
                    dist[i] = d;
                    ph[i] = Lerp(a.y, b.y, tt);
                    w[i] = 1.0f - SmoothStep01(full, end, d);
                }
        }
    }
    t->hMin = 1e30f; t->hMax = -1e30f;
    for (int i = 0; i < N; i++)
    {
        if (w[i] > 0) t->h[i] = Lerp(t->h[i], ph[i], w[i]);
        t->hMin = fminf(t->hMin, t->h[i]); t->hMax = fmaxf(t->hMax, t->h[i]);
    }

    // Normals and slopes
    float *slope = ph, *rel = w;                    // reuse: the path heights and weights are done
    for (int iz = 0; iz < n; iz++)
        for (int ix = 0; ix < n; ix++)
        {
            int x0 = ix > 0 ? ix - 1 : ix, x1 = ix < n - 1 ? ix + 1 : ix;
            int z0 = iz > 0 ? iz - 1 : iz, z1 = iz < n - 1 ? iz + 1 : iz;
            float dx = (t->h[iz*n + x1] - t->h[iz*n + x0])/((x1 - x0)*t->step);
            float dz = (t->h[z1*n + ix] - t->h[z0*n + ix])/((z1 - z0)*t->step);
            Vector3 nn = Vector3Normalize((Vector3){ -dx, 1, -dz });
            nrm[iz*n + ix] = nn;
            slope[iz*n + ix] = 1.0f - nn.y;
            rel[iz*n + ix] = t->h[iz*n + ix] - t->y0;
        }
    bool scripted = td->path[0] && Script_HasFunction(td->path, "ground_color") &&
                    Script_EvalColors(o->id, td->path, n, t->x0, t->z0, t->step, rel, slope, dist, col);
    if (!scripted)
        for (int iz = 0; iz < n; iz++)
            for (int ix = 0; ix < n; ix++)
                col[iz*n + ix] = DefaultColor(td->color, t->x0 + ix*t->step, t->z0 + iz*t->step, slope[iz*n + ix]);

    MeshBuilder b; MB_Init(&b);
    for (int iz = 0; iz < n - 1; iz++)
        for (int ix = 0; ix < n - 1; ix++)
        {
            int i00 = iz*n + ix, i10 = i00 + 1, i01 = i00 + n, i11 = i01 + 1;
            #define P(i, ix_, iz_) (Vector3){ t->x0 + (ix_)*t->step, t->h[i], t->z0 + (iz_)*t->step }
            Vector3 p00 = P(i00, ix, iz), p10 = P(i10, ix + 1, iz), p01 = P(i01, ix, iz + 1), p11 = P(i11, ix + 1, iz + 1);
            #undef P
            MB_Tri(&b, p00, p11, p10, nrm[i00], nrm[i11], nrm[i10], col[i00], col[i11], col[i10]);
            MB_Tri(&b, p00, p01, p11, nrm[i00], nrm[i01], nrm[i11], col[i00], col[i01], col[i11]);
        }
    if (t->mesh.vertexCount) UnloadMesh(t->mesh);
    MB_DropTangents(&b);                // drawn without a normal map
    t->mesh = MB_BuildGpuOnly(&b);      // only drawn: heights are read from t->h
    free(dist); free(ph); free(w); free(nrm); free(col);
}

