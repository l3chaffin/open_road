// Ragdolls: the Ragdoll component (on a node with a skinned Model and an Animator) and the
// RagdollBone component (on each of its body parts). The parts are ordinary child nodes with a
// RigidBody, a Collider and a Joint, so they can be tuned in the editor and saved in prefabs. They
// follow the animation as kinematic bodies until the ragdoll goes limp; then physics moves them and
// the skeleton follows them (Anim_SetDrivenPose). This file also builds a ragdoll from a skeleton
// and holds the editor's tuning operations (fit, mirror, overlaps) and the "ragdoll" Lua table.
// See engine.h.
#include "physics_internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
static Matrix LocalMatrix(const Object *o)
{
    return MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), RotYXZ(o->rot)), MatrixTranslate(o->pos.x, o->pos.y, o->pos.z));
}

// The rotation part of m with each axis made unit length (no translation)
static Matrix Orthonormal(Matrix m)
{
    Vector3 c[3] = { { m.m0, m.m1, m.m2 }, { m.m4, m.m5, m.m6 }, { m.m8, m.m9, m.m10 } };
    for (int i = 0; i < 3; i++) { float l = Vector3Length(c[i]); c[i] = l > 1e-6f ? Vector3Scale(c[i], 1.0f/l) : (Vector3){ i == 0, i == 1, i == 2 }; }
    Matrix r = MatrixIdentity();
    r.m0 = c[0].x; r.m1 = c[0].y; r.m2 = c[0].z;
    r.m4 = c[1].x; r.m5 = c[1].y; r.m6 = c[1].z;
    r.m8 = c[2].x; r.m9 = c[2].y; r.m10 = c[2].z;
    return r;
}

// Sets the node's position and rotation from a local matrix (its own scale is kept)
static void SetLocal(Object *o, Matrix local)
{
    Vector3 s = o->scale;
    Matrix rot = MatrixMultiply(MatrixScale(fabsf(s.x) > 1e-6f ? 1/s.x : 1, fabsf(s.y) > 1e-6f ? 1/s.y : 1, fabsf(s.z) > 1e-6f ? 1/s.z : 1), local);
    o->pos = (Vector3){ local.m12, local.m13, local.m14 };
    o->rot = EulerYXZFromMatrix(Orthonormal(rot));
}

// A frame from its axes and origin
static Matrix Frame(Vector3 x, Vector3 y, Vector3 z, Vector3 p)
{
    Matrix m = MatrixIdentity();
    m.m0 = x.x; m.m1 = x.y; m.m2 = x.z;
    m.m4 = y.x; m.m5 = y.y; m.m6 = y.z;
    m.m8 = z.x; m.m9 = z.y; m.m10 = z.z;
    m.m12 = p.x; m.m13 = p.y; m.m14 = p.z;
    return m;
}
static Vector3 AxisOf(Matrix m, int i) { return i == 0 ? (Vector3){ m.m0, m.m1, m.m2 } : i == 1 ? (Vector3){ m.m4, m.m5, m.m6 } : (Vector3){ m.m8, m.m9, m.m10 }; }
static Vector3 Origin(Matrix m) { return (Vector3){ m.m12, m.m13, m.m14 }; }

static const RagdollBoneData *PartData(int id) { const Object *o = Scene_Get(id); return o ? RAGDOLL_BONE_DATA(o) : NULL; }

// The part's bone in its parent's skinned model, -1 if none
static int PartBone(int id)
{
    const Object *o = Scene_Get(id);
    const RagdollBoneData *bd = o ? RAGDOLL_BONE_DATA(o) : NULL;
    return bd && bd->bone[0] ? Anim_BoneIndex(Anim_Model(o->parent), bd->bone) : -1;
}

int Ragdoll_Parts(int id, int *out, int max)
{
    int kids[256];
    int k = Scene_Children(id, kids, 256), n = 0;
    for (int i = 0; i < k && n < max; i++) if (PartData(kids[i])) out[n++] = kids[i];
    return n;
}

int Ragdoll_PartFor(int id, const char *bone)
{
    int parts[256];
    int n = Ragdoll_Parts(id, parts, 256);
    for (int i = 0; i < n; i++) if (bone && strcmp(PartData(parts[i])->bone, bone) == 0) return parts[i];
    return -1;
}

// ----------------------------------------------------------------------------
// Play state
// ----------------------------------------------------------------------------
#define MAX_RAGDOLLS 256
#define MAX_PARTS    64
typedef struct RagPart { int id, bone; Vector3 pos, rot; Matrix offset; } RagPart;     // pos, rot, offset: as placed (while limp)
typedef struct Rag {
    int id;                     // the model node
    int own[2], ownCount;       // the character's own bodies, switched off while limp: its CharacterController's
                                // capsule and the body of a Collider on the model node (a standing hitbox)
    int partCount;
    RagPart parts[MAX_PARTS];
    bool limp, blending;
    float weight, blendTime;    // blending back to the animation: weight goes from 1 to 0
    int bones[MAX_PARTS];       // the driven pose last given to the Animator
    Matrix locals[MAX_PARTS];
    int driven;
} Rag;

static Rag *rags[MAX_RAGDOLLS];
static int ragCount;
static bool running;
static unsigned char limpPart[MAX_OBJECTS];     // physics moves this part: it does not follow its bone

static Rag *Find(int id)
{
    for (int i = 0; i < ragCount; i++) if (rags[i]->id == id) return rags[i];
    return NULL;
}

static void Drop(int index)
{
    Rag *r = rags[index];
    for (int k = 0; k < r->partCount; k++) if (r->parts[k].id >= 0 && r->parts[k].id < MAX_OBJECTS) limpPart[r->parts[k].id] = 0;
    for (int k = 0; k < r->ownCount; k++) Physics_Suspend(r->own[k], false);
    if (Scene_Get(r->id)) Anim_ClearDrivenPose(r->id);
    free(r);
    rags[index] = rags[--ragCount];
}

// The node's ragdoll, made once its parts have their bodies; NULL while they wait (or it has none)
static Rag *Make(int id)
{
    const Object *o = Scene_Get(id);
    const RagdollData *rd = o ? RAGDOLL_DATA(o) : NULL;
    if (!rd || !running || !Anim_Model(id) || ragCount >= MAX_RAGDOLLS) return NULL;
    int parts[MAX_PARTS];
    int n = Ragdoll_Parts(id, parts, MAX_PARTS);
    Rag *r = (Rag *)calloc(1, sizeof(Rag));
    if (!r) return NULL;
    r->id = id;
    for (int i = 0; i < n; i++)
    {
        bool wait;
        int body = Physics_NodeBody(parts[i], &wait);
        if (wait) { free(r); return NULL; }
        int bone = PartBone(parts[i]);
        if (body != parts[i] || bone < 0) continue;     // no RigidBody of its own, or no such bone: not simulated
        r->parts[r->partCount++] = (RagPart){ .id = parts[i], .bone = bone };
        Physics_SetGroup(parts[i], rd->selfCollide ? 0 : -(id + 1));
    }
    if (r->partCount == 0) { free(r); return NULL; }
    // Its own bodies would sit inside the limp parts and shove them (a script still moving the node
    // carries them along): the nearest CharacterController at or above the node, and the body that
    // holds a Collider on the model node itself
    for (int a = id, d = 0; Scene_Get(a) && d < 128; a = Scene_Get(a)->parent, d++)
        if (CHARACTER_DATA(Scene_Get(a)) && Physics_HasBody(a)) { r->own[r->ownCount++] = a; break; }
    int body = COLLIDER_DATA(o) ? Physics_BodyOf(id) : -1;
    if (body >= 0 && (r->ownCount == 0 || r->own[0] != body)) r->own[r->ownCount++] = body;
    rags[ragCount++] = r;
    return r;
}

