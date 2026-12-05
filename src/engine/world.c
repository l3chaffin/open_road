// World: the Terrain, Path, Water and WorldEnvironment components and classes.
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
#include "internal.h"

#define MAX_TERRAINS    8
#define MAX_PATHS       64
#define SMOOTH_PASSES   6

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

#define HASH0 1469598103934665603ull
static unsigned long long Hash(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

// ----------------------------------------------------------------------------
// Caches
// ----------------------------------------------------------------------------
typedef struct TerrainState {
    bool used;
    int id;
    unsigned long long baseKey, finalKey;
    int n;                      // vertices per side
    float x0, z0, y0, step;     // corner, the node's height, cell size
    float *base;                // heights from the file, relative to y0
    float *h;                   // world heights of the surface (after paths); NULL until built
    float hMin, hMax;
    Mesh mesh;
} TerrainState;

typedef struct PathState {
    bool used;
    int id;
    unsigned long long key, meshKey;
    PathData d;                 // the values it was sampled with
    int count;
    Vector3 *p;                 // samples; y is the path's height
    float *s;                   // meters along the path at each sample
    float length;
    Mesh mesh;
} PathState;

static TerrainState terrains[MAX_TERRAINS];
static PathState paths[MAX_PATHS];

static void FreeTerrain(TerrainState *t)
{
    free(t->base); free(t->h);
    if (t->mesh.vertexCount) UnloadMesh(t->mesh);
    memset(t, 0, sizeof(*t));
}

static void FreePathMesh(PathState *p)
{
    if (p->mesh.vertexCount) UnloadMesh(p->mesh);
    memset(&p->mesh, 0, sizeof(Mesh));
}

static void FreePath(PathState *p)
{
    free(p->p); free(p->s);
    FreePathMesh(p);
    memset(p, 0, sizeof(*p));
}

void World_Clear(void)
{
    for (int i = 0; i < MAX_TERRAINS; i++) if (terrains[i].used) FreeTerrain(&terrains[i]);
    for (int i = 0; i < MAX_PATHS; i++) if (paths[i].used) FreePath(&paths[i]);
}

static TerrainState *TerrainOf(int id) { for (int i = 0; i < MAX_TERRAINS; i++) if (terrains[i].used && terrains[i].id == id) return &terrains[i]; return NULL; }
static PathState *PathOf(int id) { for (int i = 0; i < MAX_PATHS; i++) if (paths[i].used && paths[i].id == id) return &paths[i]; return NULL; }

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
        const TerrainState *t = &terrains[i];
        if (t->used && t->h && Inside(t, x, z)) { *h = GridAt(t, t->h, x, z); return true; }
    }
    return false;
}

