// Materials: the registry of glTF metallic-roughness materials that MeshBuilder triangles name by id,
// and material files (.mat) that define them as text
#include "internal.h"

static MaterialRes mats[MAX_MATERIALS];
static int matCount = 0;

MaterialRes Mat_DefaultValues(void)
{
    return (MaterialRes){ .name = "default", .baseColor = WHITE, .metallic = 0, .roughness = 0.6f, .normalScale = 1,
                          .occlusionStrength = 1, .alphaCutoff = 0.5f, .alphaMode = MAT_OPAQUE, .uvScale = { 1, 1 } };
}

static void EnsureDefault(void)
{
    if (matCount == 0) mats[matCount++] = Mat_DefaultValues();
}

static bool UsedElsewhere(unsigned int id, int except)
{
    for (int i = 0; i < matCount; i++)
    {
        if (i == except) continue;
        const MaterialRes *m = &mats[i];
        if (m->baseTex.id == id || m->metallicTex.id == id || m->roughnessTex.id == id || m->normalTex.id == id ||
            m->occlusionTex.id == id || m->emissiveTex.id == id) return true;
    }
    return false;
}

// Unloads material i's textures that no other material shares (one texture can fill several maps)
static void FreeTextures(int i)
{
    Texture2D *t[6] = { &mats[i].baseTex, &mats[i].metallicTex, &mats[i].roughnessTex, &mats[i].normalTex, &mats[i].occlusionTex, &mats[i].emissiveTex };
    for (int k = 0; k < 6; k++)
    {
        unsigned int id = t[k]->id;
        if (id == 0) continue;
        bool again = false;             // the same texture in one of this material's earlier maps: already unloaded
        for (int j = 0; j < k; j++) if (t[j]->id == id) again = true;
        if (!again && !UsedElsewhere(id, i) && id != rlGetTextureIdDefault()) UnloadTexture(*t[k]);
    }
    for (int k = 0; k < 6; k++) *t[k] = (Texture2D){ 0 };
}

int Mat_Find(const char *name)
{
    EnsureDefault();
    for (int i = 0; i < matCount; i++) if (strcmp(mats[i].name, name) == 0) return i;
    return -1;
}

int Mat_Define(const char *name, const MaterialRes *m)
{
    EnsureDefault();
    int id = Mat_Find(name);
    if (id == 0) { TraceLog(LOG_WARNING, "MATERIAL: the default material cannot be replaced"); return 0; }
    if (id < 0)
    {
        if (matCount >= MAX_MATERIALS) { TraceLog(LOG_WARNING, "MATERIAL: more than %d materials", MAX_MATERIALS); return 0; }
        id = matCount++;
        mats[id] = (MaterialRes){ 0 };
    }
    // The new textures may be the old ones (a file read again keeps a texture): unload only those not kept
    MaterialRes old = mats[id];
    mats[id] = *m;
    snprintf(mats[id].name, OBJ_NAME, "%s", name);
    Texture2D oldT[6] = { old.baseTex, old.metallicTex, old.roughnessTex, old.normalTex, old.occlusionTex, old.emissiveTex };
    for (int k = 0; k < 6; k++)
    {
        unsigned int tid = oldT[k].id;
        bool again = false;
        for (int j = 0; j < k; j++) if (oldT[j].id == tid) again = true;
        if (tid && !again && !UsedElsewhere(tid, -1) && tid != rlGetTextureIdDefault()) UnloadTexture(oldT[k]);
    }
    return id;
}

const MaterialRes *Mat_Get(int id)
{
    EnsureDefault();
    return &mats[(id >= 0 && id < matCount) ? id : 0];
}

int Mat_Count(void) { EnsureDefault(); return matCount; }

static int fileCount = 0;         // material files loaded (material.c's second half)

void Mat_Shutdown(void)
{
    for (int i = 0; i < matCount; i++) FreeTextures(i);
    matCount = 0;
    fileCount = 0;
}

// ----------------------------------------------------------------------------
// Material files (.mat)
// ----------------------------------------------------------------------------
const char *const Mat_Extensions[1] = { ".mat" };
const char *const Mat_TextureExtensions[5] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };
static const char *const alphaModes[3] = { "Opaque", "Mask (cut out)", "Blend (see-through)" };

