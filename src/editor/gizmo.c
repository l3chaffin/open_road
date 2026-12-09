// Editor: the move / rotate / scale gizmo, and selection boxes, colliders and skeletons
#include "editor.h"

// ----------------------------------------------------------------------------
// Gizmo
// ----------------------------------------------------------------------------
GizmoDrag gd;                                   // the drag in progress (gd.mode GZ_NONE: none)
int hoverMode = GZ_NONE, hoverAxis = -1;        // the handle under the mouse
const Color axisCol[3] = { COL_AXIS_X, COL_AXIS_Y, COL_AXIS_Z };

// Where the gizmo of the selected node is: its origin, its three axes (the node's own in local
// space, else the world's) and its size in world units (a constant size on screen).
// False when there is no gizmo (no selection, no transform, playing, or the camera is inside it).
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

// Distance from point p to the segment a-b (screen space)
static float SegDist(Vector2 p, Vector2 a, Vector2 b)
{
    Vector2 ab = Vector2Subtract(b, a);
    float t = Clamp(Vector2DotProduct(Vector2Subtract(p, a), ab)/fmaxf(Vector2DotProduct(ab, ab), 1e-6f), 0, 1);
    return Vector2Distance(p, Vector2Add(a, Vector2Scale(ab, t)));
}

static bool ShowMove(void) { return tool == TOOL_MOVE || tool == TOOL_SELECT; }
static bool ShowRotate(void) { return tool == TOOL_ROTATE || tool == TOOL_SELECT; }
static bool ShowScale(void) { return tool == TOOL_SCALE; }

// Radius of the rotate rings (smaller in the Select tool, where they sit around the move arrows)
static float RingRadius(float size) { return size*(tool == TOOL_SELECT ? 0.78f : 0.9f); }

// The point at angle a (radians) on the rotate ring of axis i: the ring lies in the plane of the other two axes
static Vector3 RingPoint(Vector3 origin, const Vector3 axes[3], int i, float radius, float a)
{
    Vector3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
    return Vector3Add(origin, Vector3Add(Vector3Scale(u, cosf(a)*radius), Vector3Scale(v, sinf(a)*radius)));
}

// The move-in-a-plane handle of axis i (the plane of the other two axes) as a screen quad.
// False when a corner is behind the camera.
static bool PlaneHandle(Vector3 origin, const Vector3 axes[3], int i, float size, Vector2 quad[4])
{
    Vector3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
    const float nearEdge = 0.22f, farEdge = 0.42f;  // fractions of the gizmo size
    const float cu[4] = { nearEdge, farEdge, farEdge, nearEdge }, cv[4] = { nearEdge, nearEdge, farEdge, farEdge };
    bool onScreen = true;
    for (int k = 0; k < 4; k++)
        onScreen &= W2S(Vector3Add(origin, Vector3Add(Vector3Scale(u, size*cu[k]), Vector3Scale(v, size*cv[k]))), &quad[k]);
    return onScreen;
}

// The gizmo handle under the mouse: the closest arrow, then a plane square, then the closest ring,
// then the uniform scale box (GZ_NONE, -1: none)
void GizmoHitTest(Vector2 mouse, int *mode, int *axis)
{
    *mode = GZ_NONE; *axis = -1;
    Vector3 origin, axes[3]; float size;
    if (!GizmoFrame(&origin, axes, &size)) return;
    Vector2 originScreen; if (!W2S(origin, &originScreen)) return;
    float best = 9.0f;                              // pixels: the farthest the mouse can be from a handle
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(origin, Vector3Scale(axes[i], size)), &tip)) continue;
            float d = SegDist(mouse, Vector2Add(originScreen, Vector2Scale(Vector2Subtract(tip, originScreen), 0.15f)), tip);
            if (d < best) { best = d; *mode = ShowMove() ? GZ_MOVE_AXIS : GZ_SCALE_AXIS; *axis = i; }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 q[4];
            // both windings: the quad may face away from the camera
            if (PlaneHandle(origin, axes, i, size, q) && (CheckCollisionPointTriangle(mouse, q[0], q[1], q[2]) || CheckCollisionPointTriangle(mouse, q[0], q[2], q[3]) ||
                                                          CheckCollisionPointTriangle(mouse, q[0], q[2], q[1]) || CheckCollisionPointTriangle(mouse, q[0], q[3], q[2]))) { *mode = GZ_MOVE_PLANE; *axis = i; return; }
        }
    }
    if (ShowRotate())
    {
        float radius = RingRadius(size);
        best = 7.0f;
        for (int i = 0; i < 3; i++)
        {
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 48; k++)           // the ring as 48 screen segments
            {
                Vector2 p; bool visible = W2S(RingPoint(origin, axes, i, radius, k*2*PI/48), &p);
                if (visible && havePrev) { float d = SegDist(mouse, prev, p); if (d < best) { best = d; *mode = GZ_ROTATE; *axis = i; } }
                prev = p; havePrev = visible;
            }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowScale() && Vector2Distance(mouse, originScreen) < 10) { *mode = GZ_SCALE_UNIFORM; *axis = -1; }
}

