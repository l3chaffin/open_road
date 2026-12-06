// Editor: the move / rotate / scale gizmo, and selection boxes, colliders and skeletons
#include "editor.h"

// ----------------------------------------------------------------------------
// Gizmo
// ----------------------------------------------------------------------------
GizmoDrag gd;
int hoverMode = GZ_NONE, hoverAxis = -1;
const Color axisCol[3] = { COL_AXIS_X, COL_AXIS_Y, COL_AXIS_Z };

static bool GizmoFrame(Vector3 *origin, Vector3 axes[3], float *size)
{
    Object *o = Scene_Get(sel);
    if (!o || !Scene_Class(o->cls)->hasTransform || playing) return false;
    Matrix w = Scene_World(sel);
    *origin = (Vector3){ w.m12, w.m13, w.m14 };
    if (localSpace)
    {
        axes[0] = Vector3Normalize((Vector3){ w.m0, w.m1, w.m2 });
        axes[1] = Vector3Normalize((Vector3){ w.m4, w.m5, w.m6 });
        axes[2] = Vector3Normalize((Vector3){ w.m8, w.m9, w.m10 });
    }
    else { axes[0] = (Vector3){ 1, 0, 0 }; axes[1] = (Vector3){ 0, 1, 0 }; axes[2] = (Vector3){ 0, 0, 1 }; }
    float dist = Vector3Distance(cam.position, *origin);
    *size = dist*0.17f*(700.0f/fmaxf(vpRect.height, 200));
    return dist > 0.3f;
}

static float SegDist(Vector2 p, Vector2 a, Vector2 b)
{
    Vector2 ab = Vector2Subtract(b, a);
    float t = Clamp(Vector2DotProduct(Vector2Subtract(p, a), ab)/fmaxf(Vector2DotProduct(ab, ab), 1e-6f), 0, 1);
    return Vector2Distance(p, Vector2Add(a, Vector2Scale(ab, t)));
}

static bool ShowMove(void) { return tool == TOOL_MOVE || tool == TOOL_SELECT; }
static bool ShowRotate(void) { return tool == TOOL_ROTATE || tool == TOOL_SELECT; }
static bool ShowScale(void) { return tool == TOOL_SCALE; }

static void RingPoint(Vector3 o, Vector3 axes[3], int i, float r, float a, Vector3 *out)
{
    Vector3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
    *out = Vector3Add(o, Vector3Add(Vector3Scale(u, cosf(a)*r), Vector3Scale(v, sinf(a)*r)));
}

void GizmoHitTest(Vector2 m, int *mode, int *axis)
{
    *mode = GZ_NONE; *axis = -1;
    Vector3 o, ax[3]; float s;
    if (!GizmoFrame(&o, ax, &s)) return;
    Vector2 so; if (!W2S(o, &so)) return;
    float best = 9.0f;
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(o, Vector3Scale(ax[i], s)), &tip)) continue;
            float d = SegDist(m, Vector2Add(so, Vector2Scale(Vector2Subtract(tip, so), 0.15f)), tip);
            if (d < best) { best = d; *mode = ShowMove() ? GZ_MOVE_AXIS : GZ_SCALE_AXIS; *axis = i; }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector3 u = ax[(i + 1) % 3], v = ax[(i + 2) % 3];
            Vector3 q[4] = { Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.22f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.22f))),
                             Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.42f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.42f))) };
            Vector2 p[4]; bool ok = true;
            for (int k = 0; k < 4; k++) ok &= W2S(q[k], &p[k]);
            if (ok && (CheckCollisionPointTriangle(m, p[0], p[1], p[2]) || CheckCollisionPointTriangle(m, p[0], p[2], p[3]) ||
                       CheckCollisionPointTriangle(m, p[0], p[2], p[1]) || CheckCollisionPointTriangle(m, p[0], p[3], p[2]))) { *mode = GZ_MOVE_PLANE; *axis = i; return; }
        }
    }
    if (ShowRotate())
    {
        float r = s*(tool == TOOL_SELECT ? 0.78f : 0.9f);
        best = 7.0f;
        for (int i = 0; i < 3; i++)
        {
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 48; k++)
            {
                Vector3 p3; RingPoint(o, ax, i, r, k*2*PI/48, &p3);
                Vector2 p; bool vis = W2S(p3, &p);
                if (vis && havePrev) { float d = SegDist(m, prev, p); if (d < best) { best = d; *mode = GZ_ROTATE; *axis = i; } }
                prev = p; havePrev = vis;
            }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowScale() && Vector2Distance(m, so) < 10) { *mode = GZ_SCALE_UNIFORM; *axis = -1; }
}