#define MF(f) PROP_OFFSET(MaterialFile, f)
#define MAP(key, label, f) { key, label, PT_FILE, MF(f), 0, 0, 0, Mat_TextureExtensions, 5, 0 }
const PropDesc Mat_FileProps[] = {
    { "base_color", "Base Color", PT_COLOR, MF(baseColor), 0, 0, 0, NULL, 0, 0 },
    MAP("base_map", "Base Color Map", baseMap),
    { "metallic", "Metallic", PT_FLOAT, MF(metallic), 0, 1, 0.01f, NULL, 0, 0 },
    MAP("metallic_map", "Metallic Map", metallicMap),
    { "roughness", "Roughness", PT_FLOAT, MF(roughness), 0, 1, 0.01f, NULL, 0, 0 },
    MAP("roughness_map", "Roughness Map", roughnessMap),
    MAP("orm_map", "Packed ORM Map", ormMap),
    MAP("normal_map", "Normal Map", normalMap),
    { "normal_scale", "Normal Strength", PT_FLOAT, MF(normalScale), 0, 4, 0.05f, NULL, 0, 0 },
    MAP("occlusion_map", "Occlusion Map", occlusionMap),
    { "occlusion_strength", "Occlusion Strength", PT_FLOAT, MF(occlusionStrength), 0, 1, 0.05f, NULL, 0, 0 },
    { "emissive_color", "Emissive Color", PT_COLOR, MF(emissiveColor), 0, 0, 0, NULL, 0, 0 },
    { "emissive_strength", "Emissive Strength", PT_FLOAT, MF(emissiveStrength), 0, 100, 0.05f, NULL, 0, 0 },
    MAP("emissive_map", "Emissive Map", emissiveMap),
    { "tiling", "Tiling", PT_FLOAT, MF(tiling), 0.01f, 1000, 0.05f, NULL, 0, 0 },
    { "pixelated", "Pixelated", PT_BOOL, MF(pixelated), 0, 0, 0, NULL, 0, 0 },
    { "alpha_mode", "Alpha", PT_ENUM, MF(alphaMode), 0, 0, 0, alphaModes, 3, 0 },
    { "alpha_cutoff", "Alpha Cutoff", PT_FLOAT, MF(alphaCutoff), 0, 1, 0.01f, NULL, 0, 0 },
    { "double_sided", "Double Sided", PT_BOOL, MF(doubleSided), 0, 0, 0, NULL, 0, 0 },
};
const int Mat_FilePropCount = (int)(sizeof(Mat_FileProps)/sizeof(Mat_FileProps[0]));
#undef MAP
#undef MF

void Mat_FileDefaults(MaterialFile *f)
{
    *f = (MaterialFile){ .baseColor = WHITE, .metallic = 0, .roughness = 0.6f, .normalScale = 1, .occlusionStrength = 1,
                         .emissiveColor = WHITE, .emissiveStrength = 0, .tiling = 1, .alphaMode = MAT_OPAQUE, .alphaCutoff = 0.5f };
}

static char *Trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

bool Mat_ReadFile(const char *rel, MaterialFile *f)
{
    Mat_FileDefaults(f);
    const char *full = Data_Path(rel);
    if (!rel[0] || !Data_FileExists(full)) return false;
    char *text = LoadFileText(full);
    if (!text) return false;
    bool ok = true;
    for (char *line = text; ok && line && *line; )
    {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *t = Trim(line);
        char *eq = strchr(t, '=');
        if (t[0] && t[0] != '#' && t[0] != ';' && eq)
        {
            *eq = 0;
            char *key = Trim(t), *val = Trim(eq + 1);
            const PropDesc *p = Props_Find(Mat_FileProps, Mat_FilePropCount, key);
            if (strcmp(key, "format") == 0)
            {
                char err[DATA_PATH_MAX + 128];
                ok = Format_Readable(FORMAT_MATERIAL, atoi(val), rel, err, sizeof(err));
                if (!ok) TraceLog(LOG_WARNING, "MATERIAL: %s", err);
            }
            else if (p) Text_ReadProp((char *)f + p->offset, p, val);
            else TraceLog(LOG_WARNING, "MATERIAL: %s: unknown key '%s'", rel, key);
        }
        line = nl ? nl + 1 : NULL;
    }
    UnloadFileText(text);
    if (!ok) Mat_FileDefaults(f);
    return ok;
}

