// nav.c: navigation volumes. Baking samples the solid, still world in columns and keeps the walkable
// surfaces (up to NAV_LAYERS a column) with links to their neighbors; paths are A* over those cells,
// with corners cut where an agent can walk straight. See engine.h.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

const char *const Nav_Extensions[1] = { ".nav" };

#define NAV_MAGIC     "ORNAV001"
#define NAV_NONE      7u            // no link in that direction
#define MAX_NAV_FILES 8
#define MAX_BAKE_VOLUMES 16
#define MAX_SURFACES  24            // surfaces one column scan looks at

// Directions: the 4 sides, then the 4 corners (each made of two sides)
static const int DX[8] = { 1, 0, -1, 0, 1, -1, -1, 1 };
static const int DZ[8] = { 0, 1, 0, -1, 1, 1, -1, -1 };
static const int SIDE_A[8] = { 0, 1, 2, 3, 0, 2, 2, 0 }, SIDE_B[8] = { 0, 1, 2, 3, 1, 1, 3, 3 };

typedef struct NavSpan {
    float y;                    // the surface's height
    unsigned links;             // 3 bits per direction: the neighbor column's layer, NAV_NONE: none
    int col;                    // x + z*nx
    int region;                 // spans linked to each other share it
} NavSpan;

typedef struct NavFileHeader {
    char magic[8];
    int nx, nz, spanCount, regions;
    float cell, origin[3], top;
    float agentRadius, agentHeight, stepHeight;
} NavFileHeader;

typedef struct NavGrid {
    int nx, nz, spanCount, regions;
    float cell, top, agentRadius, agentHeight, stepHeight;
    Vector3 origin;             // the grid's lowest corner (x, z) and the box's floor (y)
    int *colStart;              // nx*nz + 1: the first span of each column
    NavSpan *spans;
    unsigned char *blocked;     // per span, set while playing
    // A* scratch, per span
    float *g;
    int *parent, *stamp, gen;
    int *heap, heapCap;
    float *heapKey;
} NavGrid;

typedef struct NavFile {
    bool used;
    char path[OBJ_NAME];
    long modTime;
    double checkedAt;
    bool ok;
    NavGrid grid;
} NavFile;

static NavFile files[MAX_NAV_FILES];

// ----------------------------------------------------------------------------
// Grid helpers
// ----------------------------------------------------------------------------
static unsigned LinkOf(const NavSpan *s, int d) { return (s->links >> (d*3)) & 7u; }
static void SetLink(NavSpan *s, int d, unsigned layer) { s->links = (s->links & ~(7u << (d*3))) | (layer << (d*3)); }

// The span reached from s in direction d, -1 if none
static int Neighbor(const NavGrid *g, int s, int d)
{
    unsigned l = LinkOf(&g->spans[s], d);
    if (l == NAV_NONE) return -1;
    int c = g->spans[s].col + DX[d] + DZ[d]*g->nx;
    return g->colStart[c] + (int)l;
}

// A corner move needs both ways around it open (no cutting past a wall's end)
static int CornerNeighbor(const NavGrid *g, int s, int d)
{
    int n = Neighbor(g, s, d);
    if (n < 0 || d < 4) return n;
    int a = Neighbor(g, s, SIDE_A[d]), b = Neighbor(g, s, SIDE_B[d]);
    if (a < 0 || b < 0 || Neighbor(g, a, SIDE_B[d]) != n || Neighbor(g, b, SIDE_A[d]) != n) return -1;
    if (g->blocked && (g->blocked[a] || g->blocked[b])) return -1;
    return n;
}

static Vector3 SpanPos(const NavGrid *g, int s)
{
    int c = g->spans[s].col;
    return (Vector3){ g->origin.x + ((c % g->nx) + 0.5f)*g->cell, g->spans[s].y, g->origin.z + ((c / g->nx) + 0.5f)*g->cell };
}

static bool ColumnOf(const NavGrid *g, float x, float z, int *cx, int *cz)
{
    int i = (int)floorf((x - g->origin.x)/g->cell), j = (int)floorf((z - g->origin.z)/g->cell);
    if (i < 0 || j < 0 || i >= g->nx || j >= g->nz) return false;
    *cx = i; *cz = j;
    return true;
}

static bool Open(const NavGrid *g, int s) { return !g->blocked || !g->blocked[s]; }

// The span under p in its column: the closest in height among those at most half an agent height above p
static int SpanAt(const NavGrid *g, Vector3 p)
{
    int i, j;
    if (!ColumnOf(g, p.x, p.z, &i, &j)) return -1;
    int c = i + j*g->nx, best = -1;
    float bestD = 1e30f;
    for (int s = g->colStart[c]; s < g->colStart[c + 1]; s++)
    {
        float d = fabsf(g->spans[s].y - p.y);
        if (g->spans[s].y <= p.y + g->agentHeight*0.5f && d < bestD && Open(g, s)) { bestD = d; best = s; }
    }
    return best;
}

static void FreeGrid(NavGrid *g)
{
    free(g->colStart); free(g->spans); free(g->blocked);
    free(g->g); free(g->parent); free(g->stamp); free(g->heap); free(g->heapKey);
    memset(g, 0, sizeof(*g));
}

// Links every span to the closest span within step height in each neighboring column
static void ComputeLinks(NavGrid *g)
{
    for (int s = 0; s < g->spanCount; s++)
    {
        NavSpan *sp = &g->spans[s];
        sp->links = 0xFFFFFFu;
        int x = sp->col % g->nx, z = sp->col / g->nx;
        for (int d = 0; d < 8; d++)
        {
            int nx = x + DX[d], nz = z + DZ[d];
            if (nx < 0 || nz < 0 || nx >= g->nx || nz >= g->nz) continue;
            int c = nx + nz*g->nx, best = -1;
            float bestD = g->stepHeight + 1e-4f;
            for (int t = g->colStart[c]; t < g->colStart[c + 1]; t++)
            {
                float dy = fabsf(g->spans[t].y - sp->y);
                if (dy <= bestD) { bestD = dy; best = t - g->colStart[c]; }
            }
            if (best >= 0) SetLink(sp, d, (unsigned)best);
        }
    }
}

static int ComputeRegions(NavGrid *g)
{
    int *queue = (int *)malloc(sizeof(int)*(size_t)(g->spanCount > 0 ? g->spanCount : 1));
    if (!queue) return 0;
    for (int s = 0; s < g->spanCount; s++) g->spans[s].region = -1;
    int regions = 0;
    for (int s = 0; s < g->spanCount; s++)
    {
        if (g->spans[s].region >= 0) continue;
        int head = 0, tail = 0;
        queue[tail++] = s;
        g->spans[s].region = regions;
        while (head < tail)
        {
            int a = queue[head++];
            for (int d = 0; d < 8; d++)
            {
                int n = Neighbor(g, a, d);
                if (n >= 0 && g->spans[n].region < 0) { g->spans[n].region = regions; queue[tail++] = n; }
            }
        }
        regions++;
    }
    free(queue);
    return regions;
}