static float AxisParam(Ray r, Vector3 o, Vector3 a, bool *ok)
{
    Vector3 w0 = Vector3Subtract(r.position, o);
    float b = Vector3DotProduct(r.direction, a), d = Vector3DotProduct(r.direction, w0), e = Vector3DotProduct(a, w0);
    float denom = 1.0f - b*b;
    *ok = fabsf(denom) > 1e-4f;
    if (!*ok) return 0;
    return (e - b*d)/denom;
}

static bool RayPlane(Ray r, Vector3 o, Vector3 n, Vector3 *hit)
{
    float dn = Vector3DotProduct(r.direction, n);
    if (fabsf(dn) < 1e-4f) return false;
    float t = Vector3DotProduct(Vector3Subtract(o, r.position), n)/dn;
    if (t < 0) return false;
    *hit = Vector3Add(r.position, Vector3Scale(r.direction, t));
    return true;
}

static float SnapF(float v, float step) { return roundf(v/step)*step; }

void GizmoBegin(int mode, int axis)
{
    Object *o = Scene_Get(sel);
    float s;
    memset(&gd, 0, sizeof(gd));
    GizmoFrame(&gd.origin, gd.axes, &s);
    gd.mode = mode; gd.axis = axis;
    gd.startPos = o->pos; gd.startRot = o->rot; gd.startScale = o->scale;
    gd.parentWorld = Scene_Get(o->parent) ? Scene_World(o->parent) : MatrixIdentity();
    gd.startUnsnapped = Vector3Transform(o->pos, gd.parentWorld);
    Ray r = MouseRay();
    bool ok;
    switch (mode)
    {
        case GZ_MOVE_AXIS: case GZ_SCALE_AXIS: gd.t0 = AxisParam(r, gd.origin, gd.axes[axis], &ok); break;
        case GZ_MOVE_PLANE: RayPlane(r, gd.origin, gd.axes[axis], &gd.h0); break;
        case GZ_ROTATE:
        {
            Vector3 h;
            if (RayPlane(r, gd.origin, gd.axes[axis], &h)) gd.v0 = Vector3Normalize(Vector3Subtract(h, gd.origin));
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            gd.a0 = atan2f(m.y - so.y, m.x - so.x);
        } break;
        case GZ_SCALE_UNIFORM: { Vector2 so; W2S(gd.origin, &so); gd.d0 = fmaxf(Vector2Distance(GetMousePosition(), so), 4); } break;
    }
    if (mode == GZ_MOVE_AXIS || mode == GZ_MOVE_PLANE) snprintf(trackLabel, sizeof(trackLabel), "Move");
    if (mode == GZ_ROTATE) snprintf(trackLabel, sizeof(trackLabel), "Rotate");
    if (mode == GZ_SCALE_AXIS || mode == GZ_SCALE_UNIFORM) snprintf(trackLabel, sizeof(trackLabel), "Scale");
}

