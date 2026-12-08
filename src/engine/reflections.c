// Reflection probes: the ReflectionProbe component and class, baking (each probe renders the scene in
// six directions, as a light probe does, and prefilters it for each roughness), the .refl files, and the
// atlas texture the renderer reads them from (render.c binds it; lit.fs blends the probes).
//
// Each roughness level is an octahedral map (the sphere of directions folded onto a square, y up) with
// a one-texel border holding the texels across its edges, so bilinear filtering never seams. Level l is
// the GGX-filtered environment for roughness l/(REFL_LEVELS - 1), as the sky's reflection table is.
// Texels are half floats (RGB16F), in the units of Env colors without pre-exposure.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

const char *const Reflections_Extensions[1] = { ".refl" };

#define REFL_MAGIC "ORREFL01"
#define MAX_REFL_FILES 16           // loaded at once: one atlas cell each
#define MAX_BAKE_PROBES 64
#define ATLAS_COLS 4
#define CELL_W 198
#define CELL_H 130
#define ATLAS_W (CELL_W*ATLAS_COLS)
#define ATLAS_H (CELL_H*(MAX_REFL_FILES/ATLAS_COLS))
#define PREFILTER_SAMPLES 96

// Per level: x, y in the cell and the size without the border (the cell is 130 + 68 wide, 130 tall)
const int Refl_Level[REFL_LEVELS][3] = { { 0, 0, 128 }, { 130, 0, 64 }, { 130, 66, 32 }, { 164, 66, 32 }, { 130, 100, 16 }, { 148, 100, 16 } };

static int LevelTexels(int l) { int s = Refl_Level[l][2] + 2; return s*s; }
static int TotalTexels(void) { int n = 0; for (int l = 0; l < REFL_LEVELS; l++) n += LevelTexels(l); return n; }

typedef struct ReflFileHeader {
    char magic[8];
    int levels;
    int sizes[REFL_LEVELS];
    float center[3];                // where it was captured
} ReflFileHeader;

// A loaded probe file; its index is its atlas cell
typedef struct ReflFile {
    bool used;
    char path[OBJ_NAME];
    long modTime;
    double checkedAt;
    Vector3 center;
    unsigned short *texels;         // RGB halves, level after level, each (size + 2)^2 rows from v = 0
    bool uploaded;
    int lastUse;                    // Reflections_Prepare call that last used it
} ReflFile;

static ReflFile files[MAX_REFL_FILES];
static unsigned int atlas;
static int prepareCalls = 0;

// ----------------------------------------------------------------------------
// Half floats
// ----------------------------------------------------------------------------
static unsigned short ToHalf(float f)
{
    union { float f; unsigned int u; } v = { f };
    unsigned int sign = (v.u >> 16) & 0x8000u;
    int e = (int)((v.u >> 23) & 0xff) - 127 + 15;
    unsigned int m = v.u & 0x7fffffu;
    if (f != f) return 0;                                   // NaN: black
    if (e >= 31) return (unsigned short)(sign | 0x7bffu);   // the largest half (no infinities)
    if (e <= 0)
    {
        if (e < -10) return (unsigned short)sign;
        m |= 0x800000u;
        return (unsigned short)(sign | ((m >> (14 - e)) + ((m >> (13 - e)) & 1u)));
    }
    unsigned int h = sign | ((unsigned int)e << 10) | (m >> 13);
    return (unsigned short)(h + ((m >> 12) & 1u));          // round (a carry into the exponent is still right)
}

static float FromHalf(unsigned short h)
{
    unsigned int sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
    union { unsigned int u; float f; } v;
    if (e == 0) { float r = ldexpf((float)m, -24); return sign ? -r : r; }
    v.u = sign | ((e - 15 + 127) << 23) | (m << 13);
    return v.f;
}

// ----------------------------------------------------------------------------
// Octahedral maps (y up)
// ----------------------------------------------------------------------------
static Vector2 OctEncode(Vector3 n)
{
    float s = fabsf(n.x) + fabsf(n.y) + fabsf(n.z);
    if (s < 1e-8f) return (Vector2){ 0, 0 };
    Vector2 p = { n.x/s, n.z/s };
    if (n.y < 0)
    {
        Vector2 q = { (1 - fabsf(p.y))*(p.x >= 0 ? 1.0f : -1.0f), (1 - fabsf(p.x))*(p.y >= 0 ? 1.0f : -1.0f) };
        p = q;
    }
    return p;
}