// ----------------------------------------------------------------------------
// Files
// ----------------------------------------------------------------------------
static bool ReadGrid(const char *path, NavGrid *g)
{
    int size = 0;
    unsigned char *data = LoadFileData(Data_Path(path), &size);
    if (!data) return false;
    NavFileHeader h;
    bool ok = size >= (int)sizeof(h);
    if (ok) memcpy(&h, data, sizeof(h));
    ok = ok && memcmp(h.magic, NAV_MAGIC, 8) == 0 && h.nx > 0 && h.nz > 0 && (long)h.nx*h.nz <= NAV_MAX_COLUMNS &&
         h.spanCount >= 0 && h.spanCount <= (long)h.nx*h.nz*NAV_LAYERS && h.cell > 0;
    size_t cols = ok ? (size_t)h.nx*h.nz : 0;
    ok = ok && size == (int)(sizeof(h) + cols + sizeof(float)*2*(size_t)h.spanCount);
    if (ok)
    {
        memset(g, 0, sizeof(*g));
        g->nx = h.nx; g->nz = h.nz; g->spanCount = h.spanCount; g->regions = h.regions;
        g->cell = h.cell; g->top = h.top;
        g->origin = (Vector3){ h.origin[0], h.origin[1], h.origin[2] };
        g->agentRadius = h.agentRadius; g->agentHeight = h.agentHeight; g->stepHeight = h.stepHeight;
        g->colStart = (int *)malloc(sizeof(int)*(cols + 1));
        g->spans = (NavSpan *)malloc(sizeof(NavSpan)*(size_t)(h.spanCount > 0 ? h.spanCount : 1));
        ok = g->colStart && g->spans;
        const unsigned char *counts = data + sizeof(h);
        const unsigned char *rest = counts + cols;
        int n = 0;
        for (size_t c = 0; ok && c < cols; c++)
        {
            g->colStart[c] = n;
            if (counts[c] > NAV_LAYERS || n + counts[c] > h.spanCount) { ok = false; break; }
            for (int k = 0; k < counts[c]; k++, n++)
            {
                float v[2];
                memcpy(v, rest + sizeof(float)*2*(size_t)n, sizeof(v));
                g->spans[n].y = v[0];
                unsigned links; memcpy(&links, &v[1], sizeof(links));
                g->spans[n].links = links;
                g->spans[n].col = (int)c;
            }
        }
        if (ok) { g->colStart[cols] = n; ok = n == h.spanCount; }
        if (ok) g->regions = ComputeRegions(g);
        if (!ok) FreeGrid(g);
    }
    UnloadFileData(data);
    if (!ok) TraceLog(LOG_WARNING, "NAV: %s is not a navigation file (bake it again)", path);
    return ok;
}

static bool WriteGrid(const NavGrid *g, const char *rel)
{
    NavFileHeader h = { 0 };
    memcpy(h.magic, NAV_MAGIC, 8);
    h.nx = g->nx; h.nz = g->nz; h.spanCount = g->spanCount; h.regions = g->regions;
    h.cell = g->cell; h.top = g->top;
    h.origin[0] = g->origin.x; h.origin[1] = g->origin.y; h.origin[2] = g->origin.z;
    h.agentRadius = g->agentRadius; h.agentHeight = g->agentHeight; h.stepHeight = g->stepHeight;
    size_t cols = (size_t)g->nx*g->nz;
    size_t bytes = sizeof(h) + cols + sizeof(float)*2*(size_t)g->spanCount;
    unsigned char *buf = (unsigned char *)malloc(bytes);
    if (!buf) return false;
    memcpy(buf, &h, sizeof(h));
    for (size_t c = 0; c < cols; c++) buf[sizeof(h) + c] = (unsigned char)(g->colStart[c + 1] - g->colStart[c]);
    unsigned char *rest = buf + sizeof(h) + cols;
    for (int s = 0; s < g->spanCount; s++)
    {
        float v[2] = { g->spans[s].y, 0 };
        memcpy(&v[1], &g->spans[s].links, sizeof(float));
        memcpy(rest + sizeof(float)*2*(size_t)s, v, sizeof(v));
    }
    bool ok = SaveFileData(Data_Path(rel), buf, (int)bytes);
    free(buf);
    return ok;
}

static void FreeFile(NavFile *f) { FreeGrid(&f->grid); memset(f, 0, sizeof(*f)); }

void Nav_FreeAll(void) { for (int i = 0; i < MAX_NAV_FILES; i++) if (files[i].used) FreeFile(&files[i]); }

// The loaded grid of the file at path, read again when it changed (checked at most once a second)
static NavGrid *Load(const char *path)
{
    if (!path[0]) return NULL;
    NavFile *f = NULL;
    for (int i = 0; i < MAX_NAV_FILES; i++) if (files[i].used && strcmp(files[i].path, path) == 0) { f = &files[i]; break; }
    double now = GetTime();
    if (f && now - f->checkedAt < 1.0) return f->ok ? &f->grid : NULL;
    long t = Data_FileExists(Data_Path(path)) ? GetFileModTime(Data_Path(path)) : -1;
    if (f && t == f->modTime) { f->checkedAt = now; return f->ok ? &f->grid : NULL; }
    if (f) FreeFile(f);
    else
    {
        for (int i = 0; i < MAX_NAV_FILES && !f; i++) if (!files[i].used) f = &files[i];
        if (!f) { f = &files[0]; FreeFile(f); }
    }
    f->used = true;
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->modTime = t;
    f->checkedAt = now;
    f->ok = t >= 0 && ReadGrid(path, &f->grid);
    return f->ok ? &f->grid : NULL;
}

// The scene's visible volume nodes with baked data, gathered again at most twice a second (or for a new scene)
static int volIds[MAX_NAV_FILES], volCount, volGen = -1;
static double volTime;

static void GatherVolumes(void)
{
    double now = GetTime();
    if (volGen == Scene_Generation() && now - volTime < 0.5) return;
    volGen = Scene_Generation();
    volTime = now;
    volCount = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && volCount < MAX_NAV_FILES; id++)
    {
        const Object *o = Scene_Get(id);
        const NavVolumeData *d = o ? NAV_VOLUME_DATA(o) : NULL;
        if (d && d->data[0] && Scene_EffectiveVisible(id)) volIds[volCount++] = id;
    }
}