bool Mat_WriteFile(const char *rel, const MaterialFile *f)
{
    if (!rel[0]) return false;
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s", Data_Path(rel));
    MakeDirectory(GetDirectoryPath(full));
    FILE *out = fopen(full, "w");
    if (!out) { TraceLog(LOG_WARNING, "MATERIAL: could not write '%s'", full); return false; }
    fprintf(out, "# Material. Texture paths are relative to the project folder; leave a map empty for none.\n");
    fprintf(out, "format = %d\n", Format_Version(FORMAT_MATERIAL));
    for (int i = 0; i < Mat_FilePropCount; i++)
    {
        const PropDesc *p = &Mat_FileProps[i];
        const char *v = (const char *)f + p->offset;
        fprintf(out, "%s = ", p->key);
        switch (p->type)
        {
            case PT_FLOAT: fprintf(out, "%.6g\n", *(const float *)v); break;
            case PT_BOOL: fprintf(out, "%s\n", *(const bool *)v ? "true" : "false"); break;
            case PT_ENUM: fprintf(out, "%d    # 0 opaque, 1 mask (cut out at alpha_cutoff), 2 blend\n", *(const int *)v); break;
            case PT_COLOR: { const Color *c = (const Color *)v; fprintf(out, "%d %d %d %d\n", c->r, c->g, c->b, c->a); } break;
            case PT_FILE: fprintf(out, "\"%.*s\"\n", OBJ_NAME, v); break;
            default: fprintf(out, "\n"); break;
        }
    }
    fclose(out);
    return true;
}

// A loaded file: its material id, what it was built from and when its files changed
enum { MAP_BASE, MAP_METALLIC, MAP_ROUGHNESS, MAP_ORM, MAP_NORMAL, MAP_OCCLUSION, MAP_EMISSIVE, MAP_COUNT };
typedef struct MatFileRec {
    char rel[OBJ_NAME];
    int id, version;
    long modTime, texTime[MAP_COUNT];
    MaterialFile f;             // the file's values
    MaterialFile built;         // the values the material's textures were made from (texTime: their images' times)
    bool hasBuilt;
    char problem[OBJ_NAME + 96];    // the last build's first texture that would not load ("": none)
} MatFileRec;
#define MAX_MAT_FILES 512
static MatFileRec matFiles[MAX_MAT_FILES];

static const char *MapPath(const MaterialFile *f, int k)
{
    switch (k)
    {
        case MAP_BASE: return f->baseMap;
        case MAP_METALLIC: return f->metallicMap;
        case MAP_ROUGHNESS: return f->roughnessMap;
        case MAP_ORM: return f->ormMap;
        case MAP_NORMAL: return f->normalMap;
        case MAP_OCCLUSION: return f->occlusionMap;
        default: return f->emissiveMap;
    }
}

static long FileTime(const char *rel)
{
    if (!rel[0]) return 0;
    const char *full = Data_Path(rel);
    return Data_FileExists(full) ? GetFileModTime(full) : 0;
}

static Texture2D *Slot(MaterialRes *m, int k)
{
    switch (k)
    {
        case MAP_BASE: return &m->baseTex;
        case MAP_METALLIC: return &m->metallicTex;
        case MAP_ROUGHNESS: return &m->roughnessTex;
        case MAP_NORMAL: return &m->normalTex;
        case MAP_OCCLUSION: return &m->occlusionTex;
        case MAP_EMISSIVE: return &m->emissiveTex;
        default: return NULL;
    }
}

// The texture another loaded file (or this one before) already made from the same unchanged image
// with the same filtering, so materials that share a map share the texture; id 0 if none
static Texture2D SharedMap(const char *path, long time, bool pixelated)
{
    for (int i = 0; i < fileCount; i++)
    {
        MatFileRec *r = &matFiles[i];
        if (!r->hasBuilt || r->built.pixelated != pixelated || r->id <= 0 || r->id >= matCount) continue;
        for (int k = 0; k < MAP_COUNT; k++)
        {
            Texture2D *t = Slot(&mats[r->id], k);
            if (t && t->id && r->texTime[k] == time && strcmp(MapPath(&r->built, k), path) == 0) return *t;
        }
    }
    return (Texture2D){ 0 };
}

