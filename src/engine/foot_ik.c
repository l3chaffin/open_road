// The FootIK component: plants a rigged character's feet on the ground while the game plays.
// Each frame after the animation it casts a ray under each foot, smooths how far each foot and the
// hips move, and hands that to the Animator's pose (Anim_SetFootIK), which bends the legs.
#include "internal.h"

// ----------------------------------------------------------------------------
// The session's state, one per node with a FootIK at work (not saved)
// ----------------------------------------------------------------------------
typedef struct Foot {
    int gen;                    // Scene_Generation it was made in
    const ModelRes *res;        // the model its legs were found in, at this version
    int resVersion;
    char names[3][OBJ_NAME];    // left_leg, right_leg, hips when the legs were found
    bool ok;                    // two legs found
    AnimFootIK ik;              // bones; offsets are filled each frame
    float off[2], hips;         // m, smoothed, before the weight
    Vector3 normal[2];          // smoothed ground normals (world space)
    bool grounded[2];
    float weight;               // smoothed: 0 while limp or in the air
} Foot;

static Foot *feet[MAX_OBJECTS];
static int footMax = 0;

static void FreeFoot(int id)
{
    if (!feet[id]) return;
    free(feet[id]);
    feet[id] = NULL;
    Anim_SetFootIK(id, NULL);
}

void FootIK_End(void)
{
    for (int i = 0; i < footMax; i++) FreeFoot(i);
    footMax = 0;
}

// A leg with no foot bone ends below its shin at the lowest point of the mesh the shin moves,
// in the shin bone's bind frame
static Vector3 ShinEnd(const ModelRes *r, int shin)
{
    const ModelSkin *s = r->skin;
    Matrix inv = MatrixInvert(s->xf);
    Vector3 up = Vector3Normalize(Vector3Subtract(Vector3Transform((Vector3){ 0, 1, 0 }, inv), Vector3Transform((Vector3){ 0 }, inv)));
    Vector3 knee = { s->bind[shin].m12, s->bind[shin].m13, s->bind[shin].m14 };
    float low = 0;
    for (int i = 0; i < r->mesh.count; i++)
    {
        float w = 0;
        for (int k = 0; k < 4; k++)
        {
            int j = s->joints[i*4 + k];
            for (int b = j, d = 0; b >= 0 && b < s->boneCount && d <= s->boneCount; b = s->bones[b].parent, d++)
                if (b == shin) { w += s->weights[i*4 + k]; break; }
        }
        if (w < 0.5f) continue;
        Vector3 p = { s->srcPos[i*3], s->srcPos[i*3 + 1], s->srcPos[i*3 + 2] };
        low = fminf(low, Vector3DotProduct(Vector3Subtract(p, knee), up));
    }
    if (low >= 0)       // no vertices: as long as the bone above it
    {
        int thigh = s->bones[shin].parent;
        if (thigh >= 0) low = -Vector3Distance(knee, (Vector3){ s->bind[thigh].m12, s->bind[thigh].m13, s->bind[thigh].m14 });
    }
    return Vector3Transform(Vector3Add(knee, Vector3Scale(up, low)), s->invBind[shin]);
}

// The node's legs, found again when its model or bone names change; NULL if it has none
static Foot *Get(int id, const FootIKData *fd)
{
    const ModelRes *r = Anim_Model(id);
    if (!r) { FreeFoot(id); return NULL; }
    Foot *f = feet[id];
    if (f && f->gen == Scene_Generation() && f->res == r && f->resVersion == r->version && !strcmp(f->names[0], fd->leftLeg) &&
        !strcmp(f->names[1], fd->rightLeg) && !strcmp(f->names[2], fd->hips))
        return f->ok ? f : NULL;
    bool keep = f && f->gen == Scene_Generation();      // the same node: keep its smoothed values
    if (!f) { f = (Foot *)calloc(1, sizeof(Foot)); if (!f) return NULL; feet[id] = f; }
    if (!keep) *f = (Foot){ .normal = { { 0, 1, 0 }, { 0, 1, 0 } } };
    if (id + 1 > footMax) footMax = id + 1;
    f->gen = Scene_Generation();
    f->res = r;
    f->resVersion = r->version;
    snprintf(f->names[0], OBJ_NAME, "%s", fd->leftLeg);
    snprintf(f->names[1], OBJ_NAME, "%s", fd->rightLeg);
    snprintf(f->names[2], OBJ_NAME, "%s", fd->hips);
    int pelvis, thigh[2], shin[2], foot[2];
    f->ok = Skel_Legs(id, fd->leftLeg, fd->rightLeg, fd->hips, &pelvis, thigh, shin, foot);
    f->ik = (AnimFootIK){ .pelvis = pelvis, .legCount = 2 };
    for (int s = 0; s < 2; s++)
    {
        f->ik.leg[s] = (AnimLegIK){ .hip = thigh[s], .knee = shin[s], .foot = foot[s] };
        if (f->ok && foot[s] < 0) f->ik.leg[s].end = ShinEnd(r, shin[s]);
    }
    if (!f->ok) Anim_SetFootIK(id, NULL);
    return f->ok ? f : NULL;
}

