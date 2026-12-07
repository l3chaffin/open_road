// World: the environment, water and clouds (drawn after the opaque scene)
#include "world_internal.h"

// ----------------------------------------------------------------------------
// Water, clouds, environment
// ----------------------------------------------------------------------------
const EnvironmentData *Scene_Environment(void)
{
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (o && Obj_Comp(o, COMP_ENVIRONMENT) && Scene_EffectiveVisible(id)) return ENVIRONMENT_DATA(o);
    }
    return NULL;
}

static Mesh cloudMesh, waterQuad;
static unsigned long long cloudKey;

static void BuildClouds(const EnvironmentData *e)
{
    if (cloudMesh.vertexCount) UnloadMesh(cloudMesh);
    memset(&cloudMesh, 0, sizeof(Mesh));
    Rng r = { (unsigned int)e->cloudSeed*2654435761u + 12345u };
    float spread = fmaxf(e->cloudSpread, 1.0f);
    MeshBuilder b; MB_Init(&b);
    for (int c = 0; c < e->clouds; c++)
    {
        float a = RngF(&r, 0, 2*PI), rad = RngF(&r, spread*0.07f, spread);
        Vector3 cc = { cosf(a)*rad, e->cloudHeight + RngF(&r, -30, 30), sinf(a)*rad };
        int n = 5 + RngI(&r, 5);
        for (int k = 0; k < n; k++)
        {
            float s = RngF(&r, 10, 22);
            Vector3 p = { cc.x + RngF(&r, -28, 28), cc.y + RngF(&r, -3, 5), cc.z + RngF(&r, -14, 14) };
            MB_Append(&b, prim.sphereLo, TRS(p, (Vector3){ 0, RngF(&r, 0, 6), 0 }, (Vector3){ s*1.4f, s*0.55f, s }), WHITE);
        }
    }
    cloudMesh = MB_Build(&b);
}

void Scene_DrawTransparent(const Env *env)
{
    if (Render_InShadowPass()) return;
    int cap = Scene_Capacity();
    // Clouds of the first visible environment, slowly turning around it
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !Obj_Comp(o, COMP_ENVIRONMENT) || !Scene_EffectiveVisible(id)) continue;
        const EnvironmentData *e = ENVIRONMENT_DATA(o);
        unsigned long long k = Hash_Bytes(HASH_SEED, &e->clouds, sizeof(int));
        k = Hash_Bytes(k, &e->cloudSeed, sizeof(int)); k = Hash_Bytes(k, &e->cloudHeight, sizeof(float)); k = Hash_Bytes(k, &e->cloudSpread, sizeof(float));
        if (k != cloudKey || (!cloudMesh.vertexCount && e->clouds > 0)) { BuildClouds(e); cloudKey = k; }
        if (e->clouds > 0 && cloudMesh.vertexCount)
        {
            float day = 1.0f - env->night;
            SetMat(0.0f, 1.0f, 0.0f, (Vector3){ 0.12f*day, 0.12f*day, 0.13f*day });
            SetFogScale(0.12f);
            Vector3 c = Scene_WorldPos(id);
            DrawPart(cloudMesh, MatrixMultiply(MatrixRotateY(env->time*0.004f), MatrixTranslate(c.x, c.y, c.z)), WHITE);
            SetFogScale(1.0f);
        }
        break;
    }
    // Water planes
    if (!waterQuad.vertexCount)
    {
        MeshBuilder b; MB_Init(&b);
        Vector3 up = { 0, 1, 0 };
        Color w = WHITE;
        MB_Tri(&b, (Vector3){ -0.5f, 0, -0.5f }, (Vector3){ 0.5f, 0, 0.5f }, (Vector3){ 0.5f, 0, -0.5f }, up, up, up, w, w, w);
        MB_Tri(&b, (Vector3){ -0.5f, 0, -0.5f }, (Vector3){ -0.5f, 0, 0.5f }, (Vector3){ 0.5f, 0, 0.5f }, up, up, up, w, w, w);
        waterQuad = MB_Build(&b);
    }
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !Obj_Comp(o, COMP_WATER) || !Scene_EffectiveVisible(id)) continue;
        const WaterData *w = WATER_DATA(o);
        Vector3 c = Scene_WorldPos(id);
        SetWater(true);
        SetMat(2.0f, 300.0f, 0.85f, (Vector3){ 0 });
        Render_SetDoubleSided(true);        // seen from below too (underwater)
        DrawPart(waterQuad, MatrixMultiply(MatrixScale(w->size, 1, w->size), MatrixTranslate(c.x, c.y, c.z)), w->color);
        Render_SetDoubleSided(false);
        SetWater(false);
    }
    SetMatDefault();
}