static Rag *Get(int id) { Rag *r = Find(id); return r ? r : Make(id); }

// The bones' place in the node's space from where physics put the parts
static void ComputeLocals(Rag *r)
{
    r->driven = 0;
    for (int k = 0; k < r->partCount; k++)
    {
        const RagPart *p = &r->parts[k];
        const Object *o = Scene_Get(p->id);
        if (!o) continue;
        r->bones[r->driven] = p->bone;
        r->locals[r->driven] = MatrixMultiply(MatrixInvert(p->offset), LocalMatrix(o));
        r->driven++;
    }
}

bool Ragdoll_Enable(int id)
{
    Rag *r = Get(id);
    if (!r) return false;
    if (r->limp) return true;
    Matrix inv = MatrixInvert(Scene_World(id));
    for (int k = 0; k < r->partCount; k++)
    {
        RagPart *p = &r->parts[k];
        Object *o = Scene_Get(p->id);
        if (!o) continue;
        p->pos = o->pos; p->rot = o->rot;
        p->offset = LocalMatrix(o);
        SetLocal(o, MatrixMultiply(Scene_World(p->id), inv));      // where its bone put it, now relative to the model node
        limpPart[p->id] = 1;
        Physics_SetBodyType(p->id, BODY_DYNAMIC);
    }
    r->limp = true;
    r->blending = false;
    for (int k = 0; k < r->ownCount; k++) Physics_Suspend(r->own[k], true);
    ComputeLocals(r);
    Anim_SetDrivenPose(id, r->bones, r->locals, r->driven, 1);
    return true;
}

void Ragdoll_Disable(int id, float blend)
{
    Rag *r = Find(id);
    if (!r || !r->limp) return;
    const RagdollData *rd = Scene_Get(id) ? RAGDOLL_DATA(Scene_Get(id)) : NULL;
    if (blend < 0) blend = rd ? rd->blendTime : 0;
    ComputeLocals(r);
    for (int k = 0; k < r->partCount; k++)
    {
        RagPart *p = &r->parts[k];
        Object *o = Scene_Get(p->id);
        if (!o) continue;
        o->pos = p->pos; o->rot = p->rot;
        limpPart[p->id] = 0;
        Physics_SetBodyType(p->id, BODY_KINEMATIC);
    }
    r->limp = false;
    for (int k = 0; k < r->ownCount; k++) Physics_Suspend(r->own[k], false);
    if (blend > 0) { r->blending = true; r->weight = 1; r->blendTime = blend; Anim_SetDrivenPose(id, r->bones, r->locals, r->driven, 1); }
    else { r->blending = false; Anim_ClearDrivenPose(id); }
}

bool Ragdoll_IsLimp(int id) { Rag *r = running ? Find(id) : NULL; return r && r->limp; }

void Ragdoll_Begin(void)
{
    Ragdoll_End();
    running = true;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !RAGDOLL_DATA(o)) continue;
        Rag *r = Make(id);
        if (r && RAGDOLL_DATA(o)->startLimp) Ragdoll_Enable(id);
    }
}

void Ragdoll_End(void)
{
    while (ragCount > 0) Drop(ragCount - 1);
    memset(limpPart, 0, sizeof(limpPart));
    running = false;
}

void Ragdoll_Update(float dt)
{
    if (!running) return;
    for (int i = ragCount - 1; i >= 0; i--)        // ragdolls whose node or component went away
    {
        const Object *o = Scene_Get(rags[i]->id);
        if (!o || !RAGDOLL_DATA(o)) Drop(i);
    }
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)       // made while playing: once their parts have bodies
    {
        const Object *o = Scene_Get(id);
        if (!o || !RAGDOLL_DATA(o) || Find(id)) continue;
        Rag *r = Make(id);
        if (r && RAGDOLL_DATA(o)->startLimp) Ragdoll_Enable(id);
    }
    for (int i = 0; i < ragCount; i++)
    {
        Rag *r = rags[i];
        if (r->limp)
        {
            ComputeLocals(r);
            Anim_SetDrivenPose(r->id, r->bones, r->locals, r->driven, 1);
        }
        else if (r->blending)
        {
            r->weight -= r->blendTime > 0 ? dt/r->blendTime : 1;
            if (r->weight <= 0) { r->blending = false; Anim_ClearDrivenPose(r->id); }
            else Anim_SetDrivenPose(r->id, r->bones, r->locals, r->driven, r->weight);
        }
    }
}

bool Ragdoll_RestWorld(int id, Matrix *out)
{
    const Object *o = Scene_Get(id);
    int bone = PartBone(id);
    Matrix bind;
    if (!o || bone < 0 || !Anim_BindLocal(o->parent, bone, &bind)) return false;
    Matrix local = LocalMatrix(o);
    if (id < MAX_OBJECTS && limpPart[id])
    {
        Rag *r = Find(o->parent);
        for (int k = 0; r && k < r->partCount; k++) if (r->parts[k].id == id) local = r->parts[k].offset;
    }
    *out = MatrixMultiply(MatrixMultiply(local, bind), Scene_World(o->parent));
    return true;
}

// ----------------------------------------------------------------------------
// The components
// ----------------------------------------------------------------------------
static const PropDesc propsRagdoll[] = {
    { "start_limp", "Start Limp", PT_BOOL, PROP_OFFSET(RagdollData, startLimp), 0, 0, 0, NULL, 0, 0 },
    { "blend_time", "Blend Back (s)", PT_FLOAT, PROP_OFFSET(RagdollData, blendTime), 0, 5, 0.05f, NULL, 0, 0 },
    { "self_collide", "Parts Collide", PT_BOOL, PROP_OFFSET(RagdollData, selfCollide), 0, 0, 0, NULL, 0, 0 },
    { "ragdoll_mass", "Total Mass (kg)", PT_FLOAT, PROP_OFFSET(RagdollData, mass), 1, 10000, 1, NULL, 0, 0 },
    { "joint_friction", "Joint Friction", PT_FLOAT, PROP_OFFSET(RagdollData, friction), 0, 10000, 0.5f, NULL, 0, 0 },
};

static void RagdollDefaults(void *d) { *(RagdollData *)d = (RagdollData){ .blendTime = 0.4f, .mass = 70, .friction = 2 }; }

static void RagdollDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)data;
    const ModelData *md = MODEL_DATA(o);
    const ModelRes *r = Anim_Model(o->id);
    if (!md || !r) { snprintf(buf, size, "Needs a skinned Model on this node (a glTF with an armature)."); return; }
    int parts[MAX_PARTS];
    int n = Ragdoll_Parts(o->id, parts, MAX_PARTS);
    if (n == 0) { snprintf(buf, size, "No parts yet: use Build Ragdoll below\n(%d bones in %s).", r->skin->boneCount, md->path); return; }
    float mass = 0;
    for (int i = 0; i < n; i++) { const RigidBodyData *rb = RIGIDBODY_DATA(Scene_Get(parts[i])); if (rb) mass += rb->mass; }
    int pairs[64];
    int over = Ragdoll_Overlaps(o->id, pairs, 32);
    snprintf(buf, size, "%d parts, %.1f kg.%s%s\nTotal Mass and Joint Friction are shared out by Build Ragdoll.", n, mass,
             ANIMATOR_DATA(o) ? "" : "\nNeeds an Animator to go limp.",
             over ? TextFormat("\n%d pair%s of parts overlap (Fix Overlaps).", over, over == 1 ? "" : "s") : "");
}

const ComponentInfo Engine_RagdollComponent = {
    .name = "Ragdoll", .desc = "Turns the node's skinned model into a ragdoll: body parts (child nodes with RagdollBone) follow the animation until it goes limp, then physics moves them and the skeleton follows.",
    .size = sizeof(RagdollData), .props = propsRagdoll, .propCount = sizeof(propsRagdoll)/sizeof(propsRagdoll[0]), .addable = true,
    .defaults = RagdollDefaults, .describe = RagdollDescribe, .icon = "joint",
};