// Before paths flattened it (paths follow these heights)
static bool BaseHeightAt(float x, float z, float *h)
{
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        const TerrainState *t = &terrains[i];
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

static Vector3 TerrainNormal(float x, float z)
{
    float e = 0.75f, hl, hr, hd, hu;
    if (!Terrain_HeightAt(x - e, z, &hl) || !Terrain_HeightAt(x + e, z, &hr) || !Terrain_HeightAt(x, z - e, &hd) || !Terrain_HeightAt(x, z + e, &hu))
        return (Vector3){ 0, 1, 0 };
    return Vector3Normalize((Vector3){ hl - hr, 2*e, hd - hu });
}

// ----------------------------------------------------------------------------
// Paths
// ----------------------------------------------------------------------------
static Vector3 CatmullRom(Vector3 p0, Vector3 p1, Vector3 p2, Vector3 p3, float t)
{
    float t2 = t*t, t3 = t2*t;
    Vector3 r;
    r.x = 0.5f*(2*p1.x + (-p0.x + p2.x)*t + (2*p0.x - 5*p1.x + 4*p2.x - p3.x)*t2 + (-p0.x + 3*p1.x - 3*p2.x + p3.x)*t3);
    r.y = 0.5f*(2*p1.y + (-p0.y + p2.y)*t + (2*p0.y - 5*p1.y + 4*p2.y - p3.y)*t2 + (-p0.y + 3*p1.y - 3*p2.y + p3.y)*t3);
    r.z = 0.5f*(2*p1.z + (-p0.z + p2.z)*t + (2*p0.z - 5*p1.z + 4*p2.z - p3.z)*t2 + (-p0.z + 3*p1.z - 3*p2.z + p3.z)*t3);
    return r;
}

static float Dist2D(Vector3 a, Vector3 b) { return sqrtf((a.x - b.x)*(a.x - b.x) + (a.z - b.z)*(a.z - b.z)); }

// The control points: the path's children that have a transform, in scene-tree order
static int ControlPoints(int id, Vector3 *out, int max)
{
    static int kids[MAX_OBJECTS];
    int n = Scene_Children(id, kids, MAX_OBJECTS), m = 0;
    for (int i = 0; i < n && m < max; i++)
        if (Scene_Class(Scene_Get(kids[i])->cls)->hasTransform) out[m++] = Scene_WorldPos(kids[i]);
    return m;
}

static void Resample(PathState *ps, const PathData *d, const Vector3 *pts, int m)
{
    free(ps->p); free(ps->s);
    ps->p = NULL; ps->s = NULL; ps->count = 0; ps->length = 0;
    ps->d = *d;
    if (m < 2) return;
    bool closed = d->closed && m >= 3;
    ps->d.closed = closed;
    float spacing = fmaxf(d->spacing, 0.25f);
    int segs = closed ? m : m - 1, cap = 64, n = 0;
    Vector3 *p = (Vector3 *)malloc(sizeof(Vector3)*cap);
    for (int k = 0; k < segs; k++)
    {
        Vector3 p0 = pts[closed ? (k - 1 + m) % m : (k > 0 ? k - 1 : 0)], p1 = pts[k], p2 = pts[(k + 1) % m];
        Vector3 p3 = pts[closed ? (k + 2) % m : (k + 2 < m ? k + 2 : m - 1)];
        int steps = (int)ceilf(Vector3Distance(p1, p2)/spacing);
        if (steps < 1) steps = 1;
        if (steps > 100000) steps = 100000;
        for (int j = 0; j < steps; j++)
        {
            if (n >= cap) { cap *= 2; p = (Vector3 *)realloc(p, sizeof(Vector3)*cap); }
            p[n++] = CatmullRom(p0, p1, p2, p3, (float)j/steps);
        }
    }
    if (!closed) { if (n >= cap) { cap++; p = (Vector3 *)realloc(p, sizeof(Vector3)*cap); } p[n++] = pts[m - 1]; }
    float *s = (float *)malloc(sizeof(float)*n);
    s[0] = 0;
    for (int i = 1; i < n; i++) s[i] = s[i - 1] + Dist2D(p[i], p[i - 1]);
    float length = s[n - 1] + (closed ? Dist2D(p[n - 1], p[0]) : 0);

    // Heights: the terrain below (before paths flattened it), averaged along the path
    if (d->followTerrain)
    {
        for (int i = 0; i < n; i++) { float h; if (BaseHeightAt(p[i].x, p[i].z, &h)) p[i].y = h; }
        int w = (int)roundf(d->smoothing/fmaxf(length/n, 0.01f));
        if (w > n/2) w = n/2;
        if (w > 0)
        {
            float *tmp = (float *)malloc(sizeof(float)*n);
            for (int pass = 0; pass < SMOOTH_PASSES; pass++)
            {
                for (int i = 0; i < n; i++)
                {
                    float sum = 0;
                    for (int k = -w; k <= w; k++)
                    {
                        int j = i + k;
                        j = closed ? ((j % n) + n) % n : (j < 0 ? 0 : (j >= n ? n - 1 : j));
                        sum += p[j].y;
                    }
                    tmp[i] = sum/(2*w + 1);
                }
                for (int i = 0; i < n; i++) p[i].y = tmp[i];
            }
            free(tmp);
        }
    }
    for (int i = 0; i < n; i++) p[i].y = fmaxf(p[i].y, d->minHeight);
    ps->p = p; ps->s = s; ps->count = n; ps->length = length;
}

static int Segments(const PathState *ps) { return ps->count < 2 ? 0 : (ps->d.closed ? ps->count : ps->count - 1); }

// Closest point on segment k (horizontal): distance, the parameter along it
static float SegClosest(const PathState *ps, int k, float x, float z, float *tOut)
{
    Vector3 a = ps->p[k], b = ps->p[(k + 1) % ps->count];
    float abx = b.x - a.x, abz = b.z - a.z, l2 = abx*abx + abz*abz;
    float t = l2 > 1e-9f ? Clamp(((x - a.x)*abx + (z - a.z)*abz)/l2, 0.0f, 1.0f) : 0.0f;
    float qx = a.x + abx*t - x, qz = a.z + abz*t - z;
    *tOut = t;
    return sqrtf(qx*qx + qz*qz);
}

float Path_Length(int id) { const PathState *ps = PathOf(id); return ps ? ps->length : 0; }

bool Path_PointAt(int id, float s, Vector3 *pos, Vector3 *tangent)
{
    const PathState *ps = PathOf(id);
    if (!ps || ps->count < 2) return false;
    if (ps->d.closed) s = fmodf(fmodf(s, ps->length) + ps->length, ps->length);
    else s = Clamp(s, 0, ps->length);
    int lo = 0, hi = ps->count - 1;                 // the last sample at or before s
    while (lo < hi) { int mid = (lo + hi + 1)/2; if (ps->s[mid] <= s) lo = mid; else hi = mid - 1; }
    int k = lo;
    if (k >= Segments(ps)) k = Segments(ps) - 1;
    Vector3 a = ps->p[k], b = ps->p[(k + 1) % ps->count];
    float segLen = Dist2D(a, b);
    float t = segLen > 1e-6f ? Clamp((s - ps->s[k])/segLen, 0.0f, 1.0f) : 0.0f;
    if (pos) *pos = Vector3Lerp(a, b, t);
    if (tangent)
    {
        Vector3 dir = { b.x - a.x, 0, b.z - a.z };
        *tangent = Vector3Length(dir) > 1e-6f ? Vector3Normalize(dir) : (Vector3){ 0, 0, 1 };
    }
    return true;
}

float Path_Closest(int id, Vector3 p, Vector3 *point, float *s)
{
    const PathState *ps = PathOf(id);
    if (!ps || ps->count < 2) return -1;
    float best = 1e30f, bt = 0;
    int bk = 0;
    for (int k = 0; k < Segments(ps); k++)
    {
        Vector3 a = ps->p[k];
        float dx = p.x - a.x, dz = p.z - a.z;
        if (dx*dx + dz*dz > (best + 60.0f)*(best + 60.0f)) continue;    // samples are far closer than 60 m apart
        float t, d = SegClosest(ps, k, p.x, p.z, &t);
        if (d < best) { best = d; bk = k; bt = t; }
    }
    Vector3 a = ps->p[bk], b = ps->p[(bk + 1) % ps->count];
    if (point) *point = Vector3Lerp(a, b, bt);
    if (s) *s = ps->s[bk] + Dist2D(a, b)*bt;
    return best;
}

int Path_Nearest(Vector3 p, float *dist)
{
    int best = -1;
    float bd = 1e30f;
    for (int i = 0; i < MAX_PATHS; i++)
    {
        if (!paths[i].used) continue;
        float d = Path_Closest(paths[i].id, p, NULL, NULL);
        if (d >= 0 && d < bd) { bd = d; best = paths[i].id; }
    }
    if (dist) *dist = best >= 0 ? bd : -1;
    return best;
}

// Within this distance the terrain takes the path's height; it blends back by flattenEnd
static float FlattenFull(const PathData *d) { return (d->road ? d->width*0.5f + d->shoulder : 0.0f) + 0.2f; }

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

static void BuildBase(TerrainState *t, const Object *o, const TerrainData *td)
{
    int n = td->resolution + 1;
    float size = fmaxf(td->size, 1.0f);
    Vector3 c = Scene_WorldPos(o->id);
    if (t->n != n) { free(t->base); free(t->h); t->base = NULL; t->h = NULL; }
    t->n = n;
    t->step = size/(n - 1);
    t->x0 = c.x - size*0.5f; t->z0 = c.z - size*0.5f; t->y0 = c.y;
    if (!t->base) t->base = (float *)malloc(sizeof(float)*n*n);
    bool ok = td->path[0] && Script_HasFunction(td->path, "height") &&
              Script_EvalHeights(o->id, td->path, n, t->x0, t->z0, t->step, t->base);
    if (!ok) memset(t->base, 0, sizeof(float)*n*n);
}

// Flattens toward the paths, then colors and the mesh
static void BuildSurface(TerrainState *t, const Object *o, const TerrainData *td)
{
    int n = t->n, N = n*n;
    if (!t->h) t->h = (float *)malloc(sizeof(float)*N);
    float *dist = (float *)malloc(sizeof(float)*N), *ph = (float *)malloc(sizeof(float)*N), *w = (float *)calloc(N, sizeof(float));
    for (int i = 0; i < N; i++) { t->h[i] = t->y0 + t->base[i]; dist[i] = 1e6f; }
    for (int pi = 0; pi < MAX_PATHS; pi++)
    {
        const PathState *ps = &paths[pi];
        if (!ps->used || !ps->d.flatten || ps->count < 2) continue;
        float full = FlattenFull(&ps->d), end = full + fmaxf(ps->d.falloff, 0.01f);
        for (int k = 0; k < Segments(ps); k++)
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
                    float tt, d = SegClosest(ps, k, t->x0 + ix*t->step, t->z0 + iz*t->step, &tt);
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
    Vector3 *nrm = (Vector3 *)malloc(sizeof(Vector3)*N);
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
    Color *col = (Color *)malloc(sizeof(Color)*N);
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
    t->mesh = MB_Build(&b);
    free(dist); free(ph); free(w); free(nrm); free(col);
}

// ----------------------------------------------------------------------------
// Road mesh
// ----------------------------------------------------------------------------
static Vector3 SampleTangent(const PathState *ps, int i)
{
    int c = ps->count;
    int a = ps->d.closed ? (i - 1 + c) % c : (i > 0 ? i - 1 : 0);
    int b = ps->d.closed ? (i + 1) % c : (i < c - 1 ? i + 1 : c - 1);
    Vector3 t = { ps->p[b].x - ps->p[a].x, 0, ps->p[b].z - ps->p[a].z };
    return Vector3Length(t) > 1e-6f ? Vector3Normalize(t) : (Vector3){ 0, 0, 1 };
}

static Vector3 RoadVertex(const PathState *ps, Vector3 center, Vector3 right, float off, float lift)
{
    Vector3 q = { center.x + right.x*off, center.y, center.z + right.z*off };
    float h;
    if (ps->d.followTerrain && Terrain_HeightAt(q.x, q.z, &h)) q.y = h;
    q.y += lift;
    return q;
}

// A strip from offset o0 to o1 (meters to the right of the center) between samples i and i + 1
static void Strip(MeshBuilder *b, const PathState *ps, int i, float o0, float o1, float lift, Color col, int K)
{
    int i1 = (i + 1) % ps->count;
    Vector3 A = ps->p[i], B = ps->p[i1];
    Vector3 tA = SampleTangent(ps, i), tB = SampleTangent(ps, i1);
    Vector3 rA = { -tA.z, 0, tA.x }, rB = { -tB.z, 0, tB.x };
    bool terrain = ps->d.followTerrain;
    for (int k = 0; k < K; k++)
    {
        float a0 = Lerp(o0, o1, (float)k/K), a1 = Lerp(o0, o1, (float)(k + 1)/K);
        Vector3 v00 = RoadVertex(ps, A, rA, a0, lift), v01 = RoadVertex(ps, A, rA, a1, lift);
        Vector3 v10 = RoadVertex(ps, B, rB, a0, lift), v11 = RoadVertex(ps, B, rB, a1, lift);
        Vector3 n0 = terrain ? TerrainNormal(v00.x, v00.z) : (Vector3){ 0, 1, 0 };
        Vector3 n1 = terrain ? TerrainNormal(v11.x, v11.z) : (Vector3){ 0, 1, 0 };
        MB_Tri(b, v00, v11, v01, n0, n1, n0, col, col, col);
        MB_Tri(b, v00, v10, v11, n0, n1, n1, col, col, col);
    }
}

static void BuildRoad(PathState *ps)
{
    FreePathMesh(ps);
    if (!ps->d.road || ps->count < 2) return;
    const PathData *d = &ps->d;
    float hw = d->width*0.5f, sh = d->shoulder;
    MeshBuilder b; MB_Init(&b);
    for (int i = 0; i < Segments(ps); i++)
    {
        float j = (Hash2(i, 7) - 0.5f)*6.0f;
        Color asphalt = { (unsigned char)Clamp(d->asphalt.r + j, 0, 255), (unsigned char)Clamp(d->asphalt.g + j, 0, 255),
                          (unsigned char)Clamp(d->asphalt.b + j, 0, 255), 255 };
        Strip(&b, ps, i, -hw, hw, 0.10f, asphalt, 8);
        if (sh > 0)
        {
            Strip(&b, ps, i, -hw - sh, -hw, 0.06f, d->gravel, 2);
            Strip(&b, ps, i, hw, hw + sh, 0.06f, d->gravel, 2);
        }
        if (d->edgeLine.a > 0 && hw > 0.6f)
        {
            Strip(&b, ps, i, -hw + 0.25f, -hw + 0.45f, 0.13f, d->edgeLine, 1);
            Strip(&b, ps, i, hw - 0.45f, hw - 0.25f, 0.13f, d->edgeLine, 1);
        }
        if (d->centerLine.a > 0 && fmodf(ps->s[i], 7.0f) < 3.5f) Strip(&b, ps, i, -0.1f, 0.1f, 0.13f, d->centerLine, 1);
    }
    ps->mesh = MB_Build(&b);
}

// ----------------------------------------------------------------------------
// Update (Scene_Sync)
// ----------------------------------------------------------------------------
static bool Wanted(const Object *o, int type) { return o && Obj_Comp(o, type) && Scene_EffectiveVisible(o->id); }

bool World_Update(void)
{
    bool groundChanged = false;
    // Forget nodes that were deleted, hidden or lost the component
    for (int i = 0; i < MAX_TERRAINS; i++)
        if (terrains[i].used && !Wanted(Scene_Get(terrains[i].id), COMP_TERRAIN)) { FreeTerrain(&terrains[i]); groundChanged = true; }
    for (int i = 0; i < MAX_PATHS; i++)
        if (paths[i].used && !Wanted(Scene_Get(paths[i].id), COMP_PATH)) FreePath(&paths[i]);
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        Object *o = Scene_Get(id);
        if (Wanted(o, COMP_TERRAIN) && !TerrainOf(id))
            for (int i = 0; i < MAX_TERRAINS; i++) if (!terrains[i].used) { terrains[i].used = true; terrains[i].id = id; terrains[i].baseKey = terrains[i].finalKey = 0; break; }
        if (Wanted(o, COMP_PATH) && !PathOf(id))
            for (int i = 0; i < MAX_PATHS; i++) if (!paths[i].used) { paths[i].used = true; paths[i].id = id; paths[i].key = paths[i].meshKey = 0; break; }
    }

    // 1. Base heights
    unsigned long long baseAll = HASH0;
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        TerrainState *t = &terrains[i];
        if (!t->used) continue;
        Object *o = Scene_Get(t->id);
        TerrainData *td = TERRAIN_DATA(o);
        td->resolution = td->resolution < 2 ? 2 : (td->resolution > 1024 ? 1024 : td->resolution);
        Script_SyncParams(td->path, td->params, &td->paramCount);
        Vector3 c = Scene_WorldPos(t->id);
        int version = td->path[0] ? Script_FileVersion(td->path) : 0;
        unsigned long long k = Hash(HASH0, td->path, sizeof(td->path));
        k = Hash(k, &td->size, sizeof(float)); k = Hash(k, &td->resolution, sizeof(int));
        k = Hash(k, td->params, sizeof(ProcParam)*td->paramCount); k = Hash(k, &c, sizeof(c)); k = Hash(k, &version, sizeof(int));
        if (k == 0) k = 1;
        if (k != t->baseKey) { BuildBase(t, o, td); t->baseKey = k; }
        baseAll = Hash(baseAll, &k, sizeof(k));
    }

    // 2. Path samples
    static Vector3 pts[4096];
    unsigned long long flatAll = HASH0;
    for (int i = 0; i < MAX_PATHS; i++)
    {
        PathState *ps = &paths[i];
        if (!ps->used) continue;
        const PathData *d = PATH_DATA(Scene_Get(ps->id));
        int m = ControlPoints(ps->id, pts, 4096);
        unsigned long long k = Hash(HASH0, d, sizeof(PathData));
        k = Hash(k, pts, sizeof(Vector3)*m);
        if (d->followTerrain) k = Hash(k, &baseAll, sizeof(baseAll));
        if (k == 0) k = 1;
        if (k != ps->key) { Resample(ps, d, pts, m); ps->key = k; }
        if (ps->d.flatten) flatAll = Hash(flatAll, &k, sizeof(k));
    }

    // 3. Terrain surface
    unsigned long long surfAll = HASH0;
    for (int i = 0; i < MAX_TERRAINS; i++)
    {
        TerrainState *t = &terrains[i];
        if (!t->used) continue;
        Object *o = Scene_Get(t->id);
        const TerrainData *td = TERRAIN_DATA(o);
        unsigned long long k = Hash(t->baseKey, &flatAll, sizeof(flatAll));
        k = Hash(k, &td->color, sizeof(Color));
        if (k == 0) k = 1;
        if (k != t->finalKey) { BuildSurface(t, o, td); t->finalKey = k; groundChanged = true; }
        surfAll = Hash(surfAll, &k, sizeof(k));
    }

    // 4. Road meshes
    for (int i = 0; i < MAX_PATHS; i++)
    {
        PathState *ps = &paths[i];
        if (!ps->used) continue;
        unsigned long long k = ps->key;
        if (ps->d.followTerrain) k = Hash(k, &surfAll, sizeof(surfAll));
        if (k == 0) k = 1;
        if (k != ps->meshKey) { BuildRoad(ps); ps->meshKey = k; }
    }
    return groundChanged;
}