// The direction at x, y in -1..1; outside it (the border), the texel across the edge it continues into
static Vector3 OctDecode(float x, float y)
{
    if (x > 1) { x = 2 - x; y = -y; } else if (x < -1) { x = -2 - x; y = -y; }
    if (y > 1) { y = 2 - y; x = -x; } else if (y < -1) { y = -2 - y; x = -x; }
    Vector3 n = { x, 1 - fabsf(x) - fabsf(y), y };
    if (n.y < 0)
    {
        float ox = n.x, oz = n.z;
        n.x = (1 - fabsf(oz))*(ox >= 0 ? 1.0f : -1.0f);
        n.z = (1 - fabsf(ox))*(oz >= 0 ? 1.0f : -1.0f);
    }
    return Vector3Normalize(n);
}

// ----------------------------------------------------------------------------
// The captured cube (six faces as rendered, with box-filtered mips)
// ----------------------------------------------------------------------------
#define CUBE_MIPS 8                 // 128 down to 1
static const Vector3 faceDir[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
static const Vector3 faceUp[6] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0 }, { 0, 1, 0 } };

typedef struct Cube {
    int mips;
    int size[CUBE_MIPS];
    Vector3 *face[6][CUBE_MIPS];    // rows from the bottom, as GL reads them
} Cube;

static void FreeCube(Cube *c)
{
    for (int f = 0; f < 6; f++) for (int m = 0; m < CUBE_MIPS; m++) { free(c->face[f][m]); c->face[f][m] = NULL; }
}

static bool CubeMips(Cube *c)
{
    for (int m = 1; m < CUBE_MIPS && c->size[m - 1] > 1; m++)
    {
        int n = c->size[m - 1]/2, src = c->size[m - 1];
        for (int f = 0; f < 6; f++)
        {
            Vector3 *dst = (Vector3 *)malloc(sizeof(Vector3)*(size_t)n*n), *s = c->face[f][m - 1];
            if (!dst) return false;
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                {
                    Vector3 a = s[(2*y)*src + 2*x], b = s[(2*y)*src + 2*x + 1], d = s[(2*y + 1)*src + 2*x], e = s[(2*y + 1)*src + 2*x + 1];
                    dst[y*n + x] = Vector3Scale(Vector3Add(Vector3Add(a, b), Vector3Add(d, e)), 0.25f);
                }
            c->face[f][m] = dst;
        }
        c->size[m] = n;
        c->mips = m + 1;
    }
    return true;
}

static Vector3 FaceBilinear(const Vector3 *px, int n, float u, float v)
{
    u = Clamp(u, 0, n - 1); v = Clamp(v, 0, n - 1);
    int x0 = (int)u, y0 = (int)v, x1 = x0 + 1 < n ? x0 + 1 : x0, y1 = y0 + 1 < n ? y0 + 1 : y0;
    float fx = u - x0, fy = v - y0;
    Vector3 a = Vector3Lerp(px[y0*n + x0], px[y0*n + x1], fx), b = Vector3Lerp(px[y1*n + x0], px[y1*n + x1], fx);
    return Vector3Lerp(a, b, fy);
}

static Vector3 CubeLevel(const Cube *c, Vector3 d, int m)
{
    float ax = fabsf(d.x), ay = fabsf(d.y), az = fabsf(d.z);
    int f = (ax >= ay && ax >= az) ? (d.x >= 0 ? 0 : 1) : (ay >= az ? (d.y >= 0 ? 2 : 3) : (d.z >= 0 ? 4 : 5));
    Vector3 fw = faceDir[f], up = faceUp[f], right = Vector3CrossProduct(fw, up);
    float ma = Vector3DotProduct(d, fw);
    float x = Vector3DotProduct(d, right)/ma, y = Vector3DotProduct(d, up)/ma;
    int n = c->size[m];
    return FaceBilinear(c->face[f][m], n, (x + 1)*0.5f*n - 0.5f, (y + 1)*0.5f*n - 0.5f);
}

static Vector3 CubeSample(const Cube *c, Vector3 d, float lod)
{
    lod = Clamp(lod, 0, (float)(c->mips - 1));
    int m0 = (int)lod, m1 = m0 + 1 < c->mips ? m0 + 1 : m0;
    Vector3 a = CubeLevel(c, d, m0);
    return m1 == m0 ? a : Vector3Lerp(a, CubeLevel(c, d, m1), lod - m0);
}

