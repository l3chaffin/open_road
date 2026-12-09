// Skeletal animation: the Animator component (plays a skinned model's clips and draws it skinned
// on the CPU), the BoneAttach component (a node that follows a bone of its parent's model) and
// the "anim" Lua table.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

// ----------------------------------------------------------------------------
// Playback state, one per animated node (not saved, not part of the component data)
// ----------------------------------------------------------------------------
typedef struct SkinPart { int mat; Mesh mesh; int *src; } SkinPart;   // src: the rest-mesh vertex of each vertex

// A layer over the base clip (anim.play_layer)
typedef struct AnimLayer {
    int clip;                   // -1: off
    float time, speed;
    bool loop, playing, fresh;  // fresh: events at the clip's first moment still fire
    float weight, target, rate; // the weight moves to target at rate per second
    unsigned char *mask;        // per bone: 1 if the layer drives it
} AnimLayer;

typedef struct AnimState {
    int id;                     // the node
    int gen;                    // Scene_Generation it was made in
    const ModelRes *res;        // the model it was made for, at this version
    int resVersion;
    int clip;                   // index into res->skin->clips, -1: none (rest pose)
    char clipName[ANIM_NAME];   // its name (to find it again after the file is reloaded)
    char startClip[OBJ_NAME];   // the Animator's clip property when last seen
    float time;
    bool playing, loop;
    int prevClip;               // crossfading from this clip (-1: no fade)
    float prevTime, fadeLeft, fadeTotal;
    bool prevLoop;
    bool poseDirty, meshDirty;
    Matrix *pose;               // boneCount: each bone in model space
    Matrix *skinMat;            // boneCount: invBind*pose*xf
    SkinPart *parts;            // skinned copy of res->mesh, one dynamic mesh per material; NULL until drawn
    int partCount;
    float *skP, *skN, *skT;     // the skinned rest-mesh vertices (positions, normals, tangents xyz) the parts copy
    bool fresh;                 // the clip just started: events at its first moment fire
    AnimLayer layers[ANIM_LAYERS];
    int *order;                 // bone indices, parents before children
    Transform *work;            // 3*boneCount: model-space pose, local pose, a layer's model-space pose
    int root;                   // the root bone (root motion), -1: none
    Vector3 rootDelta;          // world space, the last update's root motion
    Transform *drv;             // boneCount: the driven pose (a ragdoll), model space; NULL until set
    unsigned char *drvMask;     // per bone: 1 if driven
    float drvWeight;            // 0: the animation alone, 1: the driven bones alone
    AnimFootIK *ik;             // foot IK over the pose (foot_ik.c), NULL: none
    Transform *base;            // boneCount: the model-space pose before foot IK (with ik)
} AnimState;

static AnimState *states[MAX_OBJECTS];
static int stateMax = 0;        // states[] above this are NULL
static int stateCount = 0;
static bool session = false;
static int restPreview = -1;    // outside a session, this node shows its rest pose (the ragdoll editor)

static void FreeState(int id)
{
    AnimState *st = states[id];
    if (!st) return;
    for (int k = 0; k < st->partCount; k++) { UnloadMesh(st->parts[k].mesh); free(st->parts[k].src); }
    free(st->parts); free(st->skP); free(st->skN); free(st->skT);
    free(st->pose); free(st->skinMat);
    free(st->order); free(st->work);
    for (int l = 0; l < ANIM_LAYERS; l++) free(st->layers[l].mask);
    free(st->drv); free(st->drvMask);
    free(st->ik); free(st->base);
    free(st);
    states[id] = NULL;
    stateCount--;
}

int Anim_ClipIndex(const ModelRes *r, const char *name)
{
    if (!r || !r->skin || !name) return -1;
    for (int i = 0; i < r->skin->clipCount; i++) if (strcmp(r->skin->clips[i].name, name) == 0) return i;
    return -1;
}

int Anim_BoneIndex(const ModelRes *r, const char *name)
{
    if (!r || !r->skin || !name) return -1;
    for (int i = 0; i < r->skin->boneCount; i++) if (strcmp(r->skin->bones[i].name, name) == 0) return i;
    return -1;
}

static const ModelRes *SkinnedModel(const Object *o)
{
    const ModelData *md = o ? MODEL_DATA(o) : NULL;
    if (!md) return NULL;
    const ModelRes *r = Res_Model(md->path);
    return r->ok && r->skin ? r : NULL;
}

const ModelRes *Anim_Model(int id) { return SkinnedModel(Scene_Get(id)); }

// The clip an Animator starts with: its clip by name, else the first one
static int StartClip(const ModelRes *r, const AnimatorData *ad)
{
    int c = Anim_ClipIndex(r, ad->clip);
    return c >= 0 ? c : (r->skin->clipCount > 0 ? 0 : -1);
}

static float ClipLength(const ModelRes *r, int clip)
{
    return (r && r->skin && clip >= 0 && clip < r->skin->clipCount) ? r->skin->clips[clip].duration : 0;
}

static float WrapTime(float t, float len, bool loop)
{
    if (len <= 0) return 0;
    if (!loop) return Clamp(t, 0, len);
    t = fmodf(t, len);
    return t < 0 ? t + len : t;
}

// The bones in an order where each comes after its parent
static void BoneOrder(const ModelSkin *s, int *order)
{
    int nb = s->boneCount, n = 0;
    unsigned char *done = (unsigned char *)calloc(nb > 0 ? nb : 1, 1);
    if (!done) { for (int b = 0; b < nb; b++) order[b] = b; return; }
    for (int pass = 0; pass < nb && n < nb; pass++)
        for (int b = 0; b < nb; b++)
        {
            int p = s->bones[b].parent;
            if (!done[b] && (p < 0 || p >= nb || done[p])) { done[b] = 1; order[n++] = b; }
        }
    for (int b = 0; b < nb && n < nb; b++) if (!done[b]) order[n++] = b;     // a broken hierarchy
    free(done);
}

// The node's playback state, made (or remade after the model changed) as needed; NULL if the node
// has no Animator on a skinned model
static AnimState *State(int id)
{
    const Object *o = Scene_Get(id);
    const AnimatorData *ad = o ? ANIMATOR_DATA(o) : NULL;
    const ModelRes *r = ad ? SkinnedModel(o) : NULL;
    if (!r) { if (id >= 0 && id < MAX_OBJECTS) FreeState(id); return NULL; }
    AnimState *st = states[id];
    if (st && st->gen == Scene_Generation() && st->res == r && st->resVersion == r->version)
    {
        // Outside a session, a stopped Animator shows its clip property as it changes (the editor)
        if (strcmp(st->startClip, ad->clip) != 0)
        {
            snprintf(st->startClip, OBJ_NAME, "%s", ad->clip);
            if (!session && !st->playing && Anim_ClipIndex(r, ad->clip) >= 0)
            {
                st->clip = Anim_ClipIndex(r, ad->clip);
                snprintf(st->clipName, ANIM_NAME, "%s", r->skin->clips[st->clip].name);
                st->time = 0; st->prevClip = -1; st->fadeLeft = 0;
                st->poseDirty = true;
            }
        }
        return st;
    }
    // Made for another scene: start over. The same node's model changed (reloaded, another file):
    // keep playing the same clip by name.
    char keepClip[ANIM_NAME] = "";
    float keepTime = 0;
    bool keep = st && st->gen == Scene_Generation(), keepPlaying = false, keepLoop = ad->loop;
    if (keep && st->clip >= 0)
    {
        snprintf(keepClip, sizeof(keepClip), "%s", st->clipName);
        keepTime = st->time; keepPlaying = st->playing; keepLoop = st->loop;
    }
    FreeState(id);
    st = (AnimState *)calloc(1, sizeof(AnimState));
    if (!st) return NULL;
    int nb = r->skin->boneCount;
    st->pose = (Matrix *)calloc(nb, sizeof(Matrix));
    st->skinMat = (Matrix *)calloc(nb, sizeof(Matrix));
    st->order = (int *)calloc(nb > 0 ? nb : 1, sizeof(int));
    st->work = (Transform *)calloc(3*(nb > 0 ? nb : 1), sizeof(Transform));
    if (!st->pose || !st->skinMat || !st->order || !st->work) { free(st->pose); free(st->skinMat); free(st->order); free(st->work); free(st); return NULL; }
    BoneOrder(r->skin, st->order);
    st->root = -1;
    for (int b = 0; b < nb && st->root < 0; b++) if (r->skin->bones[b].parent < 0) st->root = b;
    for (int l = 0; l < ANIM_LAYERS; l++) st->layers[l].clip = -1;
    states[id] = st;
    st->id = id;
    stateCount++;
    if (id + 1 > stateMax) stateMax = id + 1;
    st->gen = Scene_Generation();
    st->res = r;
    st->resVersion = r->version;
    st->prevClip = -1;
    snprintf(st->startClip, OBJ_NAME, "%s", ad->clip);
    st->clip = keepClip[0] ? Anim_ClipIndex(r, keepClip) : -1;
    if (st->clip >= 0) { st->time = WrapTime(keepTime, ClipLength(r, st->clip), keepLoop); st->playing = keepPlaying; st->loop = keepLoop; }
    else { st->clip = StartClip(r, ad); st->loop = ad->loop; st->playing = session && ad->autoplay && st->clip >= 0; }
    if (st->clip >= 0) snprintf(st->clipName, ANIM_NAME, "%s", r->skin->clips[st->clip].name);
    st->fresh = st->playing;
    st->poseDirty = st->meshDirty = true;
    return st;
}