// The grid of the first visible baked volume whose box holds p (a little above and below included)
static NavGrid *GridAt(Vector3 p)
{
    GatherVolumes();
    for (int v = 0; v < volCount; v++)
    {
        const Object *o = Scene_Get(volIds[v]);
        const NavVolumeData *d = o ? NAV_VOLUME_DATA(o) : NULL;
        if (!d || !d->data[0]) continue;
        NavGrid *g = Load(d->data);
        if (!g) continue;
        if (p.x < g->origin.x || p.z < g->origin.z || p.x > g->origin.x + g->nx*g->cell || p.z > g->origin.z + g->nz*g->cell) continue;
        if (p.y < g->origin.y - g->agentHeight || p.y > g->top + g->agentHeight) continue;
        return g;
    }
    return NULL;
}

// ----------------------------------------------------------------------------
// Baking
// ----------------------------------------------------------------------------
typedef struct Surface { float y, clear; Vector3 n; } Surface;

static bool hasTerrain;

static bool GroundAt(float x, float z, float *h)
{
    if (hasTerrain) return Terrain_HeightAt(x, z, h);
    float ext = Scene_Extent();
    if (fabsf(x) > ext || fabsf(z) > ext) return false;
    *h = Scene_GroundHeight(x, z);
    return true;
}

static Vector3 GroundNormalAt(float x, float z, float h)
{
    const float e = 0.1f;
    float hx0, hx1, hz0, hz1;
    if (!GroundAt(x - e, z, &hx0)) hx0 = h;
    if (!GroundAt(x + e, z, &hx1)) hx1 = h;
    if (!GroundAt(x, z - e, &hz0)) hz0 = h;
    if (!GroundAt(x, z + e, &hz1)) hz1 = h;
    return Vector3Normalize((Vector3){ hx0 - hx1, 2*e, hz0 - hz1 });
}

// Things that move are not part of the walkable world: dynamic and kinematic bodies, characters
static bool Moves(int id)
{
    for (int depth = 0; depth < 256; depth++)
    {
        const Object *o = Scene_Get(id);
        if (!o) return false;
        const RigidBodyData *rb = RIGIDBODY_DATA(o);
        if ((rb && rb->type != BODY_STATIC) || CHARACTER_DATA(o)) return true;
        id = o->parent;
    }
    return false;
}

// The first still collider the ray meets within maxDist
static bool StillRay(Vector3 from, Vector3 dir, float maxDist, CollisionHit *hit)
{
    for (int k = 0; k < 16; k++)
    {
        if (!Collision_Raycast((Ray){ from, dir }, maxDist, 0, -1, hit)) return false;
        if (!Moves(hit->id)) return true;
        float step = hit->distance + 0.002f;
        from = Vector3Add(from, Vector3Scale(dir, step));
        maxDist -= step;
        if (maxDist <= 0) return false;
    }
    return false;
}

// p is inside a solid, still collider (a surface under it is covered: the ground beneath a wall)
static bool InsideSolid(Vector3 p)
{
    int ids[64];
    int n = Collision_OverlapSphere(p, 0.01f, 0, -1, ids, 64);
    for (int i = 0; i < n; i++)
    {
        const Object *o = Scene_Get(ids[i]);
        const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
        if (cd && !cd->trigger && !Moves(ids[i])) return true;
    }
    return false;
}

// Every surface of the column from top to bottom (stops at the ground), with the room above each
static int ScanColumn(float x, float z, float top, float bottom, Surface *out)
{
    int n = 0;
    float y = top, above = 1e30f;
    while (n < MAX_SURFACES && y > bottom)
    {
        CollisionHit h;
        bool hit = StillRay((Vector3){ x, y, z }, (Vector3){ 0, -1, 0 }, y - bottom, &h);
        float gy;
        bool ground = GroundAt(x, z, &gy) && gy <= y && gy >= bottom;
        Surface s;
        if (ground && (!hit || gy >= h.point.y)) s = (Surface){ gy, 0, GroundNormalAt(x, z, gy) };
        else if (hit) s = (Surface){ h.point.y, 0, h.normal };
        else break;
        CollisionHit up;
        float room = above - s.y;
        if (StillRay((Vector3){ x, s.y + 0.05f, z }, (Vector3){ 0, 1, 0 }, 100.0f, &up)) room = fminf(room, up.distance + 0.05f);
        s.clear = InsideSolid((Vector3){ x, s.y + 0.05f, z }) ? 0 : room;
        out[n++] = s;
        if (ground && s.y == gy) break;
        above = s.y;
        y = s.y - 0.002f;
    }
    return n;
}

