// scene_instance.c: GPU instancing and levels of detail for repeated models.
// Nodes whose only geometry is a Model (no Animator drawing it, no other building component) are grouped
// by model file, material overrides, tint, shadow setting and mirroring. A group with INSTANCE_MIN or more members keeps one
// GPU copy of the model (and two simpler copies for the distance) and draws its members, still or moving,
// with one instanced draw per material and level; its members stay out of the batched chunks.
#include "scene_internal.h"

#define INSTANCE_MIN    3
#define MAX_INST_GROUPS 512
#define LOD_LEVELS      3
// A member's size on screen: its bounding radius over its distance from the camera
#define LOD1_RATIO      0.06f       // smaller than this: the first simpler copy
#define LOD2_RATIO      0.02f       // the simplest copy
#define CULL_RATIO      0.0025f     // not drawn at all (a 1 m wide model past about 200 m)

typedef struct InstLod { Mesh *mesh; int *mat; int parts, tris; } InstLod;

typedef struct InstGroup {
    bool used;
    char path[OBJ_NAME];
    unsigned long long overrides;   // the Model's material overrides (Model_OverrideKey)
    int version;                // the model file's and material's version the copies were made from
    Color tint;
    bool cast, mirror, lod;
    int count;                  // members found this sync
    int idle;                   // syncs in a row without enough members
    bool built;
    InstLod lods[LOD_LEVELS];
    int lodCount;
    BoundingBox bounds;         // local
    Matrix *xf;                 // the drawn members' world matrices this sync
    int n, cap;
} InstGroup;

static InstGroup groups[MAX_INST_GROUPS];
static Matrix *scratch[LOD_LEVELS];
static int scratchCap = 0;
static float lodBias = 1.0f;
static int statGroups, statInstances, statDrawn;

void Scene_SetLodBias(float bias) { lodBias = Clamp(bias, 0.0f, 100.0f); }
float Scene_LodBias(void) { return lodBias; }

void Scene_InstanceStats(int *groupsOut, int *instances, int *drawn)
{
    if (groupsOut) *groupsOut = statGroups;
    if (instances) *instances = statInstances;
    if (drawn) *drawn = statDrawn;
}

static void FreeLods(InstGroup *g)
{
    for (int l = 0; l < g->lodCount; l++)
    {
        for (int k = 0; k < g->lods[l].parts; k++) if (g->lods[l].mesh[k].vertexCount) UnloadMesh(g->lods[l].mesh[k]);
        free(g->lods[l].mesh); free(g->lods[l].mat);
    }
    memset(g->lods, 0, sizeof(g->lods));
    g->lodCount = 0;
    g->built = false;
}

static void FreeGroup(InstGroup *g)
{
    FreeLods(g);
    free(g->xf);
    memset(g, 0, sizeof(*g));
}

void Inst_FreeAll(void)
{
    for (int i = 0; i < MAX_INST_GROUPS; i++) if (groups[i].used) FreeGroup(&groups[i]);
    for (int l = 0; l < LOD_LEVELS; l++) { free(scratch[l]); scratch[l] = NULL; }
    scratchCap = 0;
    statGroups = statInstances = statDrawn = 0;
}

// The Model of a node that can be drawn as an instance, or NULL
static const ModelData *InstanceModel(const Object *o)
{
    if (Scene_DrawsGeometry(o)) return NULL;
    const ModelData *md = NULL;
    for (int k = 0; k < o->compCount; k++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[k].type);
        if (!ci || !ci->build) continue;
        if (o->comps[k].type != COMP_MODEL) return NULL;
        md = (const ModelData *)o->comps[k].data;
    }
    return md && md->path[0] ? md : NULL;
}

static bool SameColor(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

static int FindGroup(const ModelData *md, bool cast, bool mirror, int hint)
{
    bool lod = md->lod;
    unsigned long long key = Model_OverrideKey(md);
    #define MATCHES(g) ((g)->used && (g)->cast == cast && (g)->mirror == mirror && (g)->lod == lod && SameColor((g)->tint, md->tint) && strcmp((g)->path, md->path) == 0 && (g)->overrides == key)
    if (hint >= 0 && hint < MAX_INST_GROUPS && MATCHES(&groups[hint])) return hint;
    int free_ = -1;
    for (int i = 0; i < MAX_INST_GROUPS; i++)
    {
        if (MATCHES(&groups[i])) return i;
        if (!groups[i].used && free_ < 0) free_ = i;
    }
    #undef MATCHES
    if (free_ < 0) return -1;
    InstGroup *g = &groups[free_];
    memset(g, 0, sizeof(*g));
    g->used = true;
    snprintf(g->path, sizeof(g->path), "%s", md->path);
    g->overrides = key;
    g->tint = md->tint; g->cast = cast; g->mirror = mirror; g->lod = lod;
    g->version = -1;
    return free_;
}

void Inst_Count(void)
{
    for (int i = 0; i < MAX_INST_GROUPS; i++) { groups[i].count = 0; groups[i].n = 0; }
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
        const Object *o = &sceneObjs[i];
        int hint = c->inst - 1;
        c->inst = 0;
        if (!o->alive || !c->effVisible) continue;
        const ModelData *md = InstanceModel(o);
        if (!md) continue;
        int g = FindGroup(md, Scene_CastsShadow(o), Mat_Mirrors(c->world), hint);
        if (g < 0) continue;
        groups[g].count++;
        c->inst = g + 1;
    }
}