static float RadicalInverse(unsigned int b)
{
    b = (b << 16u) | (b >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return (float)b*2.3283064365386963e-10f;
}

// The environment around N as a surface of this roughness reflects it straight back (N = V = R), GGX
// importance sampled; each sample reads the cube mip whose texels match its share of the lobe
static Vector3 Prefilter(const Cube *c, Vector3 N, float rough, float baseLod)
{
    if (rough <= 0.0f) return CubeSample(c, N, baseLod);
    float a = rough*rough, a2 = a*a;
    Vector3 up = fabsf(N.y) < 0.999f ? (Vector3){ 0, 1, 0 } : (Vector3){ 1, 0, 0 };
    Vector3 tx = Vector3Normalize(Vector3CrossProduct(up, N)), ty = Vector3CrossProduct(N, tx);
    float texelAngle = 4.0f*PI/(6.0f*c->size[0]*c->size[0]);
    Vector3 sum = { 0 };
    float w = 0;
    for (unsigned int i = 0; i < PREFILTER_SAMPLES; i++)
    {
        float xi0 = (float)i/PREFILTER_SAMPLES, xi1 = RadicalInverse(i);
        float phi = 2*PI*xi0;
        float cosT = sqrtf((1 - xi1)/(1 + (a2 - 1)*xi1)), sinT = sqrtf(fmaxf(1 - cosT*cosT, 0));
        Vector3 H = Vector3Add(Vector3Add(Vector3Scale(tx, sinT*cosf(phi)), Vector3Scale(ty, sinT*sinf(phi))), Vector3Scale(N, cosT));
        float ndh = cosT;
        Vector3 L = Vector3Subtract(Vector3Scale(H, 2*ndh), N);
        float ndl = Vector3DotProduct(N, L);
        if (ndl <= 0) continue;
        float dd = ndh*ndh*(a2 - 1) + 1;
        float pdf = a2/(PI*dd*dd)*0.25f;                    // D * n.h / (4 v.h), with n = v
        float sampleAngle = 1.0f/(PREFILTER_SAMPLES*pdf + 1e-6f);
        float lod = fmaxf(0.5f*log2f(sampleAngle/texelAngle) + 1.0f, baseLod);
        sum = Vector3Add(sum, Vector3Scale(CubeSample(c, L, lod), ndl));
        w += ndl;
    }
    return w > 0 ? Vector3Scale(sum, 1.0f/w) : CubeSample(c, N, baseLod);
}

// Every level's octahedral texels, borders included
static void FillLevels(const Cube *c, unsigned short *out)
{
    for (int l = 0; l < REFL_LEVELS; l++)
    {
        int s = Refl_Level[l][2], n = s + 2;
        float rough = (float)l/(REFL_LEVELS - 1);
        float baseLod = fmaxf(0.5f*log2f(6.0f*c->size[0]*c->size[0]/(float)(s*s)), 0);   // octahedral texels are larger than the cube's
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++)
            {
                Vector3 d = OctDecode(((i - 1) + 0.5f)/s*2 - 1, ((j - 1) + 0.5f)/s*2 - 1);
                Vector3 v = Prefilter(c, d, rough, baseLod);
                unsigned short *t = out + ((size_t)j*n + i)*3;
                t[0] = ToHalf(v.x); t[1] = ToHalf(v.y); t[2] = ToHalf(v.z);
            }
        out += (size_t)n*n*3;
    }
}

// ----------------------------------------------------------------------------
// Sampling the stored levels (the CPU twin of lit.fs)
// ----------------------------------------------------------------------------
static const unsigned short *LevelData(const ReflFile *f, int l)
{
    const unsigned short *p = f->texels;
    for (int k = 0; k < l; k++) p += (size_t)LevelTexels(k)*3;
    return p;
}

static Vector3 LevelTexel(const unsigned short *t, int n, int x, int y)
{
    const unsigned short *p = t + ((size_t)y*n + x)*3;
    return (Vector3){ FromHalf(p[0]), FromHalf(p[1]), FromHalf(p[2]) };
}

static Vector3 SampleLevel(const ReflFile *f, int l, Vector3 d)
{
    int s = Refl_Level[l][2], n = s + 2;
    Vector2 o = OctEncode(d);
    float u = 1 + (o.x*0.5f + 0.5f)*s - 0.5f, v = 1 + (o.y*0.5f + 0.5f)*s - 0.5f;     // texel space, centers at integers
    u = Clamp(u, 0, n - 1); v = Clamp(v, 0, n - 1);
    int x0 = (int)u, y0 = (int)v, x1 = x0 + 1 < n ? x0 + 1 : x0, y1 = y0 + 1 < n ? y0 + 1 : y0;
    float fx = u - x0, fy = v - y0;
    const unsigned short *t = LevelData(f, l);
    Vector3 a = Vector3Lerp(LevelTexel(t, n, x0, y0), LevelTexel(t, n, x1, y0), fx);
    Vector3 b = Vector3Lerp(LevelTexel(t, n, x0, y1), LevelTexel(t, n, x1, y1), fx);
    return Vector3Lerp(a, b, fy);
}