// n turned toward up until it is at most maxDeg from it
static Vector3 LimitSlope(Vector3 n, float maxDeg)
{
    Vector3 up = { 0, 1, 0 };
    float c = Clamp(Vector3DotProduct(n, up), -1, 1), lim = Clamp(maxDeg, 0, 89)*DEG2RAD;
    if (acosf(c) <= lim) return n;
    Vector3 side = Vector3Subtract(n, Vector3Scale(up, c));
    if (Vector3Length(side) < 1e-6f) return up;
    return Vector3Add(Vector3Scale(up, cosf(lim)), Vector3Scale(Vector3Normalize(side), sinf(lim)));
}

// The node that carries the character: the nearest one at or above id with a CharacterController
// (its capsule is not ground, and its being in the air turns foot IK off); id if none
static int CharacterOf(int id)
{
    for (int p = id, d = 0; p >= 0 && d < MAX_OBJECTS; d++)
    {
        const Object *o = Scene_Get(p);
        if (!o) break;
        if (CHARACTER_DATA(o)) return p;
        p = o->parent;
    }
    return id;
}

static void UpdateNode(int id, const FootIKData *fd, float dt)
{
    Foot *f = Get(id, fd);
    if (!f) return;
    int chr = CharacterOf(id);
    const Object *co = Scene_Get(chr);
    float ndt = dt*Time_NodeScale(id);
    float k = fd->speed > 0 ? 1 - expf(-fd->speed*ndt) : 1;
    bool active = !Ragdoll_IsLimp(id) && !(CHARACTER_DATA(co) && Physics_HasBody(chr) && !Character_Grounded(chr));
    float targetW = active ? Clamp(fd->weight, 0, 1) : 0;
    f->weight += (targetW - f->weight)*k;
    if (f->weight < 1e-3f && targetW == 0)
    {
        f->weight = 0;
        f->off[0] = f->off[1] = f->hips = 0;
        f->grounded[0] = f->grounded[1] = false;
        Anim_SetFootIK(id, NULL);
        return;
    }
    Vector3 origin = Scene_WorldPos(id), up = { 0, 1, 0 };
    float step = fmaxf(fd->stepHeight, 0), reach = fmaxf(fd->reach, 0);
    float target[2];
    Vector3 nrm[2];
    for (int s = 0; s < 2; s++)
    {
        const AnimLegIK *L = &f->ik.leg[s];
        Vector3 ankle;
        target[s] = 0; nrm[s] = up; f->grounded[s] = false;
        if (!active || !Anim_AnimatedPoint(id, L->foot >= 0 ? L->foot : L->knee, L->foot >= 0 ? (Vector3){ 0 } : L->end, &ankle)) continue;
        CollisionHit h;
        Ray ray = { { ankle.x, origin.y + step, ankle.z }, { 0, -1, 0 } };
        if (!Physics_RaycastEx(ray, step + reach, 0, chr, &h)) continue;
        f->grounded[s] = true;
        target[s] = Clamp(h.point.y - origin.y, -reach, step);
        if (fd->alignFeet && Vector3LengthSqr(h.normal) > 1e-8f) nrm[s] = LimitSlope(Vector3Normalize(h.normal), fd->maxSlope);
    }
    // The hips go down as far as the lower foot needs (legs can bend shorter, not stretch longer)
    float hips = fminf(0, fminf(target[0], target[1]));
    f->hips += (hips - f->hips)*k;
    for (int s = 0; s < 2; s++)
    {
        f->off[s] += (target[s] - f->off[s])*k;
        f->normal[s] = Vector3Normalize(Vector3Lerp(f->normal[s], nrm[s], k));
    }
    AnimFootIK ik = f->ik;
    float w = f->weight;
    ik.pelvisOffset = (Vector3){ 0, f->hips*w, 0 };
    for (int s = 0; s < 2; s++)
    {
        ik.leg[s].offset = (Vector3){ 0, f->off[s]*w, 0 };
        ik.leg[s].normal = Vector3Normalize(Vector3Lerp(up, f->normal[s], w));
    }
    Anim_SetFootIK(id, &ik);
}

void FootIK_Update(float dt)
{
    int cap = Scene_Capacity();
    for (int id = cap; id < footMax; id++) FreeFoot(id);
    if (footMax > cap) footMax = cap;
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const FootIKData *fd = o ? FOOT_IK_DATA(o) : NULL;
        if (!fd || !ANIMATOR_DATA(o)) { if (id < footMax) FreeFoot(id); continue; }
        UpdateNode(id, fd, dt);
    }
}

