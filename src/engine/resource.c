// Resources: a cache of imported model files, and the engine's Model component that shows one.
#include "engine.h"

static ModelRes *models[MAX_MODEL_RES];
static int modelCount = 0;

// ----------------------------------------------------------------------------
// Import: any raylib-supported model file -> one vertex-colored MeshBuilder
// ----------------------------------------------------------------------------
typedef struct TexImage { unsigned int id; Image img; } TexImage;

static Color MulColor(Color a, Color b)
{
    return (Color){ (unsigned char)(a.r*b.r/255), (unsigned char)(a.g*b.g/255), (unsigned char)(a.b*b.b/255), (unsigned char)(a.a*b.a/255) };
}

// CPU copy of a material texture, read back once per import (NULL for none / the default white texture)
static const Image *TextureImage(Texture2D t, TexImage *cache, int *n, int max)
{
    if (t.id == 0 || t.id == rlGetTextureIdDefault()) return NULL;
    for (int i = 0; i < *n; i++) if (cache[i].id == t.id) return cache[i].img.data ? &cache[i].img : NULL;
    if (*n >= max) return NULL;
    cache[*n] = (TexImage){ t.id, LoadImageFromTexture(t) };
    return cache[(*n)++].img.data ? &cache[*n - 1].img : NULL;
}

static Color SampleImage(const Image *img, float u, float v)
{
    u -= floorf(u); v -= floorf(v);
    int x = (int)(u*img->width), y = (int)(v*img->height);
    if (x >= img->width) x = img->width - 1;
    if (y >= img->height) y = img->height - 1;
    return GetImageColor(*img, x, y);
}

static void AppendMesh(MeshBuilder *b, Mesh m, Matrix xf, Color base, const Image *tex)
{
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    int n = m.indices ? m.triangleCount*3 : m.vertexCount;
    for (int k = 0; k + 2 < n; k += 3)
    {
        Vector3 p[3], nn[3];
        Color c[3];
        for (int j = 0; j < 3; j++)
        {
            int i = m.indices ? m.indices[k + j] : k + j;
            p[j] = Vector3Transform((Vector3){ m.vertices[i*3], m.vertices[i*3 + 1], m.vertices[i*3 + 2] }, xf);
            if (m.normals)
            {
                Vector3 a = { m.normals[i*3], m.normals[i*3 + 1], m.normals[i*3 + 2] };
                nn[j] = Vector3Normalize((Vector3){ a.x*nm.m0 + a.y*nm.m4 + a.z*nm.m8, a.x*nm.m1 + a.y*nm.m5 + a.z*nm.m9, a.x*nm.m2 + a.y*nm.m6 + a.z*nm.m10 });
            }
            c[j] = base;
            if (m.colors) c[j] = MulColor(c[j], (Color){ m.colors[i*4], m.colors[i*4 + 1], m.colors[i*4 + 2], m.colors[i*4 + 3] });
            if (tex && m.texcoords) c[j] = MulColor(c[j], SampleImage(tex, m.texcoords[i*2], m.texcoords[i*2 + 1]));
            c[j].a = 255;
        }
        if (!m.normals)     // flat shading for files without normals
        {
            Vector3 f = Vector3Normalize(Vector3CrossProduct(Vector3Subtract(p[1], p[0]), Vector3Subtract(p[2], p[0])));
            nn[0] = nn[1] = nn[2] = f;
        }
        MB_Tri(b, p[0], p[1], p[2], nn[0], nn[1], nn[2], c[0], c[1], c[2]);
    }
}