bool Inst_Takes(int id)
{
    const ObjCache *c = &sceneCache[id];
    return c->inst > 0 && groups[c->inst - 1].count >= INSTANCE_MIN;
}

// A simpler copy of g: vertices in the same cell of a grid (cell wide) merge at their average; triangles
// that lose a corner that way are dropped. Each vertex keeps its own normal, color and UV.
static void Decimate(const MeshBuilder *g, BoundingBox box, float cell, MeshBuilder *out)
{
    MB_Init(out);
    Vector3 size = Vector3Subtract(box.max, box.min);
    int nx = (int)(size.x/cell) + 1, ny = (int)(size.y/cell) + 1, nz = (int)(size.z/cell) + 1;
    if ((long)nx*ny*nz > (1 << 22) || g->count < 3) return;
    int cells = nx*ny*nz;
    int *slot = (int *)malloc(sizeof(int)*(size_t)cells);
    int *cellOf = (int *)malloc(sizeof(int)*(size_t)g->count);
    float *sum = (float *)calloc((size_t)g->count*4, sizeof(float));
    if (!slot || !cellOf || !sum) { free(slot); free(cellOf); free(sum); return; }
    for (int i = 0; i < cells; i++) slot[i] = -1;
    int clusters = 0;
    for (int v = 0; v < g->count; v++)
    {
        const float *p = &g->pos[v*3];
        int ix = (int)((p[0] - box.min.x)/cell), iy = (int)((p[1] - box.min.y)/cell), iz = (int)((p[2] - box.min.z)/cell);
        ix = ix < 0 ? 0 : (ix >= nx ? nx - 1 : ix); iy = iy < 0 ? 0 : (iy >= ny ? ny - 1 : iy); iz = iz < 0 ? 0 : (iz >= nz ? nz - 1 : iz);
        int key = ix + nx*(iy + ny*iz);
        if (slot[key] < 0) slot[key] = clusters++;
        int k = slot[key];
        cellOf[v] = k;
        sum[k*4] += p[0]; sum[k*4 + 1] += p[1]; sum[k*4 + 2] += p[2]; sum[k*4 + 3] += 1;
    }
    for (int k = 0; k < clusters; k++) { float w = sum[k*4 + 3]; sum[k*4] /= w; sum[k*4 + 1] /= w; sum[k*4 + 2] /= w; }
    int lastMat = -1;
    for (int t = 0; t + 2 < g->count; t += 3)
    {
        int a = cellOf[t], b = cellOf[t + 1], c = cellOf[t + 2];
        if (a == b || b == c || a == c) continue;
        int m = MB_TriMaterial(g, t/3);
        if (m != lastMat) { MB_SetMaterial(out, m); lastMat = m; }
        for (int j = 0; j < 3; j++)
        {
            int v = t + j, k = cellOf[v];
            Vector3 p = { sum[k*4], sum[k*4 + 1], sum[k*4 + 2] };
            Vector3 n = { g->nrm[v*3], g->nrm[v*3 + 1], g->nrm[v*3 + 2] };
            Vector2 uv = g->uv ? (Vector2){ g->uv[v*2], g->uv[v*2 + 1] } : (Vector2){ 0 };
            Vector4 tan = g->tan ? (Vector4){ g->tan[v*4], g->tan[v*4 + 1], g->tan[v*4 + 2], g->tan[v*4 + 3] } : (Vector4){ 0 };
            Color col = { g->col[v*4], g->col[v*4 + 1], g->col[v*4 + 2], g->col[v*4 + 3] };
            MB_VertexEx(out, p, n, uv, tan, col);
        }
    }
    free(slot); free(cellOf); free(sum);
}

static bool AddLod(InstGroup *g, const MeshBuilder *geo)
{
    InstLod *l = &g->lods[g->lodCount];
    l->parts = Scene_UploadOpaqueParts(geo, &l->mesh, &l->mat);
    l->tris = geo->count/3;
    g->lodCount++;
    return l->parts > 0;
}

