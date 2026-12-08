// Light probes: the LightProbeVolume component and class, baking (each probe renders the scene in six
// directions and keeps the light as L2 spherical harmonics), the .probes files, and handing the loaded
// volumes to the renderer (render.c binds them as 3D textures; lit.fs blends them in).
//
// Stored coefficients are premultiplied by the cosine lobe (and divided by pi, the engine's light
// convention) and by the basis constants, so the ambient light for a surface facing n is the
// polynomial c0 + c1 y + c2 z + c3 x + c4 xy + c5 yz + c6 (3z^2 - 1) + c7 xz + c8 (x^2 - y^2).
// A uniform sky of radiance L gives c0 = L; a sky above and ground below gives exactly the hemisphere
// blend the shader uses without probes.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

const char *const Probes_Extensions[1] = { ".probes" };

#define SH_N 9
#define PROBE_MAGIC "ORPROBE1"
#define MAX_PROBE_FILES 16
#define MAX_BAKE_VOLUMES 32
#define SHADOW_MOVE 30.0f           // re-render the bake's shadow map when the probe is this far from its center

typedef struct ProbeFileHeader {
    char magic[8];
    int dims[3];
    float origin[3], step[3];
} ProbeFileHeader;

// A loaded volume file
typedef struct ProbeFile {
    bool used;
    char path[OBJ_NAME];
    long modTime;
    double checkedAt;
    int dims[3];
    Vector3 origin, step;
    float *coef;                    // probe-major: probe (x + nx*(y + ny*z)), then 9 coefficients of RGB
    unsigned int tex;
    int lastUse;                    // Probes_Prepare call that last used it
} ProbeFile;

static ProbeFile files[MAX_PROBE_FILES];
static int prepareCalls = 0;

// ----------------------------------------------------------------------------
// Spherical harmonics
// ----------------------------------------------------------------------------
static const float shK[SH_N] = { 0.282095f, 0.488603f, 0.488603f, 0.488603f, 1.092548f, 1.092548f, 0.315392f, 1.092548f, 0.546274f };
static const float shA[SH_N] = { 1.0f, 2.0f/3, 2.0f/3, 2.0f/3, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f };     // cosine lobe / pi

static void ShPoly(Vector3 d, float p[SH_N])
{
    p[0] = 1.0f; p[1] = d.y; p[2] = d.z; p[3] = d.x;
    p[4] = d.x*d.y; p[5] = d.y*d.z; p[6] = 3.0f*d.z*d.z - 1.0f; p[7] = d.x*d.z; p[8] = d.x*d.x - d.y*d.y;
}

static Vector3 ShEval(const float *c, Vector3 n)
{
    float p[SH_N];
    if (Vector3LengthSqr(n) < 1e-8f) return (Vector3){ c[0], c[1], c[2] };     // the average over all directions
    ShPoly(n, p);
    Vector3 r = { 0 };
    for (int k = 0; k < SH_N; k++) { r.x += c[k*3]*p[k]; r.y += c[k*3 + 1]*p[k]; r.z += c[k*3 + 2]*p[k]; }
    return (Vector3){ fmaxf(r.x, 0), fmaxf(r.y, 0), fmaxf(r.z, 0) };
}

// ----------------------------------------------------------------------------
// The grid
// ----------------------------------------------------------------------------
bool Probes_Grid(Vector3 center, const ProbeVolumeData *d, int dims[3], Vector3 *origin, Vector3 *step)
{
    float sp = fmaxf(d->spacing, 0.05f);
    float size[3] = { fmaxf(fabsf(d->size.x), 0.01f), fmaxf(fabsf(d->size.y), 0.01f), fmaxf(fabsf(d->size.z), 0.01f) };
    float st[3];
    long total = 1;
    for (int a = 0; a < 3; a++)
    {
        int n = (int)floorf(size[a]/sp + 0.5f) + 1;
        if (n < 2) n = 2;
        if (n > PROBE_AXIS_MAX) n = PROBE_AXIS_MAX;
        dims[a] = n;
        st[a] = size[a]/(n - 1);
        total *= n;
    }
    *origin = (Vector3){ center.x - size[0]*0.5f, center.y - size[1]*0.5f, center.z - size[2]*0.5f };
    *step = (Vector3){ st[0], st[1], st[2] };
    return total <= PROBE_MAX;
}