static const PropDesc propsRagdollBone[] = {
    { "ragdoll_bone", "Bone", PT_STRING, PROP_OFFSET(RagdollBoneData, bone), 0, 0, 0, NULL, 0, 0 },
};

// Follows its bone, the node's own transform placing it relative to the bone; while the ragdoll is
// limp, physics places it relative to the model node instead
static bool PartAttach(const Object *o, const void *data, Matrix *offset)
{
    const RagdollBoneData *bd = (const RagdollBoneData *)data;
    if (!bd->bone[0] || o->parent < 0 || (o->id < MAX_OBJECTS && limpPart[o->id])) return false;
    return Anim_BoneLocal(o->parent, Anim_BoneIndex(Anim_Model(o->parent), bd->bone), offset);
}

static int PartChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    const ModelRes *r = Anim_Model(o->parent);
    if (!r || strcmp(key, "ragdoll_bone") != 0) return 0;
    int n = 0;
    for (int i = 0; i < r->skin->boneCount && n < max; i++) snprintf(out[n++], OBJ_NAME, "%s", r->skin->bones[i].name);
    return n;
}

static void PartDescribe(const Object *o, const void *data, char *buf, int size)
{
    const RagdollBoneData *bd = (const RagdollBoneData *)data;
    const Object *p = Scene_Get(o->parent);
    const ModelRes *r = Anim_Model(o->parent);
    if (!r) { snprintf(buf, size, "The parent node needs a skinned Model and a Ragdoll."); return; }
    if (!bd->bone[0]) { snprintf(buf, size, "Choose one of the %d bones of %s.", r->skin->boneCount, p->name); return; }
    if (Anim_BoneIndex(r, bd->bone) < 0) { snprintf(buf, size, "%s has no bone '%s'.", r->path, bd->bone); return; }
    const char *warn = !RAGDOLL_DATA(p) ? "\nThe parent has no Ragdoll component."
                     : !RIGIDBODY_DATA(o) ? "\nNeeds a RigidBody (and a Collider) to be simulated." : "";
    snprintf(buf, size, "Body part for bone '%s'. Move or turn this node to\nfix where the part sits on the bone.%s", bd->bone, warn);
}

const ComponentInfo Engine_RagdollBoneComponent = {
    .name = "RagdollBone", .desc = "A body part of the parent's Ragdoll: follows a bone of the parent's skinned model, and moves the bone while the ragdoll is limp.",
    .size = sizeof(RagdollBoneData), .props = propsRagdollBone, .propCount = sizeof(propsRagdollBone)/sizeof(propsRagdollBone[0]), .addable = true,
    .describe = PartDescribe, .attach = PartAttach, .choices = PartChoices, .icon = "joint",
};

// ----------------------------------------------------------------------------
// Reading a skeleton: names, sides, chains
// ----------------------------------------------------------------------------
// The bone's name in lower case, without a namespace ("mixamorig:LeftArm" -> "leftarm")
static void NormName(const char *in, char *out, int n)
{
    const char *s = in;
    for (const char *c = in; *c; c++) if (*c == ':' || *c == '|') s = c + 1;
    int k = 0;
    for (; *s && k < n - 1; s++) out[k++] = (char)tolower((unsigned char)*s);
    out[k] = 0;
}

static bool Has(const char *s, const char *key) { return strstr(s, key) != NULL; }
static bool IsSep(char c) { return c == '_' || c == '.' || c == '-' || c == ' '; }

// +1 left, -1 right, 0 neither, from the name ("LeftArm", "arm_l", "upper_arm.R", "L_Thigh", "bip01_l_calf")
static int NameSide(const char *norm)
{
    if (Has(norm, "left")) return 1;
    if (Has(norm, "right")) return -1;
    size_t n = strlen(norm);
    for (int s = 0; s < 2; s++)
    {
        char c = s == 0 ? 'l' : 'r';
        int side = s == 0 ? 1 : -1;
        if (n >= 2 && norm[n - 1] == c && IsSep(norm[n - 2])) return side;
        if (n >= 2 && norm[0] == c && IsSep(norm[1])) return side;
        for (size_t i = 1; i + 1 < n; i++) if (norm[i] == c && IsSep(norm[i - 1]) && IsSep(norm[i + 1])) return side;
    }
    return 0;
}

typedef struct Skel {
    const ModelSkin *s;
    int id;                     // the model node
    int nb;
    char (*norm)[ANIM_NAME];
    Vector3 *head;              // each bone's origin in the node's space (rest pose)
    int *depth, *desc;          // depth in the tree, number of descendants
} Skel;

static bool SkelOpen(Skel *k, int id)
{
    const ModelRes *r = Anim_Model(id);
    memset(k, 0, sizeof(*k));
    if (!r) return false;
    k->s = r->skin; k->id = id; k->nb = r->skin->boneCount;
    int nb = k->nb > 0 ? k->nb : 1;
    k->norm = calloc(nb, sizeof(*k->norm));
    k->head = calloc(nb, sizeof(Vector3));
    k->depth = calloc(nb, sizeof(int));
    k->desc = calloc(nb, sizeof(int));
    if (!k->norm || !k->head || !k->depth || !k->desc) { free(k->norm); free(k->head); free(k->depth); free(k->desc); return false; }
    for (int b = 0; b < k->nb; b++)
    {
        NormName(k->s->bones[b].name, k->norm[b], ANIM_NAME);
        Matrix m;
        Anim_BindLocal(id, b, &m);
        k->head[b] = Origin(m);
        int d = 0;
        for (int p = k->s->bones[b].parent; p >= 0 && p < k->nb && d < k->nb; p = k->s->bones[p].parent) { d++; k->desc[p]++; }
        k->depth[b] = d;
    }
    return true;
}
static void SkelClose(Skel *k) { free(k->norm); free(k->head); free(k->depth); free(k->desc); }

static bool IsAncestorBone(const Skel *k, int a, int b)
{
    for (int p = k->s->bones[b].parent, d = 0; p >= 0 && p < k->nb && d < k->nb; p = k->s->bones[p].parent, d++) if (p == a) return true;
    return false;
}

// Side of bone b: from its name, else from which side of the node's YZ plane it is on
static int SideOf(const Skel *k, int b)
{
    int s = NameSide(k->norm[b]);
    return s ? s : (k->head[b].x > 1e-4f ? 1 : k->head[b].x < -1e-4f ? -1 : 0);
}

// The shallowest bone whose name has one of keys and none of skip, on the side (0: any side)
static int FindBone(const Skel *k, const char *const *keys, const char *const *skip, int side)
{
    int best = -1;
    for (int b = 0; b < k->nb; b++)
    {
        bool hit = false;
        for (int i = 0; keys[i] && !hit; i++) hit = Has(k->norm[b], keys[i]);
        for (int i = 0; skip && skip[i] && hit; i++) if (Has(k->norm[b], skip[i])) hit = false;
        if (!hit || (side && SideOf(k, b) != side)) continue;
        if (best < 0 || k->depth[b] < k->depth[best]) best = b;
    }
    return best;
}

static bool Helper(const char *norm) { return Has(norm, "twist") || Has(norm, "roll") || Has(norm, "_end") || Has(norm, "nub") || Has(norm, "ik"); }

// The child of b that carries the chain on: the one with the most bones below it (twist and end bones last)
static int MainChild(const Skel *k, int b)
{
    int best = -1, bestScore = -1;
    for (int c = 0; c < k->nb; c++)
    {
        if (k->s->bones[c].parent != b) continue;
        int score = k->desc[c]*2 + (Helper(k->norm[c]) ? 0 : 1);
        if (score > bestScore) { best = c; bestScore = score; }
    }
    return best;
}