// Where along the line through o in direction a (unit) it passes closest to the ray, as a distance from o.
// ok is false when the ray is parallel to the line.
static float AxisParam(Ray r, Vector3 o, Vector3 a, bool *ok)
{
    Vector3 w0 = Vector3Subtract(r.position, o);
    float b = Vector3DotProduct(r.direction, a), d = Vector3DotProduct(r.direction, w0), e = Vector3DotProduct(a, w0);
    float denom = 1.0f - b*b;
    *ok = fabsf(denom) > 1e-4f;
    if (!*ok) return 0;
    return (e - b*d)/denom;
}

// Where the ray hits the plane through o with normal n (false: parallel, or behind the ray)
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

// Start dragging a handle (GizmoHitTest's mode and axis): record the node's state and the grab point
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
        case GZ_MOVE_AXIS: case GZ_SCALE_AXIS: gd.startAxisParam = AxisParam(r, gd.origin, gd.axes[axis], &ok); break;
        case GZ_MOVE_PLANE: RayPlane(r, gd.origin, gd.axes[axis], &gd.startPlaneHit); break;
        case GZ_ROTATE:
        {
            Vector3 h;
            if (RayPlane(r, gd.origin, gd.axes[axis], &h)) gd.startRingDir = Vector3Normalize(Vector3Subtract(h, gd.origin));
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            gd.startMouseAngle = atan2f(m.y - so.y, m.x - so.x);
        } break;
        case GZ_SCALE_UNIFORM: { Vector2 so; W2S(gd.origin, &so); gd.startMouseDist = fmaxf(Vector2Distance(GetMousePosition(), so), 4); } break;
    }
    if (mode == GZ_MOVE_AXIS || mode == GZ_MOVE_PLANE) snprintf(trackLabel, sizeof(trackLabel), "Move");
    if (mode == GZ_ROTATE) snprintf(trackLabel, sizeof(trackLabel), "Rotate");
    if (mode == GZ_SCALE_AXIS || mode == GZ_SCALE_UNIFORM) snprintf(trackLabel, sizeof(trackLabel), "Scale");
}

// Move, rotate or scale the node from where the mouse is now (snapping: snapOn, Ctrl inverts it)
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
            float d = t - gd.startAxisParam;
            if (snap) d = SnapF(d, 1.0f);
            delta = Vector3Scale(gd.axes[gd.axis], d);
        }
        else
        {
            Vector3 h; if (!RayPlane(r, gd.origin, gd.axes[gd.axis], &h)) return;
            delta = Vector3Subtract(h, gd.startPlaneHit);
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
        if (fabsf(Vector3DotProduct(r.direction, n)) > 0.08f && Vector3Length(gd.startRingDir) > 0.5f && RayPlane(r, gd.origin, n, &h))
        {
            Vector3 v = Vector3Normalize(Vector3Subtract(h, gd.origin));
            ang = atan2f(Vector3DotProduct(Vector3CrossProduct(gd.startRingDir, v), n), Vector3DotProduct(gd.startRingDir, v));
        }
        else
        {
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            ang = -(atan2f(m.y - so.y, m.x - so.x) - gd.startMouseAngle);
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
        if (!ok || fabsf(gd.startAxisParam) < 1e-4f) return;
        float f = t/gd.startAxisParam;
        if (snap) f = SnapF(f, 0.1f);
        float *sc = &o->scale.x;
        const float *ss = &gd.startScale.x;
        sc[gd.axis] = ss[gd.axis]*f;
        if (fabsf(sc[gd.axis]) < 0.01f) sc[gd.axis] = 0.01f;
    }
    else if (gd.mode == GZ_SCALE_UNIFORM)
    {
        Vector2 so; W2S(gd.origin, &so);
        float f = Vector2Distance(GetMousePosition(), so)/gd.startMouseDist;
        if (snap) f = SnapF(f, 0.1f);
        f = fmaxf(f, 0.01f);
        o->scale = Vector3Scale(gd.startScale, f);
    }
}

