// Writes the sample models in game_files/models as binary glTF (.glb):
//   windmill.glb  - palette-textured body, material-colored sails on a rotated child node
//   crate.glb     - vertex-colored wooden crate
//   robot.glb     - skinned character: 13 bones, clips idle, walk, wave and lunge (root motion)
//   bad_robot.glb - the same skeleton as a hostile robot: clips idle, walk, attack, hit and death
// Build and run from the project folder with: make models
// It is also a small, dependency-free reference for writing glTF 2.0 from C.
#include "raylib.h"
#include "raymath.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ----------------------------------------------------------------------------
// Geometry: a Part becomes one glTF primitive (flat-shaded, indexed)
// ----------------------------------------------------------------------------
typedef struct Part {
    float *pos, *nrm, *uv;
    unsigned char *col;
    unsigned short *idx;
    int vn, in, vcap, icap;
    int material;
    bool hasUV, hasColor;
} Part;

static int Vert(Part *p, Vector3 v, Vector3 n, Vector2 uv, Color c)
{
    if (p->vn == p->vcap)
    {
        p->vcap = p->vcap ? p->vcap*2 : 256;
        p->pos = realloc(p->pos, p->vcap*12); p->nrm = realloc(p->nrm, p->vcap*12);
        p->uv = realloc(p->uv, p->vcap*8); p->col = realloc(p->col, p->vcap*4);
    }
    int i = p->vn++;
    memcpy(&p->pos[i*3], &v, 12); memcpy(&p->nrm[i*3], &n, 12);
    p->uv[i*2] = uv.x; p->uv[i*2 + 1] = uv.y;
    p->col[i*4] = c.r; p->col[i*4 + 1] = c.g; p->col[i*4 + 2] = c.b; p->col[i*4 + 3] = c.a;
    return i;
}

static void Index(Part *p, int i)
{
    if (p->in == p->icap) { p->icap = p->icap ? p->icap*2 : 512; p->idx = realloc(p->idx, p->icap*2); }
    p->idx[p->in++] = (unsigned short)i;
}

// Quad p0..p3 (in order around the face), wound so its normal points along `out`
static void Quad(Part *p, Vector3 q[4], Vector3 out, Vector2 uv, Color c)
{
    Vector3 n = Vector3CrossProduct(Vector3Subtract(q[1], q[0]), Vector3Subtract(q[2], q[0]));
    if (Vector3Length(n) < 1e-9f) n = Vector3CrossProduct(Vector3Subtract(q[2], q[0]), Vector3Subtract(q[3], q[0]));
    bool flip = Vector3DotProduct(n, out) < 0;
    n = Vector3Normalize(flip ? Vector3Negate(n) : n);
    int i[4];
    for (int k = 0; k < 4; k++) i[k] = Vert(p, q[flip ? 3 - k : k], n, uv, c);
    Index(p, i[0]); Index(p, i[1]); Index(p, i[2]);
    Index(p, i[0]); Index(p, i[2]); Index(p, i[3]);
}

// Unit cube centered on the origin, transformed by xf
static void Box(Part *p, Matrix xf, Vector2 uv, Color c)
{
    static const int f[6][4] = { { 0, 1, 3, 2 }, { 4, 6, 7, 5 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 5, 7, 3 } };
    Vector3 v[8];
    for (int k = 0; k < 8; k++) v[k] = Vector3Transform((Vector3){ (k & 4) ? 0.5f : -0.5f, (k & 2) ? 0.5f : -0.5f, (k & 1) ? 0.5f : -0.5f }, xf);
    Vector3 center = Vector3Transform((Vector3){ 0 }, xf);
    for (int s = 0; s < 6; s++)
    {
        Vector3 q[4] = { v[f[s][0]], v[f[s][1]], v[f[s][2]], v[f[s][3]] };
        Vector3 fc = Vector3Scale(Vector3Add(Vector3Add(q[0], q[1]), Vector3Add(q[2], q[3])), 0.25f);
        Quad(p, q, Vector3Subtract(fc, center), uv, c);
    }
}

static Matrix BoxAt(Vector3 at, Vector3 size) { return MatrixMultiply(MatrixScale(size.x, size.y, size.z), MatrixTranslate(at.x, at.y, at.z)); }

// Prism (r1 = 0 makes a pyramid) around the Y axis, with an optional top cap
static void Prism(Part *p, int sides, float r0, float r1, float y0, float y1, Vector2 uv, Color c, bool cap)
{
    for (int i = 0; i < sides; i++)
    {
        float a = 2*PI*i/sides, b = 2*PI*(i + 1)/sides, m = (a + b)/2;
        Vector3 q[4] = { { cosf(a)*r0, y0, sinf(a)*r0 }, { cosf(b)*r0, y0, sinf(b)*r0 }, { cosf(b)*r1, y1, sinf(b)*r1 }, { cosf(a)*r1, y1, sinf(a)*r1 } };
        Quad(p, q, (Vector3){ cosf(m), 0.3f, sinf(m) }, uv, c);
    }
    if (cap && r1 > 0)
        for (int i = 0; i < sides; i++)
        {
            float a = 2*PI*i/sides, b = 2*PI*(i + 1)/sides;
            Vector3 q[4] = { { 0, y1, 0 }, { cosf(a)*r1, y1, sinf(a)*r1 }, { cosf(b)*r1, y1, sinf(b)*r1 }, { 0, y1, 0 } };
            Quad(p, q, (Vector3){ 0, 1, 0 }, uv, c);
        }
}

// ----------------------------------------------------------------------------
// glTF writer
// ----------------------------------------------------------------------------
typedef struct MatDef { const char *name; float color[4]; bool textured; } MatDef;
typedef struct MeshDef { const char *name; Part *parts[4]; int partCount; } MeshDef;
typedef struct NodeDef { const char *name; int mesh; Vector3 t; Vector4 r; int children[4]; int childCount; } NodeDef;

typedef struct Buf { char *d; size_t n, cap; } Buf;
static void BufAdd(Buf *b, const void *src, size_t n)
{
    if (b->n + n > b->cap) { while (b->n + n > b->cap) b->cap = b->cap ? b->cap*2 : 4096; b->d = realloc(b->d, b->cap); }
    memcpy(b->d + b->n, src, n); b->n += n;
}
static void BufPad(Buf *b, char c) { while (b->n % 4) BufAdd(b, &c, 1); }
static void Json(Buf *j, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(tmp, sizeof(tmp), fmt, ap); va_end(ap);
    BufAdd(j, tmp, (size_t)n);
}

// Adds a buffer view + accessor; returns the accessor index
static int Accessor(Buf *bin, Buf *views, Buf *acc, int *nv, int *na, const void *data, int count, int comp, const char *type, int bytes, bool normalized, const float *mn, const float *mx)
{
    BufPad(bin, 0);
    Json(views, "%s{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d}", *nv ? "," : "", (int)bin->n, count*bytes);
    BufAdd(bin, data, (size_t)(count*bytes));
    Json(acc, "%s{\"bufferView\":%d,\"componentType\":%d,\"count\":%d,\"type\":\"%s\"%s", *na ? "," : "", *nv, comp, count, type, normalized ? ",\"normalized\":true" : "");
    if (mn) Json(acc, ",\"min\":[%g,%g,%g],\"max\":[%g,%g,%g]", mn[0], mn[1], mn[2], mx[0], mx[1], mx[2]);
    Json(acc, "}");
    (*nv)++;
    return (*na)++;
}