// The point a bone with no next part reaches: its farthest descendant, -1 if it has none
static int Farthest(const Skel *k, int b)
{
    int best = -1;
    float bestD = 1e-4f;
    for (int c = 0; c < k->nb; c++)
        if (IsAncestorBone(k, b, c)) { float d = Vector3Distance(k->head[b], k->head[c]); if (d > bestD) { best = c; bestD = d; } }
    return best;
}

// ----------------------------------------------------------------------------
// Building: which bones become parts
// ----------------------------------------------------------------------------
enum { RP_PELVIS, RP_SPINE, RP_HEAD, RP_UARM_L, RP_FARM_L, RP_HAND_L, RP_UARM_R, RP_FARM_R, RP_HAND_R,
       RP_THIGH_L, RP_SHIN_L, RP_FOOT_L, RP_THIGH_R, RP_SHIN_R, RP_FOOT_R, RP_COUNT };
typedef struct PartSpec {
    const char *name;
    int joint;                  // JointType to the part above
    float lo, hi;               // hinge: limits; ball: hi is the cone
    float twist;                // ball: +-twist
    float mass;                 // share of the total
    bool box;                   // a box (the trunk) instead of a capsule
    int bend;                   // hinge: the tip moves forward (+1) or back (-1) as it bends
} PartSpec;
static const PartSpec specs[RP_COUNT] = {
    { "Pelvis",     JOINT_BALL,   0,  0,   0, 0.15f,  true,   0 },
    { "Spine",      JOINT_BALL,   0,  30, 30, 0.30f,  true,   0 },
    { "Head",       JOINT_BALL,   0,  45, 60, 0.08f,  false,  0 },
    { "UpperArm L", JOINT_BALL,   0, 100, 60, 0.03f,  false,  0 },
    { "Forearm L",  JOINT_HINGE, -2, 145,  0, 0.02f,  false,  1 },
    { "Hand L",     JOINT_BALL,   0,  50, 20, 0.006f, false,  0 },
    { "UpperArm R", JOINT_BALL,   0, 100, 60, 0.03f,  false,  0 },
    { "Forearm R",  JOINT_HINGE, -2, 145,  0, 0.02f,  false,  1 },
    { "Hand R",     JOINT_BALL,   0,  50, 20, 0.006f, false,  0 },
    { "Thigh L",    JOINT_BALL,   0,  75, 30, 0.10f,  false,  0 },
    { "Shin L",     JOINT_HINGE, -2, 140,  0, 0.045f, false, -1 },
    { "Foot L",     JOINT_BALL,   0,  30, 15, 0.015f, false,  0 },
    { "Thigh R",    JOINT_BALL,   0,  75, 30, 0.10f,  false,  0 },
    { "Shin R",     JOINT_HINGE, -2, 140,  0, 0.045f, false, -1 },
    { "Foot R",     JOINT_BALL,   0,  30, 15, 0.015f, false,  0 },
};

// The bone of each part, -1 for parts the skeleton has no bone for
static void Classify(const Skel *k, int bone[RP_COUNT])
{
    for (int i = 0; i < RP_COUNT; i++) bone[i] = -1;
    static const char *const headKeys[] = { "head", NULL }, *const headSkip[] = { "end", "top", "nub", NULL };
    static const char *const pelvisKeys[] = { "hips", "pelvis", NULL };
    static const char *const armKeys[] = { "upperarm", "upper_arm", "arm", NULL }, *const armSkip[] = { "fore", "lower", "twist", "roll", "hand", NULL };
    static const char *const legKeys[] = { "upleg", "thigh", "upperleg", "upper_leg", "leg", NULL }, *const legSkip[] = { "lower", "low", "fore", "twist", "roll", NULL };
    int head = FindBone(k, headKeys, headSkip, 0);
    int pelvis = FindBone(k, pelvisKeys, NULL, 0);
    if (pelvis >= 0 && NameSide(k->norm[pelvis])) pelvis = -1;      // "LeftHip" is a thigh
    if (pelvis < 0)                                                 // the root bone with the most below it
        for (int b = 0; b < k->nb; b++) if (k->s->bones[b].parent < 0 && (pelvis < 0 || k->desc[b] > k->desc[pelvis])) pelvis = b;
    if (pelvis < 0) return;
    bone[RP_PELVIS] = pelvis;
    if (head >= 0 && IsAncestorBone(k, pelvis, head))
    {
        bone[RP_HEAD] = head;
        // The spine part: the bone below the head's chain that hangs from the pelvis
        int b = head, below = -1;
        for (int d = 0; d < k->nb && k->s->bones[b].parent >= 0 && k->s->bones[b].parent != pelvis; d++) { below = k->s->bones[b].parent; b = below; }
        if (below >= 0) bone[RP_SPINE] = below;
    }
    for (int s = 0; s < 2; s++)
    {
        int side = s == 0 ? 1 : -1, o = s == 0 ? 0 : 3;
        int arm = FindBone(k, armKeys, armSkip, side);
        if (arm >= 0 && IsAncestorBone(k, pelvis, arm))
        {
            bone[RP_UARM_L + o] = arm;
            int fore = MainChild(k, arm);
            if (fore >= 0 && !Helper(k->norm[fore]))
            {
                bone[RP_FARM_L + o] = fore;
                int hand = MainChild(k, fore);
                if (hand >= 0 && !Helper(k->norm[hand]) && Has(k->norm[hand], "hand")) bone[RP_HAND_L + o] = hand;
            }
        }
        int leg = FindBone(k, legKeys, legSkip, side);
        if (leg >= 0 && IsAncestorBone(k, pelvis, leg) && leg != arm)
        {
            bone[RP_THIGH_L + o] = leg;
            int shin = MainChild(k, leg);
            if (shin >= 0 && !Helper(k->norm[shin]))
            {
                bone[RP_SHIN_L + o] = shin;
                int foot = MainChild(k, shin);
                if (foot >= 0 && !Helper(k->norm[foot]) && (Has(k->norm[foot], "foot") || Has(k->norm[foot], "ankle"))) bone[RP_FOOT_L + o] = foot;
            }
        }
    }
}

bool Skel_Legs(int id, const char *legL, const char *legR, const char *hips, int *pelvis, int thigh[2], int shin[2], int foot[2])
{
    Skel k;
    *pelvis = -1;
    for (int s = 0; s < 2; s++) thigh[s] = shin[s] = foot[s] = -1;
    if (!SkelOpen(&k, id)) return false;
    const ModelRes *r = Anim_Model(id);
    int bone[RP_COUNT];
    Classify(&k, bone);
    bool ok = true;
    for (int s = 0; s < 2; s++)
    {
        const char *name = s == 0 ? legL : legR;
        int t = name && name[0] ? Anim_BoneIndex(r, name) : bone[RP_THIGH_L + 3*s];
        int sh = t >= 0 ? MainChild(&k, t) : -1;
        if (sh >= 0 && Helper(k.norm[sh])) sh = -1;
        int f = sh >= 0 ? MainChild(&k, sh) : -1;
        if (f >= 0 && Helper(k.norm[f])) f = -1;
        thigh[s] = t; shin[s] = sh; foot[s] = f;
        if (t < 0 || sh < 0) ok = false;
    }
    if (ok && (thigh[0] == thigh[1] || IsAncestorBone(&k, thigh[0], thigh[1]) || IsAncestorBone(&k, thigh[1], thigh[0]))) ok = false;
    int p = hips && hips[0] ? Anim_BoneIndex(r, hips) : bone[RP_PELVIS];
    if (ok && p >= 0 && IsAncestorBone(&k, p, thigh[0]) && IsAncestorBone(&k, p, thigh[1])) *pelvis = p;
    SkelClose(&k);
    return ok;
}