// ----------------------------------------------------------------------------
// Water, clouds, environment
// ----------------------------------------------------------------------------
const EnvironmentData *Scene_Environment(void)
{
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (o && Obj_Comp(o, COMP_ENVIRONMENT) && Scene_EffectiveVisible(id)) return ENVIRONMENT_DATA(o);
    }
    return NULL;
}

static Mesh cloudMesh, waterQuad;
static unsigned long long cloudKey;

static void BuildClouds(const EnvironmentData *e)
{
    if (cloudMesh.vertexCount) UnloadMesh(cloudMesh);
    memset(&cloudMesh, 0, sizeof(Mesh));
    Rng r = { (unsigned int)e->cloudSeed*2654435761u + 12345u };
    float spread = fmaxf(e->cloudSpread, 1.0f);
    MeshBuilder b; MB_Init(&b);
    for (int c = 0; c < e->clouds; c++)
    {
        float a = RngF(&r, 0, 2*PI), rad = RngF(&r, spread*0.07f, spread);
        Vector3 cc = { cosf(a)*rad, e->cloudHeight + RngF(&r, -30, 30), sinf(a)*rad };
        int n = 5 + RngI(&r, 5);
        for (int k = 0; k < n; k++)
        {
            float s = RngF(&r, 10, 22);
            Vector3 p = { cc.x + RngF(&r, -28, 28), cc.y + RngF(&r, -3, 5), cc.z + RngF(&r, -14, 14) };
            MB_Append(&b, prim.sphereLo, TRS(p, (Vector3){ 0, RngF(&r, 0, 6), 0 }, (Vector3){ s*1.4f, s*0.55f, s }), WHITE);
        }
    }
    cloudMesh = MB_Build(&b);
}