static Vector3 SampleFile(const ReflFile *f, Vector3 d, float rough)
{
    float lev = Clamp(rough, 0, 1)*(REFL_LEVELS - 1);
    int l0 = (int)lev, l1 = l0 + 1 < REFL_LEVELS ? l0 + 1 : l0;
    Vector3 a = SampleLevel(f, l0, d);
    return l1 == l0 ? a : Vector3Lerp(a, SampleLevel(f, l1, d), lev - l0);
}

// The direction to look up for a ray from p along R: toward where it leaves the box, seen from the capture point
static Vector3 BoxProject(Vector3 p, Vector3 R, Vector3 lo, Vector3 hi, Vector3 center)
{
    float t = 1e30f;
    float pc[3] = { p.x, p.y, p.z }, rc[3] = { R.x, R.y, R.z }, l[3] = { lo.x, lo.y, lo.z }, h[3] = { hi.x, hi.y, hi.z };
    for (int a = 0; a < 3; a++)
    {
        if (fabsf(rc[a]) < 1e-8f) continue;
        float ta = ((rc[a] > 0 ? h[a] : l[a]) - pc[a])/rc[a];
        if (ta < t) t = ta;
    }
    if (t >= 1e30f) return R;
    Vector3 d = Vector3Subtract(Vector3Add(p, Vector3Scale(R, t)), center);
    return Vector3LengthSqr(d) > 1e-10f ? Vector3Normalize(d) : R;
}

// How far inside the box p is, as a weight: 0 on its faces, 1 Blend Distance in
static float BoxWeight(Vector3 p, Vector3 lo, Vector3 hi, float blend)
{
    float e = fminf(fminf(fminf(p.x - lo.x, hi.x - p.x), fminf(p.y - lo.y, hi.y - p.y)), fminf(p.z - lo.z, hi.z - p.z));
    if (e <= 0) return 0;
    return Clamp(e/fmaxf(blend, 1e-3f), 0, 1);
}

// ----------------------------------------------------------------------------
// Probe files and the atlas
// ----------------------------------------------------------------------------
static void FreeFile(ReflFile *f)
{
    free(f->texels);
    memset(f, 0, sizeof(*f));
}

void Reflections_FreeAll(void)
{
    for (int i = 0; i < MAX_REFL_FILES; i++) if (files[i].used) FreeFile(&files[i]);
    if (atlas) rlUnloadTexture(atlas);
    atlas = 0;
    Render_SetReflections(0, NULL, 0);
}

int Reflections_LoadedCount(void)
{
    int n = 0;
    for (int i = 0; i < MAX_REFL_FILES; i++) if (files[i].used && files[i].texels) n++;
    return n;
}

// Reads a .refl file: false (and nothing kept) if it is missing or not a reflection probe file
static bool ReadFile(const char *path, ReflFile *f)
{
    int size = 0;
    unsigned char *data = LoadFileData(Data_Path(path), &size);
    if (!data) return false;
    ReflFileHeader h;
    size_t texels = (size_t)TotalTexels();
    bool ok = size >= (int)sizeof(h);
    if (ok) memcpy(&h, data, sizeof(h));
    ok = ok && memcmp(h.magic, REFL_MAGIC, 8) == 0 && h.levels == REFL_LEVELS;
    for (int l = 0; ok && l < REFL_LEVELS; l++) ok = h.sizes[l] == Refl_Level[l][2];
    ok = ok && (size_t)size == sizeof(h) + texels*3*sizeof(unsigned short);
    if (ok)
    {
        f->texels = (unsigned short *)malloc(texels*3*sizeof(unsigned short));
        ok = f->texels != NULL;
        if (ok) memcpy(f->texels, data + sizeof(h), texels*3*sizeof(unsigned short));
        f->center = (Vector3){ h.center[0], h.center[1], h.center[2] };
    }
    UnloadFileData(data);
    if (!ok) TraceLog(LOG_WARNING, "REFLECTIONS: %s is not a reflection probe file (bake it again)", path);
    return ok;
}

// The loaded file at path, read again when it changed (checked at most once a second); NULL if unreadable
static ReflFile *Load(const char *path)
{
    if (!path[0]) return NULL;
    ReflFile *f = NULL;
    for (int i = 0; i < MAX_REFL_FILES; i++) if (files[i].used && strcmp(files[i].path, path) == 0) { f = &files[i]; break; }
    double now = GetTime();
    if (f && now - f->checkedAt < 1.0) return f->texels ? f : NULL;
    long t = Data_FileExists(Data_Path(path)) ? GetFileModTime(Data_Path(path)) : -1;
    if (f && t == f->modTime) { f->checkedAt = now; return f->texels ? f : NULL; }
    if (f) FreeFile(f);
    else
    {
        for (int i = 0; i < MAX_REFL_FILES && !f; i++) if (!files[i].used) f = &files[i];
        if (!f)         // full: drop the one unused the longest
        {
            f = &files[0];
            for (int i = 1; i < MAX_REFL_FILES; i++) if (files[i].lastUse < f->lastUse) f = &files[i];
            FreeFile(f);
        }
    }
    f->used = true;
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->modTime = t;
    f->checkedAt = now;
    f->lastUse = prepareCalls;
    if (t < 0 || !ReadFile(path, f)) { f->texels = NULL; return NULL; }
    return f;
}