void GizmoUpdate(void)
{
    Object *o = Scene_Get(sel);
    if (!o) { gd.mode = GZ_NONE; return; }
    bool snap = snapOn ^ (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL));
    Ray r = MouseRay();
    Matrix pinv = MatrixInvert(gd.parentWorld);
    bool ok;
    if (gd.mode == GZ_MOVE_AXIS || gd.mode == GZ_MOVE_PLANE)
    {
        Vector3 delta = { 0 };
        if (gd.mode == GZ_MOVE_AXIS)
        {
            float t = AxisParam(r, gd.origin, gd.axes[gd.axis], &ok);
            if (!ok) return;
            float d = t - gd.t0;
            if (snap) d = SnapF(d, 1.0f);
            delta = Vector3Scale(gd.axes[gd.axis], d);
        }
        else
        {
            Vector3 h; if (!RayPlane(r, gd.origin, gd.axes[gd.axis], &h)) return;
            delta = Vector3Subtract(h, gd.h0);
            if (snap) { for (int k = 0; k < 3; k++) if (k != gd.axis) { float d = Vector3DotProduct(delta, gd.axes[k]); delta = Vector3Add(delta, Vector3Scale(gd.axes[k], SnapF(d, 1.0f) - d)); } }
            if (Vector3Length(delta) > 3000) return;
        }
        o->pos = Vector3Transform(Vector3Add(gd.startUnsnapped, delta), pinv);
    }
    else if (gd.mode == GZ_ROTATE)
    {
        float ang;
        Vector3 h;
        Vector3 n = gd.axes[gd.axis];
        if (fabsf(Vector3DotProduct(r.direction, n)) > 0.08f && Vector3Length(gd.v0) > 0.5f && RayPlane(r, gd.origin, n, &h))
        {
            Vector3 v = Vector3Normalize(Vector3Subtract(h, gd.origin));
            ang = atan2f(Vector3DotProduct(Vector3CrossProduct(gd.v0, v), n), Vector3DotProduct(gd.v0, v));
        }
        else
        {
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            ang = -(atan2f(m.y - so.y, m.x - so.x) - gd.a0);
            if (Vector3DotProduct(n, Vector3Subtract(cam.position, gd.origin)) < 0) ang = -ang;
        }
        if (snap) ang = SnapF(ang*RAD2DEG, 15.0f)*DEG2RAD;
        Matrix R0 = RotYXZ(gd.startRot), R1;
        if (localSpace) R1 = MatrixMultiply(MatrixRotate((Vector3){ gd.axis == 0, gd.axis == 1, gd.axis == 2 }, ang), R0);
        else
        {
            Vector3 ap = { n.x*pinv.m0 + n.y*pinv.m4 + n.z*pinv.m8, n.x*pinv.m1 + n.y*pinv.m5 + n.z*pinv.m9, n.x*pinv.m2 + n.y*pinv.m6 + n.z*pinv.m10 };
            R1 = MatrixMultiply(R0, MatrixRotate(Vector3Normalize(ap), ang));
        }
        Vector3 e = EulerYXZFromMatrix(R1);
        if (gd.axis == 1 && !localSpace && fabsf(gd.startRot.x) < 0.01f && fabsf(gd.startRot.z) < 0.01f)
            e = (Vector3){ gd.startRot.x, gd.startRot.y + ang*RAD2DEG, gd.startRot.z };   // keep yaw-only rotations clean
        o->rot = e;
    }
    else if (gd.mode == GZ_SCALE_AXIS)
    {
        float t = AxisParam(r, gd.origin, gd.axes[gd.axis], &ok);
        if (!ok || fabsf(gd.t0) < 1e-4f) return;
        float f = t/gd.t0;
        if (snap) f = SnapF(f, 0.1f);
        float *sc = &o->scale.x;
        const float *ss = &gd.startScale.x;
        sc[gd.axis] = ss[gd.axis]*f;
        if (fabsf(sc[gd.axis]) < 0.01f) sc[gd.axis] = 0.01f;
    }
    else if (gd.mode == GZ_SCALE_UNIFORM)
    {
        Vector2 so; W2S(gd.origin, &so);
        float f = Vector2Distance(GetMousePosition(), so)/gd.d0;
        if (snap) f = SnapF(f, 0.1f);
        f = fmaxf(f, 0.01f);
        o->scale = Vector3Scale(gd.startScale, f);
    }
}

void GizmoCancel(void)
{
    Object *o = Scene_Get(sel);
    if (o) { o->pos = gd.startPos; o->rot = gd.startRot; o->scale = gd.startScale; }
    gd.mode = GZ_NONE;
}

void DrawGizmo(void)
{
    Vector3 o, ax[3]; float s;
    if (!GizmoFrame(&o, ax, &s)) return;
    Vector2 so; if (!W2S(o, &so)) return;
    Color hi = { 255, 225, 110, 255 };
    int am = gd.mode != GZ_NONE ? gd.mode : hoverMode, aa = gd.mode != GZ_NONE ? gd.axis : hoverAxis;
    if (ShowRotate())
    {
        float r = s*(tool == TOOL_SELECT ? 0.78f : 0.9f);
        for (int i = 0; i < 3; i++)
        {
            Color c = (am == GZ_ROTATE && aa == i) ? hi : axisCol[i];
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 64; k++)
            {
                Vector3 p3; RingPoint(o, ax, i, r, k*2*PI/64, &p3);
                // dim the back half of the ring
                bool front = Vector3DotProduct(Vector3Subtract(p3, o), Vector3Subtract(cam.position, o)) > -0.05f*r;
                Vector2 p; bool vis = W2S(p3, &p);
                if (vis && havePrev) DrawLineEx(prev, p, front ? 2.6f : 1.2f, front ? c : Fade(c, 0.35f));
                prev = p; havePrev = vis;
            }
        }
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector3 u = ax[(i + 1) % 3], v = ax[(i + 2) % 3];
            Vector3 q[4] = { Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.22f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.22f))),
                             Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.42f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.42f))) };
            Vector2 p[4]; bool ok = true;
            for (int k = 0; k < 4; k++) ok &= W2S(q[k], &p[k]);
            if (!ok) continue;
            Color c = (am == GZ_MOVE_PLANE && aa == i) ? hi : axisCol[i];
            Color f = Fade(c, (am == GZ_MOVE_PLANE && aa == i) ? 0.6f : 0.3f);
            DrawTriangle(p[0], p[1], p[2], f); DrawTriangle(p[0], p[2], p[1], f);
            DrawTriangle(p[0], p[2], p[3], f); DrawTriangle(p[0], p[3], p[2], f);
            for (int k = 0; k < 4; k++) DrawLineEx(p[k], p[(k + 1) % 4], 1.5f, c);
        }
    }
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(o, Vector3Scale(ax[i], s)), &tip)) continue;
            bool h = (am == GZ_MOVE_AXIS || am == GZ_SCALE_AXIS) && aa == i;
            Color c = h ? hi : axisCol[i];
            Vector2 st = Vector2Add(so, Vector2Scale(Vector2Subtract(tip, so), 0.12f));
            if (ShowMove()) Arrow(st, Vector2Subtract(tip, Vector2Scale(Vector2Normalize(Vector2Subtract(tip, so)), 8)), 3.0f, c);
            else { DrawLineEx(st, tip, 3.0f, c); DrawRectangle((int)tip.x - 5, (int)tip.y - 5, 10, 10, c); }
        }
    }
    if (ShowScale()) DrawRectangle((int)so.x - 6, (int)so.y - 6, 12, 12, am == GZ_SCALE_UNIFORM ? hi : (Color){ 220, 220, 220, 255 });
}

