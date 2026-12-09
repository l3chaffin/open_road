// Editor: the ragdoll tool. Inspector buttons on a Ragdoll (build the parts from the skeleton, fit
// every shape, fix overlaps, clear) and on a part (fit, mirror to the other side, add the part
// below, select the ragdoll); the viewport overlay (the skeleton, every part's shape with overlaps
// in red, each joint's limits); and the rest pose shown while a ragdoll or one of its parts is
// selected, since joints are measured from it. Each operation is one undo step.
#include "editor.h"

// The ragdoll node a selection belongs to (the node itself or a part's parent), -1: none
int RagdollOf(int id)
{
    const Object *o = Scene_Get(id);
    if (!o) return -1;
    if (RAGDOLL_DATA(o)) return id;
    if (RAGDOLL_BONE_DATA(o) && Scene_Get(o->parent) && RAGDOLL_DATA(Scene_Get(o->parent))) return o->parent;
    return -1;
}

void RagdollTool_Update(void)
{
    int rag = playing ? -1 : RagdollOf(sel);
    Anim_SetRestPreview(rag >= 0 && Anim_Model(rag) ? rag : -1);
}

// ----------------------------------------------------------------------------
// Operations (one undo step each: every node under the ragdoll before, and those it made)
// ----------------------------------------------------------------------------
enum { OP_BUILD, OP_FIT_ALL, OP_FIX, OP_CLEAR, OP_FIT, OP_MIRROR, OP_ADD_CHILD };

static void Run(int op, int model, int part)
{
    if (playing) { Log(LOG_WARN_C, "Stop playing before editing the ragdoll."); return; }
    TrackCommit();
    UBegin();
    USnap(model);
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_IsAncestor(model, i)) USnap(i);
    const char *label = "Ragdoll";
    int parts[256], n, result = 0;
    switch (op)
    {
    case OP_BUILD:
        result = Ragdoll_Build(model);
        label = "Build Ragdoll";
        if (result) Log(LOG_INFO_C, "Built %d ragdoll parts for %s. Select a part to tune its shape, joint and place.", result, Scene_Get(model)->name);
        else Log(LOG_WARN_C, "%s has no skeleton to build a ragdoll from.", Scene_Get(model)->name);
        break;
    case OP_FIT_ALL:
        n = Ragdoll_Parts(model, parts, 256);
        for (int i = 0; i < n; i++) result += Ragdoll_FitPart(parts[i]);
        label = "Fit Ragdoll Shapes";
        Log(LOG_INFO_C, "Fitted %d of %d parts to the mesh.", result, n);
        break;
    case OP_FIX:
        result = Ragdoll_FixOverlaps(model);
        label = "Fix Ragdoll Overlaps";
        Log(LOG_INFO_C, result ? "Shrank parts: %d overlapping pair(s) fixed." : "No parts overlap.", result);
        break;
    case OP_CLEAR:
        Ragdoll_Clear(model);
        label = "Clear Ragdoll";
        break;
    case OP_FIT:
        result = Ragdoll_FitPart(part);
        label = "Fit Part Shape";
        if (!result) Log(LOG_WARN_C, "No vertices follow %s's bone: the shape is unchanged.", Scene_Get(part)->name);
        break;
    case OP_MIRROR:
        result = Ragdoll_Mirror(part);
        label = "Mirror Ragdoll Part";
        if (result >= 0) Log(LOG_INFO_C, "Copied %s to %s.", Scene_Get(part)->name, Scene_Get(result)->name);
        else Log(LOG_WARN_C, "%s's bone has no bone on the other side (names like Left/Right, _l/_r, .L/.R).", Scene_Get(part)->name);
        break;
    case OP_ADD_CHILD:
        result = Ragdoll_AddChildPart(part);
        label = "Add Ragdoll Part";
        if (result >= 0) Select(result);
        else Log(LOG_WARN_C, "The bone below %s has a part already, or there is none.", Scene_Get(part)->name);
        break;
    }
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_IsAncestor(model, i)) USnapNew(i);
    if (!Scene_Get(sel)) sel = Scene_Get(model) ? model : -1;
    UCommit(label);
    TrackReset();
}

// ----------------------------------------------------------------------------
// Inspector
// ----------------------------------------------------------------------------
static bool Btn(int uid, float x, float y, float w, const char *text) { return UI_Button(uid, (Rectangle){ x, y, w, 26 }, text, false) && !playing; }