// How far inside a grid p is, as a weight: 1 from half a cell inside its outer probes, 0 half a cell outside
static float GridWeight(const int dims[3], Vector3 origin, Vector3 step, Vector3 p, Vector3 *cell)
{
    Vector3 c = { (p.x - origin.x)/step.x, (p.y - origin.y)/step.y, (p.z - origin.z)/step.z };
    *cell = c;
    float e = fminf(fminf(fminf(c.x, dims[0] - 1 - c.x), fminf(c.y, dims[1] - 1 - c.y)), fminf(c.z, dims[2] - 1 - c.z));
    return Clamp(e + 0.5f, 0.0f, 1.0f);
}

// Trilinear blend of the 8 probes around cell (clamped into the grid)
static void GridCoef(const float *coef, const int dims[3], Vector3 cell, float out[SH_N*3])
{
    float c[3] = { Clamp(cell.x, 0, dims[0] - 1), Clamp(cell.y, 0, dims[1] - 1), Clamp(cell.z, 0, dims[2] - 1) };
    int i0[3]; float f[3];
    for (int a = 0; a < 3; a++)
    {
        i0[a] = (int)floorf(c[a]);
        if (i0[a] >= dims[a] - 1) i0[a] = dims[a] - 2;
        f[a] = c[a] - i0[a];
    }
    memset(out, 0, sizeof(float)*SH_N*3);
    for (int k = 0; k < 8; k++)
    {
        int x = i0[0] + (k & 1), y = i0[1] + ((k >> 1) & 1), z = i0[2] + ((k >> 2) & 1);
        float w = ((k & 1) ? f[0] : 1 - f[0])*(((k >> 1) & 1) ? f[1] : 1 - f[1])*(((k >> 2) & 1) ? f[2] : 1 - f[2]);
        const float *src = coef + (size_t)(x + dims[0]*(y + dims[1]*z))*SH_N*3;
        for (int j = 0; j < SH_N*3; j++) out[j] += w*src[j];
    }
}

// Coefficients as the shader reads them: block k of a 3 x 3 grid of blocks (x, y), each block the grid
static unsigned int Upload(const float *coef, const int dims[3])
{
    int nx = dims[0], ny = dims[1], nz = dims[2], w = nx*3, h = ny*3;
    float *buf = (float *)malloc(sizeof(float)*3*(size_t)w*h*nz);
    if (!buf) return 0;
    for (int z = 0; z < nz; z++)
        for (int y = 0; y < ny; y++)
            for (int x = 0; x < nx; x++)
            {
                const float *src = coef + (size_t)(x + nx*(y + ny*z))*SH_N*3;
                for (int k = 0; k < SH_N; k++)
                {
                    size_t dst = ((size_t)z*h + (k/3)*ny + y)*w + (k%3)*nx + x;
                    buf[dst*3] = src[k*3]; buf[dst*3 + 1] = src[k*3 + 1]; buf[dst*3 + 2] = src[k*3 + 2];
                }
            }
    unsigned int tex = Render_LoadTexture3D(buf, w, h, nz);
    free(buf);
    return tex;
}

// ----------------------------------------------------------------------------
// Volume files
// ----------------------------------------------------------------------------
static void FreeFile(ProbeFile *f)
{
    if (f->tex) Render_UnloadTexture3D(f->tex);
    free(f->coef);
    memset(f, 0, sizeof(*f));
}

void Probes_FreeAll(void)
{
    for (int i = 0; i < MAX_PROBE_FILES; i++) if (files[i].used) FreeFile(&files[i]);
    Render_SetProbes(NULL, 0);
}

int Probes_LoadedCount(void)
{
    int n = 0;
    for (int i = 0; i < MAX_PROBE_FILES; i++) if (files[i].used) n++;
    return n;
}