// The grid of one volume: columns, walkable spans, links, shrunk by the agent radius
static bool BakeGrid(Vector3 center, const NavVolumeData *d, NavGrid *g, char *err, int errSize)
{
    memset(g, 0, sizeof(*g));
    float cell = fmaxf(d->cell, 0.05f);
    g->cell = cell;
    g->nx = (int)ceilf(fmaxf(d->size.x, cell)/cell);
    g->nz = (int)ceilf(fmaxf(d->size.z, cell)/cell);
    if ((long)g->nx*g->nz > NAV_MAX_COLUMNS) { snprintf(err, errSize, "%d x %d columns (at most %d): raise its Cell Size or make it smaller", g->nx, g->nz, NAV_MAX_COLUMNS); return false; }
    g->origin = (Vector3){ center.x - g->nx*cell*0.5f, center.y - d->size.y*0.5f, center.z - g->nz*cell*0.5f };
    g->top = center.y + d->size.y*0.5f;
    g->agentRadius = fmaxf(d->agentRadius, 0);
    g->agentHeight = fmaxf(d->agentHeight, 0.1f);
    g->stepHeight = fmaxf(d->stepHeight, 0.01f);
    float minNy = cosf(Clamp(d->maxSlope, 0, 89.0f)*DEG2RAD);
    size_t cols = (size_t)g->nx*g->nz;
    g->colStart = (int *)malloc(sizeof(int)*(cols + 1));
    NavSpan *all = (NavSpan *)malloc(sizeof(NavSpan)*cols*NAV_LAYERS);
    if (!g->colStart || !all) { free(all); FreeGrid(g); snprintf(err, errSize, "out of memory"); return false; }
    int n = 0;
    for (int j = 0; j < g->nz; j++)
        for (int i = 0; i < g->nx; i++)
        {
            int c = i + j*g->nx;
            g->colStart[c] = n;
            Surface surf[MAX_SURFACES];
            int ns = ScanColumn(g->origin.x + (i + 0.5f)*cell, g->origin.z + (j + 0.5f)*cell, g->top, g->origin.y, surf);
            int kept = 0;
            for (int k = ns - 1; k >= 0 && kept < NAV_LAYERS; k--)     // bottom up: the lowest floors first
            {
                if (surf[k].n.y < minNy || surf[k].clear < g->agentHeight) continue;
                if (kept && surf[k].y - all[n - 1].y < 0.05f) continue;
                all[n++] = (NavSpan){ surf[k].y, 0, c, 0 };
                kept++;
            }
        }
    g->colStart[cols] = n;
    g->spans = all;
    g->spanCount = n;
    ComputeLinks(g);

    // Shrink by the agent radius: a span stays when every cell within the radius of its center has a
    // surface it could reach (within a step per cell of distance); walls, drops and the volume's sides do not
    if (g->agentRadius > 0 && n > 0)
    {
        int R = (int)ceilf(g->agentRadius/cell + 0.5f);
        int *newStart = (int *)malloc(sizeof(int)*(cols + 1));
        NavSpan *kept = (NavSpan *)malloc(sizeof(NavSpan)*(size_t)n);
        if (!newStart || !kept) { free(newStart); free(kept); FreeGrid(g); snprintf(err, errSize, "out of memory"); return false; }
        int m = 0;
        for (size_t c = 0; c < cols; c++)
        {
            newStart[c] = m;
            int x = (int)(c % (size_t)g->nx), z = (int)(c / (size_t)g->nx);
            for (int sp = g->colStart[c]; sp < g->colStart[c + 1]; sp++)
            {
                bool clear = true;
                for (int dz = -R; dz <= R && clear; dz++)
                    for (int dx = -R; dx <= R && clear; dx++)
                    {
                        // distance from this center to the nearest point of that cell
                        float ex = fmaxf(0, (abs(dx) - 0.5f)*cell), ez = fmaxf(0, (abs(dz) - 0.5f)*cell);
                        if ((dx == 0 && dz == 0) || ex*ex + ez*ez >= g->agentRadius*g->agentRadius) continue;
                        int ox = x + dx, oz = z + dz;
                        if (ox < 0 || oz < 0 || ox >= g->nx || oz >= g->nz) { clear = false; break; }
                        int oc = ox + oz*g->nx;
                        float tol = g->stepHeight*(float)(abs(dx) > abs(dz) ? abs(dx) : abs(dz)) + 1e-4f;
                        bool reach = false;
                        for (int t = g->colStart[oc]; t < g->colStart[oc + 1] && !reach; t++) reach = fabsf(g->spans[t].y - g->spans[sp].y) <= tol;
                        if (!reach) clear = false;
                    }
                if (clear) kept[m++] = g->spans[sp];
            }
        }
        newStart[cols] = m;
        free(g->colStart); free(g->spans);
        g->colStart = newStart;
        g->spans = kept;
        g->spanCount = m;
        ComputeLinks(g);
    }
    else if (n > 0)
    {
        NavSpan *fit = (NavSpan *)realloc(g->spans, sizeof(NavSpan)*(size_t)n);
        if (fit) g->spans = fit;
    }
    g->regions = ComputeRegions(g);
    return true;
}

static void SafeName(const char *in, char *out, int size)
{
    int j = 0;
    for (int i = 0; in[i] && j < size - 1; i++)
    {
        char c = in[i];
        out[j++] = (isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '_';
    }
    out[j] = 0;
    if (!j) snprintf(out, size, "volume");
}

bool Nav_Bake(int only, NavBakeStats *stats, char *err, int errSize)
{
    double t0 = GetTime();
    char localErr[8];
    if (!err || errSize <= 0) { err = localErr; errSize = sizeof(localErr); }
    if (stats) *stats = (NavBakeStats){ 0 };
    err[0] = 0;
    Scene_Sync();
    hasTerrain = false;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (o && TERRAIN_DATA(o) && Scene_EffectiveVisible(id)) hasTerrain = true;
    }
    int ids[MAX_BAKE_VOLUMES], nv = 0;
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !NAV_VOLUME_DATA(o) || (only >= 0 && id != only) || (only < 0 && !Scene_EffectiveVisible(id))) continue;
        if (nv >= MAX_BAKE_VOLUMES) { snprintf(err, errSize, "more than %d navigation volumes", MAX_BAKE_VOLUMES); return false; }
        ids[nv++] = id;
    }
    if (nv == 0) { snprintf(err, errSize, only >= 0 ? "that node is not a navigation volume" : "the scene has no visible navigation volume"); return false; }
    NavGrid grids[MAX_BAKE_VOLUMES];
    memset(grids, 0, sizeof(grids));
    bool ok = true;
    for (int i = 0; i < nv && ok; i++)
    {
        const Object *o = Scene_Get(ids[i]);
        char e[200];
        ok = BakeGrid(Scene_WorldPos(ids[i]), NAV_VOLUME_DATA(o), &grids[i], e, sizeof(e));
        if (!ok) snprintf(err, errSize, "'%s': %s", o->name, e);
    }
    if (ok)
    {
        MakeDirectory(Data_Path("nav"));
        char sceneName[16], nodeName[17], rel[OBJ_NAME];         // "nav/" + 15 + "_" + 16 + ".nav" fits in a data path
        SafeName(Scene_Path()[0] ? GetFileNameWithoutExt(Scene_Path()) : "scene", sceneName, sizeof(sceneName));
        for (int i = 0; i < nv && ok; i++)
        {
            Object *o = Scene_Get(ids[i]);
            SafeName(o->name, nodeName, sizeof(nodeName));
            snprintf(rel, sizeof(rel), "nav/%s_%s.nav", sceneName, nodeName);
            if (!WriteGrid(&grids[i], rel)) { snprintf(err, errSize, "could not write %s", rel); ok = false; break; }
            snprintf(NAV_VOLUME_DATA(o)->data, OBJ_NAME, "%s", rel);
            for (int k = 0; k < MAX_NAV_FILES; k++) if (files[k].used && strcmp(files[k].path, rel) == 0) FreeFile(&files[k]);  // read the new file
            if (stats) { stats->volumes++; stats->cells += grids[i].spanCount; stats->regions += grids[i].regions; }
        }
    }
    for (int i = 0; i < nv; i++) FreeGrid(&grids[i]);
    volGen = -1;                                    // gather the volumes again (their data paths changed)
    if (stats) stats->seconds = GetTime() - t0;
    return ok;
}

