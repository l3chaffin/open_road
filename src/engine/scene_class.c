// Scene: the class and component registries, and the components of an object
#include "scene_internal.h"

// ----------------------------------------------------------------------------
// Class registry
// ----------------------------------------------------------------------------
static const PropDesc propsNode[] = {
    { "name", "Name", PT_STRING, (int)offsetof(Object, name), 0, 0, 0, NULL, 0, 0 }
};
static const PropDesc propsNode3D[] = {
    { "position", "Position", PT_VEC3, (int)offsetof(Object, pos), -1e6f, 1e6f, 0.1f, NULL, 0, 0 },
    { "rotation", "Rotation (deg)", PT_VEC3, (int)offsetof(Object, rot), -1e6f, 1e6f, 1.0f, NULL, 0, 0 },
    { "scale", "Scale", PT_VEC3, (int)offsetof(Object, scale), -1e6f, 1e6f, 0.01f, NULL, 0, 0 },
    { "visible", "Visible", PT_BOOL, (int)offsetof(Object, visible), 0, 0, 0, NULL, 0, 0 },
};

static const ClassInfo nodeClass = {
    .name = "Node", .icon = "node", .parent = -1, .props = propsNode, .propCount = sizeof(propsNode)/sizeof(propsNode[0]), .creatable = true,
    .desc = "Base of every object. Has a name and can hold children."
};
static const ClassInfo node3dClass = {
    .name = "Node3D", .label = "Group", .icon = "node3d", .parent = CLS_NODE, .props = propsNode3D, .propCount = sizeof(propsNode3D)/sizeof(propsNode3D[0]),
    .creatable = true, .hasTransform = true,
    .desc = "Object with a 3D transform. Children inherit its transform. Use it to group objects."
};

static const int modelClassComps[] = { COMP_MODEL };
static const ClassInfo modelClass = {
    .name = "Model", .icon = "model", .parent = CLS_NODE3D, .components = modelClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Shows a model file (glTF or OBJ). Drop a file on the viewport to import one."
};

static const int shapeClassComps[] = { COMP_SHAPE };
static const ClassInfo shapeClass = {
    .name = "Shape", .icon = "shape", .parent = CLS_NODE3D, .components = shapeClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A primitive mesh: box, sphere, cylinder, cone or pyramid. Combine shapes under a Group and save it as a prefab."
};

static const int lightClassComps[] = { COMP_LIGHT };
static const ClassInfo lightClass = {
    .name = "Light", .icon = "light", .parent = CLS_NODE3D, .components = lightClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A point light, or a spot light shining along the node's -Y axis."
};

static const int procClassComps[] = { COMP_PROC_MESH };
static const ClassInfo procClass = {
    .name = "ProceduralMesh", .label = "Procedural", .icon = "procedural", .parent = CLS_NODE3D,
    .components = procClassComps, .componentCount = 1, .creatable = true, .hasTransform = true,
    .desc = "A mesh made by a Lua build script, with parameters you set in the Inspector."
};

extern const ClassInfo Engine_TerrainClass, Engine_PathClass, Engine_EnvironmentClass, Engine_WaterClass;   // world_components.c
extern const ClassInfo Engine_ParticlesClass;          // particles.c
extern const ClassInfo Engine_ProbeVolumeClass;        // probes.c
extern const ClassInfo Engine_CameraClass;             // camera.c
extern const ClassInfo Engine_NavVolumeClass;          // nav.c
extern const ClassInfo Engine_ReflectionProbeClass;    // reflections.c
static const ClassInfo *classes[MAX_CLASSES] = { &nodeClass, &node3dClass, &modelClass, &shapeClass, &lightClass, &procClass,
                                                 &Engine_TerrainClass, &Engine_PathClass, &Engine_EnvironmentClass, &Engine_WaterClass, &Engine_ParticlesClass,
                                                 &Engine_ProbeVolumeClass, &Engine_CameraClass, &Engine_NavVolumeClass, &Engine_ReflectionProbeClass };
static int classCount = CLS_ENGINE_COUNT;

int Scene_RegisterClass(const ClassInfo *ci)
{
    if (classCount >= MAX_CLASSES || !ci || ci->parent < 0 || ci->parent >= classCount) return -1;
    classes[classCount] = ci;
    return classCount++;
}

const ClassInfo *Scene_Class(int cls) { return (cls >= 0 && cls < classCount) ? classes[cls] : classes[CLS_NODE]; }
int Scene_ClassCount(void) { return classCount; }

int Scene_ClassByName(const char *n)
{
    for (int c = 0; c < classCount; c++) if (strcmp(classes[c]->name, n) == 0) return c;
    return -1;
}

bool Scene_IsA(int cls, int base)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (c == base) return true;
    return false;
}

const char *Scene_ClassIcon(int cls)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (classes[c]->icon) return classes[c]->icon;
    return "node";
}