static Vector2 CellOf(const ReflFile *f)
{
    int i = (int)(f - files);
    return (Vector2){ (float)((i % ATLAS_COLS)*CELL_W), (float)((i/ATLAS_COLS)*CELL_H) };
}

// Puts the file's levels into its atlas cell (making the atlas the first time)
static bool Upload(ReflFile *f)
{
    if (!atlas)
    {
        atlas = rlLoadTexture(NULL, ATLAS_W, ATLAS_H, PIXELFORMAT_UNCOMPRESSED_R16G16B16, 1);
        if (!atlas) return false;
        Texture2D t = { atlas, ATLAS_W, ATLAS_H, 1, PIXELFORMAT_UNCOMPRESSED_R16G16B16 };
        SetTextureFilter(t, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(t, TEXTURE_WRAP_CLAMP);
    }
    Vector2 cell = CellOf(f);
    for (int l = 0; l < REFL_LEVELS; l++)
    {
        int n = Refl_Level[l][2] + 2;           // rows of n RGB halves: 6n bytes, a multiple of 4 for even n
        rlUpdateTexture(atlas, (int)cell.x + Refl_Level[l][0], (int)cell.y + Refl_Level[l][1], n, n, PIXELFORMAT_UNCOMPRESSED_R16G16B16, LevelData(f, l));
    }
    f->uploaded = true;
    return true;
}

static void ProbeBox(int id, const ReflectionProbeData *d, Vector3 *lo, Vector3 *hi)
{
    Vector3 c = Scene_WorldPos(id), h = { fabsf(d->size.x)*0.5f, fabsf(d->size.y)*0.5f, fabsf(d->size.z)*0.5f };
    *lo = Vector3Subtract(c, h);
    *hi = Vector3Add(c, h);
}

static float BoxDistance(Vector3 p, Vector3 lo, Vector3 hi)
{
    Vector3 d = { fmaxf(fmaxf(lo.x - p.x, p.x - hi.x), 0), fmaxf(fmaxf(lo.y - p.y, p.y - hi.y), 0), fmaxf(fmaxf(lo.z - p.z, p.z - hi.z), 0) };
    return Vector3Length(d);
}

static float BoxVolume(Vector3 lo, Vector3 hi) { return (hi.x - lo.x)*(hi.y - lo.y)*(hi.z - lo.z); }

// A probe the renderer or the sampler blends, with what to sort it by
typedef struct Active { RenderReflection r; ReflFile *f; float dist, volume; } Active;

// The scene's visible baked probes, the MAX_REFLECTION_PROBES nearest viewPos, smallest box first
static int Gather(Vector3 viewPos, float preExposure, Active *out)
{
    int n = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const ReflectionProbeData *d = o ? REFLECTION_PROBE_DATA(o) : NULL;
        if (!d || !d->data[0] || !Scene_EffectiveVisible(id)) continue;
        ReflFile *f = Load(d->data);
        if (!f) continue;
        f->lastUse = prepareCalls;
        Active a = { 0 };
        a.f = f;
        ProbeBox(id, d, &a.r.boxMin, &a.r.boxMax);
        a.r.cell = CellOf(f);
        a.r.center = f->center;
        a.r.blend = d->blend;
        a.r.scale = d->intensity*preExposure;
        a.r.boxProjection = d->boxProjection;
        a.dist = BoxDistance(viewPos, a.r.boxMin, a.r.boxMax);
        a.volume = BoxVolume(a.r.boxMin, a.r.boxMax);
        // keep the nearest
        if (n == MAX_REFLECTION_PROBES && a.dist >= out[n - 1].dist) continue;
        int k = n < MAX_REFLECTION_PROBES ? n++ : MAX_REFLECTION_PROBES - 1;
        out[k] = a;
        for (; k > 0 && out[k - 1].dist > out[k].dist; k--) { Active t = out[k]; out[k] = out[k - 1]; out[k - 1] = t; }
    }
    for (int i = 1; i < n; i++)         // smallest box first: inner probes win over the ones around them
        for (int k = i; k > 0 && out[k - 1].volume > out[k].volume; k--) { Active t = out[k]; out[k] = out[k - 1]; out[k - 1] = t; }
    return n;
}