bool FootIK_Foot(int id, int side, float *offset, bool *grounded)
{
    const Foot *f = id >= 0 && id < footMax ? feet[id] : NULL;
    if (!f || !f->ok || side < 0 || side > 1) return false;
    if (offset) *offset = f->off[side]*f->weight;
    if (grounded) *grounded = f->grounded[side];
    return true;
}

float FootIK_Hips(int id)
{
    const Foot *f = id >= 0 && id < footMax ? feet[id] : NULL;
    return f && f->ok ? f->hips*f->weight : 0;
}

// ----------------------------------------------------------------------------
// The component
// ----------------------------------------------------------------------------
static const PropDesc propsFootIK[] = {
    { "foot_ik_weight", "Weight", PT_FLOAT, PROP_OFFSET(FootIKData, weight), 0, 1, 0.05f, NULL, 0, 0 },
    { "foot_step_height", "Step Height (m)", PT_FLOAT, PROP_OFFSET(FootIKData, stepHeight), 0, 5, 0.05f, NULL, 0, 0 },
    { "foot_reach", "Reach Down (m)", PT_FLOAT, PROP_OFFSET(FootIKData, reach), 0, 5, 0.05f, NULL, 0, 0 },
    { "foot_speed", "Speed (1/s)", PT_FLOAT, PROP_OFFSET(FootIKData, speed), 0, 100, 0.5f, NULL, 0, 0 },
    { "align_feet", "Align To Slope", PT_BOOL, PROP_OFFSET(FootIKData, alignFeet), 0, 0, 0, NULL, 0, 0 },
    { "foot_max_slope", "Max Tilt (deg)", PT_FLOAT, PROP_OFFSET(FootIKData, maxSlope), 0, 89, 1, NULL, 0, 0 },
    { "left_leg", "Left Thigh", PT_STRING, PROP_OFFSET(FootIKData, leftLeg), 0, 0, 0, NULL, 0, 0 },
    { "right_leg", "Right Thigh", PT_STRING, PROP_OFFSET(FootIKData, rightLeg), 0, 0, 0, NULL, 0, 0 },
    { "hips", "Hips", PT_STRING, PROP_OFFSET(FootIKData, hips), 0, 0, 0, NULL, 0, 0 },
};

static void FootIKDefaults(void *d)
{
    *(FootIKData *)d = (FootIKData){ .weight = 1, .stepHeight = 0.5f, .reach = 0.5f, .speed = 15, .alignFeet = true, .maxSlope = 35 };
}

static int FootIKChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    const ModelRes *r = Anim_Model(o->id);
    if (!r || (strcmp(key, "left_leg") && strcmp(key, "right_leg") && strcmp(key, "hips"))) return 0;
    int n = 0;
    for (int i = 0; i < r->skin->boneCount && n < max; i++) snprintf(out[n++], OBJ_NAME, "%s", r->skin->bones[i].name);
    return n;
}

static void FootIKDescribe(const Object *o, const void *data, char *buf, int size)
{
    const FootIKData *fd = (const FootIKData *)data;
    const ModelRes *r = Anim_Model(o->id);
    if (!ANIMATOR_DATA(o)) { snprintf(buf, size, "Needs an Animator on the same node."); return; }
    if (!r) { snprintf(buf, size, "Needs a skinned Model (a glTF with an armature)."); return; }
    int pelvis, thigh[2], shin[2], foot[2];
    if (!Skel_Legs(o->id, fd->leftLeg, fd->rightLeg, fd->hips, &pelvis, thigh, shin, foot))
    {
        snprintf(buf, size, "No two legs found: choose the left and right thigh bones\n(each with a shin bone below it).");
        return;
    }
    const AnimBone *b = r->skin->bones;
    int n = snprintf(buf, size, "Legs: %s > %s%s%s, %s > %s%s%s", b[thigh[0]].name, b[shin[0]].name, foot[0] >= 0 ? " > " : "", foot[0] >= 0 ? b[foot[0]].name : "",
                     b[thigh[1]].name, b[shin[1]].name, foot[1] >= 0 ? " > " : "", foot[1] >= 0 ? b[foot[1]].name : "");
    if (n >= 0 && n < size) n += snprintf(buf + n, size - n, "\nHips: %s", pelvis >= 0 ? b[pelvis].name : "none (the hips stay up)");
    if (n >= 0 && n < size && (foot[0] < 0 || foot[1] < 0)) snprintf(buf + n, size - n, "\nNo foot bone: the leg ends below the shin; feet do not tilt.");
}

const ComponentInfo Engine_FootIKComponent = {
    .name = "FootIK", .desc = "Plants the feet of the node's animated character on the ground while the game plays: feet step onto slopes and stairs, the hips lower and the knees bend.",
    .size = sizeof(FootIKData), .props = propsFootIK, .propCount = sizeof(propsFootIK)/sizeof(propsFootIK[0]), .addable = true,
    .defaults = FootIKDefaults, .describe = FootIKDescribe, .choices = FootIKChoices,
};
