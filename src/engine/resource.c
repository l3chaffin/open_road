// Resources: a cache of imported model files, and the engine's Model component that shows one.
#include "internal.h"
#include <ctype.h>
#include "external/cgltf.h"     // raylib's own glTF parser (built into libraylib): material flags raylib does not load

static ModelRes *models[MAX_MODEL_RES];
static int modelCount = 0;

// ----------------------------------------------------------------------------
// Import: any raylib-supported model file -> one MeshBuilder (UVs, tangents, a material per mesh)
// ----------------------------------------------------------------------------

// Per-vertex skin data, kept in step with the MeshBuilder (one entry per vertex it gets)
typedef struct SkinBuild { float *pos, *nrm, *tan, *w; unsigned char *j; int count, cap; } SkinBuild;

static void SkinVertex(SkinBuild *s, Vector3 p, Vector3 n, Vector4 t, const unsigned char *j, const float *w)
{
    if (s->count == s->cap)
    {
        int cap = s->cap ? s->cap*2 : 1024;
        float *pos = (float *)realloc(s->pos, cap*3*sizeof(float)), *nrm = (float *)realloc(s->nrm, cap*3*sizeof(float));
        float *ww = (float *)realloc(s->w, cap*4*sizeof(float)), *tan = (float *)realloc(s->tan, cap*4*sizeof(float));
        unsigned char *jj = (unsigned char *)realloc(s->j, cap*4);
        if (pos) s->pos = pos;
        if (nrm) s->nrm = nrm;
        if (ww) s->w = ww;
        if (tan) s->tan = tan;
        if (jj) s->j = jj;
        if (!pos || !nrm || !ww || !tan || !jj) TraceLog(LOG_FATAL, "RES: out of memory importing a skinned model");
        s->cap = cap;
    }
    int i = s->count++;
    s->pos[i*3] = p.x; s->pos[i*3 + 1] = p.y; s->pos[i*3 + 2] = p.z;
    s->nrm[i*3] = n.x; s->nrm[i*3 + 1] = n.y; s->nrm[i*3 + 2] = n.z;
    s->tan[i*4] = t.x; s->tan[i*4 + 1] = t.y; s->tan[i*4 + 2] = t.z; s->tan[i*4 + 3] = t.w;
    float sum = 0;
    for (int k = 0; k < 4; k++) sum += w ? w[k] : 0;
    for (int k = 0; k < 4; k++) { s->j[i*4 + k] = j && sum > 0 ? j[k] : 0; s->w[i*4 + k] = sum > 0 ? w[k]/sum : 0; }
}