// Put the node back as it was when the drag started
void GizmoCancel(void)
{
    Object *o = Scene_Get(sel);
    if (o) { o->pos = gd.startPos; o->rot = gd.startRot; o->scale = gd.startScale; }
    gd.mode = GZ_NONE;
}

// The gizmo of the selected node, the handle being dragged (else the one under the mouse) highlighted
void DrawGizmo(void)
{
    Vector3 origin, axes[3]; float size;
    if (!GizmoFrame(&origin, axes, &size)) return;
    Vector2 originScreen; if (!W2S(origin, &originScreen)) return;
    Color highlight = { 255, 225, 110, 255 };
    int activeMode = gd.mode != GZ_NONE ? gd.mode : hoverMode, activeAxis = gd.mode != GZ_NONE ? gd.axis : hoverAxis;
    if (ShowRotate())
    {
        float radius = RingRadius(size);
        for (int i = 0; i < 3; i++)
        {
            Color c = (activeMode == GZ_ROTATE && activeAxis == i) ? highlight : axisCol[i];
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 64; k++)
            {
                Vector3 p3 = RingPoint(origin, axes, i, radius, k*2*PI/64);
                // dim the back half of the ring
                bool front = Vector3DotProduct(Vector3Subtract(p3, origin), Vector3Subtract(cam.position, origin)) > -0.05f*radius;
                Vector2 p; bool visible = W2S(p3, &p);
                if (visible && havePrev) DrawLineEx(prev, p, front ? 2.6f : 1.2f, front ? c : Fade(c, 0.35f));
                prev = p; havePrev = visible;
            }
        }
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 p[4];
            if (!PlaneHandle(origin, axes, i, size, p)) continue;
            bool active = activeMode == GZ_MOVE_PLANE && activeAxis == i;
            Color c = active ? highlight : axisCol[i];
            Color fill = Fade(c, active ? 0.6f : 0.3f);
            // both windings: the quad may face away from the camera
            DrawTriangle(p[0], p[1], p[2], fill); DrawTriangle(p[0], p[2], p[1], fill);
            DrawTriangle(p[0], p[2], p[3], fill); DrawTriangle(p[0], p[3], p[2], fill);
            for (int k = 0; k < 4; k++) DrawLineEx(p[k], p[(k + 1) % 4], 1.5f, c);
        }
    }
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(origin, Vector3Scale(axes[i], size)), &tip)) continue;
            bool active = (activeMode == GZ_MOVE_AXIS || activeMode == GZ_SCALE_AXIS) && activeAxis == i;
            Color c = active ? highlight : axisCol[i];
            Vector2 start = Vector2Add(originScreen, Vector2Scale(Vector2Subtract(tip, originScreen), 0.12f));
            if (ShowMove()) Arrow(start, Vector2Subtract(tip, Vector2Scale(Vector2Normalize(Vector2Subtract(tip, originScreen)), 8)), 3.0f, c);
            else { DrawLineEx(start, tip, 3.0f, c); DrawRectangle((int)tip.x - 5, (int)tip.y - 5, 10, 10, c); }
        }
    }
    if (ShowScale()) DrawRectangle((int)originScreen.x - 6, (int)originScreen.y - 6, 12, 12, activeMode == GZ_SCALE_UNIFORM ? highlight : (Color){ 220, 220, 220, 255 });
}

// The bounds of a node and its subtree as an outlined box, in the node's own frame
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