void Scene_DrawTransparent(const Env *env)
{
    if (Render_InShadowPass()) return;
    int cap = Scene_Capacity();
    // Clouds of the first visible environment, slowly turning around it
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !Obj_Comp(o, COMP_ENVIRONMENT) || !Scene_EffectiveVisible(id)) continue;
        const EnvironmentData *e = ENVIRONMENT_DATA(o);
        unsigned long long k = Hash(HASH0, &e->clouds, sizeof(int));
        k = Hash(k, &e->cloudSeed, sizeof(int)); k = Hash(k, &e->cloudHeight, sizeof(float)); k = Hash(k, &e->cloudSpread, sizeof(float));
        if (k != cloudKey || (!cloudMesh.vertexCount && e->clouds > 0)) { BuildClouds(e); cloudKey = k; }
        if (e->clouds > 0 && cloudMesh.vertexCount)
        {
            float day = 1.0f - env->night;
            SetMat(0.0f, 1.0f, 0.0f, (Vector3){ 0.12f*day, 0.12f*day, 0.13f*day });
            SetFogScale(0.12f);
            Vector3 c = Scene_WorldPos(id);
            DrawPart(cloudMesh, MatrixMultiply(MatrixRotateY(env->time*0.004f), MatrixTranslate(c.x, c.y, c.z)), WHITE);
            SetFogScale(1.0f);
        }
        break;
    }
    // Water planes
    if (!waterQuad.vertexCount)
    {
        MeshBuilder b; MB_Init(&b);
        Vector3 up = { 0, 1, 0 };
        Color w = WHITE;
        MB_Tri(&b, (Vector3){ -0.5f, 0, -0.5f }, (Vector3){ 0.5f, 0, 0.5f }, (Vector3){ 0.5f, 0, -0.5f }, up, up, up, w, w, w);
        MB_Tri(&b, (Vector3){ -0.5f, 0, -0.5f }, (Vector3){ -0.5f, 0, 0.5f }, (Vector3){ 0.5f, 0, 0.5f }, up, up, up, w, w, w);
        waterQuad = MB_Build(&b);
    }
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !Obj_Comp(o, COMP_WATER) || !Scene_EffectiveVisible(id)) continue;
        const WaterData *w = WATER_DATA(o);
        Vector3 c = Scene_WorldPos(id);
        SetWater(true);
        SetMat(2.0f, 300.0f, 0.85f, (Vector3){ 0 });
        DrawPart(waterQuad, MatrixMultiply(MatrixScale(w->size, 1, w->size), MatrixTranslate(c.x, c.y, c.z)), w->color);
        SetWater(false);
    }
    SetMatDefault();
}