// ----------------------------------------------------------------------------
// Poses and skinning
// ----------------------------------------------------------------------------
static Transform SampleBone(const AnimClip *c, int nb, int b, float t)
{
    float f = Clamp(t*ANIM_FPS, 0, (float)(c->frameCount - 1));
    int f0 = (int)f, f1 = f0 + 1 < c->frameCount ? f0 + 1 : f0;
    float a = f - f0;
    const Transform *p0 = &c->poses[f0*nb + b], *p1 = &c->poses[f1*nb + b];
    return (Transform){ Vector3Lerp(p0->translation, p1->translation, a), QuaternionSlerp(p0->rotation, p1->rotation, a), Vector3Lerp(p0->scale, p1->scale, a) };
}

static Transform Mix(Transform a, Transform b, float w)
{
    return (Transform){ Vector3Lerp(a.translation, b.translation, w), QuaternionSlerp(a.rotation, b.rotation, w), Vector3Lerp(a.scale, b.scale, w) };
}
static float SafeDiv(float a, float b) { return fabsf(b) > 1e-8f ? a/b : a; }
// c (model space) relative to its parent p (model space), and back
static Transform ToLocal(Transform p, Transform c)
{
    Quaternion inv = QuaternionInvert(p.rotation);
    Vector3 t = Vector3RotateByQuaternion(Vector3Subtract(c.translation, p.translation), inv);
    return (Transform){ { SafeDiv(t.x, p.scale.x), SafeDiv(t.y, p.scale.y), SafeDiv(t.z, p.scale.z) }, QuaternionMultiply(inv, c.rotation),
                        { SafeDiv(c.scale.x, p.scale.x), SafeDiv(c.scale.y, p.scale.y), SafeDiv(c.scale.z, p.scale.z) } };
}
static Transform FromLocal(Transform p, Transform l)
{
    return (Transform){ Vector3Add(p.translation, Vector3RotateByQuaternion(Vector3Multiply(l.translation, p.scale), p.rotation)),
                        QuaternionMultiply(p.rotation, l.rotation), Vector3Multiply(p.scale, l.scale) };
}
static Transform Decompose(Matrix m)
{
    Transform t;
    MatrixDecompose(m, &t.translation, &t.rotation, &t.scale);
    return t;
}

static bool LayersOn(const AnimState *st)
{
    for (int l = 0; l < ANIM_LAYERS; l++) if (st->layers[l].clip >= 0 && st->layers[l].weight > 0 && st->layers[l].mask) return true;
    return false;
}

static int RootMode(int id)
{
    const Object *o = Scene_Get(id);
    const AnimatorData *ad = o ? ANIMATOR_DATA(o) : NULL;
    return ad ? ad->rootMotion % ROOT_MOTION_COUNT : ROOT_MOTION_OFF;
}

// ----------------------------------------------------------------------------
// Foot IK (the FootIK component, foot_ik.c, sets the targets)
// ----------------------------------------------------------------------------
static Vector3 Dir(Matrix m, Vector3 v) { return (Vector3){ m.m0*v.x + m.m4*v.y + m.m8*v.z, m.m1*v.x + m.m5*v.y + m.m9*v.z, m.m2*v.x + m.m6*v.y + m.m10*v.z }; }

static bool Below(const ModelSkin *s, int b, int root)
{
    for (int d = 0; b >= 0 && b < s->boneCount && d <= s->boneCount; b = s->bones[b].parent, d++) if (b == root) return true;
    return false;
}

// Turns bone root and everything below it by q about pivot (all in model space)
static void TurnBelow(const ModelSkin *s, Transform *model, int root, Vector3 pivot, Quaternion q)
{
    for (int b = 0; b < s->boneCount; b++)
    {
        if (!Below(s, b, root)) continue;
        model[b].translation = Vector3Add(pivot, Vector3RotateByQuaternion(Vector3Subtract(model[b].translation, pivot), q));
        model[b].rotation = QuaternionNormalize(QuaternionMultiply(q, model[b].rotation));
    }
}

// The leg's ankle: its foot bone, or its end point moving with the knee bone
static Vector3 LegEnd(const ModelSkin *s, const Transform *model, const AnimLegIK *L)
{
    (void)s;
    if (L->foot >= 0) return model[L->foot].translation;
    return Vector3Transform(L->end, Transform_ToMatrix(model[L->knee]));     // end is in the knee bone's frame
}

static bool LegOk(const ModelSkin *s, const AnimLegIK *L)
{
    int nb = s->boneCount;
    return L->hip >= 0 && L->hip < nb && L->knee >= 0 && L->knee < nb && L->foot < nb && Below(s, L->knee, L->hip) && (L->foot < 0 || Below(s, L->foot, L->knee));
}

// Two bones: the knee bends until hip-to-ankle is as long as hip-to-target, then the leg swings
// onto the target. The foot keeps its animated rotation, turned from up to the ground's normal.
static void SolveLeg(const ModelSkin *s, Transform *model, const Transform *base, const AnimLegIK *L, Matrix toModel)
{
    Vector3 t = Vector3Add(LegEnd(s, base, L), Dir(toModel, L->offset));
    Vector3 a = model[L->hip].translation, b = model[L->knee].translation, c = LegEnd(s, model, L);
    float lab = Vector3Distance(a, b), lbc = Vector3Distance(b, c);
    if (lab > 1e-5f && lbc > 1e-5f)
    {
        float lat = Clamp(Vector3Distance(a, t), fabsf(lab - lbc) + 1e-4f, (lab + lbc)*0.9999f);
        float want = acosf(Clamp((lab*lab + lbc*lbc - lat*lat)/(2*lab*lbc), -1, 1));
        Vector3 u = Vector3Subtract(a, b), v = Vector3Subtract(c, b);
        float now = Vector3Angle(u, v);
        Vector3 n = Vector3CrossProduct(u, v);
        // A straight leg has no bend plane: the knee goes forward (the model's +Z)
        if (Vector3Length(n) < 1e-4f*lab*lbc) n = Vector3CrossProduct(Vector3Normalize(Dir(MatrixInvert(s->xf), (Vector3){ 0, 0, 1 })), u);
        if (Vector3Length(n) > 1e-9f && fabsf(want - now) > 1e-6f) TurnBelow(s, model, L->knee, b, QuaternionFromAxisAngle(Vector3Normalize(n), want - now));
        Vector3 ac = Vector3Subtract(LegEnd(s, model, L), a), at = Vector3Subtract(t, a);
        if (Vector3Length(ac) > 1e-6f && Vector3Length(at) > 1e-6f && Vector3DotProduct(Vector3Normalize(ac), Vector3Normalize(at)) > -0.9999f)
            TurnBelow(s, model, L->hip, a, QuaternionFromVector3ToVector3(Vector3Normalize(ac), Vector3Normalize(at)));
    }
    if (L->foot < 0) return;
    Quaternion tilt = QuaternionIdentity();
    if (Vector3LengthSqr(L->normal) > 1e-8f)
    {
        Vector3 up = Vector3Normalize(Dir(toModel, (Vector3){ 0, 1, 0 })), nm = Vector3Normalize(Dir(toModel, L->normal));
        if (Vector3DotProduct(up, nm) > -0.99f) tilt = QuaternionFromVector3ToVector3(up, nm);
    }
    Quaternion want = QuaternionMultiply(tilt, base[L->foot].rotation);
    TurnBelow(s, model, L->foot, model[L->foot].translation, QuaternionMultiply(want, QuaternionInvert(model[L->foot].rotation)));
}

static void ApplyFootIK(AnimState *st, Transform *model)
{
    const ModelSkin *s = st->res->skin;
    const AnimFootIK *ik = st->ik;
    Matrix toModel = MatrixInvert(MatrixMultiply(s->xf, Scene_World(st->id)));
    if (ik->pelvis >= 0 && ik->pelvis < s->boneCount && Vector3LengthSqr(ik->pelvisOffset) > 0)
    {
        Vector3 d = Dir(toModel, ik->pelvisOffset);
        for (int b = 0; b < s->boneCount; b++) if (Below(s, b, ik->pelvis)) model[b].translation = Vector3Add(model[b].translation, d);
    }
    for (int i = 0; i < ik->legCount && i < 2; i++) if (LegOk(s, &ik->leg[i])) SolveLeg(s, model, st->base, &ik->leg[i], toModel);
}