float DrawRagdollTools(const Object *o, Rectangle area, float cy)
{
    float x = area.x + 12, w = area.width - 24, bw = (w - 4)/2;
    int id = o->id;
    if (RAGDOLL_DATA(o))
    {
        if (!Anim_Model(id)) return cy;
        UI_Text(playing ? "Ragdoll tool (stop playing to use it)" : "Ragdoll tool: the model shows its rest pose", x, cy + 4, 13, COL_DIM);
        cy += 22;
        int parts[64];
        bool any = Ragdoll_Parts(id, parts, 64) > 0;
        if (Btn(0x6600, x, cy, bw, any ? "Rebuild Ragdoll" : "Build Ragdoll")) Run(OP_BUILD, id, -1);
        if (Btn(0x6601, x + bw + 4, cy, bw, "Fit All Shapes") && any) Run(OP_FIT_ALL, id, -1);
        cy += 30;
        if (Btn(0x6602, x, cy, bw, "Fix Overlaps") && any) Run(OP_FIX, id, -1);
        if (Btn(0x6603, x + bw + 4, cy, bw, "Clear Parts") && any) Run(OP_CLEAR, id, -1);
        cy += 32;
    }
    else if (RAGDOLL_BONE_DATA(o) && RagdollOf(id) >= 0)
    {
        UI_Text(playing ? "Ragdoll part (stop playing to use it)" : "Ragdoll part: move or turn the node to place it", x, cy + 4, 13, COL_DIM);
        cy += 22;
        if (Btn(0x6610, x, cy, bw, "Fit Shape to Mesh")) Run(OP_FIT, o->parent, id);
        if (Btn(0x6611, x + bw + 4, cy, bw, "Mirror to Other Side")) Run(OP_MIRROR, o->parent, id);
        cy += 30;
        if (Btn(0x6612, x, cy, bw, "Add Part Below")) Run(OP_ADD_CHILD, o->parent, id);
        if (UI_Button(0x6613, (Rectangle){ x + bw + 4, cy, bw, 26 }, "Select Ragdoll", false)) { Select(o->parent); scrollToSel = true; }
        cy += 32;
    }
    return cy;
}

// ----------------------------------------------------------------------------
// Viewport overlay
// ----------------------------------------------------------------------------
static void Line3(Vector3 a, Vector3 b, float w, Color c)
{
    Vector2 sa, sb;
    if (W2S(a, &sa) && W2S(b, &sb)) DrawLineEx(sa, sb, w, c);
}

static void Shape(int part, Color c, float width)
{
    static Vector3 pts[256];
    int n = Collision_Wireframe(part, pts, 256);
    for (int k = 0; k + 1 < n; k += 2) Line3(pts[k], pts[k + 1], width, c);
}

// Two unit vectors across axis
static void Across(Vector3 axis, Vector3 hint, Vector3 *u, Vector3 *v)
{
    *u = Vector3Subtract(hint, Vector3Scale(axis, Vector3DotProduct(hint, axis)));
    if (Vector3Length(*u) < 1e-3f) *u = Vector3CrossProduct(axis, fabsf(axis.y) < 0.9f ? (Vector3){ 0, 1, 0 } : (Vector3){ 1, 0, 0 });
    *u = Vector3Normalize(*u);
    *v = Vector3CrossProduct(axis, *u);
}