static void Filter(Texture2D *t, bool pixelated)
{
    if (!t->id) return;
    if (pixelated) { SetTextureFilter(*t, TEXTURE_FILTER_POINT); return; }
    if (t->mipmaps <= 1) GenTextureMipmaps(t);
    SetTextureFilter(*t, TEXTURE_FILTER_TRILINEAR);
}

static char *buildProblem;           // Define: where BuildRes notes a texture that would not load
static int buildProblemSize;

static void NoteProblem(const char *rel, const char *path)
{
    TraceLog(LOG_WARNING, "MATERIAL: %s: could not load texture '%s'", rel, path);
    if (buildProblem && !buildProblem[0])
        snprintf(buildProblem, buildProblemSize, "Could not load %s: %s", path,
                 Data_FileExists(Data_Path(path)) ? "raylib cannot read it (not an image, or a format left out of raylib's build)" : "the file is missing");
}

static Texture2D LoadMap(const char *rel, const char *path, long time, bool pixelated)
{
    if (!path[0]) return (Texture2D){ 0 };
    Texture2D t = SharedMap(path, time, pixelated);
    if (t.id) return t;
    Image img = LoadImage(Data_Path(path));
    if (!img.data) { NoteProblem(rel, path); return t; }
    t = LoadTextureFromImage(img);
    UnloadImage(img);
    Filter(&t, pixelated);
    return t;
}

// The material f describes (its textures loaded); texTime gets each map's file time. prev: the
// file's material before, whose packed-map channels are kept when that map did not change.
static MaterialRes BuildRes(const char *rel, const MaterialFile *f, long *texTime, const MatFileRec *prev)
{
    MaterialRes m = Mat_DefaultValues();
    m.baseColor = f->baseColor;
    m.metallic = Clamp(f->metallic, 0, 1);
    m.roughness = Clamp(f->roughness, 0, 1);
    m.normalScale = f->normalScale;
    m.occlusionStrength = Clamp(f->occlusionStrength, 0, 1);
    float e = fmaxf(f->emissiveStrength, 0)/255.0f;
    m.emissive = (Vector3){ f->emissiveColor.r*e, f->emissiveColor.g*e, f->emissiveColor.b*e };
    float t = f->tiling > 0 ? f->tiling : 1;
    m.uvScale = (Vector2){ t, t };
    m.alphaMode = (f->alphaMode >= MAT_OPAQUE && f->alphaMode <= MAT_BLEND) ? f->alphaMode : MAT_OPAQUE;
    m.alphaCutoff = f->alphaCutoff;
    m.doubleSided = f->doubleSided;
    for (int k = 0; k < MAP_COUNT; k++) texTime[k] = FileTime(MapPath(f, k));
    for (int k = 0; k < MAP_COUNT; k++)
        if (Slot(&m, k)) *Slot(&m, k) = LoadMap(rel, MapPath(f, k), texTime[k], f->pixelated);
    // A packed map fills occlusion (red), roughness (green) and metallic (blue) where no map of their own is set
    Texture2D *dst[3] = { &m.occlusionTex, &m.roughnessTex, &m.metallicTex };
    if (f->ormMap[0] && prev && prev->hasBuilt && prev->id > 0 && prev->id < matCount && prev->built.pixelated == f->pixelated &&
        strcmp(prev->built.ormMap, f->ormMap) == 0 && prev->texTime[MAP_ORM] == texTime[MAP_ORM])
    {
        const char *own[3] = { prev->built.occlusionMap, prev->built.roughnessMap, prev->built.metallicMap };
        MaterialRes *pm = &mats[prev->id];
        const Texture2D *was[3] = { &pm->occlusionTex, &pm->roughnessTex, &pm->metallicTex };
        for (int c = 0; c < 3; c++) if (!dst[c]->id && !own[c][0]) *dst[c] = *was[c];
    }
    if (f->ormMap[0] && (!m.occlusionTex.id || !m.roughnessTex.id || !m.metallicTex.id))
    {
        Image img = LoadImage(Data_Path(f->ormMap));
        if (!img.data) NoteProblem(rel, f->ormMap);
        else
        {
            for (int c = 0; c < 3; c++)
            {
                if (dst[c]->id) continue;
                Image ch = ImageFromChannel(img, c);
                *dst[c] = LoadTextureFromImage(ch);
                UnloadImage(ch);
                Filter(dst[c], f->pixelated);
            }
            UnloadImage(img);
        }
    }
    return m;
}