static void UpdatePose(AnimState *st)
{
    if (!st->poseDirty) return;
    const ModelSkin *s = st->res->skin;
    int nb = s->boneCount;
    bool fade = st->prevClip >= 0 && st->fadeLeft > 0 && st->fadeTotal > 0;
    float w = fade ? 1 - st->fadeLeft/st->fadeTotal : 1;
    bool layered = LayersOn(st);
    bool driven = st->drv && st->drvWeight > 0;
    Transform *model = st->work, *local = st->work + nb, *lay = st->work + 2*nb;
    if ((st->clip < 0 && !layered && !driven && !st->ik) || (!session && st->id == restPreview))
    {
        for (int b = 0; b < nb; b++) { st->pose[b] = s->bind[b]; st->skinMat[b] = MatrixMultiply(MatrixMultiply(s->invBind[b], st->pose[b]), s->xf); }
        st->poseDirty = false;
        st->meshDirty = true;
        return;
    }
    for (int b = 0; b < nb; b++)
    {
        if (st->clip < 0) { model[b] = Decompose(s->bind[b]); continue; }
        Transform t = SampleBone(&s->clips[st->clip], nb, b, st->time);
        if (fade) t = Mix(SampleBone(&s->clips[st->prevClip], nb, b, st->prevTime), t, w);
        model[b] = t;
    }
    // Root motion: the root bone stays over the node on the ground plane (its travel moves the node)
    if (st->root >= 0 && st->clip >= 0 && RootMode(st->id) != ROOT_MOTION_OFF)
    {
        Transform r0 = SampleBone(&s->clips[st->clip], nb, st->root, 0);
        model[st->root].translation.x = r0.translation.x;
        model[st->root].translation.z = r0.translation.z;
    }
    // Layers blend in each bone's parent space, then the model-space pose is put back together
    if (layered)
    {
        for (int b = 0; b < nb; b++) { int p = s->bones[b].parent; local[b] = p < 0 || p >= nb ? model[b] : ToLocal(model[p], model[b]); }
        for (int l = 0; l < ANIM_LAYERS; l++)
        {
            const AnimLayer *L = &st->layers[l];
            if (L->clip < 0 || L->weight <= 0 || !L->mask) continue;
            for (int b = 0; b < nb; b++) lay[b] = SampleBone(&s->clips[L->clip], nb, b, L->time);
            for (int b = 0; b < nb; b++)
            {
                if (!L->mask[b]) continue;
                int p = s->bones[b].parent;
                Transform lb = p < 0 || p >= nb ? lay[b] : ToLocal(lay[p], lay[b]);
                local[b] = Mix(local[b], lb, Clamp(L->weight, 0, 1));
            }
        }
        for (int k = 0; k < nb; k++)
        {
            int b = st->order[k], p = s->bones[b].parent;
            model[b] = p < 0 || p >= nb ? local[b] : FromLocal(model[p], local[b]);
        }
    }
    // Foot IK: on the animated pose, under a ragdoll's driven pose (a limp ragdoll's legs win)
    if (st->ik && st->base)
    {
        memcpy(st->base, model, sizeof(Transform)*nb);
        ApplyFootIK(st, model);
    }
    // A driven pose (a ragdoll): driven bones go to it, blended by weight; the others keep their
    // animated pose relative to their parent, so they follow the nearest driven bone above them
    if (driven)
    {
        float dw = Clamp(st->drvWeight, 0, 1);
        for (int b = 0; b < nb; b++) { int p = s->bones[b].parent; local[b] = p < 0 || p >= nb ? model[b] : ToLocal(model[p], model[b]); }
        for (int k = 0; k < nb; k++)
        {
            int b = st->order[k], p = s->bones[b].parent;
            Transform chained = p < 0 || p >= nb ? local[b] : FromLocal(model[p], local[b]);
            model[b] = st->drvMask[b] ? Mix(chained, st->drv[b], dw) : chained;
        }
    }
    for (int b = 0; b < nb; b++)
    {
        st->pose[b] = Transform_ToMatrix(model[b]);
        st->skinMat[b] = MatrixMultiply(MatrixMultiply(s->invBind[b], st->pose[b]), s->xf);
    }
    st->poseDirty = false;
    st->meshDirty = true;
}

// Skins the rest mesh with the current pose into st->parts: one dynamic mesh per material (made and
// uploaded the first time), each with the rest-mesh vertex every one of its vertices copies
static void BuildParts(AnimState *st)
{
    const ModelRes *r = st->res;
    int mats[64];
    int n = MB_Materials(&r->mesh, mats, 64);
    st->parts = (SkinPart *)calloc(n > 0 ? n : 1, sizeof(SkinPart));
    st->skP = (float *)malloc(sizeof(float)*3*r->mesh.count);
    st->skN = (float *)malloc(sizeof(float)*3*r->mesh.count);
    st->skT = (float *)malloc(sizeof(float)*3*r->mesh.count);
    if (!st->parts || !st->skP || !st->skN || !st->skT)
    {
        // Out of memory: drawn unskinned (UpdateMesh sees no parts); freed now so a retry cannot leak them
        free(st->parts); free(st->skP); free(st->skN); free(st->skT);
        st->parts = NULL; st->skP = st->skN = st->skT = NULL;
        return;
    }
    for (int k = 0; k < n; k++)
    {
        SkinPart *p = &st->parts[k];
        MeshBuilder b; MB_Init(&b);
        int tris = MB_AppendBuilderMat(&b, &r->mesh, MatrixIdentity(), mats[k]);
        MB_Fit(&b);
        p->src = (int *)malloc(sizeof(int)*3*(tris > 0 ? tris : 1));
        int v = 0;
        for (int t = 0; p->src && t < r->mesh.count/3; t++)
            if (MB_TriMaterial(&r->mesh, t) == mats[k]) for (int c = 0; c < 3; c++) p->src[v++] = t*3 + c;
        Mesh m = { 0 };
        m.vertexCount = b.count;
        m.triangleCount = b.count/3;
        m.vertices = b.pos; m.normals = b.nrm; m.texcoords = b.uv; m.tangents = b.tan; m.colors = b.col;
        free(b.mat);
        UploadMesh(&m, true);
        p->mesh = m;
        p->mat = mats[k];
    }
    st->partCount = n;
}