static void WriteGlb(const char *path, const MatDef *mats, int matCount, const MeshDef *meshes, int meshCount,
                     const NodeDef *nodes, int nodeCount, const Image *palette)
{
    Buf bin = { 0 }, views = { 0 }, acc = { 0 }, js = { 0 };
    int nv = 0, na = 0;
    // Mesh primitives
    Buf prims = { 0 };
    for (int m = 0; m < meshCount; m++)
    {
        Json(&prims, "%s{\"name\":\"%s\",\"primitives\":[", m ? "," : "", meshes[m].name);
        for (int k = 0; k < meshes[m].partCount; k++)
        {
            Part *p = meshes[m].parts[k];
            float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
            for (int i = 0; i < p->vn; i++) for (int a = 0; a < 3; a++) { mn[a] = fminf(mn[a], p->pos[i*3 + a]); mx[a] = fmaxf(mx[a], p->pos[i*3 + a]); }
            int aPos = Accessor(&bin, &views, &acc, &nv, &na, p->pos, p->vn, 5126, "VEC3", 12, false, mn, mx);
            int aNrm = Accessor(&bin, &views, &acc, &nv, &na, p->nrm, p->vn, 5126, "VEC3", 12, false, NULL, NULL);
            Json(&prims, "%s{\"attributes\":{\"POSITION\":%d,\"NORMAL\":%d", k ? "," : "", aPos, aNrm);
            if (p->hasUV) Json(&prims, ",\"TEXCOORD_0\":%d", Accessor(&bin, &views, &acc, &nv, &na, p->uv, p->vn, 5126, "VEC2", 8, false, NULL, NULL));
            if (p->hasColor) Json(&prims, ",\"COLOR_0\":%d", Accessor(&bin, &views, &acc, &nv, &na, p->col, p->vn, 5121, "VEC4", 4, true, NULL, NULL));
            int aIdx = Accessor(&bin, &views, &acc, &nv, &na, p->idx, p->in, 5123, "SCALAR", 2, false, NULL, NULL);
            Json(&prims, "},\"indices\":%d,\"material\":%d}", aIdx, p->material);
        }
        Json(&prims, "]}");
    }
    // Palette image, stored in the binary chunk
    int imageView = -1;
    if (palette)
    {
        int size = 0;
        unsigned char *png = ExportImageToMemory(*palette, ".png", &size);
        BufPad(&bin, 0);
        Json(&views, ",{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d}", (int)bin.n, size);
        BufAdd(&bin, png, (size_t)size);
        MemFree(png);
        imageView = nv++;
    }
    BufPad(&bin, 0);

    Json(&js, "{\"asset\":{\"version\":\"2.0\",\"generator\":\"tools/make_models.c\"},\"scene\":0,\"scenes\":[{\"nodes\":[");
    bool first = true;
    for (int n = 0; n < nodeCount; n++)
    {
        bool isChild = false;
        for (int k = 0; k < nodeCount; k++) for (int c = 0; c < nodes[k].childCount; c++) if (nodes[k].children[c] == n) isChild = true;
        if (!isChild) { Json(&js, "%s%d", first ? "" : ",", n); first = false; }
    }
    Json(&js, "]}],\"nodes\":[");
    for (int n = 0; n < nodeCount; n++)
    {
        const NodeDef *d = &nodes[n];
        Json(&js, "%s{\"name\":\"%s\"", n ? "," : "", d->name);
        if (d->mesh >= 0) Json(&js, ",\"mesh\":%d", d->mesh);
        Json(&js, ",\"translation\":[%g,%g,%g],\"rotation\":[%g,%g,%g,%g]", d->t.x, d->t.y, d->t.z, d->r.x, d->r.y, d->r.z, d->r.w);
        if (d->childCount)
        {
            Json(&js, ",\"children\":[");
            for (int c = 0; c < d->childCount; c++) Json(&js, "%s%d", c ? "," : "", d->children[c]);
            Json(&js, "]");
        }
        Json(&js, "}");
    }
    Json(&js, "],\"meshes\":[");
    BufAdd(&js, prims.d, prims.n);
    Json(&js, "],\"materials\":[");
    for (int m = 0; m < matCount; m++)
    {
        Json(&js, "%s{\"name\":\"%s\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[%g,%g,%g,%g],\"metallicFactor\":0,\"roughnessFactor\":0.9",
             m ? "," : "", mats[m].name, mats[m].color[0], mats[m].color[1], mats[m].color[2], mats[m].color[3]);
        if (mats[m].textured && palette) Json(&js, ",\"baseColorTexture\":{\"index\":0}");
        Json(&js, "}}");
    }
    Json(&js, "]");
    if (palette)
        Json(&js, ",\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],\"textures\":[{\"source\":0,\"sampler\":0}],\"images\":[{\"bufferView\":%d,\"mimeType\":\"image/png\"}]", imageView);
    Json(&js, ",\"accessors\":[");
    BufAdd(&js, acc.d, acc.n);
    Json(&js, "],\"bufferViews\":[");
    BufAdd(&js, views.d, views.n);
    Json(&js, "],\"buffers\":[{\"byteLength\":%d}]}", (int)bin.n);
    BufPad(&js, ' ');

    // GLB container: header, JSON chunk, BIN chunk
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); exit(1); }
    unsigned int header[3] = { 0x46546C67u, 2, (unsigned int)(12 + 8 + js.n + 8 + bin.n) };
    unsigned int jh[2] = { (unsigned int)js.n, 0x4E4F534Au }, bh[2] = { (unsigned int)bin.n, 0x004E4942u };
    fwrite(header, 4, 3, f);
    fwrite(jh, 4, 2, f); fwrite(js.d, 1, js.n, f);
    fwrite(bh, 4, 2, f); fwrite(bin.d, 1, bin.n, f);
    fclose(f);
    printf("wrote %s (%d bytes)\n", path, (int)header[2]);
    free(bin.d); free(views.d); free(acc.d); free(js.d); free(prims.d);
}

// ----------------------------------------------------------------------------
// The models
// ----------------------------------------------------------------------------
// 4x4 palette: each part's UVs point at the center of one cell
static const Color paletteColors[16] = {
    { 236, 228, 210, 255 }, { 150, 142, 134, 255 }, { 168, 62, 48, 255 }, { 96, 64, 44, 255 },
    { 60, 82, 120, 255 }, { 210, 190, 120, 255 }, { 40, 40, 44, 255 }, { 120, 160, 90, 255 },
    { 255, 255, 255, 255 }, { 200, 200, 200, 255 }, { 128, 128, 128, 255 }, { 64, 64, 64, 255 },
    { 230, 120, 40, 255 }, { 80, 140, 200, 255 }, { 200, 60, 140, 255 }, { 250, 220, 60, 255 },
};
static Vector2 Cell(int i) { return (Vector2){ (i % 4 + 0.5f)/4, (i/4 + 0.5f)/4 }; }
enum { PAL_WHITEWASH, PAL_STONE, PAL_ROOF, PAL_DARKWOOD, PAL_WINDOW };

