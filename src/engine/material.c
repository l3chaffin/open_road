// Materials: the registry of glTF metallic-roughness materials that MeshBuilder triangles name by id
#include "internal.h"

static MaterialRes mats[MAX_MATERIALS];
static int matCount = 0;

MaterialRes Mat_DefaultValues(void)
{
    return (MaterialRes){ .name = "default", .baseColor = WHITE, .metallic = 0, .roughness = 0.6f, .normalScale = 1,
                          .occlusionStrength = 1, .alphaCutoff = 0.5f, .alphaMode = MAT_OPAQUE };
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

void Mat_Shutdown(void)
{
    for (int i = 0; i < matCount; i++) FreeTextures(i);
    matCount = 0;
}