void Reflections_Prepare(const Env *env, Vector3 viewPos)
{
    prepareCalls++;
    Active act[MAX_REFLECTION_PROBES];
    int n = Gather(viewPos, env ? env->preExposure : 1.0f, act);
    RenderReflection list[MAX_REFLECTION_PROBES];
    int m = 0;
    for (int i = 0; i < n; i++)
    {
        if (!act[i].f->uploaded && !Upload(act[i].f)) continue;
        list[m++] = act[i].r;
    }
    Render_SetReflections(atlas, list, m);
    // files no probe used for a while (deleted probes, other scenes) go
    for (int i = 0; i < MAX_REFL_FILES; i++) if (files[i].used && prepareCalls - files[i].lastUse > 600) FreeFile(&files[i]);
}

bool Reflections_Sample(Vector3 p, Vector3 dir, float roughness, Vector3 *out)
{
    Active act[MAX_REFLECTION_PROBES];
    int n = Gather(p, 1.0f, act);
    Vector3 R = Vector3LengthSqr(dir) > 1e-10f ? Vector3Normalize(dir) : (Vector3){ 0, 1, 0 };
    Vector3 sum = { 0 };
    float rest = 1;
    for (int i = 0; i < n && rest > 0.001f; i++)
    {
        const RenderReflection *r = &act[i].r;
        float w = BoxWeight(p, r->boxMin, r->boxMax, r->blend);
        if (w <= 0) continue;
        Vector3 d = r->boxProjection ? BoxProject(p, R, r->boxMin, r->boxMax, r->center) : R;
        sum = Vector3Add(sum, Vector3Scale(SampleFile(act[i].f, d, roughness), r->scale*w*rest));
        rest *= 1 - w;
    }
    if (rest >= 0.999f) return false;
    if (out) *out = Vector3Scale(sum, 1.0f/(1 - rest));      // the probes' share alone, as if they covered p fully
    return true;
}

// ----------------------------------------------------------------------------
// Baking
// ----------------------------------------------------------------------------
static RenderTexture2D capRT;

static bool MakeCapture(void)
{
    int n = REFL_CAPTURE;
    capRT = (RenderTexture2D){ 0 };
    capRT.id = rlLoadFramebuffer();
    if (!capRT.id) return false;
    capRT.texture = (Texture2D){ rlLoadTexture(NULL, n, n, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32, 1), n, n, 1, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32 };
    capRT.depth = (Texture2D){ rlLoadTextureDepth(n, n, true), n, n, 1, 19 };
    rlFramebufferAttach(capRT.id, capRT.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    rlFramebufferAttach(capRT.id, capRT.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_RENDERBUFFER, 0);
    bool ok = capRT.texture.id && rlFramebufferComplete(capRT.id);
    rlBindFramebuffer(0x8D40, 0);
    return ok;
}

static void FreeCapture(void)
{
    if (capRT.texture.id) rlUnloadTexture(capRT.texture.id);
    if (capRT.id) rlUnloadFramebuffer(capRT.id);        // also deletes the depth renderbuffer attached to it
    capRT = (RenderTexture2D){ 0 };
}

// The sky as the view draws it, as radiance (skyspec.fs: the screen colors through the inverse tone curve)
static float InvAces(float c)
{
    float y = powf(Clamp(c, 0, 0.995f), 2.2f);
    float a = 2.51f - 2.43f*y, b = 0.03f - 0.59f*y, k = -0.14f*y;
    return (-b + sqrtf(fmaxf(b*b - 4*a*k, 0)))/(2*a)/1.05f;
}

static Vector3 SkyRadiance(const Env *env, Vector3 d)
{
    Vector3 s = Vector3Lerp(env->skyHorizon, env->skyTop, powf(Clamp(d.y, 0, 1), 0.6f));
    if (d.y < 0) s = Vector3Lerp(env->skyHorizon, Vector3Scale(env->skyHorizon, 0.35f), Clamp(-d.y*3, 0, 1));
    return (Vector3){ InvAces(s.x), InvAces(s.y), InvAces(s.z) };
}

// Renders the six views around p into the cube's first level (without pre-exposure)
static bool CaptureCube(Vector3 p, const Env *env, float glow, Cube *cube)
{
    Env e = *env;
    e.lightCount = 0;
    Scene_AddLights(&e, p, glow, 160);
    int n = REFL_CAPTURE;
    float pre = env->preExposure > 0 ? env->preExposure : 1.0f;
    cube->mips = 1;
    cube->size[0] = n;
    for (int f = 0; f < 6; f++)
    {
        Camera3D cam = { p, Vector3Add(p, faceDir[f]), faceUp[f], 90.0f, CAMERA_PERSPECTIVE };
        ClearBackground(BLANK);                 // alpha 0: nothing was drawn there, the sky shows
        Render_MainBegin(cam, &e);
        Scene_Draw(p, glow);
        Scene_DrawBlended(p);
        Render_MainEnd();
        rlDrawRenderBatchActive();
        float *px = (float *)rlReadTexturePixels(capRT.texture.id, n, n, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32);
        Vector3 *dst = (Vector3 *)malloc(sizeof(Vector3)*(size_t)n*n);
        if (!px || !dst) { MemFree(px); free(dst); return false; }
        Vector3 fw = faceDir[f], right = Vector3CrossProduct(fw, faceUp[f]), up = faceUp[f];
        for (int j = 0; j < n; j++)             // rows from the bottom (GL)
            for (int i = 0; i < n; i++)
            {
                const float *c = px + ((size_t)j*n + i)*4;
                Vector3 L;
                if (c[3] > 0.5f) L = (Vector3){ c[0], c[1], c[2] };
                else
                {
                    float x = (i + 0.5f)/n*2 - 1, y = (j + 0.5f)/n*2 - 1;
                    L = SkyRadiance(&e, Vector3Normalize(Vector3Add(fw, Vector3Add(Vector3Scale(right, x), Vector3Scale(up, y)))));
                }
                dst[(size_t)j*n + i] = Vector3Scale(L, 1.0f/pre);
            }
        MemFree(px);
        cube->face[f][0] = dst;
    }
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
    if (!j) snprintf(out, size, "probe");
}

static bool WriteProbe(const char *rel, Vector3 center, const unsigned short *texels)
{
    ReflFileHeader h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, REFL_MAGIC, 8);
    h.levels = REFL_LEVELS;
    for (int l = 0; l < REFL_LEVELS; l++) h.sizes[l] = Refl_Level[l][2];
    h.center[0] = center.x; h.center[1] = center.y; h.center[2] = center.z;
    size_t bytes = sizeof(h) + (size_t)TotalTexels()*3*sizeof(unsigned short);
    unsigned char *buf = (unsigned char *)malloc(bytes);
    if (!buf) return false;
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), texels, bytes - sizeof(h));
    bool ok = SaveFileData(Data_Path(rel), buf, (int)bytes);
    free(buf);
    return ok;
}