static Vector4 QuatZ(float deg) { float h = deg*DEG2RAD/2; return (Vector4){ 0, 0, sinf(h), cosf(h) }; }

static void Windmill(void)
{
    // Body: one textured material, colors picked from the palette by UV
    Part body = { .material = 0, .hasUV = true };
    const float H = 7.0f, R0 = 2.2f, R1 = 1.5f;
    float apothem0 = R0*cosf(PI/8);
    Prism(&body, 8, R0 + 0.12f, R0 + 0.05f, 0, 0.7f, Cell(PAL_STONE), WHITE, false);
    Prism(&body, 8, R0, R1, 0.7f, H, Cell(PAL_WHITEWASH), WHITE, true);
    Prism(&body, 8, R1 + 0.35f, 0, H, H + 2.4f, Cell(PAL_ROOF), WHITE, false);
    Box(&body, BoxAt((Vector3){ 0, 0.95f, apothem0 - 0.06f }, (Vector3){ 1.0f, 1.9f, 0.3f }), Cell(PAL_DARKWOOD), WHITE);
    for (int k = 0; k < 2; k++)
    {
        float y = 3.0f + k*2.2f, r = R0 + (R1 - R0)*(y - 0.7f)/(H - 0.7f);
        Box(&body, BoxAt((Vector3){ 0, y, r*cosf(PI/8) - 0.04f }, (Vector3){ 0.6f, 0.8f, 0.2f }), Cell(PAL_WINDOW), WHITE);
    }
    // Sails: four blades around the local Z axis; spars (wood) and cloth are separate materials
    Part spars = { .material = 1 }, cloth = { .material = 2 };
    Box(&spars, BoxAt((Vector3){ 0, 0, -0.35f }, (Vector3){ 0.35f, 0.35f, 0.9f }), (Vector2){ 0 }, WHITE);     // axle
    for (int k = 0; k < 4; k++)
    {
        Matrix rot = MatrixRotateZ(k*PI/2);
        Box(&spars, MatrixMultiply(BoxAt((Vector3){ 0, 2.3f, 0.1f }, (Vector3){ 0.16f, 4.6f, 0.12f }), rot), (Vector2){ 0 }, WHITE);
        Box(&cloth, MatrixMultiply(BoxAt((Vector3){ 0.62f, 2.7f, 0.12f }, (Vector3){ 1.0f, 3.6f, 0.04f }), rot), (Vector2){ 0 }, WHITE);
    }
    Image pal = GenImageColor(4, 4, WHITE);
    for (int i = 0; i < 16; i++) ImageDrawPixel(&pal, i % 4, i/4, paletteColors[i]);
    MatDef mats[3] = {
        { "Palette", { 1, 1, 1, 1 }, true },
        { "Wood", { 0.42f, 0.29f, 0.2f, 1 }, false },
        { "Sailcloth", { 0.93f, 0.89f, 0.8f, 1 }, false },
    };
    MeshDef meshes[2] = { { "Body", { &body }, 1 }, { "Sails", { &spars, &cloth }, 2 } };
    float sy = 6.2f, sr = R0 + (R1 - R0)*(sy - 0.7f)/(H - 0.7f);
    NodeDef nodes[2] = {
        { "Windmill", 0, { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1 }, 1 },
        { "Sails", 1, { 0, sy, sr*cosf(PI/8) + 0.55f }, QuatZ(20), { 0 }, 0 },     // child node, turned 20 degrees
    };
    WriteGlb("game_files/models/windmill.glb", mats, 3, meshes, 2, nodes, 2, &pal);
    // The same windmill in two files, so a script can turn the sails (scripts/spin.lua):
    // the body, and the sails around their axle at the origin (place them at the hub, printed below)
    NodeDef bodyNode[1] = { { "Windmill", 0, { 0, 0, 0 }, { 0, 0, 0, 1 }, { 0 }, 0 } };
    WriteGlb("game_files/models/windmill_body.glb", mats, 3, meshes, 1, bodyNode, 1, &pal);
    MeshDef sailMesh[1] = { meshes[1] };
    NodeDef sailNode[1] = { { "Sails", 0, { 0, 0, 0 }, { 0, 0, 0, 1 }, { 0 }, 0 } };
    WriteGlb("game_files/models/windmill_sails.glb", mats, 3, sailMesh, 1, sailNode, 1, &pal);
    printf("  sails hub in windmill_body.glb: (0, %.3f, %.3f)\n", nodes[1].t.y, nodes[1].t.z);
    UnloadImage(pal);
}

static void Crate(void)
{
    // Vertex colors: light planks with dark edge beams, all in one primitive
    Part p = { .material = 0, .hasColor = true };
    Color plank = { 196, 150, 96, 255 }, beam = { 120, 82, 50, 255 };
    Box(&p, BoxAt((Vector3){ 0, 0.5f, 0 }, (Vector3){ 0.94f, 0.94f, 0.94f }), (Vector2){ 0 }, plank);
    for (int a = 0; a < 3; a++)
        for (int s = 0; s < 4; s++)
        {
            float u = (s & 1) ? 0.47f : -0.47f, v = (s & 2) ? 0.47f : -0.47f;
            Vector3 at = a == 0 ? (Vector3){ 0, 0.5f + u, v } : a == 1 ? (Vector3){ u, 0.5f, v } : (Vector3){ u, 0.5f + v, 0 };
            Vector3 size = a == 0 ? (Vector3){ 1.0f, 0.1f, 0.1f } : a == 1 ? (Vector3){ 0.1f, 1.0f, 0.1f } : (Vector3){ 0.1f, 0.1f, 1.0f };
            Box(&p, BoxAt(at, size), (Vector2){ 0 }, beam);
        }
    for (int side = 0; side < 4; side++)     // diagonal brace on each side
    {
        Matrix m = MatrixMultiply(MatrixMultiply(BoxAt((Vector3){ 0, 0, 0.485f }, (Vector3){ 0.1f, 1.25f, 0.05f }), MatrixRotateZ(PI/4)), MatrixRotateY(side*PI/2));
        Box(&p, MatrixMultiply(m, MatrixTranslate(0, 0.5f, 0)), (Vector2){ 0 }, beam);
    }
    MatDef mats[1] = { { "Crate", { 1, 1, 1, 1 }, false } };
    MeshDef meshes[1] = { { "Crate", { &p }, 1 } };
    NodeDef nodes[1] = { { "Crate", 0, { 0, 0, 0 }, { 0, 0, 0, 1 }, { 0 }, 0 } };
    WriteGlb("game_files/models/crate.glb", mats, 1, meshes, 1, nodes, 1, NULL);
}