// Reads a .probes file: false (and nothing kept) if it is missing or not a probe file
static bool ReadFile(const char *path, ProbeFile *f)
{
    int size = 0;
    unsigned char *data = LoadFileData(Data_Path(path), &size);
    if (!data) return false;
    ProbeFileHeader h;
    bool ok = size >= (int)sizeof(h);
    if (ok) memcpy(&h, data, sizeof(h));
    long probes = ok ? (long)h.dims[0]*h.dims[1]*h.dims[2] : 0;
    ok = ok && memcmp(h.magic, PROBE_MAGIC, 8) == 0;
    for (int a = 0; ok && a < 3; a++) ok = h.dims[a] >= 2 && h.dims[a] <= PROBE_AXIS_MAX && h.step[a] > 0;
    ok = ok && probes <= PROBE_MAX && size == (int)(sizeof(h) + sizeof(float)*SH_N*3*probes);
    if (ok)
    {
        f->coef = (float *)malloc(sizeof(float)*SH_N*3*probes);
        ok = f->coef != NULL;
        if (ok) memcpy(f->coef, data + sizeof(h), sizeof(float)*SH_N*3*probes);
        for (int a = 0; a < 3; a++) f->dims[a] = h.dims[a];
        f->origin = (Vector3){ h.origin[0], h.origin[1], h.origin[2] };
        f->step = (Vector3){ h.step[0], h.step[1], h.step[2] };
    }
    UnloadFileData(data);
    if (!ok) TraceLog(LOG_WARNING, "PROBES: %s is not a light probe file (bake it again)", path);
    return ok;
}

// The loaded file at path, read again when it changed (checked at most once a second); NULL if unreadable
static ProbeFile *Load(const char *path)
{
    if (!path[0]) return NULL;
    ProbeFile *f = NULL;
    for (int i = 0; i < MAX_PROBE_FILES; i++) if (files[i].used && strcmp(files[i].path, path) == 0) { f = &files[i]; break; }
    double now = GetTime();
    if (f && now - f->checkedAt < 1.0) return f->coef ? f : NULL;
    long t = Data_FileExists(Data_Path(path)) ? GetFileModTime(Data_Path(path)) : -1;
    if (f && t == f->modTime) { f->checkedAt = now; return f->coef ? f : NULL; }
    if (f) FreeFile(f);
    else
    {
        for (int i = 0; i < MAX_PROBE_FILES && !f; i++) if (!files[i].used) f = &files[i];
        if (!f)         // full: drop the one unused the longest
        {
            f = &files[0];
            for (int i = 1; i < MAX_PROBE_FILES; i++) if (files[i].lastUse < f->lastUse) f = &files[i];
            FreeFile(f);
        }
    }
    f->used = true;
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->modTime = t;
    f->checkedAt = now;
    f->lastUse = prepareCalls;
    if (t < 0 || !ReadFile(path, f)) { f->coef = NULL; return NULL; }
    return f;
}

static float BoxDistance(Vector3 p, Vector3 lo, Vector3 hi)
{
    Vector3 d = { fmaxf(fmaxf(lo.x - p.x, p.x - hi.x), 0), fmaxf(fmaxf(lo.y - p.y, p.y - hi.y), 0), fmaxf(fmaxf(lo.z - p.z, p.z - hi.z), 0) };
    return Vector3Length(d);
}

static Vector3 GridEnd(const int dims[3], Vector3 origin, Vector3 step)
{
    return (Vector3){ origin.x + step.x*(dims[0] - 1), origin.y + step.y*(dims[1] - 1), origin.z + step.z*(dims[2] - 1) };
}

// Keeps list sorted nearest first, at most MAX_PROBE_VOLUMES long
static void InsertNearest(RenderProbe *list, float *dist, int *n, RenderProbe rp, float d)
{
    if (*n == MAX_PROBE_VOLUMES && d >= dist[*n - 1]) return;      // farther than every one kept
    int k = *n < MAX_PROBE_VOLUMES ? (*n)++ : MAX_PROBE_VOLUMES - 1;
    list[k] = rp; dist[k] = d;
    for (; k > 0 && dist[k - 1] > dist[k]; k--)
    {
        RenderProbe t = list[k]; list[k] = list[k - 1]; list[k - 1] = t;
        float td = dist[k]; dist[k] = dist[k - 1]; dist[k - 1] = td;
    }
}

static float MinStep(Vector3 s) { return fminf(fminf(s.x, s.y), s.z); }