// A part's joint, sized to the part: the pivot; a hinge's arc; a ball's cone and twist range
static void JointLimits(int part, float size, bool bright)
{
    const JointData *jd = JOINT_DATA(Scene_Get(part));
    Vector3 pivot, axis;
    if (!jd || !Joint_Frame(part, &pivot, &axis)) return;
    Color c = bright ? (Color){ 255, 200, 110, 255 } : (Color){ 240, 180, 90, 170 };
    Matrix w = Scene_World(part);
    Vector3 nodeAxes[3] = { { w.m0, w.m1, w.m2 }, { w.m4, w.m5, w.m6 }, { w.m8, w.m9, w.m10 } };
    int ax = jd->axis >= 0 && jd->axis < 3 ? jd->axis : 1;
    Vector3 u, v;
    Across(axis, Vector3Normalize(nodeAxes[(ax + 1) % 3]), &u, &v);
    if (jd->type == JOINT_HINGE)
    {
        Line3(Vector3Subtract(pivot, Vector3Scale(axis, size*0.4f)), Vector3Add(pivot, Vector3Scale(axis, size*0.4f)), 2, c);
        if (jd->useLimit)
        {
            // Angle 0 points along the part (its Y axis, or Z for a Y hinge)
            Vector3 zero = Vector3Normalize(nodeAxes[ax == 1 ? 2 : 1]);
            float lo = fminf(jd->limitMin, jd->limitMax)*DEG2RAD, hi = fmaxf(jd->limitMin, jd->limitMax)*DEG2RAD;
            Vector3 prev = { 0 };
            for (int k = 0; k <= 20; k++)
            {
                Vector3 p = Vector3Add(pivot, Vector3Scale(Vector3RotateByAxisAngle(zero, axis, lo + (hi - lo)*k/20), size));
                if (k == 0 || k == 20) Line3(pivot, p, 1.5f, c);
                if (k > 0) Line3(prev, p, 1.5f, c);
                prev = p;
            }
        }
    }
    else if (jd->type == JOINT_BALL)
    {
        Line3(pivot, Vector3Add(pivot, Vector3Scale(axis, size)), 2, c);
        if (jd->useLimit)
        {
            float a = Clamp(fabsf(jd->limitMax), 0, 180)*DEG2RAD;
            Vector3 center = Vector3Add(pivot, Vector3Scale(axis, size*cosf(a)));
            float r = size*sinf(a);
            Vector3 prev = { 0 };
            for (int k = 0; k <= 24; k++)
            {
                float t = 2*PI*k/24;
                Vector3 p = Vector3Add(center, Vector3Add(Vector3Scale(u, cosf(t)*r), Vector3Scale(v, sinf(t)*r)));
                if (k % 6 == 0) Line3(pivot, p, 1, c);
                if (k > 0) Line3(prev, p, 1.5f, c);
                prev = p;
            }
        }
        if (jd->useTwist)
        {
            float lo = fminf(jd->twistMin, jd->twistMax)*DEG2RAD, hi = fmaxf(jd->twistMin, jd->twistMax)*DEG2RAD;
            Vector3 base = Vector3Add(pivot, Vector3Scale(axis, size*0.35f)), prev = { 0 };
            Color tc = { 120, 210, 255, bright ? 255 : 170 };
            for (int k = 0; k <= 16; k++)
            {
                Vector3 p = Vector3Add(base, Vector3Scale(Vector3RotateByAxisAngle(u, axis, lo + (hi - lo)*k/16), size*0.35f));
                if (k == 0 || k == 16) Line3(base, p, 1, tc);
                if (k > 0) Line3(prev, p, 1.5f, tc);
                prev = p;
            }
        }
    }
    Vector2 s;
    if (W2S(pivot, &s)) DrawCircleV(s, bright ? 4.5f : 3.5f, c);
}

void DrawRagdoll(int selId)
{
    int model = RagdollOf(selId);
    const ModelRes *r = model >= 0 ? Anim_Model(model) : NULL;
    if (!r || !Scene_EffectiveVisible(model)) return;
    // The skeleton, faint, under the parts
    const ModelSkin *s = r->skin;
    for (int b = 0; b < s->boneCount; b++)
    {
        Matrix w, pw;
        if (s->bones[b].parent < 0 || !Anim_BoneWorld(model, b, &w) || !Anim_BoneWorld(model, s->bones[b].parent, &pw)) continue;
        Line3((Vector3){ pw.m12, pw.m13, pw.m14 }, (Vector3){ w.m12, w.m13, w.m14 }, 1.5f, (Color){ 230, 150, 70, 120 });
    }
    int parts[64], pairs[128];
    int n = Ragdoll_Parts(model, parts, 64);
    int over = Ragdoll_Overlaps(model, pairs, 64);
    bool selfCollide = RAGDOLL_DATA(Scene_Get(model))->selfCollide;
    for (int i = 0; i < n; i++)
    {
        bool overlaps = false;
        for (int k = 0; k < over && k < 64 && !overlaps; k++) overlaps = pairs[2*k] == parts[i] || pairs[2*k + 1] == parts[i];
        bool picked = parts[i] == selId;
        // Overlaps matter when parts collide with each other: red then, orange otherwise
        Color c = overlaps ? (selfCollide ? (Color){ 255, 70, 60, 255 } : (Color){ 255, 140, 60, 220 })
                : picked ? (Color){ 120, 240, 255, 255 } : (Color){ 80, 200, 240, 150 };
        Shape(parts[i], c, picked ? 2.0f : 1.2f);
        const ColliderData *cd = COLLIDER_DATA(Scene_Get(parts[i]));
        float size = cd ? Clamp(fmaxf(cd->size.y, cd->size.x)*0.45f, 0.06f, 0.35f) : 0.12f;
        JointLimits(parts[i], size, picked || selId == model);
    }
}