// ----------------------------------------------------------------------------
// Queries
// ----------------------------------------------------------------------------
// The open span nearest p within maxDist (3D), and the nearest point on its cell
static int NearestSpan(const NavGrid *g, Vector3 p, float maxDist, Vector3 *at)
{
    int ci, cj;
    float half = g->cell*0.499f;
    float cx = Clamp(p.x, g->origin.x + 1e-3f, g->origin.x + g->nx*g->cell - 1e-3f);
    float cz = Clamp(p.z, g->origin.z + 1e-3f, g->origin.z + g->nz*g->cell - 1e-3f);
    if (!ColumnOf(g, cx, cz, &ci, &cj)) return -1;
    int R = (int)ceilf(maxDist/g->cell) + 1, best = -1;
    float bestD = maxDist;
    for (int r = 0; r <= R; r++)
    {
        if (best >= 0 && (r - 1)*g->cell > bestD) break;
        for (int j = cj - r; j <= cj + r; j++)
            for (int i = ci - r; i <= ci + r; i++)
            {
                if ((abs(i - ci) != r && abs(j - cj) != r) || i < 0 || j < 0 || i >= g->nx || j >= g->nz) continue;
                int c = i + j*g->nx;
                float x0 = g->origin.x + (i + 0.5f)*g->cell, z0 = g->origin.z + (j + 0.5f)*g->cell;
                Vector3 q = r == 0 ? (Vector3){ Clamp(p.x, x0 - half, x0 + half), 0, Clamp(p.z, z0 - half, z0 + half) } : (Vector3){ x0, 0, z0 };
                for (int s = g->colStart[c]; s < g->colStart[c + 1]; s++)
                {
                    if (!Open(g, s)) continue;
                    q.y = g->spans[s].y;
                    float dd = Vector3Distance(p, q);
                    if (dd <= bestD) { bestD = dd; best = s; if (at) *at = q; }
                }
            }
    }
    return best;
}

bool Nav_Nearest(Vector3 p, float maxDist, Vector3 *out)
{
    NavGrid *g = GridAt(p);
    if (!g) return false;
    Vector3 at;
    if (NearestSpan(g, p, fmaxf(maxDist, 0), &at) < 0) return false;
    if (out) *out = at;
    return true;
}

bool Nav_Covers(Vector3 p) { return GridAt(p) != NULL; }

// Walks the straight line from a (on span sa) toward b through linked cells. Returns the span it ends on
// (-1 if it was stopped) and *last the last point reached.
static int Walk(const NavGrid *g, int sa, Vector3 a, Vector3 b, Vector3 *last)
{
    float len = sqrtf((b.x - a.x)*(b.x - a.x) + (b.z - a.z)*(b.z - a.z));
    int steps = (int)ceilf(len/(g->cell*0.25f));
    int cur = sa;
    int ci = g->spans[sa].col % g->nx, cj = g->spans[sa].col / g->nx;
    if (last) *last = a;
    for (int k = 1; k <= steps; k++)
    {
        float t = (float)k/steps;
        float x = a.x + (b.x - a.x)*t, z = a.z + (b.z - a.z)*t;
        int i, j;
        if (!ColumnOf(g, x, z, &i, &j)) return -1;
        if (i != ci || j != cj)
        {
            int d = -1;
            for (int dd = 0; dd < 8; dd++) if (DX[dd] == i - ci && DZ[dd] == j - cj) d = dd;
            int nxt = d >= 0 ? CornerNeighbor(g, cur, d) : -1;
            if (nxt < 0 || !Open(g, nxt)) return -1;
            cur = nxt; ci = i; cj = j;
        }
        if (last) *last = (Vector3){ x, g->spans[cur].y, z };
    }
    return cur;
}

bool Nav_LineClear(Vector3 a, Vector3 b, Vector3 *stop)
{
    if (stop) *stop = a;
    NavGrid *g = GridAt(a);
    if (!g) return false;
    int sa = SpanAt(g, a);
    if (sa < 0) return false;
    Vector3 last;
    int end = Walk(g, sa, (Vector3){ a.x, g->spans[sa].y, a.z }, b, &last);
    if (stop) *stop = last;
    if (end < 0) return false;
    if (fabsf(g->spans[end].y - b.y) > g->agentHeight) return false;      // under or over b, not at it
    if (stop) *stop = b;
    return true;
}

// The heap of A*'s open spans, by key (lazy: a span may be in it more than once)
static bool HeapPush(NavGrid *g, int *n, int s, float k)
{
    if (*n >= g->heapCap)
    {
        int cap = g->heapCap ? g->heapCap*2 : 1024;
        int *h = (int *)realloc(g->heap, sizeof(int)*(size_t)cap);
        if (!h) return false;
        g->heap = h;
        float *hk = (float *)realloc(g->heapKey, sizeof(float)*(size_t)cap);
        if (!hk) return false;
        g->heapKey = hk;
        g->heapCap = cap;
    }
    int i = (*n)++;
    g->heap[i] = s; g->heapKey[i] = k;
    while (i > 0 && g->heapKey[(i - 1)/2] > g->heapKey[i])
    {
        int p = (i - 1)/2;
        int ts = g->heap[p]; float tk = g->heapKey[p];
        g->heap[p] = g->heap[i]; g->heapKey[p] = g->heapKey[i];
        g->heap[i] = ts; g->heapKey[i] = tk;
        i = p;
    }
    return true;
}

static int HeapPop(NavGrid *g, int *n)
{
    int top = g->heap[0];
    (*n)--;
    if (*n > 0)
    {
        g->heap[0] = g->heap[*n]; g->heapKey[0] = g->heapKey[*n];
        int i = 0;
        for (;;)
        {
            int l = 2*i + 1, r = l + 1, m = i;
            if (l < *n && g->heapKey[l] < g->heapKey[m]) m = l;
            if (r < *n && g->heapKey[r] < g->heapKey[m]) m = r;
            if (m == i) break;
            int ts = g->heap[m]; float tk = g->heapKey[m];
            g->heap[m] = g->heap[i]; g->heapKey[m] = g->heapKey[i];
            g->heap[i] = ts; g->heapKey[i] = tk;
            i = m;
        }
    }
    return top;
}

static float Octile(const NavGrid *g, int a, int b)
{
    int ax = g->spans[a].col % g->nx, az = g->spans[a].col / g->nx;
    int bx = g->spans[b].col % g->nx, bz = g->spans[b].col / g->nx;
    int dx = abs(ax - bx), dz = abs(az - bz);
    return (float)(dx > dz ? dx : dz) + 0.41421356f*(float)(dx < dz ? dx : dz);
}

static bool Scratch(NavGrid *g)
{
    if (g->g) return true;
    size_t n = (size_t)(g->spanCount > 0 ? g->spanCount : 1);
    g->g = (float *)malloc(sizeof(float)*n);
    g->parent = (int *)malloc(sizeof(int)*n);
    g->stamp = (int *)calloc(n, sizeof(int));
    if (g->g && g->parent && g->stamp) return true;
    free(g->g); free(g->parent); free(g->stamp);
    g->g = NULL; g->parent = g->stamp = NULL;
    return false;
}