// skin: also records each vertex before xf with its bones (NULL: a model without a skeleton)
static void AppendMesh(MeshBuilder *b, Mesh m, Matrix xf, SkinBuild *skin)
{
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    int n = m.indices ? m.triangleCount*3 : m.vertexCount;
    bool mirror = Mat_Mirrors(xf);
    int o1 = mirror ? 2 : 1, o2 = 3 - o1;      // a mirroring transform: swap corners 1 and 2 to stay counter-clockwise
    for (int k = 0; k + 2 < n; k += 3)
    {
        Vector3 p[3], nn[3], rp[3], rn[3];
        Vector2 uv[3];
        Vector4 tg[3], rt[3];
        Color c[3];
        int vi[3];
        for (int j = 0; j < 3; j++)
        {
            int i = m.indices ? m.indices[k + j] : k + j;
            vi[j] = i;
            rp[j] = (Vector3){ m.vertices[i*3], m.vertices[i*3 + 1], m.vertices[i*3 + 2] };
            p[j] = Vector3Transform(rp[j], xf);
            if (m.normals)
            {
                Vector3 a = { m.normals[i*3], m.normals[i*3 + 1], m.normals[i*3 + 2] };
                rn[j] = a;
                nn[j] = Vector3Normalize((Vector3){ a.x*nm.m0 + a.y*nm.m4 + a.z*nm.m8, a.x*nm.m1 + a.y*nm.m5 + a.z*nm.m9, a.x*nm.m2 + a.y*nm.m6 + a.z*nm.m10 });
            }
            uv[j] = m.texcoords ? (Vector2){ m.texcoords[i*2], m.texcoords[i*2 + 1] } : (Vector2){ 0, 0 };
            rt[j] = m.tangents ? (Vector4){ m.tangents[i*4], m.tangents[i*4 + 1], m.tangents[i*4 + 2], m.tangents[i*4 + 3] } : (Vector4){ 0, 0, 0, 0 };
            tg[j] = m.tangents ? MB_TransformTangent(rt[j], xf, mirror) : rt[j];
            c[j] = m.colors ? (Color){ m.colors[i*4], m.colors[i*4 + 1], m.colors[i*4 + 2], 255 } : WHITE;    // the material's color and texture apply when drawing
        }
        if (!m.normals)     // flat shading for files without normals
        {
            Vector3 f = Vector3Normalize(Vector3CrossProduct(Vector3Subtract(p[o1], p[0]), Vector3Subtract(p[o2], p[0])));   // the emitted order
            nn[0] = nn[1] = nn[2] = f;
            Vector3 rf = Vector3Normalize(Vector3CrossProduct(Vector3Subtract(rp[1], rp[0]), Vector3Subtract(rp[2], rp[0])));
            rn[0] = rn[1] = rn[2] = rf;
        }
        for (int jj = 0; jj < 3; jj++)
        {
            int j = jj == 0 ? 0 : (jj == 1 ? o1 : o2);
            MB_VertexEx(b, p[j], nn[j], uv[j], tg[j], c[j]);
            if (skin)
            {
                bool bones = m.boneIndices && m.boneWeights;
                SkinVertex(skin, rp[j], rn[j], rt[j], bones ? &m.boneIndices[vi[j]*4] : NULL, bones ? &m.boneWeights[vi[j]*4] : NULL);
            }
        }
    }
}

static void FreeSkin(ModelSkin *s)
{
    if (!s) return;
    for (int i = 0; i < s->clipCount; i++) free(s->clips[i].poses);
    free(s->clips); free(s->bones); free(s->bind); free(s->invBind);
    free(s->srcPos); free(s->srcNrm); free(s->srcTan); free(s->joints); free(s->weights);
    free(s);
}

// The skeleton and animations of a loaded model; takes the vertex data of sb
static ModelSkin *MakeSkin(const char *file, Model m, SkinBuild *sb)
{
    ModelSkin *s = (ModelSkin *)calloc(1, sizeof(ModelSkin));
    if (!s) return NULL;
    int nb = (int)m.skeleton.boneCount;
    s->boneCount = nb;
    s->bones = (AnimBone *)calloc(nb, sizeof(AnimBone));
    s->bind = (Matrix *)calloc(nb, sizeof(Matrix));
    s->invBind = (Matrix *)calloc(nb, sizeof(Matrix));
    if (!s->bones || !s->bind || !s->invBind) { FreeSkin(s); return NULL; }
    for (int i = 0; i < nb; i++)
    {
        snprintf(s->bones[i].name, ANIM_NAME, "%s", m.skeleton.bones[i].name[0] ? m.skeleton.bones[i].name : TextFormat("bone_%d", i));
        int p = m.skeleton.bones[i].parent;
        s->bones[i].parent = (p >= 0 && p < nb && p != i) ? p : -1;
        s->bind[i] = m.skeleton.bindPose ? Transform_ToMatrix(m.skeleton.bindPose[i]) : MatrixIdentity();
        s->invBind[i] = MatrixInvert(s->bind[i]);
    }
    s->srcPos = sb->pos; s->srcNrm = sb->nrm; s->srcTan = sb->tan; s->joints = sb->j; s->weights = sb->w;
    sb->pos = sb->nrm = sb->tan = sb->w = NULL; sb->j = NULL;
    s->xf = m.transform;
    int ac = 0;
    ModelAnimation *anims = LoadModelAnimations(file, &ac);
    if (anims && ac > 0)
    {
        s->clips = (AnimClip *)calloc(ac, sizeof(AnimClip));
        for (int a = 0; s->clips && a < ac; a++)
        {
            const ModelAnimation *src = &anims[a];
            if ((int)src->boneCount != nb || src->keyframeCount <= 0 || !src->keyframePoses) continue;
            AnimClip *c = &s->clips[s->clipCount];
            c->poses = (Transform *)malloc(sizeof(Transform)*nb*src->keyframeCount);
            if (!c->poses) continue;
            snprintf(c->name, ANIM_NAME, "%s", src->name[0] ? src->name : TextFormat("clip_%d", a + 1));
            c->frameCount = src->keyframeCount;
            c->duration = (c->frameCount - 1)/(float)ANIM_FPS;
            for (int f = 0; f < c->frameCount; f++) memcpy(&c->poses[f*nb], src->keyframePoses[f], sizeof(Transform)*nb);
            s->clipCount++;
        }
    }
    if (anims) UnloadModelAnimations(anims, ac);
    return s;
}