static void UpdateMesh(AnimState *st)
{
    UpdatePose(st);
    const ModelRes *r = st->res;
    const ModelSkin *s = r->skin;
    int n = r->mesh.count;
    if (n == 0) return;
    if (!st->parts) { BuildParts(st); st->meshDirty = true; }
    if (!st->meshDirty || !st->skP || !st->skN || !st->skT) return;
    float *outP = st->skP, *outN = st->skN, *outT = st->skT;
    for (int i = 0; i < n; i++)
    {
        const float *w = &s->weights[i*4];
        const unsigned char *j = &s->joints[i*4];
        Vector3 p = { s->srcPos[i*3], s->srcPos[i*3 + 1], s->srcPos[i*3 + 2] };
        Vector3 nn = { s->srcNrm[i*3], s->srcNrm[i*3 + 1], s->srcNrm[i*3 + 2] };
        Vector3 tt = s->srcTan ? (Vector3){ s->srcTan[i*4], s->srcTan[i*4 + 1], s->srcTan[i*4 + 2] } : (Vector3){ 0 };
        Vector3 sp = { 0 }, sn = { 0 }, st3 = { 0 };
        if (w[0] + w[1] + w[2] + w[3] <= 0)
        {
            const Matrix *m = &s->xf;
            sp = Vector3Transform(p, *m);
            sn = (Vector3){ nn.x*m->m0 + nn.y*m->m4 + nn.z*m->m8, nn.x*m->m1 + nn.y*m->m5 + nn.z*m->m9, nn.x*m->m2 + nn.y*m->m6 + nn.z*m->m10 };
            st3 = (Vector3){ tt.x*m->m0 + tt.y*m->m4 + tt.z*m->m8, tt.x*m->m1 + tt.y*m->m5 + tt.z*m->m9, tt.x*m->m2 + tt.y*m->m6 + tt.z*m->m10 };
        }
        else
            for (int k = 0; k < 4; k++)
            {
                if (w[k] <= 0 || j[k] >= s->boneCount) continue;
                const Matrix *m = &st->skinMat[j[k]];
                sp.x += w[k]*(m->m0*p.x + m->m4*p.y + m->m8*p.z + m->m12);
                sp.y += w[k]*(m->m1*p.x + m->m5*p.y + m->m9*p.z + m->m13);
                sp.z += w[k]*(m->m2*p.x + m->m6*p.y + m->m10*p.z + m->m14);
                sn.x += w[k]*(m->m0*nn.x + m->m4*nn.y + m->m8*nn.z);
                sn.y += w[k]*(m->m1*nn.x + m->m5*nn.y + m->m9*nn.z);
                sn.z += w[k]*(m->m2*nn.x + m->m6*nn.y + m->m10*nn.z);
                st3.x += w[k]*(m->m0*tt.x + m->m4*tt.y + m->m8*tt.z);
                st3.y += w[k]*(m->m1*tt.x + m->m5*tt.y + m->m9*tt.z);
                st3.z += w[k]*(m->m2*tt.x + m->m6*tt.y + m->m10*tt.z);
            }
        float l = sqrtf(sn.x*sn.x + sn.y*sn.y + sn.z*sn.z);
        if (l > 0) { sn.x /= l; sn.y /= l; sn.z /= l; }
        outP[i*3] = sp.x; outP[i*3 + 1] = sp.y; outP[i*3 + 2] = sp.z;
        outN[i*3] = sn.x; outN[i*3 + 1] = sn.y; outN[i*3 + 2] = sn.z;
        Vector3 tn = Vector3Normalize(st3);
        outT[i*3] = tn.x; outT[i*3 + 1] = tn.y; outT[i*3 + 2] = tn.z;
    }
    for (int k = 0; k < st->partCount; k++)        // each material's mesh takes its vertices
    {
        SkinPart *p = &st->parts[k];
        if (!p->src || !p->mesh.vertexCount) continue;
        for (int v = 0; v < p->mesh.vertexCount; v++)
        {
            memcpy(&p->mesh.vertices[v*3], &outP[p->src[v]*3], 3*sizeof(float));
            memcpy(&p->mesh.normals[v*3], &outN[p->src[v]*3], 3*sizeof(float));
            if (p->mesh.tangents) memcpy(&p->mesh.tangents[v*4], &outT[p->src[v]*3], 3*sizeof(float));     // w (handedness) stays
        }
        rlUpdateVertexBuffer(p->mesh.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_POSITION], p->mesh.vertices, p->mesh.vertexCount*3*sizeof(float), 0);
        rlUpdateVertexBuffer(p->mesh.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL], p->mesh.normals, p->mesh.vertexCount*3*sizeof(float), 0);
        if (p->mesh.tangents && p->mesh.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_TANGENT])
            rlUpdateVertexBuffer(p->mesh.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_TANGENT], p->mesh.tangents, p->mesh.vertexCount*4*sizeof(float), 0);
    }
    st->meshDirty = false;
}

// m with its three axes made unit length (the translation is kept)
static Matrix NoScale(Matrix m)
{
    Vector3 x = Vector3Normalize((Vector3){ m.m0, m.m1, m.m2 }), y = Vector3Normalize((Vector3){ m.m4, m.m5, m.m6 }), z = Vector3Normalize((Vector3){ m.m8, m.m9, m.m10 });
    m.m0 = x.x; m.m1 = x.y; m.m2 = x.z;
    m.m4 = y.x; m.m5 = y.y; m.m6 = y.z;
    m.m8 = z.x; m.m9 = z.y; m.m10 = z.z;
    return m;
}

// Bone b of the node's current pose (rest pose without an Animator) in the node's local space, scale removed
static bool BoneLocal(int id, int b, Matrix *out)
{
    const ModelRes *r = Anim_Model(id);
    if (!r || b < 0 || b >= r->skin->boneCount) return false;
    AnimState *st = ANIMATOR_DATA(Scene_Get(id)) ? State(id) : NULL;
    Matrix pose = r->skin->bind[b];
    if (st) { UpdatePose(st); pose = st->pose[b]; }
    *out = NoScale(MatrixMultiply(pose, r->skin->xf));
    return true;
}

bool Anim_BoneLocal(int id, int bone, Matrix *out) { return BoneLocal(id, bone, out); }

bool Anim_BindLocal(int id, int bone, Matrix *out)
{
    const ModelRes *r = Anim_Model(id);
    if (!r || bone < 0 || bone >= r->skin->boneCount) return false;
    *out = NoScale(MatrixMultiply(r->skin->bind[bone], r->skin->xf));
    return true;
}

void Anim_SetDrivenPose(int id, const int *bones, const Matrix *local, int count, float weight)
{
    AnimState *st = State(id);
    if (!st) return;
    const ModelSkin *s = st->res->skin;
    int nb = s->boneCount;
    if (!st->drv)
    {
        st->drv = (Transform *)calloc(nb > 0 ? nb : 1, sizeof(Transform));
        st->drvMask = (unsigned char *)calloc(nb > 0 ? nb : 1, 1);
        if (!st->drv || !st->drvMask) { free(st->drv); free(st->drvMask); st->drv = NULL; st->drvMask = NULL; return; }
    }
    memset(st->drvMask, 0, (size_t)nb);
    Matrix invXf = MatrixInvert(s->xf);
    for (int i = 0; i < count; i++)
    {
        int b = bones[i];
        if (b < 0 || b >= nb) continue;
        // local is the bone in the node's space with its scale removed: put back the scale the bone has
        // in the file and undo the file's transform, to get the pose in model space
        Matrix bx = MatrixMultiply(s->bind[b], s->xf);
        Vector3 sc = { Vector3Length((Vector3){ bx.m0, bx.m1, bx.m2 }), Vector3Length((Vector3){ bx.m4, bx.m5, bx.m6 }), Vector3Length((Vector3){ bx.m8, bx.m9, bx.m10 }) };
        st->drv[b] = Decompose(MatrixMultiply(MatrixMultiply(MatrixScale(sc.x, sc.y, sc.z), local[i]), invXf));
        st->drvMask[b] = 1;
    }
    st->drvWeight = Clamp(weight, 0, 1);
    st->poseDirty = true;
}

void Anim_SetFootIK(int id, const AnimFootIK *ik)
{
    AnimState *st = ik ? State(id) : (id >= 0 && id < MAX_OBJECTS ? states[id] : NULL);
    if (!st) return;
    if (!ik)
    {
        if (!st->ik) return;
        free(st->ik); free(st->base);
        st->ik = NULL; st->base = NULL;
        st->poseDirty = true;
        return;
    }
    if (!st->ik)
    {
        int nb = st->res->skin->boneCount;
        st->ik = (AnimFootIK *)malloc(sizeof(AnimFootIK));
        st->base = (Transform *)calloc(nb > 0 ? nb : 1, sizeof(Transform));
        if (!st->ik || !st->base) { free(st->ik); free(st->base); st->ik = NULL; st->base = NULL; return; }
    }
    *st->ik = *ik;
    st->poseDirty = true;
}

bool Anim_HasFootIK(int id) { return id >= 0 && id < MAX_OBJECTS && states[id] && states[id]->ik; }

bool Anim_AnimatedPoint(int id, int bone, Vector3 local, Vector3 *world)
{
    AnimState *st = State(id);
    if (!st || bone < 0 || bone >= st->res->skin->boneCount) return false;
    UpdatePose(st);
    const ModelSkin *s = st->res->skin;
    // local is in the bone's frame: its pose takes it to the skin's space, then the file's transform and the node's
    Matrix pose = st->ik && st->base ? Transform_ToMatrix(st->base[bone]) : st->pose[bone];
    Vector3 p = Vector3Transform(local, pose);
    *world = Vector3Transform(Vector3Transform(p, s->xf), Scene_World(id));
    return true;
}

void Anim_SetRestPreview(int id)
{
    if (id == restPreview) return;
    int old = restPreview;
    restPreview = id;
    if (old >= 0 && old < MAX_OBJECTS && states[old]) states[old]->poseDirty = true;
    if (id >= 0 && id < MAX_OBJECTS && states[id]) states[id]->poseDirty = true;
}
int Anim_RestPreview(void) { return restPreview; }

void Anim_ClearDrivenPose(int id)
{
    AnimState *st = id >= 0 && id < MAX_OBJECTS ? states[id] : NULL;
    if (!st || !st->drv) return;
    free(st->drv); free(st->drvMask);
    st->drv = NULL; st->drvMask = NULL;
    st->drvWeight = 0;
    st->poseDirty = true;
}

bool Anim_BoneWorld(int id, int bone, Matrix *out)
{
    Matrix local;
    if (!BoneLocal(id, bone, &local)) return false;
    *out = MatrixMultiply(local, Scene_World(id));
    return true;
}