// Up (pelvis to head), the character's left and forward, in the node's space
static void Basis(const Skel *k, const int bone[RP_COUNT], Vector3 *up, Vector3 *left, Vector3 *fwd)
{
    *up = (Vector3){ 0, 1, 0 };
    if (bone[RP_PELVIS] >= 0 && bone[RP_HEAD] >= 0)
    {
        Vector3 d = Vector3Subtract(k->head[bone[RP_HEAD]], k->head[bone[RP_PELVIS]]);
        if (Vector3Length(d) > 1e-4f) *up = Vector3Normalize(d);
    }
    Vector3 l = { 0 };
    if (bone[RP_UARM_L] >= 0 && bone[RP_UARM_R] >= 0) l = Vector3Add(l, Vector3Subtract(k->head[bone[RP_UARM_L]], k->head[bone[RP_UARM_R]]));
    if (bone[RP_THIGH_L] >= 0 && bone[RP_THIGH_R] >= 0) l = Vector3Add(l, Vector3Subtract(k->head[bone[RP_THIGH_L]], k->head[bone[RP_THIGH_R]]));
    l = Vector3Subtract(l, Vector3Scale(*up, Vector3DotProduct(l, *up)));
    *left = Vector3Length(l) > 1e-4f ? Vector3Normalize(l) : (Vector3){ 1, 0, 0 };
    *fwd = Vector3Normalize(Vector3CrossProduct(*left, *up));
}

// The part's frame in the node's space: origin at the bone, Y along it to tip, X the hinge axis
// (so a positive angle bends the tip toward bendDir) or across the body
static Matrix PartFrame(Vector3 head, Vector3 tip, Vector3 fallbackY, Vector3 fwd, Vector3 left, Vector3 bendDir, bool hinge)
{
    Vector3 y = Vector3Subtract(tip, head);
    y = Vector3Length(y) > 1e-4f ? Vector3Normalize(y) : fallbackY;
    Vector3 x = hinge ? Vector3CrossProduct(y, bendDir) : Vector3CrossProduct(y, fwd);
    if (Vector3Length(x) < 0.1f) x = Vector3CrossProduct(y, hinge ? left : Vector3CrossProduct(fwd, left));
    if (Vector3Length(x) < 0.1f) x = Vector3CrossProduct(y, left);
    x = Vector3Normalize(x);
    Vector3 z = Vector3Normalize(Vector3CrossProduct(x, y));
    return Frame(x, y, z, head);
}

// A new part node under the model node, placed at frame (in the node's space) on bone b
static int NewPart(int model, int b, const char *name, Matrix frame)
{
    int id = Scene_Create(CLS_NODE3D, model);
    Object *o = Scene_Get(id);
    if (!o) return -1;
    snprintf(o->name, OBJ_NAME, "Ragdoll %s", name);
    const ModelRes *r = Anim_Model(model);
    RagdollBoneData *bd = (RagdollBoneData *)Obj_AddComp(o, COMP_RAGDOLL_BONE);
    if (bd) snprintf(bd->bone, OBJ_NAME, "%s", r->skin->bones[b].name);
    Matrix bind;
    Anim_BindLocal(model, b, &bind);
    SetLocal(o, MatrixMultiply(frame, MatrixInvert(bind)));
    return id;
}

static void SetupBody(int id, float mass, int kind, float len)
{
    Object *o = Scene_Get(id);
    RigidBodyData *rb = (RigidBodyData *)Obj_AddComp(o, COMP_RIGIDBODY);
    if (rb) { rb->type = BODY_KINEMATIC; rb->mass = fmaxf(mass, 0.05f); rb->linearDamping = 0.05f; rb->angularDamping = 0.6f; }
    ColliderData *cd = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
    if (!cd) return;
    float r = fmaxf(len*0.18f, 0.02f);
    cd->kind = kind;
    cd->center = (Vector3){ 0, len*0.5f, 0 };
    cd->size = kind == COLLIDER_BOX ? (Vector3){ 2.5f*r, len, 1.5f*r } : (Vector3){ 2*r, fmaxf(len, 2*r), 2*r };
}

static void SetupJoint(int id, const char *parentName, int type, float lo, float hi, float twist, float friction)
{
    JointData *jd = (JointData *)Obj_AddComp(Scene_Get(id), COMP_JOINT);
    if (!jd) return;
    jd->type = type;
    snprintf(jd->connectTo, OBJ_NAME, "%s", parentName);
    jd->anchor = (Vector3){ 0 };
    jd->axis = type == JOINT_HINGE ? 0 : 1;
    jd->collide = false;
    jd->useLimit = true;
    jd->limitMin = type == JOINT_HINGE ? lo : 0;
    jd->limitMax = hi;
    jd->useTwist = type == JOINT_BALL && twist > 0;
    jd->twistMin = -twist; jd->twistMax = twist;
    jd->useMotor = friction > 0;            // a motor held at speed 0 is the joint's friction
    jd->motorSpeed = 0;
    jd->motorStrength = friction;
    jd->useSpring = false;
}

void Ragdoll_Clear(int id)
{
    int parts[256];
    int n = Ragdoll_Parts(id, parts, 256);
    for (int i = 0; i < n; i++)
    {
        for (int k = 0; k < Scene_Capacity(); k++) if (Scene_Get(k) && Scene_IsAncestor(parts[i], k)) Scene_Get(k)->alive = false;
        Scene_Get(parts[i])->alive = false;
    }
}

int Ragdoll_Build(int id)
{
    Object *m = Scene_Get(id);
    Skel k;
    if (!m || !SkelOpen(&k, id)) return 0;
    RagdollData *rd = (RagdollData *)Obj_AddComp(m, COMP_RAGDOLL);
    if (!ANIMATOR_DATA(m)) Obj_AddComp(m, COMP_ANIMATOR);
    float total = rd ? rd->mass : 70, friction = rd ? rd->friction : 2;
    Ragdoll_Clear(id);
    int bone[RP_COUNT];
    Classify(&k, bone);
    Vector3 up, left, fwd;
    Basis(&k, bone, &up, &left, &fwd);
    float share = 0;
    for (int i = 0; i < RP_COUNT; i++) if (bone[i] >= 0) share += specs[i].mass;
    int part[RP_COUNT], made = 0;
    for (int i = 0; i < RP_COUNT; i++)
    {
        part[i] = -1;
        int b = bone[i];
        if (b < 0) continue;
        // Where the part reaches: the next part's bone, else the farthest bone below it, else a guess
        int next = i == RP_PELVIS ? (bone[RP_SPINE] >= 0 ? bone[RP_SPINE] : bone[RP_HEAD])
                 : i == RP_SPINE ? bone[RP_HEAD]
                 : (i == RP_UARM_L || i == RP_FARM_L || i == RP_UARM_R || i == RP_FARM_R || i == RP_THIGH_L || i == RP_SHIN_L || i == RP_THIGH_R || i == RP_SHIN_R) ? bone[i + 1] : -1;
        if (next < 0) next = Farthest(&k, b);
        Vector3 head = k.head[b], tip;
        int above = k.s->bones[b].parent;
        Vector3 dirAbove = above >= 0 && Vector3Distance(k.head[b], k.head[above]) > 1e-4f ? Vector3Normalize(Vector3Subtract(k.head[b], k.head[above])) : up;
        if (next >= 0 && Vector3Distance(k.head[next], head) > 1e-3f) tip = k.head[next];
        else
        {
            float len = above >= 0 ? Vector3Distance(k.head[b], k.head[above]) : 0.2f;
            if (len < 1e-3f) len = 0.2f;
            Vector3 dir = i == RP_HEAD ? up : (i == RP_FOOT_L || i == RP_FOOT_R) ? fwd : dirAbove;
            tip = Vector3Add(head, Vector3Scale(dir, len*(i == RP_HEAD ? 1.0f : 0.5f)));
        }
        if (i == RP_PELVIS) tip = Vector3Add(head, Vector3Scale(up, fmaxf(Vector3Distance(tip, head), 0.05f)));
        const PartSpec *sp = &specs[i];
        Vector3 bendDir = Vector3Scale(fwd, (float)sp->bend);
        Matrix frame = PartFrame(head, tip, dirAbove, fwd, left, bendDir, sp->joint == JOINT_HINGE);
        int id2 = NewPart(id, b, sp->name, frame);
        if (id2 < 0) continue;
        part[i] = id2;
        SetupBody(id2, total*sp->mass/(share > 0 ? share : 1), sp->box ? COLLIDER_BOX : COLLIDER_CAPSULE, Vector3Distance(head, tip));
        made++;
    }
    // Joints: each part to the part of the nearest bone above it
    for (int i = 0; i < RP_COUNT; i++)
    {
        if (part[i] < 0 || i == RP_PELVIS) continue;
        int above = -1;
        for (int p = k.s->bones[bone[i]].parent, d = 0; p >= 0 && above < 0 && d < k.nb; p = k.s->bones[p].parent, d++)
            for (int j = 0; j < RP_COUNT; j++) if (part[j] >= 0 && bone[j] == p) above = j;
        if (above < 0) continue;
        const PartSpec *sp = &specs[i];
        SetupJoint(part[i], Scene_Get(part[above])->name, sp->joint, sp->lo, sp->hi, sp->twist, friction);
    }
    for (int i = 0; i < RP_COUNT; i++) if (part[i] >= 0) Ragdoll_FitPart(part[i]);
    SkelClose(&k);
    return made;
}