bool Scene_ClassHasComp(int cls, int type)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent)
        for (int i = 0; i < classes[c]->componentCount; i++) if (classes[c]->components[i] == type) return true;
    return false;
}

static const ClassInfo *PickBoxClass(int cls)
{
    for (int c = cls; c >= 0 && c < classCount; c = classes[c]->parent) if (classes[c]->usePickBox) return classes[c];
    return NULL;
}

// The fixed pick box of the object's class or of one of its components (class first)

// ----------------------------------------------------------------------------
// Component registry and per-object components
// ----------------------------------------------------------------------------
extern const ComponentInfo Engine_ModelComponent;      // resource.c
extern const ComponentInfo Engine_ScriptComponent;     // script.c
extern const ComponentInfo Engine_ShapeComponent;      // nodes.c
extern const ComponentInfo Engine_LightComponent;      // nodes.c
extern const ComponentInfo Engine_ProcMeshComponent;   // script_build.c
extern const ComponentInfo Engine_ColliderComponent;   // collision.c
extern const ComponentInfo Engine_PropComponent;       // nodes.c
extern const ComponentInfo Engine_AudioComponent;      // audio.c
extern const ComponentInfo Engine_RigidBodyComponent;  // physics.c
extern const ComponentInfo Engine_AnimatorComponent, Engine_BoneAttachComponent;   // animation.c
extern const ComponentInfo Engine_UiCanvasComponent;   // script_api_ui.c
extern const ComponentInfo Engine_ParticleComponent;   // particles.c
extern const ComponentInfo Engine_ProbeVolumeComponent;    // probes.c
extern const ComponentInfo Engine_CharacterComponent;  // character.c
extern const ComponentInfo Engine_CameraRigComponent;  // camera.c
extern const ComponentInfo Engine_NavVolumeComponent;  // nav.c
extern const ComponentInfo Engine_ReflectionProbeComponent;    // reflections.c
extern const ComponentInfo Engine_JointComponent;      // joints.c
extern const ComponentInfo Engine_RagdollComponent, Engine_RagdollBoneComponent;   // ragdoll.c
extern const ComponentInfo Engine_FootIKComponent;     // foot_ik.c
extern const ComponentInfo Engine_TerrainComponent, Engine_PathComponent, Engine_EnvironmentComponent, Engine_WaterComponent;   // world_components.c
static const ComponentInfo *compTypes[MAX_COMPONENT_TYPES] = { &Engine_ModelComponent, &Engine_ScriptComponent, &Engine_ShapeComponent, &Engine_LightComponent, &Engine_ProcMeshComponent, &Engine_ColliderComponent, &Engine_PropComponent,
                                                                &Engine_TerrainComponent, &Engine_PathComponent, &Engine_EnvironmentComponent, &Engine_WaterComponent, &Engine_AudioComponent, &Engine_RigidBodyComponent,
                                                                &Engine_AnimatorComponent, &Engine_BoneAttachComponent, &Engine_UiCanvasComponent, &Engine_ParticleComponent,
                                                                &Engine_ProbeVolumeComponent, &Engine_CharacterComponent, &Engine_CameraRigComponent, &Engine_NavVolumeComponent,
                                                                &Engine_ReflectionProbeComponent, &Engine_JointComponent, &Engine_RagdollComponent, &Engine_RagdollBoneComponent,
                                                                &Engine_FootIKComponent };
static int compTypeCount = COMP_ENGINE_COUNT;

int Comp_Register(const ComponentInfo *ci)
{
    if (compTypeCount >= MAX_COMPONENT_TYPES || !ci || !ci->name) return -1;
    if (Comp_ByName(ci->name) >= 0) { TraceLog(LOG_WARNING, "SCENE: component '%s' registered twice", ci->name); return -1; }
    compTypes[compTypeCount] = ci;
    return compTypeCount++;
}

const ComponentInfo *Comp_Info(int type) { return (type >= 0 && type < compTypeCount) ? compTypes[type] : NULL; }
int Comp_TypeCount(void) { return compTypeCount; }

int Comp_ByName(const char *n)
{
    for (int t = 0; t < compTypeCount; t++) if (strcmp(compTypes[t]->name, n) == 0) return t;
    return -1;
}

int Comp_Props(int type, void *data, PropDesc *out, int max)
{
    const ComponentInfo *ci = Comp_Info(type);
    if (!ci) return 0;
    int n = 0;
    for (int i = 0; i < ci->propCount && n < max; i++) out[n++] = ci->props[i];
    if (ci->dataProps && data && n < max) n += ci->dataProps(data, out + n, max - n);
    return n;
}

const char *Scene_NodeIcon(int id)
{
    const Object *o = Scene_Get(id);
    if (!o) return "node";
    if (o->cls == CLS_NODE || o->cls == CLS_NODE3D)
        for (int i = 0; i < o->compCount; i++)
        {
            const ComponentInfo *ci = Comp_Info(o->comps[i].type);
            if (ci && ci->icon) return ci->icon;
        }
    return Scene_ClassIcon(o->cls);
}