// ----------------------------------------------------------------------------
// Skinned, animated model: a blocky robot with 13 bones and four clips
// ----------------------------------------------------------------------------
typedef struct Joint { const char *name; int parent; Vector3 head; } Joint;
enum { J_HIPS, J_SPINE, J_HEAD, J_ARM_L, J_FOREARM_L, J_ARM_R, J_FOREARM_R, J_LEG_L, J_SHIN_L, J_LEG_R, J_SHIN_R, J_FOOT_L, J_FOOT_R, J_COUNT };
static const Joint joints[J_COUNT] = {
    { "hips", -1, { 0, 0.95f, 0 } }, { "spine", J_HIPS, { 0, 1.1f, 0 } }, { "head", J_SPINE, { 0, 1.52f, 0 } },
    { "arm_l", J_SPINE, { 0.3f, 1.46f, 0 } }, { "forearm_l", J_ARM_L, { 0.3f, 1.16f, 0 } },
    { "arm_r", J_SPINE, { -0.3f, 1.46f, 0 } }, { "forearm_r", J_ARM_R, { -0.3f, 1.16f, 0 } },
    { "leg_l", J_HIPS, { 0.12f, 0.88f, 0 } }, { "shin_l", J_LEG_L, { 0.12f, 0.48f, 0 } },
    { "leg_r", J_HIPS, { -0.12f, 0.88f, 0 } }, { "shin_r", J_LEG_R, { -0.12f, 0.48f, 0 } },
    { "foot_l", J_SHIN_L, { 0.12f, 0.08f, 0 } }, { "foot_r", J_SHIN_R, { -0.12f, 0.08f, 0 } },      // ankles (foot IK tilts them)
};

// One animated property of a joint: rotation (euler degrees, x then y then z) or translation, at key times
#define MAX_KEYS 12
typedef struct Channel { int joint; bool translation; int keys; float t[MAX_KEYS]; Vector3 v[MAX_KEYS]; } Channel;
typedef struct Clip { const char *name; const Channel *ch; int count; } Clip;

static Vector4 QuatEuler(Vector3 deg)
{
    Quaternion q = QuaternionFromEuler(deg.x*DEG2RAD, deg.y*DEG2RAD, deg.z*DEG2RAD);
    return (Vector4){ q.x, q.y, q.z, q.w };
}

static int AccessorN(Buf *bin, Buf *views, Buf *acc, int *nv, int *na, const void *data, int count, int comp, const char *type, int bytes, int ncomp, const float *mn, const float *mx)
{
    BufPad(bin, 0);
    Json(views, "%s{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d}", *nv ? "," : "", (int)bin->n, count*bytes);
    BufAdd(bin, data, (size_t)(count*bytes));
    Json(acc, "%s{\"bufferView\":%d,\"componentType\":%d,\"count\":%d,\"type\":\"%s\"", *na ? "," : "", *nv, comp, count, type);
    if (mn)
    {
        Json(acc, ",\"min\":[");
        for (int k = 0; k < ncomp; k++) Json(acc, "%s%g", k ? "," : "", mn[k]);
        Json(acc, "],\"max\":[");
        for (int k = 0; k < ncomp; k++) Json(acc, "%s%g", k ? "," : "", mx[k]);
        Json(acc, "]");
    }
    Json(acc, "}");
    (*nv)++;
    return (*na)++;
}