// ----------------------------------------------------------------------------
// Tuning: fitting shapes to the mesh
// ----------------------------------------------------------------------------
static int CmpFloat(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
static float Percentile(float *v, int n, float p) { qsort(v, n, sizeof(float), CmpFloat); int i = (int)(p*(n - 1) + 0.5f); return v[i < 0 ? 0 : i >= n ? n - 1 : i]; }

// The part a bone moves with: its own or the nearest above it that is a part (-1: none)
static int OwnerPart(const ModelSkin *s, int b, const int *partBone, const int *partId, int n)
{
    for (int d = 0; b >= 0 && b < s->boneCount && d <= s->boneCount; b = s->bones[b].parent, d++)
        for (int i = 0; i < n; i++) if (partBone[i] == b) return partId[i];
    return -1;
}

bool Ragdoll_FitPart(int part)
{
    Object *o = Scene_Get(part);
    ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
    int self = PartBone(part);
    const ModelRes *r = o ? Anim_Model(o->parent) : NULL;
    Matrix bind;
    if (!cd || self < 0 || !r || !Anim_BindLocal(o->parent, self, &bind)) return false;
    const ModelSkin *s = r->skin;
    int ids[MAX_PARTS], bones[MAX_PARTS];
    int n = Ragdoll_Parts(o->parent, ids, MAX_PARTS);
    for (int i = 0; i < n; i++) bones[i] = PartBone(ids[i]);
    unsigned char *mine = calloc(s->boneCount > 0 ? s->boneCount : 1, 1);
    int count = r->mesh.count;
    float *xs = malloc(sizeof(float)*(count > 0 ? count : 1)), *ys = malloc(sizeof(float)*(count > 0 ? count : 1)), *zs = malloc(sizeof(float)*(count > 0 ? count : 1));
    float *rs = malloc(sizeof(float)*(count > 0 ? count : 1));
    if (!mine || !xs || !ys || !zs || !rs) { free(mine); free(xs); free(ys); free(zs); free(rs); return false; }
    for (int b = 0; b < s->boneCount; b++) mine[b] = OwnerPart(s, b, bones, ids, n) == part;
    // The part's frame at rest in the node's space; each vertex of its bones in that frame
    Matrix inv = MatrixInvert(MatrixMultiply(LocalMatrix(o), bind));
    int m = 0;
    for (int v = 0; v < count; v++)
    {
        const float *w = &s->weights[v*4];
        const unsigned char *j = &s->joints[v*4];
        int best = -1; float bw = 0;
        for (int q = 0; q < 4; q++) if (w[q] > bw && j[q] < s->boneCount) { bw = w[q]; best = j[q]; }
        if (best < 0 || !mine[best]) continue;
        Vector3 p = Vector3Transform(Vector3Transform((Vector3){ s->srcPos[v*3], s->srcPos[v*3 + 1], s->srcPos[v*3 + 2] }, s->xf), inv);
        xs[m] = p.x; ys[m] = p.y; zs[m] = p.z; m++;
    }
    bool ok = m >= 4;
    if (ok)
    {
        float cx = 0, cz = 0;
        for (int i = 0; i < m; i++) { cx += xs[i]; cz += zs[i]; }
        cx /= m; cz /= m;
        for (int i = 0; i < m; i++) rs[i] = sqrtf((xs[i] - cx)*(xs[i] - cx) + (zs[i] - cz)*(zs[i] - cz));
        float radius = fmaxf(Percentile(rs, m, 0.8f), 0.01f);
        float y0 = Percentile(ys, m, 0.02f), y1 = Percentile(ys, m, 0.98f);
        float x0 = Percentile(xs, m, 0.02f), x1 = Percentile(xs, m, 0.98f), z0 = Percentile(zs, m, 0.02f), z1 = Percentile(zs, m, 0.98f);
        if (cd->kind == COLLIDER_BOX)
        {
            cd->center = (Vector3){ (x0 + x1)*0.5f, (y0 + y1)*0.5f, (z0 + z1)*0.5f };
            cd->size = (Vector3){ fmaxf(x1 - x0, 0.02f), fmaxf(y1 - y0, 0.02f), fmaxf(z1 - z0, 0.02f) };
        }
        else if (cd->kind == COLLIDER_SPHERE)
        {
            float cy = (y0 + y1)*0.5f, d = fmaxf(fmaxf(x1 - x0, y1 - y0), z1 - z0);
            cd->center = (Vector3){ cx, cy, cz };
            cd->size = (Vector3){ d, d, d };
        }
        else
        {
            cd->center = (Vector3){ cx, (y0 + y1)*0.5f, cz };
            cd->size = (Vector3){ 2*radius, fmaxf(y1 - y0, 2*radius), 2*radius };
        }
    }
    free(mine); free(xs); free(ys); free(zs); free(rs);
    return ok;
}

// ----------------------------------------------------------------------------
// Tuning: overlapping parts
// ----------------------------------------------------------------------------
typedef struct Cap { Vector3 a, b; float r; } Cap;      // a capsule in the node's space (a box: the capsule inside it)

static bool PartCap(int part, Cap *c)
{
    const Object *o = Scene_Get(part);
    const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
    int bone = PartBone(part);
    Matrix bind;
    if (!cd || !cd->enabled || bone < 0 || !Anim_BindLocal(o->parent, bone, &bind)) return false;
    Matrix f = MatrixMultiply(LocalMatrix(o), bind);
    Vector3 axis = { 0, 1, 0 };
    float half = 0, r;
    if (cd->kind == COLLIDER_SPHERE) r = cd->size.x*0.5f;
    else if (cd->kind == COLLIDER_BOX)
    {
        float h[3] = { cd->size.x*0.5f, cd->size.y*0.5f, cd->size.z*0.5f };
        int big = h[0] >= h[1] && h[0] >= h[2] ? 0 : h[1] >= h[2] ? 1 : 2;
        r = fminf(h[(big + 1) % 3], h[(big + 2) % 3]);
        half = fmaxf(h[big] - r, 0);
        axis = (Vector3){ big == 0, big == 1, big == 2 };
    }
    else { r = cd->size.x*0.5f; half = fmaxf(cd->size.y*0.5f - r, 0); }
    c->a = Vector3Transform(Vector3Subtract(cd->center, Vector3Scale(axis, half)), f);
    c->b = Vector3Transform(Vector3Add(cd->center, Vector3Scale(axis, half)), f);
    c->r = r;
    return true;
}

// The distance between segments p1-q1 and p2-q2
static float SegDist(Vector3 p1, Vector3 q1, Vector3 p2, Vector3 q2)
{
    Vector3 d1 = Vector3Subtract(q1, p1), d2 = Vector3Subtract(q2, p2), r = Vector3Subtract(p1, p2);
    float a = Vector3DotProduct(d1, d1), e = Vector3DotProduct(d2, d2), f = Vector3DotProduct(d2, r), s, t;
    if (a <= 1e-9f && e <= 1e-9f) return Vector3Length(r);
    if (a <= 1e-9f) { s = 0; t = Clamp(f/e, 0, 1); }
    else
    {
        float c = Vector3DotProduct(d1, r);
        if (e <= 1e-9f) { t = 0; s = Clamp(-c/a, 0, 1); }
        else
        {
            float b = Vector3DotProduct(d1, d2), den = a*e - b*b;
            s = den > 1e-9f ? Clamp((b*f - c*e)/den, 0, 1) : 0;
            t = (b*s + f)/e;
            if (t < 0) { t = 0; s = Clamp(-c/a, 0, 1); }
            else if (t > 1) { t = 1; s = Clamp((b - c)/a, 0, 1); }
        }
    }
    return Vector3Distance(Vector3Add(p1, Vector3Scale(d1, s)), Vector3Add(p2, Vector3Scale(d2, t)));
}

// Parts joined by a joint (they never collide)
static bool Joined(int a, int b)
{
    const JointData *ja = JOINT_DATA(Scene_Get(a)), *jb = JOINT_DATA(Scene_Get(b));
    return (ja && strcmp(ja->connectTo, Scene_Get(b)->name) == 0) || (jb && strcmp(jb->connectTo, Scene_Get(a)->name) == 0);
}

// How deep two parts overlap at rest (0: apart, or joined)
static float Depth(int a, int b)
{
    Cap x, y;
    if (Joined(a, b) || !PartCap(a, &x) || !PartCap(b, &y)) return 0;
    float d = x.r + y.r - SegDist(x.a, x.b, y.a, y.b);
    return d > 0.002f ? d : 0;
}

int Ragdoll_Overlaps(int id, int *pairs, int maxPairs)
{
    int parts[MAX_PARTS];
    int n = Ragdoll_Parts(id, parts, MAX_PARTS), count = 0;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (Depth(parts[i], parts[j]) > 0)
            {
                if (pairs && count < maxPairs) { pairs[count*2] = parts[i]; pairs[count*2 + 1] = parts[j]; }
                count++;
            }
    return count;
}

// Makes the part's shape thinner by d
static void Shrink(int part, float d)
{
    ColliderData *cd = COLLIDER_DATA(Scene_Get(part));
    if (cd->kind == COLLIDER_BOX)
    {
        float *h[3] = { &cd->size.x, &cd->size.y, &cd->size.z };
        int big = cd->size.x >= cd->size.y && cd->size.x >= cd->size.z ? 0 : cd->size.y >= cd->size.z ? 1 : 2;
        for (int i = 0; i < 3; i++) if (i != big) *h[i] = fmaxf(*h[i] - 2*d, 0.02f);
    }
    else
    {
        cd->size.x = fmaxf(cd->size.x - 2*d, 0.02f);
        cd->size.z = cd->size.x;
    }
}

int Ragdoll_FixOverlaps(int id)
{
    int parts[MAX_PARTS], pairs[256];
    int n = Ragdoll_Parts(id, parts, MAX_PARTS), fixed = Ragdoll_Overlaps(id, pairs, 128);
    for (int pass = 0; pass < 8; pass++)
    {
        bool any = false;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
            {
                float d = Depth(parts[i], parts[j]);
                if (d <= 0) continue;
                any = true;
                // The thinner part gives way first (a forearm, not the chest); boxes keep their width when they can
                const ColliderData *a = COLLIDER_DATA(Scene_Get(parts[i])), *b = COLLIDER_DATA(Scene_Get(parts[j]));
                bool aBox = a->kind == COLLIDER_BOX, bBox = b->kind == COLLIDER_BOX;
                if (aBox != bBox) Shrink(aBox ? parts[j] : parts[i], d + 0.005f);
                else { Shrink(parts[i], d*0.5f + 0.003f); Shrink(parts[j], d*0.5f + 0.003f); }
            }
        if (!any) break;
    }
    return fixed;
}

// ----------------------------------------------------------------------------
// Tuning: mirroring a part to the other side, adding parts
// ----------------------------------------------------------------------------
// name with its side swapped (Left/Right, _L/_R, .l/.r, L_/R_ ...) into out; false if it has no side
static bool SwapSide(const char *name, char *out, int size)
{
    static const char *const pairs[][2] = { { "Left", "Right" }, { "left", "right" }, { "LEFT", "RIGHT" } };
    for (int i = 0; i < 3; i++)
        for (int w = 0; w < 2; w++)
        {
            const char *f = strstr(name, pairs[i][w]);
            if (!f) continue;
            snprintf(out, size, "%.*s%s%s", (int)(f - name), name, pairs[i][!w], f + strlen(pairs[i][w]));
            return true;
        }
    size_t n = strlen(name);
    snprintf(out, size, "%s", name);
    if ((int)n >= size) return false;
    static const char sides[2][2] = { { 'l', 'r' }, { 'L', 'R' } };
    for (int c = 0; c < 2; c++)
        for (int w = 0; w < 2; w++)
        {
            char from = sides[c][w], to = sides[c][!w];
            if (n >= 2 && name[n - 1] == from && IsSep(name[n - 2])) { out[n - 1] = to; return true; }
            if (n >= 2 && name[0] == from && IsSep(name[1])) { out[0] = to; return true; }
            for (size_t i = 1; i + 1 < n; i++) if (name[i] == from && IsSep(name[i - 1]) && IsSep(name[i + 1])) { out[i] = to; return true; }
        }
    return false;
}

// Rotations around a node axis other than X change direction in the mirror (see Ragdoll_Mirror)
static void MirrorRange(float *lo, float *hi) { float a = -*hi, b = -*lo; *lo = a; *hi = b; }

int Ragdoll_Mirror(int part)
{
    Object *o = Scene_Get(part);
    const RagdollBoneData *bd = PartData(part);
    if (!o || !bd) return -1;
    int model = o->parent;
    const ModelRes *r = Anim_Model(model);
    char other[OBJ_NAME];
    int src = PartBone(part);
    if (!r || src < 0 || !SwapSide(bd->bone, other, OBJ_NAME)) return -1;
    int dst = Anim_BoneIndex(r, other);
    if (dst < 0 || dst == src) return -1;
    int target = Ragdoll_PartFor(model, other);
    if (target < 0)
    {
        target = Scene_Create(CLS_NODE3D, model);
        o = Scene_Get(part);                // Scene_Create may move the scene's nodes
        if (!Scene_Get(target)) return -1;
        Object copy;
        Obj_Init(&copy, CLS_NODE3D);
        Obj_CopyInto(&copy, o);
        copy.id = target; copy.parent = model; copy.order = o->order + 0.5f; copy.alive = true;
        copy.prefab[0] = 0; copy.prefabPart = false;
        char nm[OBJ_NAME];
        if (SwapSide(o->name, nm, OBJ_NAME)) snprintf(copy.name, OBJ_NAME, "%s", nm); else snprintf(copy.name, OBJ_NAME, "Ragdoll %.*s", OBJ_NAME - 9, other);
        Scene_SetSlot(target, &copy);
        Obj_Release(&copy);
        RagdollBoneData *tb = RAGDOLL_BONE_DATA(Scene_Get(target));
        snprintf(tb->bone, OBJ_NAME, "%s", other);
        o = Scene_Get(part);
    }
    Object *t = Scene_Get(target);
    // The mirror: the plane halfway between the two bones, across the line joining them
    Matrix bs, bd2;
    Anim_BindLocal(model, src, &bs);
    Anim_BindLocal(model, dst, &bd2);
    Vector3 nrm = Vector3Subtract(Origin(bs), Origin(bd2));
    if (Vector3Length(nrm) < 1e-5f) return -1;
    nrm = Vector3Normalize(nrm);
    Vector3 mid = Vector3Scale(Vector3Add(Origin(bs), Origin(bd2)), 0.5f);
    Matrix fl = MatrixMultiply(LocalMatrix(o), bs);
    Matrix f = Orthonormal(fl);
    Vector3 p = Origin(fl);
    #define REFL(v) Vector3Subtract((v), Vector3Scale(nrm, 2*Vector3DotProduct((v), nrm)))
    Vector3 x = Vector3Negate(REFL(AxisOf(f, 0))), y = REFL(AxisOf(f, 1)), z = REFL(AxisOf(f, 2));
    Vector3 mp = Vector3Add(mid, REFL(Vector3Subtract(p, mid)));
    #undef REFL
    t->scale = o->scale;
    SetLocal(t, MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), Frame(x, y, z, mp)), MatrixInvert(bd2)));
    // The shape, body and joint: in the mirrored frame a point (x, y, z) is at (-x, y, z)
    const ColliderData *sc = COLLIDER_DATA(o);
    if (sc)
    {
        ColliderData *tc = (ColliderData *)Obj_AddComp(t, COMP_COLLIDER);
        if (tc) { *tc = *sc; tc->center.x = -tc->center.x; }
    }
    const RigidBodyData *sb = RIGIDBODY_DATA(o);
    if (sb) { RigidBodyData *tb = (RigidBodyData *)Obj_AddComp(t, COMP_RIGIDBODY); if (tb) *tb = *sb; }
    const JointData *sj = JOINT_DATA(o);
    if (sj)
    {
        JointData *tj = (JointData *)Obj_AddComp(t, COMP_JOINT);
        if (tj)
        {
            *tj = *sj;
            tj->anchor.x = -tj->anchor.x;
            if (sj->axis != 0 && sj->type == JOINT_HINGE)
            {
                MirrorRange(&tj->limitMin, &tj->limitMax);
                tj->springTarget = -tj->springTarget;
                tj->motorSpeed = -tj->motorSpeed;
            }
            if (sj->axis != 0 && sj->type == JOINT_BALL) MirrorRange(&tj->twistMin, &tj->twistMax);
            char nm[OBJ_NAME];
            if (SwapSide(sj->connectTo, nm, OBJ_NAME))
            {
                // Connect to the mirrored part above when there is one (Forearm R to UpperArm R)
                int kids[256];
                int k = Scene_Children(model, kids, 256);
                for (int i = 0; i < k; i++) if (strcmp(Scene_Get(kids[i])->name, nm) == 0) { snprintf(tj->connectTo, OBJ_NAME, "%s", nm); break; }
            }
        }
    }
    return target;
}