void Probes_Prepare(const Env *env, Vector3 viewPos)
{
    prepareCalls++;
    RenderProbe list[MAX_PROBE_VOLUMES];
    float dist[MAX_PROBE_VOLUMES];
    int n = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const ProbeVolumeData *d = o ? PROBE_VOLUME_DATA(o) : NULL;
        if (!d || !d->data[0] || !Scene_EffectiveVisible(id)) continue;
        ProbeFile *f = Load(d->data);
        if (!f) continue;
        if (!f->tex) f->tex = Upload(f->coef, f->dims);
        if (!f->tex) continue;
        f->lastUse = prepareCalls;
        RenderProbe rp = { f->tex, f->origin, f->step, { f->dims[0], f->dims[1], f->dims[2] },
                           d->intensity*(env ? env->preExposure : 1.0f), d->normalBias*MinStep(f->step) };
        InsertNearest(list, dist, &n, rp, BoxDistance(viewPos, f->origin, GridEnd(f->dims, f->origin, f->step)));
    }
    Render_SetProbes(list, n);
    // files no volume used for a while (deleted volumes, other scenes) go
    for (int i = 0; i < MAX_PROBE_FILES; i++) if (files[i].used && prepareCalls - files[i].lastUse > 600) FreeFile(&files[i]);
}

bool Probes_Sample(Vector3 p, Vector3 n, Vector3 *out)
{
    Vector3 acc = { 0 };
    float wsum = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const ProbeVolumeData *d = o ? PROBE_VOLUME_DATA(o) : NULL;
        if (!d || !d->data[0] || !Scene_EffectiveVisible(id)) continue;
        ProbeFile *f = Load(d->data);
        if (!f) continue;
        Vector3 q = Vector3Add(p, Vector3Scale(n, d->normalBias*MinStep(f->step)));
        Vector3 cell;
        float w = GridWeight(f->dims, f->origin, f->step, q, &cell);
        if (w <= 0) continue;
        float c[SH_N*3];
        GridCoef(f->coef, f->dims, cell, c);
        acc = Vector3Add(acc, Vector3Scale(ShEval(c, n), w*d->intensity));
        wsum += w;
    }
    if (wsum <= 0) return false;
    if (out) *out = Vector3Scale(acc, 1.0f/wsum);
    return true;
}

// ----------------------------------------------------------------------------
// Baking
// ----------------------------------------------------------------------------
typedef struct BakeVol {
    int id;
    int dims[3], count;
    Vector3 origin, step;
    int bounces;
    float bias;
    float *coef;
    unsigned int tex;               // the latest bounce, used by the next one
} BakeVol;

static RenderTexture2D capRT;

static bool MakeCapture(void)
{
    int n = PROBE_CAPTURE;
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

// The bake's volumes nearest p, with their latest bounce, for the probe being captured
static int NearestBaked(const BakeVol *v, int nv, Vector3 p, RenderProbe *out)
{
    float dist[MAX_PROBE_VOLUMES];
    int n = 0;
    for (int i = 0; i < nv; i++)
    {
        if (!v[i].tex) continue;
        RenderProbe rp = { v[i].tex, v[i].origin, v[i].step, { v[i].dims[0], v[i].dims[1], v[i].dims[2] }, 1.0f, v[i].bias };
        InsertNearest(out, dist, &n, rp, BoxDistance(p, v[i].origin, GridEnd(v[i].dims, v[i].origin, v[i].step)));
    }
    return n;
}

static const Vector3 faceDir[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
static const Vector3 faceUp[6] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0 }, { 0, 1, 0 } };