// ----------------------------------------------------------------------------
// Components
// ----------------------------------------------------------------------------
static const char *const luaExt[1] = { ".lua" };

static const PropDesc propsTerrain[] = {
    { "script", "Height Script", PT_FILE, PROP_OFFSET(TerrainData, path), 0, 0, 0, luaExt, 1, 0 },
    { "size", "Size", PT_FLOAT, PROP_OFFSET(TerrainData, size), 1, 10000, 1, NULL, 0, 0 },
    { "resolution", "Resolution", PT_INT, PROP_OFFSET(TerrainData, resolution), 2, 1024, 1, NULL, 0, 0 },
    { "color", "Grass Color", PT_COLOR, PROP_OFFSET(TerrainData, color), 0, 0, 0, NULL, 0, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(TerrainData, castShadow), 0, 0, 0, NULL, 0, 0 },
};

static void TerrainDefaults(void *data)
{
    TerrainData *d = (TerrainData *)data;
    d->size = 100; d->resolution = 50; d->color = (Color){ 90, 160, 60, 255 }; d->castShadow = true;
}

static int TerrainDataProps(void *data, PropDesc *out, int max)
{
    TerrainData *d = (TerrainData *)data;
    Script_SyncParams(d->path, d->params, &d->paramCount);
    return Script_ParamProps(d->path, d->params, d->paramCount, offsetof(TerrainData, params), out, max);
}