// ----------------------------------------------------------------------------
// Playback
// ----------------------------------------------------------------------------
bool Anim_Play(int id, const char *clip, float fade, bool loop)
{
    AnimState *st = State(id);
    if (!st) return false;
    int c = (clip && clip[0]) ? Anim_ClipIndex(st->res, clip) : st->clip;
    if (c < 0) return false;
    if (c == st->clip && st->playing && clip && clip[0]) { st->loop = loop; return true; }   // already playing it
    if (fade < 0) fade = ANIMATOR_DATA(Scene_Get(id))->fade;
    if (fade > 0 && st->clip >= 0 && c != st->clip)
    {
        st->prevClip = st->clip; st->prevTime = st->time; st->prevLoop = st->loop;
        st->fadeLeft = st->fadeTotal = fade;
    }
    else { st->prevClip = -1; st->fadeLeft = 0; }
    st->clip = c;
    snprintf(st->clipName, ANIM_NAME, "%s", st->res->skin->clips[c].name);
    st->time = 0;
    st->loop = loop;
    st->playing = true;
    st->fresh = true;
    st->poseDirty = true;
    return true;
}

void Anim_Stop(int id)
{
    AnimState *st = State(id);
    if (!st) return;
    st->playing = false;
    st->time = 0;
    st->prevClip = -1; st->fadeLeft = 0;
    st->poseDirty = true;
}

void Anim_SetPaused(int id, bool paused)
{
    AnimState *st = State(id);
    if (!st || st->clip < 0) return;
    if (!paused && !st->loop && st->time >= ClipLength(st->res, st->clip)) st->time = 0;   // resume at the end: from the start
    st->playing = !paused;
}

bool Anim_IsPlaying(int id) { AnimState *st = State(id); return st && st->playing; }
int Anim_Clip(int id) { AnimState *st = State(id); return st ? st->clip : -1; }
float Anim_Time(int id) { AnimState *st = State(id); return st ? st->time : 0; }

void Anim_SetTime(int id, float t)
{
    AnimState *st = State(id);
    if (!st || st->clip < 0) return;
    st->time = WrapTime(t, ClipLength(st->res, st->clip), st->loop);
    st->prevClip = -1; st->fadeLeft = 0;
    st->poseDirty = true;
}

// ----------------------------------------------------------------------------
// Layers
// ----------------------------------------------------------------------------
static AnimLayer *Layer(int id, int layer, AnimState **stOut)
{
    AnimState *st = State(id);
    if (stOut) *stOut = st;
    return st && layer >= 1 && layer <= ANIM_LAYERS ? &st->layers[layer - 1] : NULL;
}

bool Anim_PlayLayer(int id, int layer, const char *clip, const char *bone, float weight, float fade, bool loop, float speed)
{
    AnimState *st;
    AnimLayer *L = Layer(id, layer, &st);
    if (!L) return false;
    const ModelSkin *s = st->res->skin;
    int c = Anim_ClipIndex(st->res, clip), top = bone && bone[0] ? Anim_BoneIndex(st->res, bone) : -1;
    if (c < 0 || (bone && bone[0] && top < 0)) return false;
    if (!L->mask) L->mask = (unsigned char *)calloc(s->boneCount > 0 ? s->boneCount : 1, 1);
    if (!L->mask) return false;
    for (int b = 0; b < s->boneCount; b++)             // the bone and every bone below it
    {
        int k = b, depth = 0;
        while (k >= 0 && k != top && depth++ < 256) k = s->bones[k].parent;
        L->mask[b] = top < 0 || k == top;
    }
    bool wasOn = L->clip >= 0 && L->weight > 0;
    L->clip = c;
    L->time = 0;
    L->speed = speed;
    L->loop = loop;
    L->playing = true;
    L->fresh = true;
    L->target = Clamp(weight, 0, 1);
    if (fade > 0) { L->rate = 1.0f/fade; if (!wasOn) L->weight = 0; }
    else { L->rate = 0; L->weight = L->target; }
    st->poseDirty = true;
    return true;
}

void Anim_StopLayer(int id, int layer, float fade)
{
    AnimState *st;
    AnimLayer *L = Layer(id, layer, &st);
    if (!L || L->clip < 0) return;
    L->target = 0;
    if (fade > 0) L->rate = 1.0f/fade;
    else { L->weight = 0; L->clip = -1; L->playing = false; }
    st->poseDirty = true;
}

void Anim_SetLayerWeight(int id, int layer, float weight, float seconds)
{
    AnimState *st;
    AnimLayer *L = Layer(id, layer, &st);
    if (!L || L->clip < 0) return;
    L->target = Clamp(weight, 0, 1);
    if (seconds > 0) L->rate = fabsf(L->target - L->weight)/seconds;
    else { L->weight = L->target; L->rate = 0; }
    st->poseDirty = true;
}

int Anim_LayerClip(int id, int layer) { AnimLayer *L = Layer(id, layer, NULL); return L ? L->clip : -1; }
float Anim_LayerTime(int id, int layer) { AnimLayer *L = Layer(id, layer, NULL); return L && L->clip >= 0 ? L->time : 0; }
float Anim_LayerWeight(int id, int layer) { AnimLayer *L = Layer(id, layer, NULL); return L && L->clip >= 0 ? L->weight : 0; }
Vector3 Anim_RootMotion(int id) { AnimState *st = id >= 0 && id < MAX_OBJECTS ? states[id] : NULL; return st ? st->rootDelta : (Vector3){ 0 }; }

// ----------------------------------------------------------------------------
// Clip events
// ----------------------------------------------------------------------------
#define MAX_ANIM_EVENTS 1024
typedef struct AnimEvent { char model[OBJ_NAME]; char clip[ANIM_NAME]; float time; char name[32]; } AnimEvent;
static AnimEvent events[MAX_ANIM_EVENTS];
static int eventCount;

bool Anim_AddEvent(const char *modelPath, const char *clip, float time, const char *name)
{
    if (!modelPath || !clip || !name || eventCount >= MAX_ANIM_EVENTS) return false;
    AnimEvent *e = &events[eventCount++];
    snprintf(e->model, sizeof(e->model), "%s", modelPath);
    snprintf(e->clip, sizeof(e->clip), "%s", clip);
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->time = time;
    return true;
}

void Anim_ClearEvents(const char *modelPath, const char *clip)
{
    int n = 0;
    for (int i = 0; i < eventCount; i++)
    {
        bool drop = (!modelPath || strcmp(events[i].model, modelPath) == 0) && (!clip || strcmp(events[i].clip, clip) == 0);
        if (!drop) events[n++] = events[i];
    }
    eventCount = n;
}

int Anim_EventCount(void) { return eventCount; }

// Events met between t0 and t0 + step (raw: not wrapped) are queued for the node's script
#define MAX_FIRED 128
typedef struct Fired { int id; char name[32]; char clip[ANIM_NAME]; bool end; } Fired;
static Fired fired[MAX_FIRED];
static int firedCount;

static bool Passed(float te, float t0, float raw, float len, bool loop, bool fresh)
{
    if (raw >= t0)
    {
        if (loop && raw > len) return te > t0 || (fresh && te == t0) || te <= raw - len;
        return (te > t0 || (fresh && te == t0)) && te <= raw;
    }
    if (loop && raw < 0) return te < t0 || (fresh && te == t0) || te >= raw + len;
    return (te < t0 || (fresh && te == t0)) && te >= raw;
}

static void QueueFired(int id, const char *name, const char *clip, bool end)
{
    if (firedCount >= MAX_FIRED) return;
    Fired *f = &fired[firedCount++];
    f->id = id; f->end = end;
    snprintf(f->name, sizeof(f->name), "%s", name);
    snprintf(f->clip, sizeof(f->clip), "%s", clip);
}

static void FireEvents(AnimState *st, int clip, float t0, float raw, bool loop, bool fresh)
{
    if (!eventCount || clip < 0) return;
    const AnimClip *c = &st->res->skin->clips[clip];
    for (int i = 0; i < eventCount; i++)
    {
        const AnimEvent *e = &events[i];
        if (strcmp(e->clip, c->name) != 0 || strcmp(e->model, st->res->path) != 0) continue;
        if (Passed(e->time, t0, raw, c->duration, loop, fresh)) QueueFired(st->id, e->name, c->name, false);
    }
}

// The root bone's position in the clip at t (pose space)
static Vector3 RootAt(const AnimState *st, int clip, float t)
{
    const ModelSkin *s = st->res->skin;
    return SampleBone(&s->clips[clip], s->boneCount, st->root, Clamp(t, 0, s->clips[clip].duration)).translation;
}

