// Basic nodes: the Shape component and class (a primitive mesh) and the Light component and class
// (a point or spot light). Together with Node3D and Model they are the building blocks of prefabs.
#include "engine.h"

// ----------------------------------------------------------------------------
// Shape
// ----------------------------------------------------------------------------
static const char *const shapeKinds[SHAPE_KIND_COUNT] = { "Box", "Sphere", "Low-poly Sphere", "Cylinder", "Cone", "Pyramid" };

static const PropDesc propsShape[] = {
    { "shape", "Shape", PT_ENUM, PROP_OFFSET(ShapeData, kind), 0, 0, 0, shapeKinds, SHAPE_KIND_COUNT, 0 },
    { "size", "Size", PT_VEC3, PROP_OFFSET(ShapeData, size), 0, 1000, 0.05f, NULL, 0, 0 },
    { "color", "Color", PT_COLOR, PROP_OFFSET(ShapeData, color), 0, 0, 0, NULL, 0, 0 },
    { "glow", "Glow", PT_FLOAT, PROP_OFFSET(ShapeData, glow), 0, 20, 0.05f, NULL, 0, 0 },
    { "glow_color", "Glow Color", PT_COLOR, PROP_OFFSET(ShapeData, glowColor), 0, 0, 0, NULL, 0, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(ShapeData, castShadow), 0, 0, 0, NULL, 0, 0 },
    { "material", "Material", PT_FILE, PROP_OFFSET(ShapeData, material), 0, 0, 0, Mat_Extensions, 1, 0 },
};

static void ShapeDefaults(void *d)
{
    *(ShapeData *)d = (ShapeData){ .kind = SHAPE_BOX, .size = { 1, 1, 1 }, .color = { 200, 200, 200, 255 },
                                   .glowColor = { 255, 200, 120, 255 }, .castShadow = true };
}

Mesh Shape_Mesh(int kind, Vector3 s, Matrix *xf)
{
    Matrix down = MatrixTranslate(0, -0.5f, 0);       // cylinder and cone meshes span y 0..1
    switch (kind)
    {
        case SHAPE_SPHERE: *xf = MatrixScale(s.x*0.5f, s.y*0.5f, s.z*0.5f); return prim.sphere;
        case SHAPE_LOW_SPHERE: *xf = MatrixScale(s.x*0.5f, s.y*0.5f, s.z*0.5f); return prim.sphereLo;
        case SHAPE_TINY_SPHERE: *xf = MatrixScale(s.x*0.5f, s.y*0.5f, s.z*0.5f); return prim.sphereTiny;
        case SHAPE_CYLINDER: *xf = MatrixMultiply(down, MatrixScale(s.x*0.5f, s.y, s.z*0.5f)); return prim.cyl;
        case SHAPE_TINY_CYLINDER: *xf = MatrixMultiply(down, MatrixScale(s.x*0.5f, s.y, s.z*0.5f)); return prim.cylTiny;
        case SHAPE_CONE: *xf = MatrixMultiply(down, MatrixScale(s.x*0.5f, s.y, s.z*0.5f)); return prim.cone;
        case SHAPE_PYRAMID:     // the 4-sided cone has its corners on the axes: turn them to the diagonals
            *xf = MatrixMultiply(MatrixMultiply(down, MatrixRotateY(PI/4)), MatrixScale(s.x/1.41421f, s.y, s.z/1.41421f));
            return prim.cone4;
        default: *xf = MatrixScale(s.x, s.y, s.z); return prim.cube;
    }
}

