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

typedef struct AnimState {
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
} AnimState;

static AnimState *states[MAX_OBJECTS];
static int stateMax = 0;        // states[] above this are NULL
static int stateCount = 0;
static bool session = false;

static void FreeState(int id)
{
    AnimState *st = states[id];
    if (!st) return;
    for (int k = 0; k < st->partCount; k++) { UnloadMesh(st->parts[k].mesh); free(st->parts[k].src); }
    free(st->parts); free(st->skP); free(st->skN); free(st->skT);
    free(st->pose); free(st->skinMat);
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
    if (!st->pose || !st->skinMat) { free(st->pose); free(st->skinMat); free(st); return NULL; }
    states[id] = st;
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

static void UpdatePose(AnimState *st)
{
    if (!st->poseDirty) return;
    const ModelSkin *s = st->res->skin;
    int nb = s->boneCount;
    bool fade = st->prevClip >= 0 && st->fadeLeft > 0 && st->fadeTotal > 0;
    float w = fade ? 1 - st->fadeLeft/st->fadeTotal : 1;
    for (int b = 0; b < nb; b++)
    {
        if (st->clip < 0) st->pose[b] = s->bind[b];
        else
        {
            Transform t = SampleBone(&s->clips[st->clip], nb, b, st->time);
            if (fade)
            {
                Transform p = SampleBone(&s->clips[st->prevClip], nb, b, st->prevTime);
                t = (Transform){ Vector3Lerp(p.translation, t.translation, w), QuaternionSlerp(p.rotation, t.rotation, w), Vector3Lerp(p.scale, t.scale, w) };
            }
            st->pose[b] = Transform_ToMatrix(t);
        }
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

void Anim_Begin(void)
{
    for (int i = 0; i < stateMax; i++) FreeState(i);
    stateMax = 0;
    session = true;
}

void Anim_End(void)
{
    for (int i = 0; i < stateMax; i++) FreeState(i);
    stateMax = 0;
    session = false;
}

bool Anim_SessionRunning(void) { return session; }
int Anim_InstanceCount(void) { return stateCount; }

void Anim_Update(float dt)
{
    int cap = Scene_Capacity();
    for (int id = cap; id < stateMax; id++) FreeState(id);      // the scene got smaller (cleared)
    if (stateMax > cap) stateMax = cap;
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
        if (st->prevClip >= 0 && st->fadeLeft > 0)
        {
            st->fadeLeft -= ndt;
            st->prevTime = WrapTime(st->prevTime + step, ClipLength(st->res, st->prevClip), st->prevLoop);
            if (st->fadeLeft <= 0) { st->prevClip = -1; st->fadeLeft = 0; }
            st->poseDirty = true;
        }
        if (!st->playing || st->clip < 0 || step == 0) continue;
        float len = ClipLength(st->res, st->clip);
        float t = st->time + step;
        st->poseDirty = true;
        if (st->loop || len <= 0) { st->time = WrapTime(t, len, true); continue; }
        if ((step > 0 && t < len) || (step < 0 && t > 0)) { st->time = t; continue; }
        st->time = step > 0 ? len : 0;          // a clip that does not loop ended
        st->playing = false;
        char name[ANIM_NAME];
        snprintf(name, sizeof(name), "%s", st->res->skin->clips[st->clip].name);
        if (Script_Running()) Script_CallHookString(id, "on_animation_end", name);     // may change or delete the node
    }
}

// ----------------------------------------------------------------------------
// The Animator component
// ----------------------------------------------------------------------------
static const PropDesc propsAnimator[] = {
    { "clip", "Clip", PT_STRING, PROP_OFFSET(AnimatorData, clip), 0, 0, 0, NULL, 0, 0 },
    { "anim_speed", "Speed", PT_FLOAT, PROP_OFFSET(AnimatorData, speed), -10, 10, 0.05f, NULL, 0, 0 },
    { "anim_loop", "Loop", PT_BOOL, PROP_OFFSET(AnimatorData, loop), 0, 0, 0, NULL, 0, 0 },
    { "anim_autoplay", "Play On Start", PT_BOOL, PROP_OFFSET(AnimatorData, autoplay), 0, 0, 0, NULL, 0, 0 },
    { "crossfade", "Crossfade (s)", PT_FLOAT, PROP_OFFSET(AnimatorData, fade), 0, 5, 0.05f, NULL, 0, 0 },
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
    for (int k = 0; k < st->partCount; k++) DrawPartMat(st->parts[k].mesh, world, md->tint, st->parts[k].mat);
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

void Anim_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "play", LAnimPlay }, { "stop", LAnimStop }, { "pause", LAnimPause }, { "resume", LAnimResume },
        { "is_playing", LAnimIsPlaying }, { "clip", LAnimClip }, { "time", LAnimTime }, { "set_time", LAnimSetTime },
        { "length", LAnimLength }, { "clips", LAnimClips }, { "bones", LAnimBones }, { "bone_position", LAnimBonePosition }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "anim");
}