// How far the root bone travelled on the ground plane from t0 to t0 + step (raw), in world space
static Vector3 RootTravel(const AnimState *st, int id, float t0, float raw, bool loop)
{
    int c = st->clip;
    float len = ClipLength(st->res, c);
    Vector3 d;
    if (loop && raw > len && len > 0) d = Vector3Add(Vector3Subtract(RootAt(st, c, len), RootAt(st, c, t0)), Vector3Subtract(RootAt(st, c, raw - len), RootAt(st, c, 0)));
    else if (loop && raw < 0 && len > 0) d = Vector3Add(Vector3Subtract(RootAt(st, c, 0), RootAt(st, c, t0)), Vector3Subtract(RootAt(st, c, raw + len), RootAt(st, c, len)));
    else d = Vector3Subtract(RootAt(st, c, raw), RootAt(st, c, t0));
    d.y = 0;
    const Matrix *x = &st->res->skin->xf;          // pose space -> the node's space -> the world (directions)
    Vector3 v = { d.x*x->m0 + d.y*x->m4 + d.z*x->m8, d.x*x->m1 + d.y*x->m5 + d.z*x->m9, d.x*x->m2 + d.y*x->m6 + d.z*x->m10 };
    Matrix w = Scene_World(id);
    return (Vector3){ v.x*w.m0 + v.y*w.m4 + v.z*w.m8, v.x*w.m1 + v.y*w.m5 + v.z*w.m9, v.x*w.m2 + v.y*w.m6 + v.z*w.m10 };
}

void Anim_Begin(void)
{
    for (int i = 0; i < stateMax; i++) FreeState(i);
    stateMax = 0;
    session = true;
    eventCount = 0;
}

void Anim_End(void)
{
    for (int i = 0; i < stateMax; i++) FreeState(i);
    stateMax = 0;
    session = false;
    eventCount = 0;
}

bool Anim_SessionRunning(void) { return session; }
int Anim_InstanceCount(void) { return stateCount; }

// Advances node id's layers by its time ndt
static void UpdateLayers(AnimState *st, float ndt, float speed)
{
    for (int l = 0; l < ANIM_LAYERS; l++)
    {
        AnimLayer *L = &st->layers[l];
        if (L->clip < 0) continue;
        if (L->weight != L->target)
        {
            float step = L->rate > 0 ? L->rate*fabsf(ndt) : 1e9f;
            L->weight = L->weight < L->target ? fminf(L->weight + step, L->target) : fmaxf(L->weight - step, L->target);
            st->poseDirty = true;
        }
        if (L->target <= 0 && L->weight <= 0) { L->clip = -1; L->playing = false; st->poseDirty = true; continue; }
        if (!L->playing || ndt*speed == 0) continue;
        float len = ClipLength(st->res, L->clip), t0 = L->time, raw = t0 + ndt*speed*L->speed;
        FireEvents(st, L->clip, t0, raw, L->loop, L->fresh);
        L->fresh = false;
        st->poseDirty = true;
        if (L->loop || len <= 0) { L->time = WrapTime(raw, len, true); continue; }
        if (raw < len && raw > 0) { L->time = raw; continue; }
        L->time = Clamp(raw, 0, len);           // the layer's clip ended: it fades out
        L->playing = false;
        L->target = 0;
        if (L->rate <= 0) L->rate = 1.0f/0.2f;
        QueueFired(st->id, st->res->skin->clips[L->clip].name, "", true);
    }
}

void Anim_Update(float dt)
{
    int cap = Scene_Capacity();
    for (int id = cap; id < stateMax; id++) FreeState(id);      // the scene got smaller (cleared)
    if (stateMax > cap) stateMax = cap;
    firedCount = 0;
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const AnimatorData *ad = o ? ANIMATOR_DATA(o) : NULL;
        if (!ad) { FreeState(id); continue; }
        if (!states[id] && !session) continue;      // shown at time 0 until something plays it
        AnimState *st = State(id);
        if (!st) continue;
        float ndt = dt*Time_NodeScale(id);          // the node's own time (slow motion, frozen nodes)
        float step = ndt*ad->speed;
        st->rootDelta = (Vector3){ 0 };
        UpdateLayers(st, ndt, ad->speed);
        if (st->prevClip >= 0 && st->fadeLeft > 0)
        {
            st->fadeLeft -= ndt;
            st->prevTime = WrapTime(st->prevTime + step, ClipLength(st->res, st->prevClip), st->prevLoop);
            if (st->fadeLeft <= 0) { st->prevClip = -1; st->fadeLeft = 0; }
            st->poseDirty = true;
        }
        if (!st->playing || st->clip < 0 || step == 0) continue;
        float len = ClipLength(st->res, st->clip), t0 = st->time, t = t0 + step;
        FireEvents(st, st->clip, t0, t, st->loop, st->fresh);
        st->fresh = false;
        int rm = ad->rootMotion % ROOT_MOTION_COUNT;
        if (rm != ROOT_MOTION_OFF && st->root >= 0)
        {
            st->rootDelta = RootTravel(st, id, t0, t, st->loop);
            if (rm == ROOT_MOTION_APPLY && Vector3LengthSqr(st->rootDelta) > 0)
            {
                if (CHARACTER_DATA(o) && Physics_HasBody(id)) Character_Move(id, st->rootDelta);
                else Scene_SetWorldPos(id, Vector3Add(Scene_WorldPos(id), st->rootDelta));
            }
        }
        st->poseDirty = true;
        if (st->loop || len <= 0) { st->time = WrapTime(t, len, true); continue; }
        if ((step > 0 && t < len) || (step < 0 && t > 0)) { st->time = t; continue; }
        st->time = step > 0 ? len : 0;          // a clip that does not loop ended
        st->playing = false;
        QueueFired(id, st->res->skin->clips[st->clip].name, "", true);
    }
    // The scripts hear about it once every node has moved on (a hook may change or delete nodes)
    for (int i = 0; i < firedCount && Script_Running(); i++)
    {
        if (fired[i].end) Script_CallHookString(fired[i].id, "on_animation_end", fired[i].name);
        else Script_CallHookStrings(fired[i].id, "on_anim_event", fired[i].name, fired[i].clip);
    }
    firedCount = 0;
}

// ----------------------------------------------------------------------------
// The Animator component
// ----------------------------------------------------------------------------
static const char *const rootMotionModes[ROOT_MOTION_COUNT] = { "Off", "Apply", "Script Only" };

static const PropDesc propsAnimator[] = {
    { "clip", "Clip", PT_STRING, PROP_OFFSET(AnimatorData, clip), 0, 0, 0, NULL, 0, 0 },
    { "anim_speed", "Speed", PT_FLOAT, PROP_OFFSET(AnimatorData, speed), -10, 10, 0.05f, NULL, 0, 0 },
    { "anim_loop", "Loop", PT_BOOL, PROP_OFFSET(AnimatorData, loop), 0, 0, 0, NULL, 0, 0 },
    { "anim_autoplay", "Play On Start", PT_BOOL, PROP_OFFSET(AnimatorData, autoplay), 0, 0, 0, NULL, 0, 0 },
    { "crossfade", "Crossfade (s)", PT_FLOAT, PROP_OFFSET(AnimatorData, fade), 0, 5, 0.05f, NULL, 0, 0 },
    { "root_motion", "Root Motion", PT_ENUM, PROP_OFFSET(AnimatorData, rootMotion), 0, 0, 0, rootMotionModes, ROOT_MOTION_COUNT, 0 },
};

static void AnimatorDefaults(void *d) { *(AnimatorData *)d = (AnimatorData){ .speed = 1, .loop = true, .autoplay = true, .fade = 0.2f }; }

static bool AnimatorDrawsGeometry(const Object *o, const void *data) { (void)data; return SkinnedModel(o) != NULL; }

static void AnimatorDraw(const Object *o, const void *data, Matrix world)
{
    (void)data;
    const ModelData *md = MODEL_DATA(o);
    if (!md || (Render_InShadowPass() && !md->castShadow)) return;
    AnimState *st = State(o->id);
    if (!st) return;
    UpdateMesh(st);
    const ModelRes *r = Res_Model(md->path);
    bool over = md->material[0] || md->slotOverrideCount;      // the Model's material overrides, per slot or for all
    for (int k = 0; k < st->partCount; k++)
        DrawPartMat(st->parts[k].mesh, world, md->tint, over ? Model_MaterialFor(md, r, st->parts[k].mat) : st->parts[k].mat);
}

static int AnimatorChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    const ModelRes *r = SkinnedModel(o);
    if (!r || strcmp(key, "clip") != 0) return 0;
    int n = 0;
    for (int i = 0; i < r->skin->clipCount && n < max; i++) snprintf(out[n++], OBJ_NAME, "%s", r->skin->clips[i].name);
    return n;
}