static void TerrainDraw(const Object *o, const void *data, Matrix world)
{
    (void)world;
    const TerrainState *t = TerrainOf(o->id);
    if (!t || !t->mesh.vertexCount) return;
    if (Render_InShadowPass() && !((const TerrainData *)data)->castShadow) return;
    SetMat(0.05f, 12.0f, 0.0f, (Vector3){ 0 });
    DrawPart(t->mesh, MatrixIdentity(), WHITE);
}

static void TerrainDescribe(const Object *o, const void *data, char *buf, int size)
{
    const TerrainData *d = (const TerrainData *)data;
    const TerrainState *t = TerrainOf(o->id);
    const char *err = d->path[0] ? Script_FileError(d->path) : "";
    if (err[0]) { snprintf(buf, size, "Script error:\n%s", err); return; }
    char range[64] = "";
    if (t && t->h) snprintf(range, sizeof(range), "\nHeights %.1f to %.1f m.", t->hMin, t->hMax);
    if (!d->path[0]) snprintf(buf, size, "Flat: no height script chosen.%s", range);
    else if (!Script_HasFunction(d->path, "height")) snprintf(buf, size, "%s has no height(node, x, z) function.", GetFileName(d->path));
    else snprintf(buf, size, "%d x %d heights from %s%s.%s", d->resolution + 1, d->resolution + 1, GetFileName(d->path),
                  Script_HasFunction(d->path, "ground_color") ? ", colored by its ground_color()" : "", range);
}