int Ragdoll_AddChildPart(int part)
{
    const Object *o = Scene_Get(part);
    int self = PartBone(part);
    Skel k;
    if (!o || self < 0 || !SkelOpen(&k, o->parent)) return -1;
    int model = o->parent;
    int b = MainChild(&k, self);
    if (b < 0 || Ragdoll_PartFor(model, k.s->bones[b].name) >= 0) { SkelClose(&k); return -1; }
    int bone[RP_COUNT];
    Classify(&k, bone);
    Vector3 up, left, fwd;
    Basis(&k, bone, &up, &left, &fwd);
    int next = MainChild(&k, b);
    if (next < 0) next = Farthest(&k, b);
    Vector3 dir = Vector3Distance(k.head[b], k.head[self]) > 1e-4f ? Vector3Normalize(Vector3Subtract(k.head[b], k.head[self])) : up;
    float len = fmaxf(Vector3Distance(k.head[b], k.head[self])*0.5f, 0.03f);
    Vector3 tip = next >= 0 && Vector3Distance(k.head[next], k.head[b]) > 1e-3f ? k.head[next] : Vector3Add(k.head[b], Vector3Scale(dir, len));
    Matrix frame = PartFrame(k.head[b], tip, dir, fwd, left, fwd, false);
    char name[OBJ_NAME];
    snprintf(name, sizeof(name), "%s", k.s->bones[b].name);
    int id = NewPart(model, b, name, frame);
    if (id >= 0)
    {
        const RigidBodyData *rb = RIGIDBODY_DATA(Scene_Get(part));
        const RagdollData *rd = RAGDOLL_DATA(Scene_Get(model));
        SetupBody(id, rb ? rb->mass*0.4f : 1, COLLIDER_CAPSULE, Vector3Distance(k.head[b], tip));
        SetupJoint(id, Scene_Get(part)->name, JOINT_BALL, 0, 45, 30, rd ? rd->friction : 2);
        Ragdoll_FitPart(id);
    }
    SkelClose(&k);
    return id;
}