static void AnimatorDescribe(const Object *o, const void *data, char *buf, int size)
{
    const AnimatorData *ad = (const AnimatorData *)data;
    const ModelData *md = MODEL_DATA(o);
    const ModelRes *r = SkinnedModel(o);
    if (!md) { snprintf(buf, size, "Needs a Model component on the same node."); return; }
    if (!r) { snprintf(buf, size, md->path[0] ? "%s has no skeleton: nothing to animate." : "Choose a skinned model file (glTF with an armature).", md->path); return; }
    if (r->skin->clipCount == 0) { snprintf(buf, size, "%s has %d bones but no animations.", md->path, r->skin->boneCount); return; }
    int n = 0;
    if (ad->clip[0] && Anim_ClipIndex(r, ad->clip) < 0)
        n = snprintf(buf, size, "No clip '%s' in the file: starts with '%s'.\n", ad->clip, r->skin->clips[0].name);
    if (n >= 0 && n < size) snprintf(buf + n, size - n, "%d bones, %d clip%s", r->skin->boneCount, r->skin->clipCount, r->skin->clipCount == 1 ? "" : "s");
}

const ComponentInfo Engine_AnimatorComponent = {
    .name = "Animator", .desc = "Plays the skeletal animations of the node's Model (a glTF file with an armature) and draws it skinned.",
    .size = sizeof(AnimatorData), .props = propsAnimator, .propCount = sizeof(propsAnimator)/sizeof(propsAnimator[0]), .addable = true,
    .defaults = AnimatorDefaults, .describe = AnimatorDescribe, .draw = AnimatorDraw,
    .drawsGeometry = AnimatorDrawsGeometry, .choices = AnimatorChoices,
};

// ----------------------------------------------------------------------------
// The BoneAttach component
// ----------------------------------------------------------------------------
static const PropDesc propsBoneAttach[] = {
    { "bone", "Bone", PT_STRING, PROP_OFFSET(BoneAttachData, bone), 0, 0, 0, NULL, 0, 0 },
};

static bool BoneAttachOffset(const Object *o, const void *data, Matrix *offset)
{
    const BoneAttachData *bd = (const BoneAttachData *)data;
    if (!bd->bone[0] || o->parent < 0) return false;
    return BoneLocal(o->parent, Anim_BoneIndex(Anim_Model(o->parent), bd->bone), offset);
}

static int BoneAttachChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    const ModelRes *r = Anim_Model(o->parent);
    if (!r || strcmp(key, "bone") != 0) return 0;
    int n = 0;
    for (int i = 0; i < r->skin->boneCount && n < max; i++) snprintf(out[n++], OBJ_NAME, "%s", r->skin->bones[i].name);
    return n;
}

static void BoneAttachDescribe(const Object *o, const void *data, char *buf, int size)
{
    const BoneAttachData *bd = (const BoneAttachData *)data;
    const Object *p = Scene_Get(o->parent);
    const ModelRes *r = Anim_Model(o->parent);
    if (!r) snprintf(buf, size, "The parent node needs a skinned Model (a glTF with an armature).");
    else if (!bd->bone[0]) snprintf(buf, size, "Choose one of the %d bones of %s.", r->skin->boneCount, p->name);
    else if (Anim_BoneIndex(r, bd->bone) < 0) snprintf(buf, size, "%s has no bone '%s'.", r->path, bd->bone);
    else snprintf(buf, size, "Follows bone '%s' of %s.", bd->bone, p->name);
}

const ComponentInfo Engine_BoneAttachComponent = {
    .name = "BoneAttach", .desc = "The node follows a bone of its parent's animated model (a sword in a hand, a hat on a head).",
    .size = sizeof(BoneAttachData), .props = propsBoneAttach, .propCount = sizeof(propsBoneAttach)/sizeof(propsBoneAttach[0]), .addable = true,
    .describe = BoneAttachDescribe, .attach = BoneAttachOffset, .choices = BoneAttachChoices,
};

// ----------------------------------------------------------------------------
// Lua: the "anim" table
// ----------------------------------------------------------------------------
static int LAnimPlay(lua_State *S)          // anim.play(node, clip [, fade [, loop]])
{
    int id = Script_ToNode(S, 1);
    const char *clip = luaL_checkstring(S, 2);
    float fade = (float)luaL_optnumber(S, 3, -1);
    const AnimatorData *ad = ANIMATOR_DATA(Scene_Get(id));
    bool loop = lua_isnoneornil(S, 4) ? (ad ? ad->loop : true) : lua_toboolean(S, 4);
    lua_pushboolean(S, Anim_Play(id, clip, fade, loop));
    return 1;
}
static int LAnimStop(lua_State *S) { Anim_Stop(Script_ToNode(S, 1)); return 0; }
static int LAnimPause(lua_State *S) { Anim_SetPaused(Script_ToNode(S, 1), true); return 0; }
static int LAnimResume(lua_State *S) { Anim_SetPaused(Script_ToNode(S, 1), false); return 0; }
static int LAnimIsPlaying(lua_State *S) { lua_pushboolean(S, Anim_IsPlaying(Script_ToNode(S, 1))); return 1; }
static int LAnimTime(lua_State *S) { lua_pushnumber(S, Anim_Time(Script_ToNode(S, 1))); return 1; }
static int LAnimSetTime(lua_State *S) { int id = Script_ToNode(S, 1); Anim_SetTime(id, (float)luaL_checknumber(S, 2)); return 0; }

static int LAnimClip(lua_State *S)
{
    int id = Script_ToNode(S, 1), c = Anim_Clip(id);
    if (c < 0) lua_pushnil(S); else lua_pushstring(S, Anim_Model(id)->skin->clips[c].name);
    return 1;
}

static int LAnimLength(lua_State *S)        // anim.length(node [, clip])
{
    int id = Script_ToNode(S, 1);
    const ModelRes *r = Anim_Model(id);
    int c = lua_isnoneornil(S, 2) ? Anim_Clip(id) : Anim_ClipIndex(r, luaL_checkstring(S, 2));
    if (!r || c < 0) lua_pushnil(S); else lua_pushnumber(S, ClipLength(r, c));
    return 1;
}

static int LAnimNames(lua_State *S, bool bones)
{
    const ModelRes *r = Anim_Model(Script_ToNode(S, 1));
    int n = r ? (bones ? r->skin->boneCount : r->skin->clipCount) : 0;
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(S, bones ? r->skin->bones[i].name : r->skin->clips[i].name); lua_rawseti(S, -2, i + 1); }
    return 1;
}
static int LAnimClips(lua_State *S) { return LAnimNames(S, false); }
static int LAnimBones(lua_State *S) { return LAnimNames(S, true); }

static int LAnimBonePosition(lua_State *S)  // anim.bone_position(node, bone)
{
    int id = Script_ToNode(S, 1);
    Matrix w;
    if (!Anim_BoneWorld(id, Anim_BoneIndex(Anim_Model(id), luaL_checkstring(S, 2)), &w)) lua_pushnil(S);
    else Script_PushVec3(S, (Vector3){ w.m12, w.m13, w.m14 });
    return 1;
}