static bool Import(const char *file, MeshBuilder *b, int *meshCount)
{
    if (!FileExists(file)) return false;
    Model m = LoadModel(file);
    int verts = 0;
    for (int i = 0; i < m.meshCount; i++) verts += m.meshes[i].vertexCount;
    if (verts == 0) { UnloadModel(m); return false; }
    TexImage texCache[16]; int texN = 0;
    for (int i = 0; i < m.meshCount; i++)
    {
        Color base = WHITE;
        const Image *tex = NULL;
        int mi = m.meshMaterial ? m.meshMaterial[i] : 0;
        if (m.materials && mi >= 0 && mi < m.materialCount && m.materials[mi].maps)
        {
            base = m.materials[mi].maps[MATERIAL_MAP_ALBEDO].color;
            tex = TextureImage(m.materials[mi].maps[MATERIAL_MAP_ALBEDO].texture, texCache, &texN, 16);
        }
        AppendMesh(b, m.meshes[i], m.transform, base, tex);
    }
    for (int i = 0; i < texN; i++) UnloadImage(texCache[i].img);
    *meshCount = m.meshCount;
    UnloadModel(m);
    return b->count > 0;
}

static void Load(ModelRes *r)
{
    char file[OBJ_NAME + 64];
    snprintf(file, sizeof(file), "%s/%s", DATA_DIR, r->path);
    MB_Free(&r->mesh);
    r->meshCount = 0;
    r->modTime = FileExists(file) ? GetFileModTime(file) : 0;
    r->ok = r->path[0] && Import(file, &r->mesh, &r->meshCount);
    if (!r->ok)
    {
        MB_Free(&r->mesh);
        // Placeholder: a 1 m magenta box standing on the origin, so the node can still be seen and picked
        MB_Append(&r->mesh, prim.cube, MatrixTranslate(0, 0.5f, 0), (Color){ 230, 40, 200, 255 });
        if (r->path[0]) TraceLog(LOG_WARNING, "RES: could not load model '%s'", file);
    }
    BoundingBox bb = { { 1e9f, 1e9f, 1e9f }, { -1e9f, -1e9f, -1e9f } };
    for (int i = 0; i < r->mesh.count; i++)
    {
        Vector3 p = { r->mesh.pos[i*3], r->mesh.pos[i*3 + 1], r->mesh.pos[i*3 + 2] };
        bb.min = Vector3Min(bb.min, p); bb.max = Vector3Max(bb.max, p);
    }
    r->bounds = bb;
    r->triangleCount = r->mesh.count/3;
    r->version++;
}

// ----------------------------------------------------------------------------
// Cache
// ----------------------------------------------------------------------------
const ModelRes *Res_Model(const char *path)
{
    for (int i = 0; i < modelCount; i++) if (strcmp(models[i]->path, path) == 0) return models[i];
    static ModelRes overflow;           // used only when the cache is full
    ModelRes *r = modelCount < MAX_MODEL_RES ? (ModelRes *)calloc(1, sizeof(ModelRes)) : &overflow;
    if (r == &overflow) TraceLog(LOG_WARNING, "RES: model cache full (%d files)", MAX_MODEL_RES);
    else models[modelCount++] = r;
    snprintf(r->path, OBJ_NAME, "%s", path);
    Load(r);
    return r;
}

int Res_PollChanges(void)
{
    static double last = -10;
    if (GetTime() - last < 1.0) return 0;
    last = GetTime();
    int n = 0;
    for (int i = 0; i < modelCount; i++)
    {
        char file[OBJ_NAME + 64];
        snprintf(file, sizeof(file), "%s/%s", DATA_DIR, models[i]->path);
        long t = FileExists(file) ? GetFileModTime(file) : 0;
        if (t != models[i]->modTime) { Load(models[i]); n++; TraceLog(LOG_INFO, "RES: reloaded '%s'", models[i]->path); }
    }
    return n;
}

int Res_ModelCount(void) { return modelCount; }
const ModelRes *Res_ModelAt(int i) { return (i >= 0 && i < modelCount) ? models[i] : NULL; }

void Res_Clear(void)
{
    for (int i = 0; i < modelCount; i++) { MB_Free(&models[i]->mesh); free(models[i]); }
    modelCount = 0;
}