// A light probe volume: its box, and a dot at each probe (when there are not too many to read)
void DrawProbeVolume(int id)
{
    const Object *o = Scene_Get(id);
    const ProbeVolumeData *d = o ? PROBE_VOLUME_DATA(o) : NULL;
    if (!d) return;
    int dims[3]; Vector3 origin, step;
    bool fits = Probes_Grid(Scene_WorldPos(id), d, dims, &origin, &step);
    Vector3 hi = { origin.x + step.x*(dims[0] - 1), origin.y + step.y*(dims[1] - 1), origin.z + step.z*(dims[2] - 1) };
    Color edge = fits ? (Color){ 190, 170, 255, 255 } : (Color){ 240, 100, 100, 255 };
    for (int e = 0; e < 12; e++)        // the 12 edges: along each axis, at the 4 corners of the other two
    {
        int axis = e/4, a = (e & 1), b = (e >> 1) & 1;
        Vector3 p0 = origin, p1;
        float *c0 = &p0.x;
        float lo[3] = { origin.x, origin.y, origin.z }, h[3] = { hi.x, hi.y, hi.z };
        c0[(axis + 1) % 3] = a ? h[(axis + 1) % 3] : lo[(axis + 1) % 3];
        c0[(axis + 2) % 3] = b ? h[(axis + 2) % 3] : lo[(axis + 2) % 3];
        p1 = p0;
        (&p1.x)[axis] = h[axis];
        Vector2 s0, s1;
        if (W2S(p0, &s0) && W2S(p1, &s1)) DrawLineEx(s0, s1, 1.5f, edge);
    }
    if (!fits || dims[0]*dims[1]*dims[2] > 4000) return;
    for (int z = 0; z < dims[2]; z++)
        for (int y = 0; y < dims[1]; y++)
            for (int x = 0; x < dims[0]; x++)
            {
                Vector2 s;
                if (W2S((Vector3){ origin.x + step.x*x, origin.y + step.y*y, origin.z + step.z*z }, &s)) DrawCircleV(s, 2.0f, (Color){ 255, 225, 140, 200 });
            }
}

static void Line3(Vector3 a, Vector3 b, float w, Color c)
{
    Vector2 sa, sb;
    if (W2S(a, &sa) && W2S(b, &sb)) DrawLineEx(sa, sb, w, c);
}

// A reflection probe: its box, the inner box where it is at full strength (Blend Distance in), and
// its capture point
void DrawReflectionProbe(int id)
{
    const Object *o = Scene_Get(id);
    const ReflectionProbeData *d = o ? REFLECTION_PROBE_DATA(o) : NULL;
    if (!d) return;
    Vector3 c = Scene_WorldPos(id), h = { fabsf(d->size.x)*0.5f, fabsf(d->size.y)*0.5f, fabsf(d->size.z)*0.5f };
    for (int box = 0; box < 2; box++)
    {
        Vector3 e = box ? (Vector3){ h.x - d->blend, h.y - d->blend, h.z - d->blend } : h;
        if (e.x <= 0 || e.y <= 0 || e.z <= 0) continue;
        Color col = box ? (Color){ 140, 220, 255, 120 } : (Color){ 140, 220, 255, 255 };
        for (int k = 0; k < 12; k++)    // the 12 edges: along each axis, at the 4 corners of the other two
        {
            int axis = k/4;
            float s1 = (k & 1) ? 1.0f : -1.0f, s2 = (k & 2) ? 1.0f : -1.0f;
            float p0[3], p1[3], ev[3] = { e.x, e.y, e.z }, cv[3] = { c.x, c.y, c.z };
            for (int a = 0; a < 3; a++) p0[a] = p1[a] = cv[a];
            p0[(axis + 1) % 3] = p1[(axis + 1) % 3] = cv[(axis + 1) % 3] + s1*ev[(axis + 1) % 3];
            p0[(axis + 2) % 3] = p1[(axis + 2) % 3] = cv[(axis + 2) % 3] + s2*ev[(axis + 2) % 3];
            p0[axis] -= ev[axis]; p1[axis] += ev[axis];
            Line3((Vector3){ p0[0], p0[1], p0[2] }, (Vector3){ p1[0], p1[1], p1[2] }, box ? 1.0f : 1.5f, col);
        }
    }
    Vector2 s;
    if (W2S(c, &s)) { DrawCircleV(s, 6.0f, (Color){ 225, 240, 255, 255 }); DrawCircleV((Vector2){ s.x - 2, s.y - 2 }, 2.0f, (Color){ 90, 150, 210, 255 }); }
}