bool Reflections_Bake(const Env *env, int only, ReflectionBakeStats *stats, char *err, int errSize)
{
    double t0 = GetTime();
    char localErr[8];
    if (!err || errSize <= 0) { err = localErr; errSize = sizeof(localErr); }
    if (stats) *stats = (ReflectionBakeStats){ 0 };
    err[0] = 0;
    Scene_Sync();
    int ids[MAX_BAKE_PROBES], np = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !REFLECTION_PROBE_DATA(o) || (only >= 0 && id != only) || (only < 0 && !Scene_EffectiveVisible(id))) continue;
        if (np >= MAX_BAKE_PROBES) { snprintf(err, errSize, "more than %d reflection probes", MAX_BAKE_PROBES); return false; }
        ids[np++] = id;
    }
    if (np == 0) { snprintf(err, errSize, only >= 0 ? "that node is not a reflection probe" : "the scene has no visible reflection probe"); return false; }

    size_t perProbe = (size_t)TotalTexels()*3;
    unsigned short *baked = (unsigned short *)malloc(sizeof(unsigned short)*perProbe*(size_t)np);
    if (!baked) { snprintf(err, errSize, "out of memory"); return false; }
    if (!MakeCapture()) { snprintf(err, errSize, "could not make the capture target"); FreeCapture(); free(baked); return false; }

    float glow = SmoothStep01(0.25f, 0.7f, env->night);
    bool failed = false;
    Render_SetReflections(0, NULL, 0);          // the captures reflect the sky only
    Render_CaptureBegin(capRT);
    for (int i = 0; i < np && !failed; i++)
    {
        Vector3 p = Scene_WorldPos(ids[i]);
        Probes_Prepare(env, p);                 // the light probes' indirect light around this probe
        Render_ShadowBegin(p, env->sunDir);
        Scene_Draw(p, glow);
        Render_ShadowEnd();
        Cube cube = { 0 };
        if (!CaptureCube(p, env, glow, &cube)) { snprintf(err, errSize, "could not read the capture back"); failed = true; }
        else if (!CubeMips(&cube)) { snprintf(err, errSize, "out of memory"); failed = true; }
        else FillLevels(&cube, baked + perProbe*i);
        FreeCube(&cube);
        if (!failed) TraceLog(LOG_INFO, "REFLECTIONS: captured '%s'", Scene_Get(ids[i])->name);
    }
    Render_CaptureEnd();
    FreeCapture();
    if (failed) { free(baked); return false; }

    // Write every probe (only when all baked)
    MakeDirectory(Data_Path("reflections"));
    char sceneName[16], nodeName[17], rel[OBJ_NAME];     // "reflections/" + 15 + "_" + 16 + ".refl" fits in a data path
    SafeName(Scene_Path()[0] ? GetFileNameWithoutExt(Scene_Path()) : "scene", sceneName, sizeof(sceneName));
    for (int i = 0; i < np; i++)
    {
        Object *o = Scene_Get(ids[i]);
        SafeName(o->name, nodeName, sizeof(nodeName));
        snprintf(rel, sizeof(rel), "reflections/%s_%s.refl", sceneName, nodeName);
        if (!WriteProbe(rel, Scene_WorldPos(ids[i]), baked + perProbe*i)) { snprintf(err, errSize, "could not write %s", rel); free(baked); return false; }
        snprintf(REFLECTION_PROBE_DATA(o)->data, OBJ_NAME, "%s", rel);
        for (int k = 0; k < MAX_REFL_FILES; k++) if (files[k].used && strcmp(files[k].path, rel) == 0) FreeFile(&files[k]);  // read the new file
        if (stats) stats->probes++;
    }
    free(baked);
    if (stats) stats->seconds = GetTime() - t0;
    return true;
}