// Moves a texture out of a raylib material map (UnloadModel then leaves it alone); id 0 if the map has none
static Texture2D TakeTexture(Texture2D *t)
{
    Texture2D r = { 0 };
    if (t->id && t->id != rlGetTextureIdDefault()) r = *t;
    *t = (Texture2D){ rlGetTextureIdDefault(), 1, 1, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
    return r;
}

// Filtering as the file asks: nearest (pixel art, palettes) or smooth with mipmaps
static void FilterTexture(Texture2D *t, bool nearest)
{
    if (!t->id) return;
    if (nearest) { SetTextureFilter(*t, TEXTURE_FILTER_POINT); return; }
    if (t->mipmaps <= 1) GenTextureMipmaps(t);
    SetTextureFilter(*t, TEXTURE_FILTER_TRILINEAR);
}

static bool NearestSampler(const cgltf_texture_view *v)
{
    return v->texture && v->texture->sampler && v->texture->sampler->mag_filter == cgltf_filter_type_nearest;
}

// The engine material for raylib material j of the file (gm: its glTF material, NULL for other formats)
static int DefineMaterial(const char *rel, int j, Material *rm, const cgltf_material *gm)
{
    MaterialRes mr = Mat_DefaultValues();
    MaterialMap *mp = rm->maps;
    mr.baseColor = mp[MATERIAL_MAP_ALBEDO].color;
    mr.baseTex = TakeTexture(&mp[MATERIAL_MAP_ALBEDO].texture);
    mr.metallicTex = TakeTexture(&mp[MATERIAL_MAP_METALNESS].texture);
    mr.roughnessTex = TakeTexture(&mp[MATERIAL_MAP_ROUGHNESS].texture);
    mr.normalTex = TakeTexture(&mp[MATERIAL_MAP_NORMAL].texture);
    mr.occlusionTex = TakeTexture(&mp[MATERIAL_MAP_OCCLUSION].texture);
    mr.emissiveTex = TakeTexture(&mp[MATERIAL_MAP_EMISSION].texture);
    Color e = mp[MATERIAL_MAP_EMISSION].color;
    mr.emissive = (Vector3){ e.r/255.0f, e.g/255.0f, e.b/255.0f };
    bool nearest = false;
    if (gm)
    {
        mr.metallic = gm->has_pbr_metallic_roughness ? gm->pbr_metallic_roughness.metallic_factor : 0;
        mr.roughness = gm->has_pbr_metallic_roughness ? gm->pbr_metallic_roughness.roughness_factor : 1;
        mr.doubleSided = gm->double_sided;
        mr.alphaMode = gm->alpha_mode == cgltf_alpha_mode_blend ? MAT_BLEND : (gm->alpha_mode == cgltf_alpha_mode_mask ? MAT_MASK : MAT_OPAQUE);
        mr.alphaCutoff = gm->alpha_cutoff;
        if (gm->normal_texture.texture) mr.normalScale = gm->normal_texture.scale;
        if (gm->occlusion_texture.texture) mr.occlusionStrength = gm->occlusion_texture.scale;
        nearest = NearestSampler(&gm->pbr_metallic_roughness.base_color_texture);
    }
    else if (e.r == 0 && e.g == 0 && e.b == 0) mr.emissive = (Vector3){ 0 };
    Texture2D *texs[6] = { &mr.baseTex, &mr.metallicTex, &mr.roughnessTex, &mr.normalTex, &mr.occlusionTex, &mr.emissiveTex };
    for (int k = 0; k < 6; k++)
    {
        bool again = false;
        for (int q = 0; q < k; q++) if (texs[q]->id == texs[k]->id) again = true;
        if (!again) FilterTexture(texs[k], nearest);
        else for (int q = 0; q < k; q++) if (texs[q]->id == texs[k]->id) { *texs[k] = *texs[q]; break; }
    }
    return Mat_Define(TextFormat("%s#%d", rel, j), &mr);
}

static bool IsGltf(const char *file) { return IsFileExtension(file, ".gltf;.glb"); }

// rel: the file relative to the data folder (names its materials)
// Slot k of r: material id mat, named after the file's material (unique among the slots)
static void AddSlot(ModelRes *r, int mat, const char *fileName, int j)
{
    if (r->slotCount >= MODEL_MAX_SLOTS) return;
    for (int k = 0; k < r->slotCount; k++) if (r->slotMat[k] == mat) return;
    char name[SLOT_NAME];
    if (fileName && fileName[0]) snprintf(name, sizeof(name), "%s", fileName);
    else snprintf(name, sizeof(name), "Material %d", j);
    for (int k = 0; k < r->slotCount; k++)
        if (strcmp(r->slotName[k], name) == 0) { char u[SLOT_NAME]; snprintf(u, sizeof(u), "%.50s (%d)", name, j); snprintf(name, sizeof(name), "%s", u); break; }
    r->slotMat[r->slotCount] = mat;
    snprintf(r->slotName[r->slotCount++], SLOT_NAME, "%s", name);
}

int Res_ModelSlot(const ModelRes *r, const char *name)
{
    for (int k = 0; r && name && k < r->slotCount; k++) if (strcmp(r->slotName[k], name) == 0) return k;
    return -1;
}

static bool Import(const char *file, const char *rel, MeshBuilder *b, int *meshCount, ModelSkin **skinOut, ModelRes *r)
{
    if (!Data_FileExists(file)) return false;
    Model m = LoadModel(file);
    int verts = 0;
    for (int i = 0; i < m.meshCount; i++) verts += m.meshes[i].vertexCount;
    if (verts == 0) { UnloadModel(m); return false; }
    bool skinned = m.skeleton.boneCount > 0 && m.skeleton.bones != NULL;
    // Materials: raylib's material j of a glTF file is the file's material j - 1 (0 is raylib's default)
    cgltf_data *gd = NULL;
    if (IsGltf(file))
    {
        cgltf_options opt = { 0 };
        if (cgltf_parse_file(&opt, file, &gd) != cgltf_result_success) gd = NULL;
    }
    int *matIds = (int *)calloc(m.materialCount > 0 ? m.materialCount : 1, sizeof(int));
    for (int j = 0; matIds && j < m.materialCount; j++)
    {
        if (IsGltf(file) && j == 0) { matIds[j] = 0; continue; }     // meshes without a material: the engine's default
        const cgltf_material *gm = (gd && j >= 1 && (cgltf_size)(j - 1) < gd->materials_count) ? &gd->materials[j - 1] : NULL;
        matIds[j] = m.materials[j].maps ? DefineMaterial(rel, j, &m.materials[j], gm) : 0;
    }
    SkinBuild sb = { 0 };
    for (int i = 0; i < m.meshCount; i++)
    {
        int mi = m.meshMaterial ? m.meshMaterial[i] : 0;
        int mat = (matIds && mi >= 0 && mi < m.materialCount) ? matIds[mi] : 0;
        MB_SetMaterial(b, mat);
        const cgltf_material *gm = (gd && mi >= 1 && (cgltf_size)(mi - 1) < gd->materials_count) ? &gd->materials[mi - 1] : NULL;
        if (m.meshes[i].vertexCount > 0) AddSlot(r, mat, gm ? gm->name : NULL, mi);
        Mesh *me = &m.meshes[i];
        if (me->texcoords && me->normals && !me->tangents) GenMeshTangents(me);     // for normal maps (raylib's generator)
        AppendMesh(b, *me, m.transform, skinned ? &sb : NULL);
    }
    MB_SetMaterial(b, 0);
    free(matIds);
    if (gd) cgltf_free(gd);
    *meshCount = m.meshCount;
    if (skinned && sb.count == b->count) *skinOut = MakeSkin(file, m, &sb);
    free(sb.pos); free(sb.nrm); free(sb.w); free(sb.j);
    UnloadModel(m);
    return b->count > 0;
}

static void Load(ModelRes *r)
{
    char file[DATA_PATH_MAX];
    snprintf(file, sizeof(file), "%s/%s", Data_Dir(), r->path);
    MB_Free(&r->mesh);
    FreeSkin(r->skin);
    r->skin = NULL;
    r->meshCount = 0;
    r->modTime = Data_FileExists(file) ? GetFileModTime(file) : 0;
    r->slotCount = 0;
    r->ok = r->path[0] && Import(file, r->path, &r->mesh, &r->meshCount, &r->skin, r);
    if (!r->ok) r->slotCount = 0;
    if (!r->ok)
    {
        MB_Free(&r->mesh);
        FreeSkin(r->skin);
        r->skin = NULL;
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
    ModelRes *r = modelCount < MAX_MODEL_RES ? (ModelRes *)calloc(1, sizeof(ModelRes)) : NULL;
    if (!r) { r = &overflow; TraceLog(LOG_WARNING, "RES: model cache full (%d files) or out of memory", MAX_MODEL_RES); }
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
    Render_PollShaders();               // the project's shader files (render.c logs what it reloads)
    int n = Mat_PollChanges();          // material files and their textures
    for (int i = 0; i < modelCount; i++)
    {
        char file[DATA_PATH_MAX];
        snprintf(file, sizeof(file), "%s/%s", Data_Dir(), models[i]->path);
        long t = Data_FileExists(file) ? GetFileModTime(file) : 0;
        if (t != models[i]->modTime) { Load(models[i]); n++; TraceLog(LOG_INFO, "RES: reloaded '%s'", models[i]->path); }
    }
    return n;
}

int Res_ModelCount(void) { return modelCount; }
const ModelRes *Res_ModelAt(int i) { return (i >= 0 && i < modelCount) ? models[i] : NULL; }

void Res_Clear(void)
{
    for (int i = 0; i < modelCount; i++) { MB_Free(&models[i]->mesh); FreeSkin(models[i]->skin); free(models[i]); }
    modelCount = 0;
}

static int CmpPath(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

const char *const Res_ModelExtensions[3] = { ".glb", ".gltf", ".obj" };

int Res_ListFiles(const char *const *exts, int extCount, char out[][OBJ_NAME], int max)
{
    if (extCount <= 0) return 0;
    char filter[256] = "";
    for (int i = 0; i < extCount; i++) { if (i) strcat(filter, ";"); strncat(filter, exts[i], 200 - strlen(filter)); }
    if (Pack_Mounted())         // an exported game: the packed files
    {
        int n = 0;
        for (int i = 0; i < Pack_FileCount() && n < max; i++)
        {
            const char *p = Pack_FileName(i);
            if (strlen(p) < OBJ_NAME && IsFileExtension(p, filter)) snprintf(out[n++], OBJ_NAME, "%s", p);
        }
        qsort(out, n, OBJ_NAME, CmpPath);
        return n;
    }
    if (!DirectoryExists(Data_Dir())) return 0;
    FilePathList list = LoadDirectoryFilesEx(Data_Dir(), filter, true);
    int n = 0;
    size_t skip = strlen(Data_Dir()) + 1;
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
    { "lod", "LOD & Culling", PT_BOOL, PROP_OFFSET(ModelData, lod), 0, 0, 0, NULL, 0, 0 },
    { "material", "Material (all slots)", PT_FILE, PROP_OFFSET(ModelData, material), 0, 0, 0, Mat_Extensions, 1, 0 },
};

static void ModelDefaults(void *d) { *(ModelData *)d = (ModelData){ .tint = WHITE, .snap = true, .castShadow = true, .lod = true }; }

static void ModelBuild(const Object *o, const void *data, ObjGeometry *g)
{
    (void)o;
    const ModelData *md = (const ModelData *)data;
    const ModelRes *r = Res_Model(md->path);
    MeshBuilder *b = &g->mesh;
    int start = b->count;
    MB_AppendBuilder(b, &r->mesh, MatrixIdentity());
    if (md->material[0] || md->slotOverrideCount)       // overrides: each triangle's material through its slot's
    {
        int last = -1, lastTo = 0;
        for (int t = start/3; t < b->count/3; t++)
        {
            if (b->mat[t] != last) { last = b->mat[t]; lastTo = Model_MaterialFor(md, r, last); }
            b->mat[t] = (unsigned short)lastTo;
        }
    }
    if (md->tint.r != 255 || md->tint.g != 255 || md->tint.b != 255)
        for (int i = start; i < b->count; i++)
        {
            unsigned char *c = &b->col[i*4];
            c[0] = (unsigned char)(c[0]*md->tint.r/255); c[1] = (unsigned char)(c[1]*md->tint.g/255); c[2] = (unsigned char)(c[2]*md->tint.b/255);
        }
}

static const SlotOverride *FindOverride(const ModelData *md, const char *slot)
{
    for (int i = 0; i < md->slotOverrideCount && i < MODEL_SLOT_OVERRIDES; i++)
        if (strcmp(md->slotOverrides[i].slot, slot) == 0) return &md->slotOverrides[i];
    return NULL;
}

int Model_MaterialFor(const ModelData *md, const ModelRes *r, int fileMat)
{
    for (int k = 0; k < r->slotCount; k++)
        if (r->slotMat[k] == fileMat)
        {
            const SlotOverride *so = FindOverride(md, r->slotName[k]);
            if (so && so->path[0]) return Mat_Load(so->path);
            break;
        }
    return md->material[0] ? Mat_Load(md->material) : fileMat;
}

int Model_MaterialVersion(const ModelData *md)
{
    int v = Mat_FileVersion(md->material);
    for (int i = 0; i < md->slotOverrideCount && i < MODEL_SLOT_OVERRIDES; i++) v += Mat_FileVersion(md->slotOverrides[i].path)*(i + 2);
    return v;
}

unsigned long long Model_OverrideKey(const ModelData *md)
{
    unsigned long long h = Hash_Bytes(HASH_SEED, md->material, strlen(md->material) + 1);
    for (int i = 0; i < md->slotOverrideCount && i < MODEL_SLOT_OVERRIDES; i++)
    {
        const SlotOverride *so = &md->slotOverrides[i];
        if (!so->path[0]) continue;
        h = Hash_Bytes(h, so->slot, strlen(so->slot) + 1);
        h = Hash_Bytes(h, so->path, strlen(so->path) + 1);
    }
    return h;
}

// A slot's property key: "material." and its name in letters, digits and '_'; unique among the first n
static void SlotKey(const SlotOverride *list, int n, const char *slot, char *out)
{
    int k = snprintf(out, SLOT_KEY, "material.");
    for (const char *s = slot; *s && k < SLOT_KEY - 8; s++) out[k++] = isalnum((unsigned char)*s) ? *s : '_';
    out[k] = 0;
    for (int i = 0; i < n; i++)
        if (strcmp(list[i].key, out) == 0) { snprintf(out + k, SLOT_KEY - k, "_%d", n); break; }
}

// Makes md's per-slot list follow its model's slots, keeping the files of slots it still has. Only
// writes when the slots differ, and leaves the list alone while the file cannot be loaded.
static void SyncSlots(ModelData *md)
{
    const ModelRes *r = Res_Model(md->path);
    if (!r->ok) return;
    int want = r->slotCount > 1 ? (r->slotCount < MODEL_SLOT_OVERRIDES ? r->slotCount : MODEL_SLOT_OVERRIDES) : 0;
    bool same = md->slotOverrideCount == want;
    for (int k = 0; k < want && same; k++) same = strcmp(md->slotOverrides[k].slot, r->slotName[k]) == 0;
    if (same) return;
    SlotOverride list[MODEL_SLOT_OVERRIDES];
    memset(list, 0, sizeof(list));                      // no stale bytes: copies compare equal
    for (int k = 0; k < want; k++)
    {
        snprintf(list[k].slot, SLOT_NAME, "%s", r->slotName[k]);
        SlotKey(list, k, r->slotName[k], list[k].key);
        const SlotOverride *old = FindOverride(md, r->slotName[k]);
        if (old) snprintf(list[k].path, OBJ_NAME, "%s", old->path);
    }
    memcpy(md->slotOverrides, list, sizeof(list));
    md->slotOverrideCount = want;
}

// One row per slot: a material file for it
static int ModelDataProps(void *data, PropDesc *out, int max)
{
    ModelData *md = (ModelData *)data;
    SyncSlots(md);
    int n = 0;
    for (int i = 0; i < md->slotOverrideCount && n < max; i++)
        out[n++] = (PropDesc){ md->slotOverrides[i].key, md->slotOverrides[i].slot, PT_FILE,
                               (int)(offsetof(ModelData, slotOverrides) + i*sizeof(SlotOverride) + offsetof(SlotOverride, path)),
                               0, 0, 0, Mat_Extensions, 1, PROP_PARAM };
    return n;
}

static bool ModelSnaps(const void *d) { return ((const ModelData *)d)->snap; }
static bool ModelCastsShadow(const void *d) { return ((const ModelData *)d)->castShadow; }
static int ModelVersion(const void *d)
{
    const ModelData *md = (const ModelData *)d;
    return Res_Model(md->path)->version*7919 + Model_MaterialVersion(md);
}

static void ModelDescribe(const Object *o, const void *data, char *buf, int size)
{
    const ModelRes *r = Res_Model(((const ModelData *)data)->path);
    if (!r->path[0]) snprintf(buf, size, "No file chosen (showing a placeholder box)");
    else if (!r->ok) snprintf(buf, size, "Could not load %s\nShowing a placeholder box.", r->path);
    else
    {
        Vector3 s = Vector3Subtract(r->bounds.max, r->bounds.min);
        int n = snprintf(buf, size, "%d mesh%s, %d triangles\nSize %.2f x %.2f x %.2f m", r->meshCount, r->meshCount == 1 ? "" : "es", r->triangleCount, s.x, s.y, s.z);
        if (r->skin && n > 0 && n < size)
            n += snprintf(buf + n, size - n, "\nSkeleton: %d bones, %d animation%s%s", r->skin->boneCount, r->skin->clipCount, r->skin->clipCount == 1 ? "" : "s",
                     ANIMATOR_DATA(o) ? "" : " (add an Animator to play them)");
        // Its material slots, so it is clear why there are slot rows, or none
        if (r->slotCount == 1 && n > 0 && n < size)
            n += snprintf(buf + n, size - n, "\nOne material slot, '%s': Material (all slots) sets it", r->slotName[0]);
        else if (r->slotCount > 1 && n > 0 && n < size)
        {
            n += snprintf(buf + n, size - n, "\n%d material slots, each with its own row above%s:\n", r->slotCount,
                          r->slotCount > MODEL_SLOT_OVERRIDES ? TextFormat(" (the first %d)", MODEL_SLOT_OVERRIDES) : "");
            for (int k = 0; k < r->slotCount && n > 0 && n < size; k++) n += snprintf(buf + n, size - n, "%s%s", k ? ", " : "", r->slotName[k]);
        }
    }
}

const ComponentInfo Engine_ModelComponent = {
    .name = "Model", .desc = "Shows a model file (glTF or OBJ) from the data folder. A material file (.mat) can replace all of the file's materials, and each of its material slots can have its own (it wins over the one for all slots).",
    .size = sizeof(ModelData), .props = propsModel, .propCount = sizeof(propsModel)/sizeof(propsModel[0]), .addable = true,
    .defaults = ModelDefaults, .build = ModelBuild, .snapsToGround = ModelSnaps, .castsShadow = ModelCastsShadow,
    .describe = ModelDescribe, .buildVersion = ModelVersion, .dataProps = ModelDataProps,
};