// A* from span a to span b. The spans of the path from b back to a go to rev; returns how many, 0 if none.
static int AStar(NavGrid *g, int a, int b, int **rev)
{
    if (!Scratch(g)) return 0;
    if (g->gen > 0x7ffffff0) { memset(g->stamp, 0, sizeof(int)*(size_t)g->spanCount); g->gen = 0; }
    g->gen += 2;
    int open = g->gen, closed = g->gen + 1;         // a span's stamp: open or closed in this search (older: not seen)
    int hn = 0;
    g->g[a] = 0; g->parent[a] = -1; g->stamp[a] = open;
    if (!HeapPush(g, &hn, a, Octile(g, a, b))) return 0;
    bool found = false;
    while (hn > 0)
    {
        int s = HeapPop(g, &hn);
        if (g->stamp[s] == closed) continue;
        g->stamp[s] = closed;
        if (s == b) { found = true; break; }
        for (int d = 0; d < 8; d++)
        {
            int t = CornerNeighbor(g, s, d);
            if (t < 0 || !Open(g, t) || g->stamp[t] == closed) continue;
            float ng = g->g[s] + (d < 4 ? 1.0f : 1.41421356f) + fabsf(g->spans[t].y - g->spans[s].y)/g->cell*0.5f;
            if (g->stamp[t] == open && ng >= g->g[t]) continue;
            g->stamp[t] = open; g->g[t] = ng; g->parent[t] = s;
            if (!HeapPush(g, &hn, t, ng + Octile(g, t, b))) return 0;
        }
    }
    if (!found) return 0;
    int n = 0;
    for (int s = b; s >= 0; s = g->parent[s]) n++;
    *rev = (int *)malloc(sizeof(int)*(size_t)n);
    if (!*rev) return 0;
    int k = 0;
    for (int s = b; s >= 0; s = g->parent[s]) (*rev)[k++] = s;
    return n;
}

int Nav_FindPath(Vector3 from, Vector3 to, Vector3 *out, int max)
{
    if (max < 2) return 0;
    NavGrid *g = GridAt(from);
    if (!g) return 0;
    float reach = g->cell*2 + g->agentRadius;
    Vector3 pa, pb;
    int a = NearestSpan(g, from, fmaxf(reach, g->agentHeight), &pa);
    int b = NearestSpan(g, to, fmaxf(reach, g->agentHeight), &pb);
    if (a < 0 || b < 0 || g->spans[a].region != g->spans[b].region) return 0;
    int *rev = NULL;
    int n = AStar(g, a, b, &rev);
    if (n == 0) return 0;
    // rev[n-1] is a, rev[0] is b. String pulling: from each corner, keep going while the way is clear.
    #define SPAN(i) rev[n - 1 - (i)]
    #define POS(i) ((i) == 0 ? pa : (i) == n - 1 ? pb : SpanPos(g, SPAN(i)))
    int count = 0;
    out[count++] = pa;
    int anchor = 0;
    for (int i = 2; i < n; i++)
    {
        if (Walk(g, SPAN(anchor), POS(anchor), POS(i), NULL) == SPAN(i)) continue;
        anchor = i - 1;
        if (count < max - 1) out[count++] = POS(anchor);
    }
    out[count++] = pb;
    #undef SPAN
    #undef POS
    free(rev);
    return count;
}

bool Nav_RandomPoint(Vector3 center, float radius, Vector3 *out)
{
    NavGrid *g = GridAt(center);
    if (!g || radius <= 0) return false;
    int home = NearestSpan(g, center, fmaxf(g->cell*2, g->agentHeight), NULL);
    for (int tries = 0; tries < 64; tries++)
    {
        float ang = GetRandomValue(0, 1 << 20)/(float)(1 << 20)*2*PI;
        float r = sqrtf(GetRandomValue(0, 1 << 20)/(float)(1 << 20))*radius;
        float x = center.x + cosf(ang)*r, z = center.z + sinf(ang)*r;
        int i, j;
        if (!ColumnOf(g, x, z, &i, &j)) continue;
        int c = i + j*g->nx, cnt = g->colStart[c + 1] - g->colStart[c];
        if (cnt <= 0) continue;
        int s = g->colStart[c] + GetRandomValue(0, cnt - 1);
        if (!Open(g, s) || fabsf(g->spans[s].y - center.y) > radius) continue;
        if (home >= 0 && g->spans[s].region != g->spans[home].region) continue;
        if (out) *out = (Vector3){ x, g->spans[s].y, z };
        return true;
    }
    return false;
}

int Nav_SetBlocked(BoundingBox box, bool blocked)
{
    GatherVolumes();
    for (int v = 0; v < volCount; v++) { const Object *o = Scene_Get(volIds[v]); if (o && NAV_VOLUME_DATA(o)) Load(NAV_VOLUME_DATA(o)->data); }
    int changed = 0;
    for (int f = 0; f < MAX_NAV_FILES; f++)
    {
        if (!files[f].used || !files[f].ok) continue;
        NavGrid *g = &files[f].grid;
        if (!g->blocked)
        {
            if (!blocked) continue;
            g->blocked = (unsigned char *)calloc((size_t)(g->spanCount > 0 ? g->spanCount : 1), 1);
            if (!g->blocked) continue;
        }
        int i0, j0, i1, j1;
        float x0 = Clamp(box.min.x, g->origin.x, g->origin.x + g->nx*g->cell - 1e-3f), x1 = Clamp(box.max.x, g->origin.x, g->origin.x + g->nx*g->cell - 1e-3f);
        float z0 = Clamp(box.min.z, g->origin.z, g->origin.z + g->nz*g->cell - 1e-3f), z1 = Clamp(box.max.z, g->origin.z, g->origin.z + g->nz*g->cell - 1e-3f);
        if (box.max.x < g->origin.x || box.max.z < g->origin.z || !ColumnOf(g, x0, z0, &i0, &j0) || !ColumnOf(g, x1, z1, &i1, &j1)) continue;
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++)
            {
                int c = i + j*g->nx;
                for (int s = g->colStart[c]; s < g->colStart[c + 1]; s++)
                {
                    Vector3 p = SpanPos(g, s);
                    if (p.x < box.min.x || p.x > box.max.x || p.z < box.min.z || p.z > box.max.z || p.y < box.min.y || p.y > box.max.y) continue;
                    if ((g->blocked[s] != 0) != blocked) { g->blocked[s] = blocked; changed++; }
                }
            }
    }
    return changed;
}

void Nav_ClearBlocked(void)
{
    for (int f = 0; f < MAX_NAV_FILES; f++) if (files[f].used) { free(files[f].grid.blocked); files[f].grid.blocked = NULL; }
}