// A navigation volume: its box, and the outline of its baked walkable area (blocked cells crossed out)
void DrawNavVolume(int id)
{
    const Object *o = Scene_Get(id);
    const NavVolumeData *d = o ? NAV_VOLUME_DATA(o) : NULL;
    if (!d) return;
    Vector3 c = Scene_WorldPos(id), h = Vector3Scale(d->size, 0.5f);
    Vector3 lo = Vector3Subtract(c, h), hi = Vector3Add(c, h);
    Color edge = { 120, 220, 150, 255 };
    for (int e = 0; e < 12; e++)
    {
        int axis = e/4, a = e & 1, b = (e >> 1) & 1;
        float l[3] = { lo.x, lo.y, lo.z }, u[3] = { hi.x, hi.y, hi.z }, p[3], q[3];
        p[axis] = l[axis]; q[axis] = u[axis];
        p[(axis + 1) % 3] = q[(axis + 1) % 3] = a ? u[(axis + 1) % 3] : l[(axis + 1) % 3];
        p[(axis + 2) % 3] = q[(axis + 2) % 3] = b ? u[(axis + 2) % 3] : l[(axis + 2) % 3];
        Line3((Vector3){ p[0], p[1], p[2] }, (Vector3){ q[0], q[1], q[2] }, 1.5f, edge);
    }
    static Vector3 pts[60000];
    int n = Nav_DebugLines(id, pts, 60000);
    for (int i = 0; i + 1 < n; i += 2) Line3(pts[i], pts[i + 1], 1.5f, (Color){ 90, 240, 140, 220 });
}

// Every Camera node as a small view pyramid along its +Z axis (the selected one brighter)
void DrawCameraRigs(int sel)
{
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const CameraRigData *cd = o ? CAMERA_RIG_DATA(o) : NULL;
        if (!cd || !Scene_EffectiveVisible(i)) continue;
        Matrix w = Scene_World(i);
        Vector3 p = { w.m12, w.m13, w.m14 };
        Vector3 f = Vector3Normalize((Vector3){ w.m8, w.m9, w.m10 }), u = Vector3Normalize((Vector3){ w.m4, w.m5, w.m6 }), r = Vector3Normalize((Vector3){ w.m0, w.m1, w.m2 });
        float d = 0.8f, h = tanf(cd->fov*0.5f*DEG2RAD)*d, wd = h*16.0f/9.0f;
        Color c = i == sel ? (Color){ 150, 210, 255, 255 } : (Color){ 120, 160, 200, 150 };
        Vector3 k[4];
        for (int j = 0; j < 4; j++)
            k[j] = Vector3Add(Vector3Add(p, Vector3Scale(f, d)), Vector3Add(Vector3Scale(r, (j & 1) ? wd : -wd), Vector3Scale(u, (j & 2) ? h : -h)));
        for (int j = 0; j < 4; j++) Line3(p, k[j], 1.5f, c);
        Line3(k[0], k[1], 1.5f, c); Line3(k[1], k[3], 1.5f, c); Line3(k[3], k[2], 1.5f, c); Line3(k[2], k[0], 1.5f, c);
        Line3(Vector3Add(Vector3Add(p, Vector3Scale(f, d)), Vector3Scale(u, h*1.2f)), Vector3Add(Vector3Add(p, Vector3Scale(f, d)), Vector3Scale(u, h*1.7f)), 2.0f, c);  // which way is up
    }
}

// The selected node's CharacterController capsule: rings at the feet, the middle and the head, joined
void DrawCharacterCapsule(int id)
{
    const Object *o = Scene_Get(id);
    const CharacterData *cd = o ? CHARACTER_DATA(o) : NULL;
    if (!cd) return;
    Vector3 feet = Scene_WorldPos(id);
    float r = fmaxf(cd->radius, 0.01f), h = fmaxf(cd->height, 2*r);
    Color c = { 120, 230, 160, 255 };
    float ys[2] = { r, h - r };
    for (int ring = 0; ring < 2; ring++)
        for (int k = 0; k < 24; k++)
        {
            float a0 = k*2*PI/24, a1 = (k + 1)*2*PI/24;
            Line3((Vector3){ feet.x + cosf(a0)*r, feet.y + ys[ring], feet.z + sinf(a0)*r }, (Vector3){ feet.x + cosf(a1)*r, feet.y + ys[ring], feet.z + sinf(a1)*r }, 1.5f, c);
        }
    for (int k = 0; k < 4; k++)
    {
        float a = k*PI/2;
        Vector3 side = { cosf(a)*r, 0, sinf(a)*r };
        Line3(Vector3Add(feet, (Vector3){ side.x, r, side.z }), Vector3Add(feet, (Vector3){ side.x, h - r, side.z }), 1.5f, c);
        for (int j = 0; j < 8; j++)         // the end caps: quarter arcs to the top and bottom
        {
            float b0 = j*PI/16, b1 = (j + 1)*PI/16;
            for (int e = 0; e < 2; e++)
            {
                float y0 = e ? h - r + sinf(b0)*r : r - sinf(b0)*r, y1 = e ? h - r + sinf(b1)*r : r - sinf(b1)*r;
                Line3(Vector3Add(feet, (Vector3){ side.x*cosf(b0), y0, side.z*cosf(b0) }), Vector3Add(feet, (Vector3){ side.x*cosf(b1), y1, side.z*cosf(b1) }), 1.5f, c);
            }
        }
    }
}