// ----------------------------------------------------------------------------
// Lua: the "ragdoll" table
// ----------------------------------------------------------------------------
static int LEnable(lua_State *S) { lua_pushboolean(S, Ragdoll_Enable(Script_ToNode(S, 1))); return 1; }
static int LDisable(lua_State *S) { Ragdoll_Disable(Script_ToNode(S, 1), (float)luaL_optnumber(S, 2, -1)); return 0; }
static int LIsLimp(lua_State *S) { lua_pushboolean(S, Ragdoll_IsLimp(Script_ToNode(S, 1))); return 1; }
static int LPart(lua_State *S)              // ragdoll.part(node, bone)
{
    Script_PushNode(S, Ragdoll_PartFor(Script_ToNode(S, 1), luaL_checkstring(S, 2)));
    return 1;
}
static int LParts(lua_State *S)
{
    int parts[MAX_PARTS];
    int n = Ragdoll_Parts(Script_ToNode(S, 1), parts, MAX_PARTS);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushNode(S, parts[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}
static int LHit(lua_State *S)               // ragdoll.hit(node, point, impulse): limp, and the nearest part is pushed at point
{
    int id = Script_ToNode(S, 1);
    Vector3 p = Script_ToVec3(S, 2), j = Script_ToVec3(S, 3);
    if (!Ragdoll_Enable(id)) { lua_pushnil(S); return 1; }
    int parts[MAX_PARTS], best = -1;
    int n = Ragdoll_Parts(id, parts, MAX_PARTS);
    float bestD = 1e30f;
    for (int i = 0; i < n; i++)
    {
        if (!Physics_HasBody(parts[i])) continue;
        BoundingBox b = Physics_Bounds(parts[i]);
        Vector3 c = { Clamp(p.x, b.min.x, b.max.x), Clamp(p.y, b.min.y, b.max.y), Clamp(p.z, b.min.z, b.max.z) };
        float d = Vector3Distance(c, p);
        if (d < bestD) { bestD = d; best = parts[i]; }
    }
    if (best >= 0) Physics_ApplyImpulse(best, j, &p);
    Script_PushNode(S, best);
    return 1;
}

void Ragdoll_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = {
        { "enable", LEnable }, { "disable", LDisable }, { "is_limp", LIsLimp }, { "part", LPart }, { "parts", LParts }, { "hit", LHit },
        { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "ragdoll");
}