// Box-projected UVs for b's vertices from first on, in meters: each triangle takes the axis its face
// points along most and maps the other two (seen from outside, the image upright on the sides). The
// tangent follows u and its handedness makes the bitangent follow v, as the lit shader expects.
static void BoxUVs(MeshBuilder *b, int first)
{
    if (!b->uv) return;
    for (int t = first; t + 2 < b->count; t += 3)
    {
        const float *p0 = &b->pos[t*3], *p1 = &b->pos[(t + 1)*3], *p2 = &b->pos[(t + 2)*3];
        Vector3 e1 = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] }, e2 = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
        Vector3 fn = Vector3CrossProduct(e1, e2);
        float ax = fabsf(fn.x), ay = fabsf(fn.y), az = fabsf(fn.z);
        Vector3 right, up;              // the image's right and up on this face
        if (ay >= ax && ay >= az) { right = (Vector3){ 1, 0, 0 }; up = (Vector3){ 0, 0, fn.y > 0 ? -1.0f : 1.0f }; }
        else if (ax >= az) { right = (Vector3){ 0, 0, fn.x > 0 ? -1.0f : 1.0f }; up = (Vector3){ 0, 1, 0 }; }
        else { right = (Vector3){ fn.z > 0 ? 1.0f : -1.0f, 0, 0 }; up = (Vector3){ 0, 1, 0 }; }
        for (int v = t; v < t + 3; v++)
        {
            Vector3 p = { b->pos[v*3], b->pos[v*3 + 1], b->pos[v*3 + 2] };
            b->uv[v*2] = Vector3DotProduct(p, right);
            b->uv[v*2 + 1] = -Vector3DotProduct(p, up);         // v grows down the image
            if (!b->tan) continue;
            Vector3 n = { b->nrm[v*3], b->nrm[v*3 + 1], b->nrm[v*3 + 2] };
            Vector3 tg = Vector3Subtract(right, Vector3Scale(n, Vector3DotProduct(n, right)));
            if (Vector3LengthSqr(tg) < 1e-8f) tg = right;
            tg = Vector3Normalize(tg);
            float w = Vector3DotProduct(Vector3CrossProduct(n, tg), up) > 0 ? -1.0f : 1.0f;     // bitangent along -up (growing v)
            b->tan[v*4] = tg.x; b->tan[v*4 + 1] = tg.y; b->tan[v*4 + 2] = tg.z; b->tan[v*4 + 3] = w;
        }
    }
}

static void ShapeBuild(const Object *o, const void *data, ObjGeometry *g)
{
    (void)o;
    const ShapeData *sd = (const ShapeData *)data;
    Matrix xf;
    Mesh m = Shape_Mesh(sd->kind, sd->size, &xf);
    if (sd->glow > 0)
    {
        Vector3 e = { sd->glowColor.r/255.0f*sd->glow, sd->glowColor.g/255.0f*sd->glow, sd->glowColor.b/255.0f*sd->glow };
        Geo_AddGlowMesh(g, m, xf, sd->color, e, 0.8f, 100.0f, 0.25f);
        return;
    }
    int mat = Mat_Load(sd->material), first = g->mesh.count;
    MB_SetMaterial(&g->mesh, mat);
    MB_Append(&g->mesh, m, xf, sd->color);
    MB_SetMaterial(&g->mesh, 0);
    if (mat) BoxUVs(&g->mesh, first);
}

static int ShapeVersion(const void *d) { return Mat_FileVersion(((const ShapeData *)d)->material); }

static bool ShapeCastsShadow(const void *d) { return ((const ShapeData *)d)->castShadow; }

const ComponentInfo Engine_ShapeComponent = {
    .name = "Shape", .desc = "A box, sphere, cylinder, cone or pyramid of the given size, centered on the node. Set Glow above 0 for a part that lights up at night. A Material file (.mat) gives it textures, repeated once a meter; Color tints it.",
    .size = sizeof(ShapeData), .props = propsShape, .propCount = sizeof(propsShape)/sizeof(propsShape[0]), .addable = true,
    .defaults = ShapeDefaults, .build = ShapeBuild, .castsShadow = ShapeCastsShadow, .buildVersion = ShapeVersion,
};

// ----------------------------------------------------------------------------
// Light
// ----------------------------------------------------------------------------
static const PropDesc propsLight[] = {
    { "color", "Color", PT_COLOR, PROP_OFFSET(LightData, color), 0, 0, 0, NULL, 0, 0 },
    { "intensity", "Intensity", PT_FLOAT, PROP_OFFSET(LightData, intensity), 0, 100000, 0.05f, NULL, 0, 0 },    // candela with physical units
    { "range", "Range", PT_FLOAT, PROP_OFFSET(LightData, range), 0.5f, 200, 0.1f, NULL, 0, 0 },
    { "spot_angle", "Spot Angle (deg)", PT_FLOAT, PROP_OFFSET(LightData, spotAngle), 0, 89, 0.5f, NULL, 0, 0 },
    { "night_only", "Night Only", PT_BOOL, PROP_OFFSET(LightData, nightOnly), 0, 0, 0, NULL, 0, 0 },
};