// p: one primitive with vertex colors; bone: the joint of each of its vertices
static void WriteSkinnedGlb(const char *path, const Part *p, const unsigned char *bone, const Clip *clips, int clipCount)
{
    Buf bin = { 0 }, views = { 0 }, acc = { 0 }, js = { 0 };
    int nv = 0, na = 0;
    float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
    for (int i = 0; i < p->vn; i++) for (int a = 0; a < 3; a++) { mn[a] = fminf(mn[a], p->pos[i*3 + a]); mx[a] = fmaxf(mx[a], p->pos[i*3 + a]); }
    unsigned char *jd = calloc(p->vn, 4);
    float *wd = calloc(p->vn, 16);
    for (int i = 0; i < p->vn; i++) { jd[i*4] = bone[i]; wd[i*4] = 1; }
    int aPos = AccessorN(&bin, &views, &acc, &nv, &na, p->pos, p->vn, 5126, "VEC3", 12, 3, mn, mx);
    int aNrm = AccessorN(&bin, &views, &acc, &nv, &na, p->nrm, p->vn, 5126, "VEC3", 12, 3, NULL, NULL);
    int aCol = AccessorN(&bin, &views, &acc, &nv, &na, p->col, p->vn, 5121, "VEC4", 4, 4, NULL, NULL);
    int aJnt = AccessorN(&bin, &views, &acc, &nv, &na, jd, p->vn, 5121, "VEC4", 4, 4, NULL, NULL);
    int aWgt = AccessorN(&bin, &views, &acc, &nv, &na, wd, p->vn, 5126, "VEC4", 16, 4, NULL, NULL);
    int aIdx = AccessorN(&bin, &views, &acc, &nv, &na, p->idx, p->in, 5123, "SCALAR", 2, 1, NULL, NULL);
    free(jd); free(wd);
    // Inverse bind matrices: the joints are not rotated at rest, so each is a translation by -head
    float ibm[J_COUNT][16];
    for (int j = 0; j < J_COUNT; j++)
    {
        float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -joints[j].head.x, -joints[j].head.y, -joints[j].head.z, 1 };
        memcpy(ibm[j], m, sizeof(m));
    }
    int aIbm = AccessorN(&bin, &views, &acc, &nv, &na, ibm, J_COUNT, 5126, "MAT4", 64, 0, NULL, NULL);
    // Animations: one sampler per channel
    Buf anims = { 0 };
    for (int c = 0; c < clipCount; c++)
    {
        Buf samplers = { 0 }, channels = { 0 };
        for (int k = 0; k < clips[c].count; k++)
        {
            const Channel *ch = &clips[c].ch[k];
            float tmn = ch->t[0], tmx = ch->t[ch->keys - 1];
            int aIn = AccessorN(&bin, &views, &acc, &nv, &na, ch->t, ch->keys, 5126, "SCALAR", 4, 1, &tmn, &tmx);
            int aOut;
            if (ch->translation) aOut = AccessorN(&bin, &views, &acc, &nv, &na, ch->v, ch->keys, 5126, "VEC3", 12, 3, NULL, NULL);
            else
            {
                Vector4 q[MAX_KEYS];
                for (int i = 0; i < ch->keys; i++) q[i] = QuatEuler(ch->v[i]);
                aOut = AccessorN(&bin, &views, &acc, &nv, &na, q, ch->keys, 5126, "VEC4", 16, 4, NULL, NULL);
            }
            Json(&samplers, "%s{\"input\":%d,\"output\":%d,\"interpolation\":\"LINEAR\"}", k ? "," : "", aIn, aOut);
            Json(&channels, "%s{\"sampler\":%d,\"target\":{\"node\":%d,\"path\":\"%s\"}}", k ? "," : "", k, 1 + ch->joint, ch->translation ? "translation" : "rotation");
        }
        Json(&anims, "%s{\"name\":\"%s\",\"samplers\":[", c ? "," : "", clips[c].name);
        BufAdd(&anims, samplers.d, samplers.n);
        Json(&anims, "],\"channels\":[");
        BufAdd(&anims, channels.d, channels.n);
        Json(&anims, "]}");
        free(samplers.d); free(channels.d);
    }
    BufPad(&bin, 0);

    // Nodes: 0 is the skinned mesh, 1.. are the joints (joint j is node 1 + j)
    Json(&js, "{\"asset\":{\"version\":\"2.0\",\"generator\":\"tools/make_models.c\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],\"nodes\":[");
    Json(&js, "{\"name\":\"Robot\",\"mesh\":0,\"skin\":0}");
    for (int j = 0; j < J_COUNT; j++)
    {
        Vector3 t = joints[j].head;
        if (joints[j].parent >= 0) t = Vector3Subtract(t, joints[joints[j].parent].head);
        Json(&js, ",{\"name\":\"%s\",\"translation\":[%g,%g,%g]", joints[j].name, t.x, t.y, t.z);
        int first = 1;
        for (int c = 0; c < J_COUNT; c++)
            if (joints[c].parent == j) { Json(&js, "%s%d", first ? ",\"children\":[" : ",", 1 + c); first = 0; }
        Json(&js, "%s}", first ? "" : "]");
    }
    Json(&js, "],\"skins\":[{\"name\":\"Armature\",\"inverseBindMatrices\":%d,\"skeleton\":1,\"joints\":[", aIbm);
    for (int j = 0; j < J_COUNT; j++) Json(&js, "%s%d", j ? "," : "", 1 + j);
    Json(&js, "]}],\"meshes\":[{\"name\":\"Robot\",\"primitives\":[{\"attributes\":{\"POSITION\":%d,\"NORMAL\":%d,\"COLOR_0\":%d,\"JOINTS_0\":%d,\"WEIGHTS_0\":%d},\"indices\":%d,\"material\":0}]}]",
         aPos, aNrm, aCol, aJnt, aWgt, aIdx);
    Json(&js, ",\"materials\":[{\"name\":\"Robot\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,1],\"metallicFactor\":0,\"roughnessFactor\":0.8}}]");
    Json(&js, ",\"animations\":[");
    BufAdd(&js, anims.d, anims.n);
    Json(&js, "],\"accessors\":[");
    {
        // Copy the accessors (no nested objects: each ends at its '}'), marking the color
        // accessor as normalized bytes
        int idx = 0;
        size_t start = 0;
        for (size_t i = 0; i < acc.n; i++)
        {
            if (acc.d[i] == '}')
            {
                BufAdd(&js, acc.d + start, i - start);
                if (idx == aCol) Json(&js, ",\"normalized\":true");
                BufAdd(&js, "}", 1);
                start = i + 1;
                idx++;
            }
        }
        BufAdd(&js, acc.d + start, acc.n - start);
    }
    Json(&js, "],\"bufferViews\":[");
    BufAdd(&js, views.d, views.n);
    Json(&js, "],\"buffers\":[{\"byteLength\":%d}]}", (int)bin.n);
    BufPad(&js, ' ');

    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); exit(1); }
    unsigned int header[3] = { 0x46546C67u, 2, (unsigned int)(12 + 8 + js.n + 8 + bin.n) };
    unsigned int jh[2] = { (unsigned int)js.n, 0x4E4F534Au }, bh[2] = { (unsigned int)bin.n, 0x004E4942u };
    fwrite(header, 4, 3, f);
    fwrite(jh, 4, 2, f); fwrite(js.d, 1, js.n, f);
    fwrite(bh, 4, 2, f); fwrite(bin.d, 1, bin.n, f);
    fclose(f);
    printf("wrote %s (%d bytes)\n", path, (int)header[2]);
    free(bin.d); free(views.d); free(acc.d); free(js.d); free(anims.d);
}