// ----------------------------------------------------------------------------
// The ReflectionProbe component and class
// ----------------------------------------------------------------------------
static const PropDesc propsRefl[] = {
    { "size", "Size", PT_VEC3, PROP_OFFSET(ReflectionProbeData, size), 0.5f, 1000, 0.5f, NULL, 0, 0 },
    { "blend", "Blend Distance", PT_FLOAT, PROP_OFFSET(ReflectionProbeData, blend), 0, 20, 0.1f, NULL, 0, 0 },
    { "box_projection", "Box Projection", PT_BOOL, PROP_OFFSET(ReflectionProbeData, boxProjection), 0, 1, 1, NULL, 0, 0 },
    { "intensity", "Intensity", PT_FLOAT, PROP_OFFSET(ReflectionProbeData, intensity), 0, 8, 0.05f, NULL, 0, 0 },
    { "data", "Baked Data", PT_FILE, PROP_OFFSET(ReflectionProbeData, data), 0, 0, 0, Reflections_Extensions, 1, 0 },
};

static void ReflDefaults(void *data)
{
    ReflectionProbeData *d = (ReflectionProbeData *)data;
    d->size = (Vector3){ 10, 5, 10 };
    d->blend = 1.0f;
    d->boxProjection = true;
    d->intensity = 1.0f;
}

static void ReflDescribe(const Object *o, const void *data, char *buf, int size)
{
    const ReflectionProbeData *d = (const ReflectionProbeData *)data;
    if (!d->data[0]) { snprintf(buf, size, "Not baked yet: press Bake Reflection Probes."); return; }
    ReflFile *f = Load(d->data);
    if (!f) { snprintf(buf, size, "The baked file is missing or unreadable:\n%s\nBake again.", d->data); return; }
    bool same = !o || Vector3Distance(f->center, Scene_WorldPos(o->id)) < 0.01f;
    snprintf(buf, size, "Baked: %s%s", GetFileName(d->data), same ? "" : "\nThe probe moved since it was baked: bake again.");
}

const ComponentInfo Engine_ReflectionProbeComponent = {
    .name = "ReflectionProbe", .desc = "Baked reflections for shiny surfaces inside its box: floors, metal and water reflect the room around them instead of the sky.",
    .size = sizeof(ReflectionProbeData), .props = propsRefl, .propCount = sizeof(propsRefl)/sizeof(propsRefl[0]), .addable = true,
    .defaults = ReflDefaults, .describe = ReflDescribe, .icon = "reflection",
    .usePickBox = true, .pickBox = { { -0.4f, -0.4f, -0.4f }, { 0.4f, 0.4f, 0.4f } },
};

static const int reflClassComps[] = { COMP_REFLECTION_PROBE };
const ClassInfo Engine_ReflectionProbeClass = {
    .name = "ReflectionProbe", .label = "Reflection", .icon = "reflection", .parent = CLS_NODE3D, .components = reflClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A reflection captured at its position: bake it so shiny surfaces inside its box reflect what is around them."
};

// ----------------------------------------------------------------------------
// Lua: reflections.sample(p, dir [, roughness])
// ----------------------------------------------------------------------------
static int LSample(lua_State *S)
{
    Vector3 p = Script_ToVec3(S, 1), d = Script_ToVec3(S, 2);
    float rough = (float)luaL_optnumber(S, 3, 0);
    Vector3 c;
    if (!Reflections_Sample(p, d, rough, &c)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, c);
    return 1;
}

void Reflections_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "sample", LSample }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "reflections");
}