// Renders the six views around p and projects them to coefficients (without pre-exposure)
static bool CaptureProbe(Vector3 p, const Env *env, float glow, float *out)
{
    Env e = *env;
    e.lightCount = 0;
    Scene_AddLights(&e, p, glow, 160);
    double acc[SH_N*3] = { 0 }, wsum = 0;
    int n = PROBE_CAPTURE;
    float pre = env->preExposure > 0 ? env->preExposure : 1.0f;
    for (int f = 0; f < 6; f++)
    {
        Camera3D cam = { p, Vector3Add(p, faceDir[f]), faceUp[f], 90.0f, CAMERA_PERSPECTIVE };
        ClearBackground(BLANK);                 // alpha 0: nothing was drawn there, the sky shows
        Render_MainBegin(cam, &e);
        Scene_Draw(p, glow);
        Render_MainEnd();
        rlDrawRenderBatchActive();
        float *px = (float *)rlReadTexturePixels(capRT.texture.id, n, n, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32);
        if (!px) return false;
        Vector3 fw = faceDir[f], right = Vector3Normalize(Vector3CrossProduct(fw, faceUp[f])), up = Vector3CrossProduct(right, fw);
        for (int j = 0; j < n; j++)             // rows from the bottom (GL)
            for (int i = 0; i < n; i++)
            {
                float x = (i + 0.5f)/n*2 - 1, y = (j + 0.5f)/n*2 - 1;
                Vector3 d = Vector3Normalize(Vector3Add(fw, Vector3Add(Vector3Scale(right, x), Vector3Scale(up, y))));
                const float *c = px + ((size_t)j*n + i)*4;
                Vector3 L = c[3] > 0.5f ? (Vector3){ c[0], c[1], c[2] } : (d.y >= 0 ? e.ambSky : e.ambGround);
                float dw = 1.0f/powf(1 + x*x + y*y, 1.5f);      // the texel's solid angle (up to a constant)
                float poly[SH_N];
                ShPoly(d, poly);
                for (int k = 0; k < SH_N; k++)
                {
                    double b = dw*poly[k]*shK[k];   // the basis function's value
                    acc[k*3] += L.x*b; acc[k*3 + 1] += L.y*b; acc[k*3 + 2] += L.z*b;
                }
                wsum += dw;
            }
        MemFree(px);
    }
    double norm = 4.0*PI/wsum;                  // the texels' solid angles sum to the sphere
    for (int k = 0; k < SH_N; k++)
        for (int c = 0; c < 3; c++) out[k*3 + c] = (float)(acc[k*3 + c]*norm*shA[k]*shK[k]/pre);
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

static bool WriteVolume(const BakeVol *v, const char *rel)
{
    ProbeFileHeader h;
    memcpy(h.magic, PROBE_MAGIC, 8);
    for (int a = 0; a < 3; a++) h.dims[a] = v->dims[a];
    h.origin[0] = v->origin.x; h.origin[1] = v->origin.y; h.origin[2] = v->origin.z;
    h.step[0] = v->step.x; h.step[1] = v->step.y; h.step[2] = v->step.z;
    size_t bytes = sizeof(h) + sizeof(float)*SH_N*3*(size_t)v->count;
    unsigned char *buf = (unsigned char *)malloc(bytes);
    if (!buf) return false;
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), v->coef, bytes - sizeof(h));
    bool ok = SaveFileData(Data_Path(rel), buf, (int)bytes);
    free(buf);
    return ok;
}