const ComponentInfo Engine_TerrainComponent = {
    .name = "Terrain", .desc = "A height field from a Lua file's height(node, x, z) function. Nodes that snap stand on it; paths can flatten it.",
    .size = sizeof(TerrainData), .props = propsTerrain, .propCount = 5, .addable = false,
    .defaults = TerrainDefaults, .draw = TerrainDraw, .describe = TerrainDescribe, .dataProps = TerrainDataProps, .icon = "terrain",
};

static const PropDesc propsPath[] = {
    { "closed", "Closed Loop", PT_BOOL, PROP_OFFSET(PathData, closed), 0, 0, 0, NULL, 0, 0 },
    { "spacing", "Sample Spacing", PT_FLOAT, PROP_OFFSET(PathData, spacing), 0.25f, 50, 0.05f, NULL, 0, 0 },
    { "follow_terrain", "Follow Terrain", PT_BOOL, PROP_OFFSET(PathData, followTerrain), 0, 0, 0, NULL, 0, 0 },
    { "smoothing", "Smoothing (m)", PT_FLOAT, PROP_OFFSET(PathData, smoothing), 0, 500, 0.5f, NULL, 0, 0 },
    { "min_height", "Min Height", PT_FLOAT, PROP_OFFSET(PathData, minHeight), -1e6f, 1e6f, 0.1f, NULL, 0, 0 },
    { "flatten", "Flatten Terrain", PT_BOOL, PROP_OFFSET(PathData, flatten), 0, 0, 0, NULL, 0, 0 },
    { "falloff", "Flatten Falloff", PT_FLOAT, PROP_OFFSET(PathData, falloff), 0, 500, 0.5f, NULL, 0, 0 },
    { "road", "Road", PT_BOOL, PROP_OFFSET(PathData, road), 0, 0, 0, NULL, 0, 0 },
    { "width", "Road Width", PT_FLOAT, PROP_OFFSET(PathData, width), 0.5f, 100, 0.1f, NULL, 0, 0 },
    { "shoulder", "Shoulder Width", PT_FLOAT, PROP_OFFSET(PathData, shoulder), 0, 20, 0.1f, NULL, 0, 0 },
    { "asphalt", "Asphalt Color", PT_COLOR, PROP_OFFSET(PathData, asphalt), 0, 0, 0, NULL, 0, 0 },
    { "gravel", "Shoulder Color", PT_COLOR, PROP_OFFSET(PathData, gravel), 0, 0, 0, NULL, 0, 0 },
    { "edge_line", "Edge Line Color", PT_COLOR, PROP_OFFSET(PathData, edgeLine), 0, 0, 0, NULL, 0, 0 },
    { "center_line", "Center Line Color", PT_COLOR, PROP_OFFSET(PathData, centerLine), 0, 0, 0, NULL, 0, 0 },
};

static void PathDefaults(void *data)
{
    PathData *d = (PathData *)data;
    d->closed = false; d->spacing = 1.0f; d->followTerrain = true; d->smoothing = 16.0f; d->minHeight = -1000.0f;
    d->flatten = true; d->falloff = 18.5f; d->road = true; d->width = 10.0f; d->shoulder = 1.3f;
    d->asphalt = (Color){ 62, 63, 70, 255 }; d->gravel = (Color){ 120, 112, 100, 255 };
    d->edgeLine = (Color){ 235, 235, 235, 255 }; d->centerLine = (Color){ 245, 190, 30, 255 };
}

static void PathDraw(const Object *o, const void *data, Matrix world)
{
    (void)data; (void)world;
    const PathState *ps = PathOf(o->id);
    if (!ps || !ps->mesh.vertexCount || Render_InShadowPass()) return;
    SetMat(0.35f, 40.0f, 0.04f, (Vector3){ 0 });
    DrawPart(ps->mesh, MatrixIdentity(), WHITE);
}

static void PathDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)data;
    static Vector3 pts[4096];
    int m = ControlPoints(o->id, pts, 4096);
    const PathState *ps = PathOf(o->id);
    if (m < 2) snprintf(buf, size, "Add two or more child nodes (Node3D): the path runs through them in tree order.");
    else snprintf(buf, size, "%d points, %.0f m long.", m, ps ? ps->length : 0.0f);
}