int Nav_DebugLines(int id, Vector3 *out, int max)
{
    const Object *o = Scene_Get(id);
    const NavVolumeData *d = o ? NAV_VOLUME_DATA(o) : NULL;
    NavGrid *g = d ? Load(d->data) : NULL;
    if (!g) return 0;
    int n = 0;
    float h = g->cell*0.5f, lift = 0.03f;
    for (int s = 0; s < g->spanCount && n + 2 <= max; s++)
    {
        Vector3 p = SpanPos(g, s);
        p.y += lift;
        if (!Open(g, s))
        {
            out[n++] = (Vector3){ p.x - h, p.y, p.z - h }; out[n++] = (Vector3){ p.x + h, p.y, p.z + h };
            if (n + 2 <= max) { out[n++] = (Vector3){ p.x - h, p.y, p.z + h }; out[n++] = (Vector3){ p.x + h, p.y, p.z - h }; }
            continue;
        }
        for (int dd = 0; dd < 4 && n + 2 <= max; dd++)
        {
            if (LinkOf(&g->spans[s], dd) != NAV_NONE) continue;
            float ex = DX[dd]*h, ez = DZ[dd]*h;         // the side's middle, then along it
            Vector3 m = { p.x + ex, p.y, p.z + ez };
            Vector3 along = { DZ[dd] != 0 ? h : 0, 0, DX[dd] != 0 ? h : 0 };
            out[n++] = Vector3Subtract(m, along);
            out[n++] = Vector3Add(m, along);
        }
    }
    return n;
}

// ----------------------------------------------------------------------------
// The NavVolume component and class
// ----------------------------------------------------------------------------
static const PropDesc propsNav[] = {
    { "size", "Size", PT_VEC3, PROP_OFFSET(NavVolumeData, size), 1, 4000, 0.5f, NULL, 0, 0 },
    { "nav_cell", "Cell Size", PT_FLOAT, PROP_OFFSET(NavVolumeData, cell), 0.05f, 4, 0.05f, NULL, 0, 0 },
    { "agent_radius", "Agent Radius", PT_FLOAT, PROP_OFFSET(NavVolumeData, agentRadius), 0, 10, 0.05f, NULL, 0, 0 },
    { "agent_height", "Agent Height", PT_FLOAT, PROP_OFFSET(NavVolumeData, agentHeight), 0.1f, 20, 0.05f, NULL, 0, 0 },
    { "max_slope", "Max Slope", PT_FLOAT, PROP_OFFSET(NavVolumeData, maxSlope), 0, 89, 1, NULL, 0, 0 },
    { "nav_step", "Step Height", PT_FLOAT, PROP_OFFSET(NavVolumeData, stepHeight), 0.01f, 5, 0.05f, NULL, 0, 0 },
    { "data", "Baked Data", PT_FILE, PROP_OFFSET(NavVolumeData, data), 0, 0, 0, Nav_Extensions, 1, 0 },
};

static void NavDefaults(void *data)
{
    NavVolumeData *d = (NavVolumeData *)data;
    d->size = (Vector3){ 40, 10, 40 };
    d->cell = 0.25f;
    d->agentRadius = 0.35f;
    d->agentHeight = 1.8f;
    d->maxSlope = 45;
    d->stepHeight = 0.35f;
}

static void NavDescribe(const Object *o, const void *data, char *buf, int size)
{
    const NavVolumeData *d = (const NavVolumeData *)data;
    float cell = fmaxf(d->cell, 0.05f);
    int nx = (int)ceilf(fmaxf(d->size.x, cell)/cell), nz = (int)ceilf(fmaxf(d->size.z, cell)/cell);
    char cols[96];
    snprintf(cols, sizeof(cols), "%d x %d columns", nx, nz);
    if ((long)nx*nz > NAV_MAX_COLUMNS) { snprintf(buf, size, "%s: too many (at most %d). Raise the Cell Size.", cols, NAV_MAX_COLUMNS); return; }
    if (!d->data[0]) { snprintf(buf, size, "%s.\nNot baked yet: press Bake Navigation.", cols); return; }
    NavGrid *g = Load(d->data);
    if (!g) { snprintf(buf, size, "%s.\nThe baked file is missing or unreadable:\n%s\nBake again.", cols, d->data); return; }
    Vector3 c = o ? Scene_WorldPos(o->id) : (Vector3){ 0 };
    Vector3 origin = { c.x - nx*cell*0.5f, c.y - d->size.y*0.5f, c.z - nz*cell*0.5f };
    bool same = g->nx == nx && g->nz == nz && fabsf(g->cell - cell) < 1e-4f && Vector3Distance(g->origin, origin) < 0.01f &&
                fabsf(g->agentRadius - d->agentRadius) < 1e-4f && fabsf(g->agentHeight - d->agentHeight) < 1e-4f && fabsf(g->stepHeight - d->stepHeight) < 1e-4f;
    snprintf(buf, size, "%s.\nBaked: %s, %d walkable cells, %d area%s%s", cols, GetFileName(d->data), g->spanCount, g->regions, g->regions == 1 ? "" : "s",
             same ? "" : "\nThe volume moved or changed since it was baked: bake again.");
}

const ComponentInfo Engine_NavVolumeComponent = {
    .name = "NavVolume", .desc = "The walkable area inside its box, baked for paths: characters steered with the nav table find their way around walls, up stairs and over bridges.",
    .size = sizeof(NavVolumeData), .props = propsNav, .propCount = sizeof(propsNav)/sizeof(propsNav[0]), .addable = true,
    .defaults = NavDefaults, .describe = NavDescribe, .icon = "nav",
    .usePickBox = true, .pickBox = { { -0.4f, -0.4f, -0.4f }, { 0.4f, 0.4f, 0.4f } },
};

static const int navClassComps[] = { COMP_NAV_VOLUME };
const ClassInfo Engine_NavVolumeClass = {
    .name = "NavVolume", .label = "Nav", .icon = "nav", .parent = CLS_NODE3D, .components = navClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A box whose walkable area is baked for pathfinding (nav.path, nav.agent)."
};

// ----------------------------------------------------------------------------
// Lua: the nav table
// ----------------------------------------------------------------------------
#define LUA_PATH_MAX 1024