bool Probes_Bake(const Env *env, int only, ProbeBakeStats *stats, char *err, int errSize)
{
    double t0 = GetTime();
    char localErr[8];
    if (!err || errSize <= 0) { err = localErr; errSize = sizeof(localErr); }
    if (stats) *stats = (ProbeBakeStats){ 0 };
    err[0] = 0;
    Scene_Sync();
    BakeVol vols[MAX_BAKE_VOLUMES];
    int nv = 0, maxBounces = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const ProbeVolumeData *d = o ? PROBE_VOLUME_DATA(o) : NULL;
        if (!d || (only >= 0 && id != only) || (only < 0 && !Scene_EffectiveVisible(id))) continue;
        if (nv >= MAX_BAKE_VOLUMES) { snprintf(err, errSize, "more than %d light probe volumes", MAX_BAKE_VOLUMES); goto fail; }
        BakeVol *v = &vols[nv];
        memset(v, 0, sizeof(*v));
        v->id = id;
        if (!Probes_Grid(Scene_WorldPos(id), d, v->dims, &v->origin, &v->step))
        {
            snprintf(err, errSize, "'%s' would have %d probes (at most %d): raise its Probe Spacing or make it smaller",
                     o->name, v->dims[0]*v->dims[1]*v->dims[2], PROBE_MAX);
            goto fail;
        }
        v->count = v->dims[0]*v->dims[1]*v->dims[2];
        v->bounces = d->bounces < 1 ? 1 : (d->bounces > 4 ? 4 : d->bounces);
        v->bias = d->normalBias*MinStep(v->step);
        v->coef = (float *)calloc((size_t)v->count*SH_N*3, sizeof(float));
        nv++;
        if (!v->coef) { snprintf(err, errSize, "out of memory for '%s'", o->name); goto fail; }
        if (v->bounces > maxBounces) maxBounces = v->bounces;
    }
    if (nv == 0) { snprintf(err, errSize, only >= 0 ? "that node is not a light probe volume" : "the scene has no visible light probe volume"); return false; }
    if (!MakeCapture()) { snprintf(err, errSize, "could not make the capture target"); FreeCapture(); goto fail; }

    {
        float glow = SmoothStep01(0.25f, 0.7f, env->night);
        Render_CaptureBegin(capRT);
        bool failed = false;
        for (int b = 1; b <= maxBounces && !failed; b++)
        {
            for (int i = 0; i < nv && !failed; i++)
            {
                BakeVol *v = &vols[i];
                if (b > v->bounces) continue;
                float *next = (float *)malloc(sizeof(float)*SH_N*3*(size_t)v->count);
                if (!next) { snprintf(err, errSize, "out of memory"); failed = true; break; }
                Vector3 shadowAt = { 1e30f, 1e30f, 1e30f };
                for (int z = 0; z < v->dims[2] && !failed; z++)
                    for (int y = 0; y < v->dims[1] && !failed; y++)
                        for (int x = 0; x < v->dims[0] && !failed; x++)
                        {
                            Vector3 p = { v->origin.x + v->step.x*x, v->origin.y + v->step.y*y, v->origin.z + v->step.z*z };
                            if (Vector3Distance(p, shadowAt) > SHADOW_MOVE)
                            {
                                Render_ShadowBegin(p, env->sunDir);
                                Scene_Draw(p, glow);
                                Render_ShadowEnd();
                                shadowAt = p;
                            }
                            RenderProbe near[MAX_PROBE_VOLUMES];
                            int nn = b > 1 ? NearestBaked(vols, nv, p, near) : 0;     // the first bounce: the sky's light only
                            Render_SetProbes(near, nn);
                            if (!CaptureProbe(p, env, glow, next + (size_t)(x + v->dims[0]*(y + v->dims[1]*z))*SH_N*3))
                            { snprintf(err, errSize, "could not read the capture back"); failed = true; }
                        }
                if (failed) { free(next); break; }
                free(v->coef);
                v->coef = next;
                if (v->tex) Render_UnloadTexture3D(v->tex);
                v->tex = Upload(v->coef, v->dims);
                TraceLog(LOG_INFO, "PROBES: '%s' bounce %d: %d probes", Scene_Get(v->id)->name, b, v->count);
            }
        }
        Render_SetProbes(NULL, 0);              // the next Probes_Prepare gives the renderer the scene's volumes again
        Render_CaptureEnd();
        FreeCapture();
        if (failed) goto fail;
    }

    // Write every volume (only when all baked)
    MakeDirectory(Data_Path("probes"));
    char sceneName[16], nodeName[17], rel[OBJ_NAME];     // "probes/" + 15 + "_" + 16 + ".probes" fits in a data path
    SafeName(Scene_Path()[0] ? GetFileNameWithoutExt(Scene_Path()) : "scene", sceneName, sizeof(sceneName));
    for (int i = 0; i < nv; i++)
    {
        Object *o = Scene_Get(vols[i].id);
        SafeName(o->name, nodeName, sizeof(nodeName));
        snprintf(rel, sizeof(rel), "probes/%s_%s.probes", sceneName, nodeName);
        if (!WriteVolume(&vols[i], rel)) { snprintf(err, errSize, "could not write %s", rel); goto fail; }
        snprintf(PROBE_VOLUME_DATA(o)->data, OBJ_NAME, "%s", rel);
        for (int k = 0; k < MAX_PROBE_FILES; k++) if (files[k].used && strcmp(files[k].path, rel) == 0) FreeFile(&files[k]);  // read the new file
        if (stats) { stats->volumes++; stats->probes += vols[i].count; }
    }
    for (int i = 0; i < nv; i++) { if (vols[i].tex) Render_UnloadTexture3D(vols[i].tex); free(vols[i].coef); }
    if (stats) stats->seconds = GetTime() - t0;
    return true;

fail:
    for (int i = 0; i < nv; i++) { if (vols[i].tex) Render_UnloadTexture3D(vols[i].tex); free(vols[i].coef); }
    return false;
}

