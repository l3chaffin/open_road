// World: sampling paths, path queries and road meshes
#include "world_internal.h"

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
int World_ControlPoints(int id, Vector3 *out, int max)
{
    static int kids[MAX_OBJECTS];
    int n = Scene_Children(id, kids, MAX_OBJECTS), m = 0;
    for (int i = 0; i < n && m < max; i++)
        if (Scene_Class(Scene_Get(kids[i])->cls)->hasTransform) out[m++] = Scene_WorldPos(kids[i]);
    return m;
}

// Resizes the samples to cap (*p keeps its samples if that fails; a failed grow frees them: false)
static bool GrowPoints(Vector3 **p, int *cap, int newCap)
{
    Vector3 *q = (Vector3 *)realloc(*p, sizeof(Vector3)*newCap);
    if (q) { *p = q; *cap = newCap; return true; }
    if (newCap < *cap) return true;     // shrinking failed: the larger block still holds them
    free(*p); *p = NULL;
    TraceLog(LOG_WARNING, "PATH: out of memory");
    return false;
}

void World_Resample(PathState *ps, const PathData *d, const Vector3 *pts, int m)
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
    if (!p) { TraceLog(LOG_WARNING, "PATH: out of memory"); return; }
    for (int k = 0; k < segs; k++)
    {
        Vector3 p0 = pts[closed ? (k - 1 + m) % m : (k > 0 ? k - 1 : 0)], p1 = pts[k], p2 = pts[(k + 1) % m];
        Vector3 p3 = pts[closed ? (k + 2) % m : (k + 2 < m ? k + 2 : m - 1)];
        int steps = (int)ceilf(Vector3Distance(p1, p2)/spacing);
        if (steps < 1) steps = 1;
        if (steps > 100000) steps = 100000;
        for (int j = 0; j < steps; j++)
        {
            if (n >= cap && !GrowPoints(&p, &cap, cap*2)) return;
            p[n++] = CatmullRom(p0, p1, p2, p3, (float)j/steps);
        }
    }
    if (!closed) { if (n >= cap && !GrowPoints(&p, &cap, cap + 1)) return; p[n++] = pts[m - 1]; }
    if (n < cap) GrowPoints(&p, &cap, n);           // kept with the path: no unused room
    float *s = (float *)malloc(sizeof(float)*n);
    if (!s) { free(p); TraceLog(LOG_WARNING, "PATH: out of memory"); return; }
    s[0] = 0;
    for (int i = 1; i < n; i++) s[i] = s[i - 1] + Dist2D(p[i], p[i - 1]);
    float length = s[n - 1] + (closed ? Dist2D(p[n - 1], p[0]) : 0);

    // Heights: the terrain below (before paths flattened it), averaged along the path
    if (d->followTerrain)
    {
        for (int i = 0; i < n; i++) { float h; if (World_BaseHeightAt(p[i].x, p[i].z, &h)) p[i].y = h; }
        int w = (int)roundf(d->smoothing/fmaxf(length/n, 0.01f));
        if (w > n/2) w = n/2;
        if (w > 0)
        {
            float *tmp = (float *)malloc(sizeof(float)*n);
            for (int pass = 0; tmp && pass < SMOOTH_PASSES; pass++)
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

int World_Segments(const PathState *ps) { return ps->count < 2 ? 0 : (ps->d.closed ? ps->count : ps->count - 1); }

// Closest point on segment k (horizontal): distance, the parameter along it
float World_SegClosest(const PathState *ps, int k, float x, float z, float *tOut)
{
    Vector3 a = ps->p[k], b = ps->p[(k + 1) % ps->count];
    float abx = b.x - a.x, abz = b.z - a.z, l2 = abx*abx + abz*abz;
    float t = l2 > 1e-9f ? Clamp(((x - a.x)*abx + (z - a.z)*abz)/l2, 0.0f, 1.0f) : 0.0f;
    float qx = a.x + abx*t - x, qz = a.z + abz*t - z;
    *tOut = t;
    return sqrtf(qx*qx + qz*qz);
}

float Path_Length(int id) { const PathState *ps = World_PathOf(id); return ps ? ps->length : 0; }

bool Path_PointAt(int id, float s, Vector3 *pos, Vector3 *tangent)
{
    const PathState *ps = World_PathOf(id);
    if (!ps || ps->count < 2) return false;
    if (ps->d.closed) s = fmodf(fmodf(s, ps->length) + ps->length, ps->length);
    else s = Clamp(s, 0, ps->length);
    int lo = 0, hi = ps->count - 1;                 // the last sample at or before s
    while (lo < hi) { int mid = (lo + hi + 1)/2; if (ps->s[mid] <= s) lo = mid; else hi = mid - 1; }
    int k = lo;
    if (k >= World_Segments(ps)) k = World_Segments(ps) - 1;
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
    const PathState *ps = World_PathOf(id);
    if (!ps || ps->count < 2) return -1;
    float best = 1e30f, bt = 0;
    int bk = 0;
    for (int k = 0; k < World_Segments(ps); k++)
    {
        Vector3 a = ps->p[k];
        float dx = p.x - a.x, dz = p.z - a.z;
        if (dx*dx + dz*dz > (best + 60.0f)*(best + 60.0f)) continue;    // samples are far closer than 60 m apart
        float t, d = World_SegClosest(ps, k, p.x, p.z, &t);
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
        if (!worldPaths[i].used) continue;
        float d = Path_Closest(worldPaths[i].id, p, NULL, NULL);
        if (d >= 0 && d < bd) { bd = d; best = worldPaths[i].id; }
    }
    if (dist) *dist = best >= 0 ? bd : -1;
    return best;
}

// Within this distance the terrain takes the path's height; it blends back by flattenEnd
float World_FlattenFull(const PathData *d) { return (d->road ? d->width*0.5f + d->shoulder : 0.0f) + 0.2f; }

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
        Vector3 n0 = terrain ? World_TerrainNormal(v00.x, v00.z) : (Vector3){ 0, 1, 0 };
        Vector3 n1 = terrain ? World_TerrainNormal(v11.x, v11.z) : (Vector3){ 0, 1, 0 };
        MB_Tri(b, v00, v01, v11, n0, n0, n1, col, col, col);     // counter-clockwise seen from above
        MB_Tri(b, v00, v11, v10, n0, n1, n1, col, col, col);
    }
}

void World_BuildRoad(PathState *ps)
{
    World_FreePathMesh(ps);
    if (!ps->d.road || ps->count < 2) return;
    const PathData *d = &ps->d;
    float hw = d->width*0.5f, sh = d->shoulder;
    MeshBuilder b; MB_Init(&b);
    for (int i = 0; i < World_Segments(ps); i++)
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
    MB_DropTangents(&b);                // drawn without a normal map
    ps->mesh = MB_BuildGpuOnly(&b);     // only drawn
}