static MatFileRec *FindFile(const char *rel)
{
    for (int i = 0; i < fileCount; i++) if (strcmp(matFiles[i].rel, rel) == 0) return &matFiles[i];
    return NULL;
}

// Builds rec's material from rec->f and (re)defines it
static void Define(MatFileRec *rec)
{
    long texTime[MAP_COUNT];
    rec->problem[0] = 0;
    buildProblem = rec->problem; buildProblemSize = (int)sizeof(rec->problem);
    MaterialRes m = BuildRes(rec->rel, &rec->f, texTime, rec);
    buildProblem = NULL;
    // Geometry depends only on whether there is a normal map (tangents kept), the alpha mode (blended
    // parts are drawn apart) and double-sidedness: the rest is read when drawing
    const MaterialRes *old = rec->hasBuilt ? Mat_Get(rec->id) : NULL;
    bool structural = !old || (old->normalTex.id != 0) != (m.normalTex.id != 0) || old->alphaMode != m.alphaMode || old->doubleSided != m.doubleSided;
    rec->id = Mat_Define(rec->rel, &m);
    memcpy(rec->texTime, texTime, sizeof(texTime));
    rec->built = rec->f;
    rec->hasBuilt = true;
    if (structural) rec->version++;
}

static MatFileRec *AddFile(const char *rel)
{
    EnsureDefault();
    if (fileCount >= MAX_MAT_FILES) { TraceLog(LOG_WARNING, "MATERIAL: more than %d material files", MAX_MAT_FILES); return NULL; }
    MatFileRec *rec = &matFiles[fileCount++];
    memset(rec, 0, sizeof(*rec));
    snprintf(rec->rel, sizeof(rec->rel), "%s", rel);
    return rec;
}

int Mat_Load(const char *rel)
{
    if (!rel || !rel[0]) return 0;
    MatFileRec *rec = FindFile(rel);
    if (rec) return rec->id;
    rec = AddFile(rel);
    if (!rec) return 0;
    rec->modTime = FileTime(rel);
    if (!Mat_ReadFile(rel, &rec->f)) TraceLog(LOG_WARNING, "MATERIAL: could not read '%s'", rel);
    Define(rec);
    return rec->id;
}

int Mat_ApplyFile(const char *rel, const MaterialFile *f)
{
    if (!rel || !rel[0]) return 0;
    MatFileRec *rec = FindFile(rel);
    if (!rec && !(rec = AddFile(rel))) return 0;
    rec->f = *f;
    rec->modTime = FileTime(rel);
    Define(rec);
    return rec->id;
}

int Mat_FileVersion(const char *rel)
{
    if (!rel || !rel[0]) return 0;
    Mat_Load(rel);
    MatFileRec *rec = FindFile(rel);
    return rec ? rec->version : 0;
}

const char *Mat_FileProblem(const char *rel)
{
    MatFileRec *rec = (rel && rel[0]) ? FindFile(rel) : NULL;
    return rec && rec->problem[0] ? rec->problem : NULL;
}

int Mat_PollChanges(void)
{
    int n = 0;
    for (int i = 0; i < fileCount; i++)
    {
        MatFileRec *rec = &matFiles[i];
        bool changed = FileTime(rec->rel) != rec->modTime;
        for (int k = 0; k < MAP_COUNT && !changed; k++) changed = FileTime(MapPath(&rec->f, k)) != rec->texTime[k];
        if (!changed) continue;
        rec->modTime = FileTime(rec->rel);
        Mat_ReadFile(rec->rel, &rec->f);
        Define(rec);
        TraceLog(LOG_INFO, "MATERIAL: reloaded '%s'", rec->rel);
        n++;
    }
    return n;
}