// The selected node's Joint: a dot at the pivot, its axis (both ways), a dashed line to the node it
// ties to (to the pivot for a rope), and for a limited hinge the arc it may turn through
void DrawJoint(int id)
{
    const Object *o = Scene_Get(id);
    const JointData *jd = o ? JOINT_DATA(o) : NULL;
    Vector3 pivot, axis;
    if (!jd || !Joint_Frame(id, &pivot, &axis)) return;
    Color c = { 240, 180, 90, 255 }, faint = { 240, 180, 90, 150 };
    int type = jd->type % JOINT_TYPE_COUNT;
    if (type == JOINT_HINGE || type == JOINT_SLIDER || type == JOINT_BALL)
        Line3(Vector3Subtract(pivot, Vector3Scale(axis, 0.6f)), Vector3Add(pivot, Vector3Scale(axis, 0.6f)), 2.0f, c);
    if (type == JOINT_SLIDER && jd->useLimit)       // where the slide stops
        for (int e = 0; e < 2; e++)
        {
            Vector3 p = Vector3Add(pivot, Vector3Scale(axis, e ? jd->limitMax : jd->limitMin));
            Line3(Vector3Add(p, (Vector3){ 0, 0.12f, 0 }), Vector3Subtract(p, (Vector3){ 0, 0.12f, 0 }), 2.0f, faint);
        }
    if (type == JOINT_HINGE && jd->useLimit)        // the arc it may turn through, around the axis
    {
        Vector3 side = fabsf(axis.y) < 0.9f ? Vector3Normalize(Vector3CrossProduct(axis, (Vector3){ 0, 1, 0 })) : Vector3Normalize(Vector3CrossProduct(axis, (Vector3){ 1, 0, 0 }));
        float lo = fminf(jd->limitMin, jd->limitMax)*DEG2RAD, hi = fmaxf(jd->limitMin, jd->limitMax)*DEG2RAD;
        Vector3 prev = { 0 };
        for (int k = 0; k <= 16; k++)
        {
            Vector3 p = Vector3Add(pivot, Vector3Scale(Vector3RotateByAxisAngle(side, axis, lo + (hi - lo)*k/16), 0.5f));
            if (k == 0 || k == 16) Line3(pivot, p, 1.0f, faint);
            if (k > 0) Line3(prev, p, 1.5f, faint);
            prev = p;
        }
    }
    int other = Joint_FindNear(id, jd->connectTo);
    Vector3 from = type == JOINT_DISTANCE ? Scene_WorldPos(id) : pivot;
    Vector3 to = type == JOINT_DISTANCE ? pivot : other >= 0 ? Scene_WorldPos(other) : pivot;
    float len = Vector3Distance(from, to);
    float dash = fmaxf(0.15f, len/60);
    for (int k = 0; len > 0.01f && k < 64; k += 2)  // dashes
    {
        float t0 = k*dash/len, t1 = fminf((k + 1)*dash/len, 1.0f);
        if (t0 >= 1) break;
        Line3(Vector3Lerp(from, to, t0), Vector3Lerp(from, to, t1), 1.5f, type == JOINT_DISTANCE ? c : faint);
    }
    Vector2 s;
    if (W2S(pivot, &s)) { DrawCircleV(s, 5, c); DrawCircleLines((int)s.x, (int)s.y, 5, (Color){ 40, 30, 20, 255 }); }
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