bool Scene_PickBox(const Object *o, BoundingBox *out)
{
    const ClassInfo *pb = PickBoxClass(o->cls);
    if (pb) { *out = pb->pickBox; return true; }
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (ci && ci->usePickBox) { *out = ci->pickBox; return true; }
    }
    return false;
}

static int CompIndex(const Object *o, int type)
{
    for (int i = 0; i < o->compCount; i++) if (o->comps[i].type == type) return i;
    return -1;
}

void *Obj_Comp(const Object *o, int type)
{
    if (!o) return NULL;
    int i = CompIndex(o, type);
    return i >= 0 ? o->comps[i].data : NULL;
}

size_t Comp_Size(int type) { const ComponentInfo *ci = Comp_Info(type); return (ci && ci->size > 0) ? (size_t)ci->size : 1; }

void *Obj_AddComp(Object *o, int type)
{
    const ComponentInfo *ci = Comp_Info(type);
    if (!o || !ci) return NULL;
    void *have = Obj_Comp(o, type);
    if (have) return have;
    if (o->compCount >= MAX_COMPONENTS) { TraceLog(LOG_WARNING, "SCENE: '%s' already has %d components", o->name, MAX_COMPONENTS); return NULL; }
    void *data = calloc(1, Comp_Size(type));
    if (!data) return NULL;
    if (ci->defaults) ci->defaults(data);
    o->comps[o->compCount++] = (Component){ type, data };
    return data;
}

bool Obj_CompRequired(const Object *o, int type) { return o && Scene_ClassHasComp(o->cls, type); }

bool Obj_RemoveComp(Object *o, int type)
{
    int i = o ? CompIndex(o, type) : -1;
    if (i < 0 || Obj_CompRequired(o, type)) return false;
    free(o->comps[i].data);
    memmove(&o->comps[i], &o->comps[i + 1], sizeof(Component)*(o->compCount - i - 1));
    o->compCount--;
    o->comps[o->compCount] = (Component){ 0 };
    return true;
}

void Obj_Release(Object *o)
{
    for (int i = 0; i < o->compCount; i++) free(o->comps[i].data);
    o->compCount = 0;
    memset(o->comps, 0, sizeof(o->comps));
}

void Obj_CopyInto(Object *dst, const Object *src)
{
    if (dst == src) return;
    // Copy the data first: dst may share component data with src (after a plain struct copy)
    Object tmp;
    memcpy(&tmp, src, sizeof(Object));
    for (int i = 0; i < src->compCount; i++)
    {
        size_t n = Comp_Size(src->comps[i].type);
        tmp.comps[i].data = malloc(n);
        // Out of memory: end with a message (LOG_FATAL exits) rather than a crash or an object missing data
        if (!tmp.comps[i].data) TraceLog(LOG_FATAL, "SCENE: out of memory copying node '%s'", src->name);
        memcpy(tmp.comps[i].data, src->comps[i].data, n);
    }
    Obj_Release(dst);
    memcpy(dst, &tmp, sizeof(Object));
}

bool Obj_Equal(const Object *a, const Object *b)
{
    if (memcmp(a, b, offsetof(Object, compCount)) != 0 || a->compCount != b->compCount) return false;
    for (int i = 0; i < a->compCount; i++)
    {
        if (a->comps[i].type != b->comps[i].type) return false;
        if (memcmp(a->comps[i].data, b->comps[i].data, Comp_Size(a->comps[i].type)) != 0) return false;
    }
    return true;
}

void *Obj_FindProp(const Object *o, const char *key, const PropDesc **out)
{
    const PropDesc *p = NULL;
    for (int c = o->cls; c >= 0 && c < classCount; c = classes[c]->parent)
        if ((p = Props_Find(classes[c]->props, classes[c]->propCount, key))) { if (out) *out = p; return (char *)o + p->offset; }
    for (int i = 0; i < o->compCount; i++)
    {
        const ComponentInfo *ci = Comp_Info(o->comps[i].type);
        if (!ci) continue;
        if ((p = Props_Find(ci->props, ci->propCount, key))) { if (out) *out = p; return (char *)o->comps[i].data + p->offset; }
        if (ci->dataProps)
        {
            static PropDesc found;          // per-data descriptors are made on demand: keep a copy
            PropDesc dp[MAX_PROPS];
            int n = ci->dataProps(o->comps[i].data, dp, MAX_PROPS);
            if ((p = Props_Find(dp, n, key))) { found = *p; if (out) *out = &found; return (char *)o->comps[i].data + p->offset; }
        }
    }
    return NULL;
}

// Component hooks combined over all of an object's components
bool Obj_Builds(const Object *o)
{
    for (int i = 0; i < o->compCount; i++) { const ComponentInfo *ci = Comp_Info(o->comps[i].type); if (ci && ci->build) return true; }
    return false;
}