static int CmpPath(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

const char *const Res_ModelExtensions[3] = { ".glb", ".gltf", ".obj" };

int Res_ListFiles(const char *const *exts, int extCount, char out[][OBJ_NAME], int max)
{
    if (!DirectoryExists(DATA_DIR) || extCount <= 0) return 0;
    char filter[256] = "";
    for (int i = 0; i < extCount; i++) { if (i) strcat(filter, ";"); strncat(filter, exts[i], 200 - strlen(filter)); }
    FilePathList list = LoadDirectoryFilesEx(DATA_DIR, filter, true);
    int n = 0;
    size_t skip = strlen(DATA_DIR) + 1;
    for (unsigned int i = 0; i < list.count && n < max; i++)
    {
        const char *p = list.paths[i];
        if (strlen(p) <= skip || strlen(p) - skip >= OBJ_NAME) continue;     // too long to store in a path property
        snprintf(out[n], OBJ_NAME, "%s", p + skip);
        for (char *s = out[n]; *s; s++) if (*s == '\\') *s = '/';
        n++;
    }
    UnloadDirectoryFiles(list);
    qsort(out, n, OBJ_NAME, CmpPath);
    return n;
}

// ----------------------------------------------------------------------------
// The Model component
// ----------------------------------------------------------------------------
static const PropDesc propsModel[] = {
    { "model", "Model File", PT_FILE, PROP_OFFSET(ModelData, path), 0, 0, 0, Res_ModelExtensions, 3, 0 },
    { "tint", "Tint", PT_COLOR, PROP_OFFSET(ModelData, tint), 0, 0, 0, NULL, 0, 0 },
    { "snap_to_ground", "Snap To Ground", PT_BOOL, PROP_OFFSET(ModelData, snap), 0, 0, 0, NULL, 0, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(ModelData, castShadow), 0, 0, 0, NULL, 0, 0 },
};

static void ModelDefaults(void *d) { *(ModelData *)d = (ModelData){ .tint = WHITE, .snap = true, .castShadow = true }; }

static void ModelBuild(const Object *o, const void *data, ObjGeometry *g)
{
    (void)o;
    const ModelData *md = (const ModelData *)data;
    const ModelRes *r = Res_Model(md->path);
    MeshBuilder *b = &g->mesh;
    int start = b->count;
    MB_AppendBuilder(b, &r->mesh, MatrixIdentity());
    if (md->tint.r != 255 || md->tint.g != 255 || md->tint.b != 255)
        for (int i = start; i < b->count; i++)
        {
            unsigned char *c = &b->col[i*4];
            c[0] = (unsigned char)(c[0]*md->tint.r/255); c[1] = (unsigned char)(c[1]*md->tint.g/255); c[2] = (unsigned char)(c[2]*md->tint.b/255);
        }
}

static bool ModelSnaps(const void *d) { return ((const ModelData *)d)->snap; }
static bool ModelCastsShadow(const void *d) { return ((const ModelData *)d)->castShadow; }
static int ModelVersion(const void *d) { return Res_Model(((const ModelData *)d)->path)->version; }

static void ModelDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const ModelRes *r = Res_Model(((const ModelData *)data)->path);
    if (!r->path[0]) snprintf(buf, size, "No file chosen (showing a placeholder box)");
    else if (!r->ok) snprintf(buf, size, "Could not load %s/%s\nShowing a placeholder box.", DATA_DIR, r->path);
    else
    {
        Vector3 s = Vector3Subtract(r->bounds.max, r->bounds.min);
        snprintf(buf, size, "%d mesh%s, %d triangles\nSize %.2f x %.2f x %.2f m", r->meshCount, r->meshCount == 1 ? "" : "es", r->triangleCount, s.x, s.y, s.z);
    }
}

const ComponentInfo Engine_ModelComponent = {
    .name = "Model", .desc = "Shows a model file (glTF or OBJ) from the data folder.",
    .size = sizeof(ModelData), .props = propsModel, .propCount = 4, .addable = true,
    .defaults = ModelDefaults, .build = ModelBuild, .snapsToGround = ModelSnaps, .castsShadow = ModelCastsShadow,
    .describe = ModelDescribe, .buildVersion = ModelVersion,
};