static void Build(InstGroup *g, int id, int version)
{
    FreeLods(g);
    g->version = version;
    g->built = true;
    g->bounds = sceneCache[id].bounds;
    const MeshBuilder *geo = Scene_Geometry(id);
    if (!geo || geo->count == 0) return;
    AddLod(g, geo);
    if (!g->lod) return;
    float size = Vector3Length(Vector3Subtract(g->bounds.max, g->bounds.min));
    static const float div[LOD_LEVELS - 1] = { 40.0f, 14.0f };
    int prevTris = geo->count/3;
    for (int k = 0; k < LOD_LEVELS - 1 && size > 0; k++)
    {
        MeshBuilder simple;
        Decimate(geo, g->bounds, size/div[k], &simple);
        int tris = simple.count/3;
        if (tris > 0 && tris < prevTris*0.8f) { AddLod(g, &simple); prevTris = tris; }
        MB_Free(&simple);
    }
}

void Inst_Finish(void)
{
    statGroups = statInstances = 0;
    for (int i = 0; i < MAX_INST_GROUPS; i++)
    {
        InstGroup *g = &groups[i];
        if (!g->used) continue;
        if (g->count < INSTANCE_MIN)
        {
            if (++g->idle > 2) FreeGroup(g);
            else if (g->built) FreeLods(g);
            continue;
        }
        g->idle = 0;
        statGroups++;
        statInstances += g->count;
        if (g->count > g->cap)
        {
            int cap = g->count + g->count/2 + 8;
            Matrix *xf = (Matrix *)realloc(g->xf, sizeof(Matrix)*(size_t)cap);
            if (!xf) continue;
            g->xf = xf;
            g->cap = cap;
        }
        if (g->count > scratchCap)
        {
            int cap = g->count + g->count/2 + 8;
            bool ok = true;
            for (int l = 0; l < LOD_LEVELS && ok; l++)
            {
                Matrix *s = (Matrix *)realloc(scratch[l], sizeof(Matrix)*(size_t)cap);
                if (s) scratch[l] = s; else ok = false;
            }
            if (ok) scratchCap = cap;
        }
    }
    for (int i = 0; i < sceneObjCount; i++)
    {
        ObjCache *c = &sceneCache[i];
        if (!c->instanced) continue;
        InstGroup *g = &groups[c->inst - 1];
        const ModelData *md = MODEL_DATA(&sceneObjs[i]);
        int version = Res_Model(g->path)->version*7919 + (md ? Model_MaterialVersion(md) : 0);
        if (!g->built || g->version != version) Build(g, i, version);
        if (g->n < g->cap) g->xf[g->n++] = c->world;
    }
}

void Inst_Draw(Vector3 camPos, bool shadow)
{
    statDrawn = 0;
    for (int i = 0; i < MAX_INST_GROUPS; i++)
    {
        InstGroup *g = &groups[i];
        if (!g->used || !g->built || g->lodCount == 0 || g->n == 0 || (shadow && !g->cast)) continue;
        int n[LOD_LEVELS] = { 0 };
        float radius = Vector3Length(Vector3Subtract(g->bounds.max, g->bounds.min))*0.5f;
        for (int k = 0; k < g->n && k < scratchCap; k++)
        {
            BoundingBox wb = Scene_WorldBox(g->bounds, g->xf[k]);
            Vector3 d = Vector3Subtract(wb.max, wb.min);
            float size = fmaxf(d.x, fmaxf(d.y, d.z));
            if ((shadow && Scene_TooSmallToCast(size)) || !Render_BoxVisible(wb)) continue;
            int level = 0;
            if (g->lod && lodBias > 0)
            {
                Vector3 center = Vector3Scale(Vector3Add(wb.min, wb.max), 0.5f);
                float scale = Vector3Length((Vector3){ g->xf[k].m0, g->xf[k].m1, g->xf[k].m2 });
                float ratio = radius*scale/fmaxf(Vector3Distance(camPos, center), 0.001f)/lodBias;
                if (ratio < CULL_RATIO) continue;
                level = ratio < LOD2_RATIO ? 2 : ratio < LOD1_RATIO ? 1 : 0;
                if (level >= g->lodCount) level = g->lodCount - 1;
            }
            scratch[level][n[level]++] = g->xf[k];
        }
        for (int l = 0; l < g->lodCount; l++)
        {
            if (!n[l]) continue;
            statDrawn += n[l];
            for (int p = 0; p < g->lods[l].parts; p++) DrawPartMatInstanced(g->lods[l].mesh[p], scratch[l], n[l], g->mirror, g->lods[l].mat[p]);
        }
    }
}

int Inst_LodTriangles(const char *path, int level)
{
    for (int i = 0; i < MAX_INST_GROUPS; i++)
        if (groups[i].used && groups[i].built && strcmp(groups[i].path, path) == 0)
            return level >= 0 && level < groups[i].lodCount ? groups[i].lods[level].tris : 0;
    return 0;
}