static void Robot(void)
{
    Part p = { .material = 0, .hasColor = true };
    unsigned char bone[4096];
    Color body = { 70, 130, 200, 255 }, dark = { 50, 54, 64, 255 }, face = { 225, 225, 215, 255 }, eye = { 30, 30, 30, 255 }, accent = { 240, 170, 40, 255 };
    struct { Vector3 at, size; Color c; int j; } boxes[] = {
        { { 0, 0.95f, 0 }, { 0.36f, 0.2f, 0.22f }, dark, J_HIPS },
        { { 0, 1.28f, 0 }, { 0.46f, 0.42f, 0.26f }, body, J_SPINE },
        { { 0, 1.3f, 0.135f }, { 0.16f, 0.12f, 0.02f }, accent, J_SPINE },       // chest light
        { { 0, 1.53f, 0 }, { 0.1f, 0.06f, 0.1f }, dark, J_HEAD },                // neck
        { { 0, 1.7f, 0 }, { 0.3f, 0.28f, 0.28f }, face, J_HEAD },
        { { 0.07f, 1.72f, 0.145f }, { 0.06f, 0.05f, 0.02f }, eye, J_HEAD },
        { { -0.07f, 1.72f, 0.145f }, { 0.06f, 0.05f, 0.02f }, eye, J_HEAD },
        { { 0, 1.88f, 0 }, { 0.03f, 0.1f, 0.03f }, dark, J_HEAD },               // antenna
        { { 0, 1.94f, 0 }, { 0.06f, 0.06f, 0.06f }, accent, J_HEAD },
        { { 0.3f, 1.31f, 0 }, { 0.12f, 0.32f, 0.12f }, body, J_ARM_L },
        { { 0.3f, 1.0f, 0 }, { 0.1f, 0.3f, 0.1f }, dark, J_FOREARM_L },
        { { 0.3f, 0.82f, 0 }, { 0.12f, 0.08f, 0.12f }, face, J_FOREARM_L },      // hand
        { { -0.3f, 1.31f, 0 }, { 0.12f, 0.32f, 0.12f }, body, J_ARM_R },
        { { -0.3f, 1.0f, 0 }, { 0.1f, 0.3f, 0.1f }, dark, J_FOREARM_R },
        { { -0.3f, 0.82f, 0 }, { 0.12f, 0.08f, 0.12f }, face, J_FOREARM_R },
        { { 0.12f, 0.68f, 0 }, { 0.15f, 0.42f, 0.15f }, body, J_LEG_L },
        { { 0.12f, 0.27f, 0 }, { 0.13f, 0.42f, 0.13f }, dark, J_SHIN_L },
        { { 0.12f, 0.04f, 0.04f }, { 0.15f, 0.08f, 0.25f }, dark, J_FOOT_L },     // foot
        { { -0.12f, 0.68f, 0 }, { 0.15f, 0.42f, 0.15f }, body, J_LEG_R },
        { { -0.12f, 0.27f, 0 }, { 0.13f, 0.42f, 0.13f }, dark, J_SHIN_R },
        { { -0.12f, 0.04f, 0.04f }, { 0.15f, 0.08f, 0.25f }, dark, J_FOOT_R },
    };
    for (size_t k = 0; k < sizeof(boxes)/sizeof(boxes[0]); k++)
    {
        int start = p.vn;
        Box(&p, BoxAt(boxes[k].at, boxes[k].size), (Vector2){ 0 }, boxes[k].c);
        for (int i = start; i < p.vn; i++) bone[i] = (unsigned char)boxes[k].j;
    }
    // Clips. Rotations in degrees about the joint's X (forward/back swing), Y and Z (sideways).
    static const Channel idle[] = {
        { J_HIPS, true, 3, { 0, 1, 2 }, { { 0, 0.95f, 0 }, { 0, 0.935f, 0 }, { 0, 0.95f, 0 } } },
        { J_SPINE, false, 3, { 0, 1, 2 }, { { 0, 0, 0 }, { -3, 0, 0 }, { 0, 0, 0 } } },
        { J_HEAD, false, 5, { 0, 0.5f, 1, 1.5f, 2 }, { { 0, 0, 0 }, { 2, 8, 0 }, { 0, 0, 0 }, { 2, -8, 0 }, { 0, 0, 0 } } },
        { J_ARM_L, false, 3, { 0, 1, 2 }, { { 0, 0, 5 }, { 0, 0, 9 }, { 0, 0, 5 } } },
        { J_ARM_R, false, 3, { 0, 1, 2 }, { { 0, 0, -5 }, { 0, 0, -9 }, { 0, 0, -5 } } },
        { J_FOREARM_L, false, 2, { 0, 2 }, { { -10, 0, 0 }, { -10, 0, 0 } } },
        { J_FOREARM_R, false, 2, { 0, 2 }, { { -10, 0, 0 }, { -10, 0, 0 } } },
    };
    static const Channel walk[] = {
        { J_HIPS, true, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 0, 0.95f, 0 }, { 0, 0.99f, 0 }, { 0, 0.95f, 0 }, { 0, 0.99f, 0 }, { 0, 0.95f, 0 } } },
        { J_SPINE, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 4, 6, 0 }, { 4, 0, 0 }, { 4, -6, 0 }, { 4, 0, 0 }, { 4, 6, 0 } } },
        { J_LEG_L, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { -28, 0, 0 }, { 0, 0, 0 }, { 28, 0, 0 }, { 0, 0, 0 }, { -28, 0, 0 } } },
        { J_LEG_R, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 28, 0, 0 }, { 0, 0, 0 }, { -28, 0, 0 }, { 0, 0, 0 }, { 28, 0, 0 } } },
        { J_SHIN_L, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 5, 0, 0 }, { 15, 0, 0 }, { 40, 0, 0 }, { 25, 0, 0 }, { 5, 0, 0 } } },
        { J_SHIN_R, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 40, 0, 0 }, { 25, 0, 0 }, { 5, 0, 0 }, { 15, 0, 0 }, { 40, 0, 0 } } },
        { J_ARM_L, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { 25, 0, 5 }, { 0, 0, 5 }, { -25, 0, 5 }, { 0, 0, 5 }, { 25, 0, 5 } } },
        { J_ARM_R, false, 5, { 0, 0.25f, 0.5f, 0.75f, 1 }, { { -25, 0, -5 }, { 0, 0, -5 }, { 25, 0, -5 }, { 0, 0, -5 }, { -25, 0, -5 } } },
        { J_FOREARM_L, false, 2, { 0, 1 }, { { -25, 0, 0 }, { -25, 0, 0 } } },
        { J_FOREARM_R, false, 2, { 0, 1 }, { { -25, 0, 0 }, { -25, 0, 0 } } },
    };
    static const Channel wave[] = {
        { J_ARM_R, false, 4, { 0, 0.3f, 1.3f, 1.6f }, { { 0, 0, -5 }, { 0, 0, -150 }, { 0, 0, -150 }, { 0, 0, -5 } } },
        { J_FOREARM_R, false, 9, { 0, 0.3f, 0.45f, 0.6f, 0.75f, 0.9f, 1.05f, 1.3f, 1.6f },
          { { -10, 0, 0 }, { 0, 0, 0 }, { 0, 0, -30 }, { 0, 0, 25 }, { 0, 0, -30 }, { 0, 0, 25 }, { 0, 0, -30 }, { 0, 0, 0 }, { -10, 0, 0 } } },
        { J_HEAD, false, 4, { 0, 0.3f, 1.3f, 1.6f }, { { 0, 0, 0 }, { 0, -15, 8 }, { 0, -15, 8 }, { 0, 0, 0 } } },
        { J_ARM_L, false, 2, { 0, 1.6f }, { { 0, 0, 5 }, { 0, 0, 5 } } },
    };
    // lunge: the hips travel 0.8 forward (+Z) in 0.8 s, for root motion
    static const Channel lunge[] = {
        { J_HIPS, true, 3, { 0, 0.4f, 0.8f }, { { 0, 0.95f, 0 }, { 0, 0.9f, 0.4f }, { 0, 0.95f, 0.8f } } },
        { J_SPINE, false, 3, { 0, 0.4f, 0.8f }, { { 0, 0, 0 }, { 20, 0, 0 }, { 0, 0, 0 } } },
        { J_ARM_R, false, 3, { 0, 0.4f, 0.8f }, { { 0, 0, -5 }, { -80, 0, -5 }, { 0, 0, -5 } } },
    };
    Clip clips[4] = { { "idle", idle, sizeof(idle)/sizeof(idle[0]) }, { "walk", walk, sizeof(walk)/sizeof(walk[0]) }, { "wave", wave, sizeof(wave)/sizeof(wave[0]) },
                      { "lunge", lunge, sizeof(lunge)/sizeof(lunge[0]) } };
    WriteSkinnedGlb("game_files/models/robot.glb", &p, bone, clips, 4);
}