static void LightDefaults(void *d)
{
    *(LightData *)d = (LightData){ .color = { 255, 210, 150, 255 }, .intensity = 2, .range = 15, .nightOnly = true };
}

static void LightDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const LightData *l = (const LightData *)data;
    if (l->spotAngle > 0) snprintf(buf, size, "Spot light: shines along the node's -Y axis.");
    else snprintf(buf, size, "Point light: shines in every direction.");
}

const ComponentInfo Engine_LightComponent = {
    .name = "Light", .desc = "A point or spot light. The host adds the nearest lights to each frame (Scene_AddLights). Intensity is in candela when the Environment uses physical units (a household bulb: about 100).",
    .size = sizeof(LightData), .props = propsLight, .propCount = sizeof(propsLight)/sizeof(propsLight[0]), .addable = true,
    .defaults = LightDefaults, .describe = LightDescribe,
    .usePickBox = true, .pickBox = { { -0.25f, -0.25f, -0.25f }, { 0.25f, 0.25f, 0.25f } },
};

// ----------------------------------------------------------------------------
// Prop
// ----------------------------------------------------------------------------
static const PropDesc propsProp[] = {
    { "snap_to_ground", "Snap To Ground", PT_BOOL, PROP_OFFSET(PropData, snap), 0, 0, 0, NULL, 0, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(PropData, castShadow), 0, 0, 0, NULL, 0, 0 },
};
static void PropDefaults(void *d) { *(PropData *)d = (PropData){ .snap = true, .castShadow = true }; }
static bool PropSnaps(const void *d) { return ((const PropData *)d)->snap; }
static bool PropCastsShadow(const void *d) { return ((const PropData *)d)->castShadow; }

const ComponentInfo Engine_PropComponent = {
    .name = "Prop", .desc = "Scenery: snaps to the ground and casts a shadow. Put it on the root of a scenery prefab, with a Collider if it should block movement.",
    .size = sizeof(PropData), .props = propsProp, .propCount = sizeof(propsProp)/sizeof(propsProp[0]), .addable = true,
    .defaults = PropDefaults, .snapsToGround = PropSnaps, .castsShadow = PropCastsShadow,
};

int Scene_AddLights(Env *env, Vector3 center, float night, float maxDist)
{
    static int ids[MAX_OBJECTS];
    static float dist[MAX_OBJECTS];
    int n = 0;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const LightData *l = o ? LIGHT_DATA(o) : NULL;
        if (!l || !Scene_EffectiveVisible(i) || l->intensity <= 0) continue;
        if (l->nightOnly && night <= 0.001f) continue;
        float d = Vector3Distance(Scene_WorldPos(i), center);
        if (d > maxDist) continue;
        ids[n] = i; dist[n] = d; n++;
    }
    int added = 0;
    while (env->lightCount < MAX_LIGHTS && added < n)
    {
        int best = added;       // selection sort, only as far as needed
        for (int k = added + 1; k < n; k++) if (dist[k] < dist[best]) best = k;
        int ti = ids[best]; float td = dist[best];
        ids[best] = ids[added]; dist[best] = dist[added]; ids[added] = ti; dist[added] = td;
        const LightData *l = LIGHT_DATA(Scene_Get(ti));
        Matrix w = Scene_World(ti);
        float k = l->intensity*(l->nightOnly ? night : 1.0f);
        if (env->physical) k *= env->preExposure/PI;    // candela: luminance at 1 m (pi folded, as the shader's lights)
        PointLight L = { 0 };
        L.pos = (Vector3){ w.m12, w.m13, w.m14 };
        L.color = (Vector3){ l->color.r/255.0f*k, l->color.g/255.0f*k, l->color.b/255.0f*k };
        L.range = l->range;
        L.dir = Vector3Negate(Vector3Normalize((Vector3){ w.m4, w.m5, w.m6 }));
        L.cosCone = l->spotAngle > 0 ? cosf(l->spotAngle*DEG2RAD) : -2.0f;
        env->lights[env->lightCount++] = L;
        added++;
    }
    return added;
}