static int LPath(lua_State *S)
{
    static Vector3 pts[LUA_PATH_MAX];
    int n = Nav_FindPath(Script_ToVec3(S, 1), Script_ToVec3(S, 2), pts, LUA_PATH_MAX);
    if (n == 0) { lua_pushnil(S); return 1; }
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushVec3(S, pts[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int LNearest(lua_State *S)
{
    Vector3 out;
    if (!Nav_Nearest(Script_ToVec3(S, 1), (float)luaL_optnumber(S, 2, 2.0), &out)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, out);
    return 1;
}

static int LLineClear(lua_State *S)
{
    Vector3 stop;
    lua_pushboolean(S, Nav_LineClear(Script_ToVec3(S, 1), Script_ToVec3(S, 2), &stop));
    Script_PushVec3(S, stop);
    return 2;
}

static int LRandomPoint(lua_State *S)
{
    Vector3 out;
    if (!Nav_RandomPoint(Script_ToVec3(S, 1), (float)luaL_checknumber(S, 2), &out)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, out);
    return 1;
}

static int LBlock(lua_State *S)
{
    Vector3 c = Script_ToVec3(S, 1), sz = Script_ToVec3(S, 2);
    bool on = lua_isnoneornil(S, 3) ? true : lua_toboolean(S, 3);
    Vector3 h = Vector3Scale(sz, 0.5f);
    lua_pushinteger(S, Nav_SetBlocked((BoundingBox){ Vector3Subtract(c, h), Vector3Add(c, h) }, on));
    return 1;
}

static int LCovers(lua_State *S) { lua_pushboolean(S, Nav_Covers(Script_ToVec3(S, 1))); return 1; }

// nav.agent(node, opts): walks a node along paths, with a CharacterController when it has one
static const char *const agentLua =
    "local nav = ...\n"
    "local A = {}\n"
    "A.__index = A\n"
    "local function flat(v) return vec3(v.x, 0, v.z) end\n"
    "local function wrap(a) return (a + 180) % 360 - 180 end\n"
    "function A:plan(goal)\n"
    "  self.repath_t = 0\n"
    "  self.path = goal and nav.path(self.node:world_position(), goal) or nil\n"
    "  self.index = 2\n"
    "  if goal and not self.path then self.state = 'failed' elseif self.path then self.state = 'moving' end\n"
    "  return self.path ~= nil\n"
    "end\n"
    "function A:move_to(p) self.goal, self.target = p, nil; return self:plan(p) end\n"
    "function A:follow(node, distance) self.target, self.goal = node, nil; self.follow_distance = distance or self.follow_distance; self.path = nil; self.state = 'moving' end\n"
    "function A:stop() self.goal, self.target, self.path = nil, nil, nil; self.state = 'idle' end\n"
    "function A:arrived() return self.state == 'arrived' end\n"
    "function A:destroy() self.dead = true; self:stop() end\n"
    "function A:remaining()\n"
    "  if not self.path then return 0 end\n"
    "  local d, p = 0, self.node:world_position()\n"
    "  for i = self.index, #self.path do d = d + flat(self.path[i] - p):length(); p = self.path[i] end\n"
    "  return d\n"
    "end\n"
    "function A:update(dt)\n"
    "  local n = self.node\n"
    "  if self.dead or not n:exists() or dt <= 0 then return end\n"
    "  local pos = n:world_position()\n"
    "  if self.target then\n"
    "    if not self.target:exists() then self:stop()\n"
    "    else\n"
    "      local tp = self.target:world_position()\n"
    "      if flat(tp - pos):length() <= self.follow_distance then self.path = nil; self.state = 'arrived'\n"
    "      else\n"
    "        self.repath_t = (self.repath_t or 0) + dt\n"
    "        if self.repath_t >= self.repath or (not self.path and self.state ~= 'failed') then self:plan(tp) end\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "  local vel = vec3()\n"
    "  if self.path then\n"
    "    local wp = self.path[self.index]\n"
    "    while wp do\n"
    "      local last = self.index == #self.path\n"
    "      if flat(wp - pos):length() > (last and self.arrive or self.corner) then break end\n"
    "      self.index = self.index + 1\n"
    "      wp = self.path[self.index]\n"
    "    end\n"
    "    if not wp then\n"
    "      self.path = nil\n"
    "      if not self.target then self.state = 'arrived'; self.goal = nil end\n"
    "    else\n"
    "      local d = flat(wp - pos)\n"
    "      local len = d:length()\n"
    "      local speed = self.speed\n"
    "      if self.index == #self.path and not self.target then speed = math.min(speed, len / dt) end\n"
    "      if len > 1e-4 then\n"
    "        local dir = d / len\n"
    "        vel = dir * speed\n"
    "        if self.face then\n"
    "          local want = math.deg(math.atan(dir.x, dir.z)) + self.face_offset\n"
    "          local r = n.rotation\n"
    "          local step = wrap(want - r.y)\n"
    "          local most = self.turn_speed * dt\n"
    "          if step > most then step = most elseif step < -most then step = -most end\n"
    "          n.rotation = vec3(r.x, r.y + step, r.z)\n"
    "        end\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "  self.velocity = vel\n"
    "  if n:has('CharacterController') then\n"
    "    self.fall = (self.fall or 0) - self.gravity * dt\n"
    "    character.move(n, vec3(vel.x * dt, self.fall * dt, vel.z * dt))\n"
    "    if character.grounded(n) and self.fall < 0 then self.fall = 0 end\n"
    "  elseif vel.x ~= 0 or vel.z ~= 0 then\n"
    "    local p = pos + vel * dt\n"
    "    local on = nav.nearest(p, 1)\n"
    "    if on then p = vec3(p.x, on.y, p.z) end\n"
    "    n:set_world_position(p)\n"
    "  end\n"
    "end\n"
    "function nav.agent(node, opts)\n"
    "  opts = opts or {}\n"
    "  local a = setmetatable({ node = node, speed = opts.speed or 3.5, arrive = opts.arrive or 0.25, corner = opts.corner or 0.3,\n"
    "                           repath = opts.repath or 0.5, follow_distance = opts.follow_distance or 1.5, turn_speed = opts.turn_speed or 540,\n"
    "                           face = opts.face ~= false, face_offset = opts.face_offset or 0, gravity = opts.gravity or 20,\n"
    "                           state = 'idle', velocity = vec3() }, A)\n"
    "  if opts.auto ~= false then\n"
    "    a.task = task.start(function()\n"
    "      while node:exists() and not a.dead do a:update(wait()) end\n"
    "    end)\n"
    "  end\n"
    "  return a\n"
    "end\n";

void Nav_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "path", LPath }, { "nearest", LNearest }, { "line_clear", LLineClear },
        { "random_point", LRandomPoint }, { "block", LBlock }, { "covers", LCovers }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_pushvalue(S, -1);
    lua_setglobal(S, "nav");
    if (luaL_loadbuffer(S, agentLua, strlen(agentLua), "=nav.agent") != LUA_OK) TraceLog(LOG_FATAL, "SCRIPT: %s", lua_tostring(S, -1));
    lua_insert(S, -2);
    lua_call(S, 1, 0);
}