// The hostile robot: the robot's skeleton (so its ragdoll builds the same way) in gunmetal and red,
// hunched, with clips idle, walk (0.7 s stride, about 2.4 m/s), attack (a two-handed smash that
// lands at 0.5 s), hit (a flinch) and death (staggers back, knees buckle, slumps forward: the
// game goes limp near its end so the ragdoll finishes the fall)
static void BadRobot(void)
{
    Part p = { .material = 0, .hasColor = true };
    unsigned char bone[4096];
    Color body = { 62, 64, 72, 255 }, dark = { 34, 34, 40, 255 }, red = { 200, 40, 30, 255 }, eye = { 255, 60, 30, 255 }, steel = { 150, 150, 158, 255 };
    struct { Vector3 at, size; Color c; int j; } boxes[] = {
        { { 0, 0.95f, 0 }, { 0.38f, 0.2f, 0.24f }, dark, J_HIPS },
        { { 0, 1.28f, 0 }, { 0.52f, 0.44f, 0.3f }, body, J_SPINE },
        { { 0, 1.32f, 0.155f }, { 0.3f, 0.06f, 0.02f }, red, J_SPINE },          // chest stripe
        { { 0, 1.2f, 0.155f }, { 0.18f, 0.04f, 0.02f }, red, J_SPINE },
        { { 0.3f, 1.5f, 0 }, { 0.2f, 0.1f, 0.24f }, dark, J_SPINE },             // shoulder plates
        { { -0.3f, 1.5f, 0 }, { 0.2f, 0.1f, 0.24f }, dark, J_SPINE },
        { { 0.33f, 1.6f, 0 }, { 0.05f, 0.12f, 0.05f }, steel, J_SPINE },         // spikes
        { { -0.33f, 1.6f, 0 }, { 0.05f, 0.12f, 0.05f }, steel, J_SPINE },
        { { 0, 1.53f, 0 }, { 0.12f, 0.06f, 0.12f }, dark, J_HEAD },              // neck
        { { 0, 1.68f, 0.01f }, { 0.32f, 0.24f, 0.28f }, body, J_HEAD },
        { { 0, 1.73f, 0.152f }, { 0.24f, 0.05f, 0.02f }, dark, J_HEAD },         // visor
        { { 0.07f, 1.73f, 0.165f }, { 0.07f, 0.03f, 0.02f }, eye, J_HEAD },
        { { -0.07f, 1.73f, 0.165f }, { 0.07f, 0.03f, 0.02f }, eye, J_HEAD },
        { { 0, 1.6f, 0.16f }, { 0.18f, 0.06f, 0.02f }, steel, J_HEAD },          // jaw grille
        { { 0, 1.83f, -0.02f }, { 0.06f, 0.06f, 0.2f }, red, J_HEAD },           // crest
        { { 0.3f, 1.31f, 0 }, { 0.14f, 0.32f, 0.14f }, body, J_ARM_L },
        { { 0.3f, 1.0f, 0 }, { 0.13f, 0.3f, 0.13f }, dark, J_FOREARM_L },
        { { 0.3f, 0.8f, 0 }, { 0.17f, 0.12f, 0.17f }, steel, J_FOREARM_L },      // fists
        { { -0.3f, 1.31f, 0 }, { 0.14f, 0.32f, 0.14f }, body, J_ARM_R },
        { { -0.3f, 1.0f, 0 }, { 0.13f, 0.3f, 0.13f }, dark, J_FOREARM_R },
        { { -0.3f, 0.8f, 0 }, { 0.17f, 0.12f, 0.17f }, steel, J_FOREARM_R },
        { { 0.12f, 0.68f, 0 }, { 0.16f, 0.42f, 0.16f }, body, J_LEG_L },
        { { 0.12f, 0.27f, 0 }, { 0.14f, 0.42f, 0.14f }, dark, J_SHIN_L },
        { { 0.12f, 0.48f, 0.08f }, { 0.1f, 0.1f, 0.04f }, red, J_SHIN_L },       // knee guards
        { { 0.12f, 0.04f, 0.04f }, { 0.16f, 0.08f, 0.26f }, dark, J_FOOT_L },
        { { -0.12f, 0.68f, 0 }, { 0.16f, 0.42f, 0.16f }, body, J_LEG_R },
        { { -0.12f, 0.27f, 0 }, { 0.14f, 0.42f, 0.14f }, dark, J_SHIN_R },
        { { -0.12f, 0.48f, 0.08f }, { 0.1f, 0.1f, 0.04f }, red, J_SHIN_R },
        { { -0.12f, 0.04f, 0.04f }, { 0.16f, 0.08f, 0.26f }, dark, J_FOOT_R },
    };
    for (size_t k = 0; k < sizeof(boxes)/sizeof(boxes[0]); k++)
    {
        int start = p.vn;
        Box(&p, BoxAt(boxes[k].at, boxes[k].size), (Vector2){ 0 }, boxes[k].c);
        for (int i = start; i < p.vn; i++) bone[i] = (unsigned char)boxes[k].j;
    }
    // Rotations in degrees about the joint's X (positive bends the spine forward and swings a
    // hanging limb back), Y and Z (sideways)
    static const Channel idle[] = {
        { J_HIPS, true, 3, { 0, 1.2f, 2.4f }, { { 0, 0.93f, 0 }, { 0, 0.91f, 0 }, { 0, 0.93f, 0 } } },
        { J_SPINE, false, 3, { 0, 1.2f, 2.4f }, { { 12, 0, 0 }, { 15, 0, 0 }, { 12, 0, 0 } } },
        { J_HEAD, false, 5, { 0, 0.6f, 1.2f, 1.8f, 2.4f }, { { -10, 0, 0 }, { -8, 20, 0 }, { -10, 0, 0 }, { -8, -20, 0 }, { -10, 0, 0 } } },
        { J_ARM_L, false, 3, { 0, 1.2f, 2.4f }, { { -10, 0, 14 }, { -14, 0, 18 }, { -10, 0, 14 } } },
        { J_ARM_R, false, 3, { 0, 1.2f, 2.4f }, { { -10, 0, -14 }, { -14, 0, -18 }, { -10, 0, -14 } } },
        { J_FOREARM_L, false, 2, { 0, 2.4f }, { { -30, 0, 0 }, { -30, 0, 0 } } },
        { J_FOREARM_R, false, 2, { 0, 2.4f }, { { -30, 0, 0 }, { -30, 0, 0 } } },
        { J_LEG_L, false, 2, { 0, 2.4f }, { { -6, 0, 0 }, { -6, 0, 0 } } },
        { J_LEG_R, false, 2, { 0, 2.4f }, { { -6, 0, 0 }, { -6, 0, 0 } } },
        { J_SHIN_L, false, 2, { 0, 2.4f }, { { 10, 0, 0 }, { 10, 0, 0 } } },
        { J_SHIN_R, false, 2, { 0, 2.4f }, { { 10, 0, 0 }, { 10, 0, 0 } } },
    };
    static const Channel walk[] = {
        { J_HIPS, true, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 0, 0.92f, 0 }, { 0, 0.97f, 0 }, { 0, 0.92f, 0 }, { 0, 0.97f, 0 }, { 0, 0.92f, 0 } } },
        { J_SPINE, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 18, 8, 0 }, { 16, 0, 0 }, { 18, -8, 0 }, { 16, 0, 0 }, { 18, 8, 0 } } },
        { J_HEAD, false, 2, { 0, 0.7f }, { { -14, 0, 0 }, { -14, 0, 0 } } },
        { J_LEG_L, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { -32, 0, 0 }, { 0, 0, 0 }, { 32, 0, 0 }, { 0, 0, 0 }, { -32, 0, 0 } } },
        { J_LEG_R, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 32, 0, 0 }, { 0, 0, 0 }, { -32, 0, 0 }, { 0, 0, 0 }, { 32, 0, 0 } } },
        { J_SHIN_L, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 6, 0, 0 }, { 20, 0, 0 }, { 50, 0, 0 }, { 30, 0, 0 }, { 6, 0, 0 } } },
        { J_SHIN_R, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 50, 0, 0 }, { 30, 0, 0 }, { 6, 0, 0 }, { 20, 0, 0 }, { 50, 0, 0 } } },
        { J_ARM_L, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { 0, 0, 14 }, { -20, 0, 14 }, { -40, 0, 14 }, { -20, 0, 14 }, { 0, 0, 14 } } },
        { J_ARM_R, false, 5, { 0, 0.175f, 0.35f, 0.525f, 0.7f }, { { -40, 0, -14 }, { -20, 0, -14 }, { 0, 0, -14 }, { -20, 0, -14 }, { -40, 0, -14 } } },
        { J_FOREARM_L, false, 2, { 0, 0.7f }, { { -35, 0, 0 }, { -35, 0, 0 } } },
        { J_FOREARM_R, false, 2, { 0, 0.7f }, { { -35, 0, 0 }, { -35, 0, 0 } } },
    };
    // attack: both fists up and back, then a smash down in front that lands at 0.5 s
    static const Channel attack[] = {
        { J_HIPS, true, 4, { 0, 0.4f, 0.55f, 1 }, { { 0, 0.93f, 0 }, { 0, 0.95f, -0.08f }, { 0, 0.86f, 0.2f }, { 0, 0.93f, 0 } } },
        { J_SPINE, false, 5, { 0, 0.4f, 0.5f, 0.7f, 1 }, { { 12, 0, 0 }, { -12, 0, 0 }, { 35, 0, 0 }, { 30, 0, 0 }, { 12, 0, 0 } } },
        { J_HEAD, false, 4, { 0, 0.4f, 0.55f, 1 }, { { -10, 0, 0 }, { -5, 0, 0 }, { -30, 0, 0 }, { -10, 0, 0 } } },
        { J_ARM_L, false, 5, { 0, 0.4f, 0.5f, 0.7f, 1 }, { { -10, 0, 14 }, { -170, 0, 10 }, { -70, 0, 4 }, { -60, 0, 4 }, { -10, 0, 14 } } },
        { J_ARM_R, false, 5, { 0, 0.4f, 0.5f, 0.7f, 1 }, { { -10, 0, -14 }, { -170, 0, -10 }, { -70, 0, -4 }, { -60, 0, -4 }, { -10, 0, -14 } } },
        { J_FOREARM_L, false, 4, { 0, 0.4f, 0.5f, 1 }, { { -30, 0, 0 }, { -60, 0, 0 }, { -5, 0, 0 }, { -30, 0, 0 } } },
        { J_FOREARM_R, false, 4, { 0, 0.4f, 0.5f, 1 }, { { -30, 0, 0 }, { -60, 0, 0 }, { -5, 0, 0 }, { -30, 0, 0 } } },
        { J_LEG_L, false, 3, { 0, 0.55f, 1 }, { { -6, 0, 0 }, { -30, 0, 0 }, { -6, 0, 0 } } },
        { J_SHIN_L, false, 3, { 0, 0.55f, 1 }, { { 10, 0, 0 }, { 35, 0, 0 }, { 10, 0, 0 } } },
        { J_LEG_R, false, 3, { 0, 0.55f, 1 }, { { -6, 0, 0 }, { 10, 0, 0 }, { -6, 0, 0 } } },
        { J_SHIN_R, false, 3, { 0, 0.55f, 1 }, { { 10, 0, 0 }, { 20, 0, 0 }, { 10, 0, 0 } } },
    };
    // hit: knocked back a little and recovers
    static const Channel hit[] = {
        { J_SPINE, false, 3, { 0, 0.08f, 0.35f }, { { 12, 0, 0 }, { -14, 0, 6 }, { 12, 0, 0 } } },
        { J_HEAD, false, 3, { 0, 0.08f, 0.35f }, { { -10, 0, 0 }, { -30, 10, 0 }, { -10, 0, 0 } } },
        { J_ARM_L, false, 3, { 0, 0.08f, 0.35f }, { { -10, 0, 14 }, { 15, 0, 35 }, { -10, 0, 14 } } },
        { J_ARM_R, false, 3, { 0, 0.08f, 0.35f }, { { -10, 0, -14 }, { 15, 0, -35 }, { -10, 0, -14 } } },
    };
    // death: jolts back, the knees buckle and it slumps forward onto them
    static const Channel death[] = {
        { J_HIPS, true, 4, { 0, 0.15f, 0.55f, 1.0f }, { { 0, 0.93f, 0 }, { 0, 0.95f, -0.06f }, { 0, 0.7f, -0.12f }, { 0, 0.46f, -0.1f } } },
        { J_SPINE, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { 12, 0, 0 }, { -22, 10, 0 }, { 20, 5, 0 }, { 50, 0, 0 } } },
        { J_HEAD, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { -10, 0, 0 }, { -35, -10, 0 }, { 15, 0, 10 }, { 35, 0, 15 } } },
        { J_ARM_L, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { -10, 0, 14 }, { 20, 0, 45 }, { -10, 0, 20 }, { -30, 0, 8 } } },
        { J_ARM_R, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { -10, 0, -14 }, { 20, 0, -45 }, { -10, 0, -20 }, { -30, 0, -8 } } },
        { J_FOREARM_L, false, 3, { 0, 0.15f, 1.0f }, { { -30, 0, 0 }, { -10, 0, 0 }, { -5, 0, 0 } } },
        { J_FOREARM_R, false, 3, { 0, 0.15f, 1.0f }, { { -30, 0, 0 }, { -10, 0, 0 }, { -5, 0, 0 } } },
        { J_LEG_L, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { -6, 0, 0 }, { 0, 0, 0 }, { -45, 0, 0 }, { -50, 0, 0 } } },
        { J_LEG_R, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { -6, 0, 0 }, { -10, 0, 0 }, { -35, 0, 0 }, { -45, 0, 0 } } },
        { J_SHIN_L, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { 10, 0, 0 }, { 5, 0, 0 }, { 80, 0, 0 }, { 120, 0, 0 } } },
        { J_SHIN_R, false, 4, { 0, 0.15f, 0.55f, 1.0f }, { { 10, 0, 0 }, { 15, 0, 0 }, { 70, 0, 0 }, { 115, 0, 0 } } },
    };
    Clip clips[5] = { { "idle", idle, sizeof(idle)/sizeof(idle[0]) }, { "walk", walk, sizeof(walk)/sizeof(walk[0]) },
                      { "attack", attack, sizeof(attack)/sizeof(attack[0]) }, { "hit", hit, sizeof(hit)/sizeof(hit[0]) },
                      { "death", death, sizeof(death)/sizeof(death[0]) } };
    WriteSkinnedGlb("game_files/models/bad_robot.glb", &p, bone, clips, 5);
}

int main(void)
{
    SetTraceLogLevel(LOG_WARNING);
    if (!DirectoryExists("game_files")) { printf("run this from the project folder\n"); return 1; }
    MakeDirectory("game_files/models");
    Windmill();
    Crate();
    Robot();
    BadRobot();
    return 0;
}