void DrawSelectionBox(int id, Color c)
{
    BoundingBox b = Scene_SubtreeBounds(id);
    Matrix w = Scene_World(id);
    Vector3 corner[8];
    for (int i = 0; i < 8; i++)
        corner[i] = Vector3Transform((Vector3){ (i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z }, w);
    static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    // the whole box as a thin outline, with a small square on each corner
    for (int e = 0; e < 12; e++)
    {
        Vector2 pa, pb;
        if (W2S(corner[edges[e][0]], &pa) && W2S(corner[edges[e][1]], &pb)) DrawLineEx(pa, pb, 1.5f, Fade(c, 0.8f));
    }
    for (int i = 0; i < 8; i++)
    {
        Vector2 p;
        if (W2S(corner[i], &p)) { DrawRectangle((int)p.x - 3, (int)p.y - 3, 6, 6, c); DrawRectangleLines((int)p.x - 3, (int)p.y - 3, 6, 6, COL_BORDER); }
    }
}

// The colliders of a node and everything below it, as wireframes: solid ones cyan, triggers
// yellow, disabled ones grey
void DrawColliders(int id)
{
    static Vector3 pts[256];
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
        if (!cd || (i != id && !Scene_IsAncestor(id, i)) || !Scene_EffectiveVisible(i)) continue;
        Color c = !cd->enabled ? (Color){ 150, 150, 150, 160 } : cd->trigger ? (Color){ 255, 215, 70, 255 } : (Color){ 80, 220, 255, 255 };
        int n = Collision_Wireframe(i, pts, 256);
        for (int k = 0; k + 1 < n; k += 2)
        {
            Vector2 a, b;
            if (W2S(pts[k], &a) && W2S(pts[k + 1], &b)) DrawLineEx(a, b, 1.5f, c);
        }
    }
}

// The skeletons of the animated models in a node's subtree: a line from each bone to its parent,
// a dot on each joint (the bones of the selected node brighter)
void DrawSkeletons(int id)
{
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const ModelRes *r = Scene_Get(i) ? Anim_Model(i) : NULL;
        if (!r || (i != id && !Scene_IsAncestor(id, i)) || !Scene_EffectiveVisible(i)) continue;
        Color c = i == id ? (Color){ 255, 170, 60, 255 } : (Color){ 230, 150, 70, 170 };
        const ModelSkin *s = r->skin;
        for (int b = 0; b < s->boneCount; b++)
        {
            Matrix w, pw;
            Vector2 a, pa;
            if (!Anim_BoneWorld(i, b, &w) || !W2S((Vector3){ w.m12, w.m13, w.m14 }, &a)) continue;
            if (s->bones[b].parent >= 0 && Anim_BoneWorld(i, s->bones[b].parent, &pw) && W2S((Vector3){ pw.m12, pw.m13, pw.m14 }, &pa))
                DrawLineEx(pa, a, 2, c);
            DrawCircleV(a, 3.5f, c);
            DrawCircleLinesV(a, 3.5f, COL_BORDER);
        }
    }
}