const ComponentInfo Engine_PathComponent = {
    .name = "Path", .desc = "A smooth curve through the node's children. It can follow and flatten the terrain and draw a road.",
    .size = sizeof(PathData), .props = propsPath, .propCount = 14, .addable = false,
    .defaults = PathDefaults, .draw = PathDraw, .describe = PathDescribe, .icon = "road",
};

static const PropDesc propsWater[] = {
    { "size", "Size", PT_FLOAT, PROP_OFFSET(WaterData, size), 1, 100000, 1, NULL, 0, 0 },
    { "color", "Color", PT_COLOR, PROP_OFFSET(WaterData, color), 0, 0, 0, NULL, 0, 0 },
};
static void WaterDefaults(void *data) { WaterData *d = (WaterData *)data; d->size = 100; d->color = (Color){ 40, 120, 170, 200 }; }

const ComponentInfo Engine_WaterComponent = {
    .name = "Water", .desc = "A flat, transparent water surface at the node's height.",
    .size = sizeof(WaterData), .props = propsWater, .propCount = 2, .addable = false, .defaults = WaterDefaults,
    .usePickBox = true, .pickBox = { { -1, -0.2f, -1 }, { 1, 0.2f, 1 } },
};

static const PropDesc propsEnv[] = {
    { "start_hour", "Start Hour", PT_FLOAT, PROP_OFFSET(EnvironmentData, startHour), 0, 24, 0.1f, NULL, 0, 0 },
    { "day_minutes", "Minutes per Day", PT_FLOAT, PROP_OFFSET(EnvironmentData, dayMinutes), 0.1f, 1440, 0.5f, NULL, 0, 0 },
    { "time_flows", "Time Flows", PT_BOOL, PROP_OFFSET(EnvironmentData, timeFlows), 0, 0, 0, NULL, 0, 0 },
    { "fog_density", "Fog Density", PT_FLOAT, PROP_OFFSET(EnvironmentData, fogDensity), 0, 0.1f, 0.0001f, NULL, 0, 0 },
    { "sun_intensity", "Sun Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, sunIntensity), 0, 4, 0.05f, NULL, 0, 0 },
    { "ambient_intensity", "Ambient Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, ambientIntensity), 0, 4, 0.05f, NULL, 0, 0 },
    { "clouds", "Clouds", PT_INT, PROP_OFFSET(EnvironmentData, clouds), 0, 300, 1, NULL, 0, 0 },
    { "cloud_seed", "Cloud Seed", PT_INT, PROP_OFFSET(EnvironmentData, cloudSeed), 0, 1000000, 1, NULL, 0, 0 },
    { "cloud_height", "Cloud Height", PT_FLOAT, PROP_OFFSET(EnvironmentData, cloudHeight), 0, 5000, 1, NULL, 0, 0 },
    { "cloud_spread", "Cloud Spread", PT_FLOAT, PROP_OFFSET(EnvironmentData, cloudSpread), 1, 20000, 1, NULL, 0, 0 },
};

static void EnvDefaults(void *data)
{
    EnvironmentData *d = (EnvironmentData *)data;
    d->startHour = 15; d->dayMinutes = 12; d->timeFlows = true; d->fogDensity = 0.0021f;
    d->sunIntensity = 1; d->ambientIntensity = 1;
    d->clouds = 40; d->cloudSeed = 777; d->cloudHeight = 160; d->cloudSpread = 700;
}

const ComponentInfo Engine_EnvironmentComponent = {
    .name = "Environment", .desc = "Time of day, fog, light levels and clouds for the play session. The first visible one is used.",
    .size = sizeof(EnvironmentData), .props = propsEnv, .propCount = 10, .addable = false, .defaults = EnvDefaults, .icon = "sun",
};

static const int terrainComps[] = { COMP_TERRAIN };
const ClassInfo Engine_TerrainClass = {
    .name = "Terrain", .icon = "terrain", .parent = CLS_NODE3D, .components = terrainComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Ground shaped by a Lua height script. Only its position applies (not rotation or scale)."
};
static const int pathComps[] = { COMP_PATH };
const ClassInfo Engine_PathClass = {
    .name = "Path", .icon = "road", .parent = CLS_NODE3D, .components = pathComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A curve through its child nodes: a road, a track or a route for scripts."
};
static const int envComps[] = { COMP_ENVIRONMENT };
const ClassInfo Engine_EnvironmentClass = {
    .name = "WorldEnvironment", .label = "Environment", .icon = "sun", .parent = CLS_NODE3D, .components = envComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Time of day, fog and clouds. Clouds circle the node."
};
static const int waterComps[] = { COMP_WATER };
const ClassInfo Engine_WaterClass = {
    .name = "Water", .icon = "shape", .parent = CLS_NODE3D, .components = waterComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A flat water surface."
};