// The model path an events function means: a string, or a node's skinned model
static const char *EventModel(lua_State *S, int idx)
{
    if (lua_type(S, idx) == LUA_TSTRING) return lua_tostring(S, idx);
    const ModelRes *r = Anim_Model(Script_ToNode(S, idx));
    if (!r) luaL_error(S, "the node has no skinned model");
    return r->path;
}
static int LAnimAddEvent(lua_State *S)      // anim.add_event(node_or_path, clip, time, name)
{
    const char *model = EventModel(S, 1), *clip = luaL_checkstring(S, 2), *name = luaL_checkstring(S, 4);
    if (!Anim_AddEvent(model, clip, (float)luaL_checknumber(S, 3), name)) return luaL_error(S, "too many animation events (%d)", MAX_ANIM_EVENTS);
    return 0;
}
static int LAnimClearEvents(lua_State *S)   // anim.clear_events([node_or_path [, clip]])
{
    Anim_ClearEvents(lua_isnoneornil(S, 1) ? NULL : EventModel(S, 1), luaL_optstring(S, 2, NULL));
    return 0;
}
static int LayerArg(lua_State *S, int idx)
{
    lua_Integer l = luaL_checkinteger(S, idx);
    if (l < 1 || l > ANIM_LAYERS) luaL_error(S, "layer %d is not 1..%d", (int)l, ANIM_LAYERS);
    return (int)l;
}
static float OptField(lua_State *S, int idx, const char *key, float def)
{
    float v = def;
    if (lua_istable(S, idx) && lua_getfield(S, idx, key) != LUA_TNIL) v = (float)luaL_checknumber(S, -1);
    if (lua_istable(S, idx)) lua_pop(S, 1);
    return v;
}
static int LAnimPlayLayer(lua_State *S)     // anim.play_layer(node, layer, clip [, { bone, weight, fade, loop, speed }])
{
    int id = Script_ToNode(S, 1), layer = LayerArg(S, 2);
    const char *clip = luaL_checkstring(S, 3);
    if (!lua_isnoneornil(S, 4)) luaL_checktype(S, 4, LUA_TTABLE);
    char bone[ANIM_NAME] = "";
    bool loop = false;
    if (lua_istable(S, 4))
    {
        if (lua_getfield(S, 4, "bone") != LUA_TNIL) snprintf(bone, sizeof(bone), "%s", luaL_checkstring(S, -1));
        lua_pop(S, 1);
        lua_getfield(S, 4, "loop"); loop = lua_toboolean(S, -1); lua_pop(S, 1);
    }
    lua_pushboolean(S, Anim_PlayLayer(id, layer, clip, bone, OptField(S, 4, "weight", 1), OptField(S, 4, "fade", 0.2f), loop, OptField(S, 4, "speed", 1)));
    return 1;
}
static int LAnimStopLayer(lua_State *S) { Anim_StopLayer(Script_ToNode(S, 1), LayerArg(S, 2), (float)luaL_optnumber(S, 3, 0.2)); return 0; }
static int LAnimSetLayerWeight(lua_State *S)
{
    Anim_SetLayerWeight(Script_ToNode(S, 1), LayerArg(S, 2), (float)luaL_checknumber(S, 3), (float)luaL_optnumber(S, 4, 0));
    return 0;
}
static int LAnimLayerClip(lua_State *S)
{
    int id = Script_ToNode(S, 1), c = Anim_LayerClip(id, LayerArg(S, 2));
    if (c < 0) lua_pushnil(S); else lua_pushstring(S, Anim_Model(id)->skin->clips[c].name);
    return 1;
}
static int LAnimLayerTime(lua_State *S) { lua_pushnumber(S, Anim_LayerTime(Script_ToNode(S, 1), LayerArg(S, 2))); return 1; }
static int LAnimLayerWeight(lua_State *S) { lua_pushnumber(S, Anim_LayerWeight(Script_ToNode(S, 1), LayerArg(S, 2))); return 1; }
static int LAnimRootMotion(lua_State *S) { Script_PushVec3(S, Anim_RootMotion(Script_ToNode(S, 1))); return 1; }
static int LAnimFoot(lua_State *S)           // anim.foot(node, "left" | "right"): offset, grounded; nil without foot IK
{
    int id = Script_ToNode(S, 1);
    static const char *const sides[] = { "left", "right", NULL };
    int side = luaL_checkoption(S, 2, NULL, sides);
    float off;
    bool ground;
    if (!FootIK_Foot(id, side, &off, &ground)) { lua_pushnil(S); return 1; }
    lua_pushnumber(S, off);
    lua_pushboolean(S, ground);
    return 2;
}
static int LAnimHips(lua_State *S) { lua_pushnumber(S, FootIK_Hips(Script_ToNode(S, 1))); return 1; }

// anim.machine(node, def): a state machine over anim.play, run by a task of the calling script.
//   def.start: the first state; def.fade: default crossfade; def.params: the values conditions read
//   def.states = { name = { clip, loop (default true), fade, speed (number or function(params, m)),
//                           next (state when the clip ends), on_enter(m, prev), on_update(m, dt) } }
//   def.transitions = { { from (a state, a list of them or "any"), to, when = function(params, m),
//                         trigger = name, exit = 0..1 (the clip's progress), fade, reenter } }
//     A transition with no when, trigger or exit goes when the clip ends. The first one that holds wins.
//   def.on_enter(m, state, prev); def.auto = false: no task, call m:update(dt) yourself.
//   m:set(key, value), m.params, m:trigger(name) (lasts until the next update), m:go(state [, fade]),
//   m:is(state), m.state, m.time (seconds in the state)
static const char *const machineLua =
    "local anim = ...\n"
    "local M = {}\n"
    "M.__index = M\n"
    "local function holds(m, tr)\n"
    "  if tr.trigger and not m.triggers[tr.trigger] then return false end\n"
    "  if tr.when and not tr.when(m.params, m) then return false end\n"
    "  if tr.exit then\n"
    "    local len = anim.length(m.node)\n"
    "    if not len or len <= 0 or anim.time(m.node) / len < tr.exit then return false end\n"
    "  end\n"
    "  if not tr.trigger and not tr.when and not tr.exit then return not anim.is_playing(m.node) end\n"
    "  return true\n"
    "end\n"
    "local function from(tr, state)\n"
    "  local f = tr.from\n"
    "  if f == nil or f == 'any' or f == '*' then return true end\n"
    "  if type(f) == 'table' then for _, s in ipairs(f) do if s == state then return true end end return false end\n"
    "  return f == state\n"
    "end\n"
    "function M:go(name, fade)\n"
    "  local st = self.states[name]\n"
    "  if not st then error(\"anim.machine: no state '\" .. tostring(name) .. \"'\", 2) end\n"
    "  local prev = self.state\n"
    "  self.state, self.time = name, 0\n"
    "  if st.clip then\n"
    "    local loop = st.loop\n"
    "    if loop == nil then loop = true end\n"
    "    if not anim.play(self.node, st.clip, fade or st.fade or self.fade, loop) then\n"
    "      warn(\"anim.machine: cannot play clip '\" .. tostring(st.clip) .. \"' (state '\" .. name .. \"')\")\n"
    "    end\n"
    "  end\n"
    "  if type(st.speed) == 'number' then self.node.anim_speed = st.speed end\n"
    "  if st.on_enter then st.on_enter(self, prev) end\n"
    "  if self.on_enter then self.on_enter(self, name, prev) end\n"
    "end\n"
    "function M:set(k, v) self.params[k] = v end\n"
    "function M:trigger(name) self.triggers[name] = true end\n"
    "function M:is(name) return self.state == name end\n"
    "function M:update(dt)\n"
    "  dt = dt or 0\n"
    "  self.time = self.time + dt\n"
    "  local st = self.states[self.state]\n"
    "  if type(st.speed) == 'function' then self.node.anim_speed = st.speed(self.params, self) end\n"
    "  if st.on_update then st.on_update(self, dt) end\n"
    "  if st == self.states[self.state] then\n"
    "    for _, tr in ipairs(self.transitions) do\n"
    "      if from(tr, self.state) and (tr.to ~= self.state or tr.reenter) and holds(self, tr) then\n"
    "        if tr.trigger then self.triggers[tr.trigger] = nil end\n"
    "        self:go(tr.to, tr.fade)\n"
    "        break\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "  if st == self.states[self.state] and st.next and not anim.is_playing(self.node) then self:go(st.next) end\n"
    "  self.triggers = {}\n"
    "end\n"
    "function anim.machine(node, def)\n"
    "  if type(def) ~= 'table' or type(def.states) ~= 'table' then error('anim.machine(node, def): def.states is a table of states', 2) end\n"
    "  if not def.start or not def.states[def.start] then error('anim.machine: def.start names the first state', 2) end\n"
    "  local m = setmetatable({ node = node, states = def.states, transitions = def.transitions or {}, params = def.params or {},\n"
    "                           fade = def.fade, on_enter = def.on_enter, triggers = {}, time = 0 }, M)\n"
    "  m:go(def.start)\n"
    "  if def.auto ~= false then\n"
    "    m.task = task.start(function()\n"
    "      while node:exists() do m:update(wait()) end\n"
    "    end)\n"
    "  end\n"
    "  return m\n"
    "end\n";

void Anim_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "play", LAnimPlay }, { "stop", LAnimStop }, { "pause", LAnimPause }, { "resume", LAnimResume },
        { "is_playing", LAnimIsPlaying }, { "clip", LAnimClip }, { "time", LAnimTime }, { "set_time", LAnimSetTime },
        { "length", LAnimLength }, { "clips", LAnimClips }, { "bones", LAnimBones }, { "bone_position", LAnimBonePosition },
        { "add_event", LAnimAddEvent }, { "clear_events", LAnimClearEvents }, { "play_layer", LAnimPlayLayer }, { "stop_layer", LAnimStopLayer },
        { "set_layer_weight", LAnimSetLayerWeight }, { "layer_clip", LAnimLayerClip }, { "layer_time", LAnimLayerTime },
        { "layer_weight", LAnimLayerWeight }, { "root_motion", LAnimRootMotion }, { "foot", LAnimFoot }, { "hips_offset", LAnimHips }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_pushvalue(S, -1);
    lua_setglobal(S, "anim");
    if (luaL_loadbuffer(S, machineLua, strlen(machineLua), "=anim.machine") != LUA_OK) TraceLog(LOG_FATAL, "SCRIPT: %s", lua_tostring(S, -1));
    lua_insert(S, -2);
    lua_call(S, 1, 0);
}