// ----------------------------------------------------------------------------
// The LightProbeVolume component and class
// ----------------------------------------------------------------------------
static const PropDesc propsProbes[] = {
    { "size", "Size", PT_VEC3, PROP_OFFSET(ProbeVolumeData, size), 0.5f, 1000, 0.5f, NULL, 0, 0 },
    { "spacing", "Probe Spacing", PT_FLOAT, PROP_OFFSET(ProbeVolumeData, spacing), 0.25f, 50, 0.25f, NULL, 0, 0 },
    { "bounces", "Bounces", PT_INT, PROP_OFFSET(ProbeVolumeData, bounces), 1, 4, 1, NULL, 0, 0 },
    { "intensity", "Intensity", PT_FLOAT, PROP_OFFSET(ProbeVolumeData, intensity), 0, 8, 0.05f, NULL, 0, 0 },
    { "normal_bias", "Normal Offset", PT_FLOAT, PROP_OFFSET(ProbeVolumeData, normalBias), 0, 1, 0.05f, NULL, 0, 0 },
    { "data", "Baked Data", PT_FILE, PROP_OFFSET(ProbeVolumeData, data), 0, 0, 0, Probes_Extensions, 1, 0 },
};

static void ProbesDefaults(void *data)
{
    ProbeVolumeData *d = (ProbeVolumeData *)data;
    d->size = (Vector3){ 12, 6, 12 };
    d->spacing = 2.0f;
    d->bounces = 2;
    d->intensity = 1.0f;
    d->normalBias = 0.25f;
}

static void ProbesDescribe(const Object *o, const void *data, char *buf, int size)
{
    const ProbeVolumeData *d = (const ProbeVolumeData *)data;
    int dims[3]; Vector3 origin, step;
    bool fits = Probes_Grid(o ? Scene_WorldPos(o->id) : (Vector3){ 0 }, d, dims, &origin, &step);
    int n = dims[0]*dims[1]*dims[2];
    char grid[96];
    snprintf(grid, sizeof(grid), "%d x %d x %d = %d probes", dims[0], dims[1], dims[2], n);
    if (!fits) { snprintf(buf, size, "%s: too many (at most %d). Raise the Probe Spacing.", grid, PROBE_MAX); return; }
    if (!d->data[0]) { snprintf(buf, size, "%s.\nNot baked yet: press Bake Light Probes.", grid); return; }
    ProbeFile *f = Load(d->data);
    if (!f) { snprintf(buf, size, "%s.\nThe baked file is missing or unreadable:\n%s\nBake again.", grid, d->data); return; }
    bool same = f->dims[0] == dims[0] && f->dims[1] == dims[1] && f->dims[2] == dims[2] &&
                Vector3Distance(f->origin, origin) < 0.01f && Vector3Distance(f->step, step) < 0.001f;
    snprintf(buf, size, "%s.\nBaked: %s%s", grid, GetFileName(d->data),
             same ? "" : "\nThe volume moved or changed since it was baked: bake again.");
}

const ComponentInfo Engine_ProbeVolumeComponent = {
    .name = "LightProbeVolume", .desc = "Baked indirect light for everything inside its box: walls, floors and moving characters get light bounced off what is around them.",
    .size = sizeof(ProbeVolumeData), .props = propsProbes, .propCount = sizeof(propsProbes)/sizeof(propsProbes[0]), .addable = true,
    .defaults = ProbesDefaults, .describe = ProbesDescribe, .icon = "probes",
    .usePickBox = true, .pickBox = { { -0.4f, -0.4f, -0.4f }, { 0.4f, 0.4f, 0.4f } },
};

static const int probeClassComps[] = { COMP_PROBE_VOLUME };
const ClassInfo Engine_ProbeVolumeClass = {
    .name = "LightProbeVolume", .label = "Probes", .icon = "probes", .parent = CLS_NODE3D, .components = probeClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A box of light probes: bake it to give everything inside indirect light (light bounced off walls, floors and lit surfaces)."
};

// ----------------------------------------------------------------------------
// Lua: probes.sample(p [, n])
// ----------------------------------------------------------------------------
static int LSample(lua_State *S)
{
    Vector3 p = Script_ToVec3(S, 1), n = lua_isnoneornil(S, 2) ? (Vector3){ 0 } : Vector3Normalize(Script_ToVec3(S, 2));
    Vector3 c;
    if (!Probes_Sample(p, n, &c)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, c);
    return 1;
}

void Probes_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "sample", LSample }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "probes");
}
