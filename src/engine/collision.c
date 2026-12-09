// Collision: the Collider component (a box, sphere, cylinder or capsule on a node) and the queries
// that test against colliders: raycast, sphere overlap, and pushing a sphere or capsule out.
// Scene_Sync calls Collision_Gather, which turns every enabled collider of a visible node into a
// world-space entry; the queries only read those entries.
#include "internal.h"

// ----------------------------------------------------------------------------
// The component
// ----------------------------------------------------------------------------
static const char *const colliderKinds[COLLIDER_KIND_COUNT] = { "Box", "Sphere", "Cylinder", "Capsule" };

static const PropDesc propsCollider[] = {
    { "shape", "Shape", PT_ENUM, PROP_OFFSET(ColliderData, kind), 0, 0, 0, colliderKinds, COLLIDER_KIND_COUNT, 0 },
    { "center", "Center", PT_VEC3, PROP_OFFSET(ColliderData, center), -1000, 1000, 0.05f, NULL, 0, 0 },
    { "size", "Size", PT_VEC3, PROP_OFFSET(ColliderData, size), 0, 1000, 0.05f, NULL, 0, 0 },
    { "layer", "Layer", PT_INT, PROP_OFFSET(ColliderData, layer), 0, 31, 1, NULL, 0, 0 },
    { "trigger", "Trigger", PT_BOOL, PROP_OFFSET(ColliderData, trigger), 0, 0, 0, NULL, 0, 0 },
    { "enabled", "Enabled", PT_BOOL, PROP_OFFSET(ColliderData, enabled), 0, 0, 0, NULL, 0, 0 },
};

static void ColliderDefaults(void *d)
{
    *(ColliderData *)d = (ColliderData){ .kind = COLLIDER_BOX, .size = { 1, 1, 1 }, .enabled = true };
}

static void ColliderDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const ColliderData *c = (const ColliderData *)data;
    const char *what = c->kind == COLLIDER_SPHERE ? TextFormat("Sphere, %.2f m across", c->size.x)
                     : c->kind == COLLIDER_CYLINDER ? TextFormat("Cylinder, %.2f m across, %.2f m tall", c->size.x, c->size.y)
                     : c->kind == COLLIDER_CAPSULE ? TextFormat("Capsule, %.2f m across, %.2f m long", c->size.x, fmaxf(c->size.y, c->size.x))
                     : TextFormat("Box, %.2f x %.2f x %.2f m", c->size.x, c->size.y, c->size.z);
    const char *how = !c->enabled ? "Disabled: collides with nothing."
                    : c->trigger ? "Trigger: does not block. Found by overlap queries."
                    : "Solid: blocks movement and rays.";
    snprintf(buf, size, "%s (before the node's scale).\n%s", what, how);
}

const ComponentInfo Engine_ColliderComponent = {
    .name = "Collider", .desc = "A box, sphere, cylinder or capsule that blocks movement and rays, or a trigger zone. Scripts test against colliders with the collision table.",
    .size = sizeof(ColliderData), .props = propsCollider, .propCount = sizeof(propsCollider)/sizeof(propsCollider[0]), .addable = true,
    .defaults = ColliderDefaults, .describe = ColliderDescribe,
};

// ----------------------------------------------------------------------------
// World-space entries, gathered by Scene_Sync
// ----------------------------------------------------------------------------
typedef struct Entry {
    int id, kind;
    unsigned bit;               // 1 << layer
    bool trigger;
    Vector3 c;                  // world center
    Vector3 ax[3];              // the node's world axes, unit length
    Vector3 half;               // box: half extents; sphere: radius (x); cylinder: radius (x), half height (y);
                                // capsule: radius (x), half the length of its core segment (y)
    BoundingBox box;            // world bounds, for quick rejection
} Entry;

static Entry entries[MAX_OBJECTS];
static int entryCount = 0;

static float Axis(Vector3 v, int j) { return j == 0 ? v.x : (j == 1 ? v.y : v.z); }

static bool MakeEntry(int id, const ColliderData *cd, Entry *e)
{
    Matrix w = Scene_World(id);
    Vector3 col[3] = { { w.m0, w.m1, w.m2 }, { w.m4, w.m5, w.m6 }, { w.m8, w.m9, w.m10 } };
    static const Vector3 unit[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    float s[3];
    for (int i = 0; i < 3; i++)
    {
        s[i] = Vector3Length(col[i]);
        e->ax[i] = s[i] > 1e-6f ? Vector3Scale(col[i], 1.0f/s[i]) : unit[i];
    }
    e->id = id;
    e->kind = cd->kind;
    e->bit = 1u << (cd->layer & 31);
    e->trigger = cd->trigger;
    e->c = Vector3Transform(cd->center, w);
    Vector3 ext;
    if (cd->kind == COLLIDER_SPHERE)
    {
        float r = cd->size.x*0.5f*fmaxf(s[0], fmaxf(s[1], s[2]));
        e->half = (Vector3){ r, r, r };
        ext = e->half;
    }
    else if (cd->kind == COLLIDER_CYLINDER)
    {
        float r = cd->size.x*0.5f*fmaxf(s[0], s[2]), hh = cd->size.y*0.5f*s[1];
        e->half = (Vector3){ r, hh, r };
        Vector3 a = e->ax[1];
        ext = (Vector3){ fabsf(a.x)*hh + r*sqrtf(fmaxf(0, 1 - a.x*a.x)),
                         fabsf(a.y)*hh + r*sqrtf(fmaxf(0, 1 - a.y*a.y)),
                         fabsf(a.z)*hh + r*sqrtf(fmaxf(0, 1 - a.z*a.z)) };
    }
    else if (cd->kind == COLLIDER_CAPSULE)
    {
        float r = cd->size.x*0.5f*fmaxf(s[0], s[2]), hh = fmaxf(cd->size.y*0.5f*s[1] - r, 0.0f);
        e->half = (Vector3){ r, hh, r };
        Vector3 a = e->ax[1];
        ext = (Vector3){ fabsf(a.x)*hh + r, fabsf(a.y)*hh + r, fabsf(a.z)*hh + r };
    }
    else
    {
        e->kind = COLLIDER_BOX;
        e->half = (Vector3){ cd->size.x*0.5f*s[0], cd->size.y*0.5f*s[1], cd->size.z*0.5f*s[2] };
        float x = 0, y = 0, z = 0;
        for (int i = 0; i < 3; i++)
        {
            float h = Axis(e->half, i);
            x += fabsf(e->ax[i].x)*h; y += fabsf(e->ax[i].y)*h; z += fabsf(e->ax[i].z)*h;
        }
        ext = (Vector3){ x, y, z };
    }
    e->box = (BoundingBox){ Vector3Subtract(e->c, ext), Vector3Add(e->c, ext) };
    return true;
}

void Collision_Gather(void)
{
    entryCount = 0;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
        if (!cd || !cd->enabled || !Scene_EffectiveVisible(i)) continue;
        if (MakeEntry(i, cd, &entries[entryCount])) entryCount++;
    }
}

int Collision_ColliderCount(void) { return entryCount; }

// ----------------------------------------------------------------------------
// Geometry helpers (all shapes are tested in the collider's own frame)
// ----------------------------------------------------------------------------
static Vector3 ToLocal(const Entry *e, Vector3 p)
{
    Vector3 d = Vector3Subtract(p, e->c);
    return (Vector3){ Vector3DotProduct(d, e->ax[0]), Vector3DotProduct(d, e->ax[1]), Vector3DotProduct(d, e->ax[2]) };
}
static Vector3 LocalDir(const Entry *e, Vector3 v)     // world direction -> local
{
    return (Vector3){ Vector3DotProduct(v, e->ax[0]), Vector3DotProduct(v, e->ax[1]), Vector3DotProduct(v, e->ax[2]) };
}
static Vector3 WorldDir(const Entry *e, Vector3 l)     // local direction -> world
{
    return Vector3Add(Vector3Add(Vector3Scale(e->ax[0], l.x), Vector3Scale(e->ax[1], l.y)), Vector3Scale(e->ax[2], l.z));
}
static Vector3 WorldPoint(const Entry *e, Vector3 l) { return Vector3Add(e->c, WorldDir(e, l)); }

static bool Skip(const Entry *e, unsigned layers, int ignore)
{
    if (layers && !(layers & e->bit)) return true;
    return ignore >= 0 && (e->id == ignore || Scene_IsAncestor(ignore, e->id));
}

static bool BoxNearSphere(BoundingBox b, Vector3 c, float r)
{
    return c.x + r >= b.min.x && c.x - r <= b.max.x && c.y + r >= b.min.y && c.y - r <= b.max.y && c.z + r >= b.min.z && c.z - r <= b.max.z;
}

// The point of the collider's surface nearest to p. If p is inside, *inside is set, *n is the
// shortest way out and *depth the distance to the surface along it.
static Vector3 Closest(const Entry *e, Vector3 p, bool *inside, Vector3 *n, float *depth)
{
    *inside = false;
    Vector3 l = ToLocal(e, p);
    if (e->kind == COLLIDER_SPHERE)
    {
        Vector3 d = Vector3Subtract(p, e->c);
        float len = Vector3Length(d), R = e->half.x;
        Vector3 dir = len > 1e-6f ? Vector3Scale(d, 1.0f/len) : e->ax[1];
        if (len < R) { *inside = true; *n = dir; *depth = R - len; }
        return Vector3Add(e->c, Vector3Scale(dir, R));
    }
    if (e->kind == COLLIDER_CAPSULE)          // the sphere around the nearest point of the core segment
    {
        Vector3 core = WorldPoint(e, (Vector3){ 0, Clamp(l.y, -e->half.y, e->half.y), 0 });
        Vector3 d = Vector3Subtract(p, core);
        float len = Vector3Length(d), R = e->half.x;
        Vector3 dir = len > 1e-6f ? Vector3Scale(d, 1.0f/len) : e->ax[0];
        if (len < R) { *inside = true; *n = dir; *depth = R - len; }
        return Vector3Add(core, Vector3Scale(dir, R));
    }
    if (e->kind == COLLIDER_CYLINDER)
    {
        float R = e->half.x, hh = e->half.y, rl = sqrtf(l.x*l.x + l.z*l.z);
        float dx = rl > 1e-6f ? l.x/rl : 1, dz = rl > 1e-6f ? l.z/rl : 0;
        if (rl <= R && fabsf(l.y) <= hh)
        {
            *inside = true;
            float dr = R - rl, dv = hh - fabsf(l.y);
            if (dr < dv) { *n = WorldDir(e, (Vector3){ dx, 0, dz }); *depth = dr; }
            else { *n = WorldDir(e, (Vector3){ 0, l.y >= 0 ? 1.0f : -1.0f, 0 }); *depth = dv; }
            return Vector3Add(p, Vector3Scale(*n, *depth));
        }
        float qr = fminf(rl, R);
        return WorldPoint(e, (Vector3){ dx*qr, Clamp(l.y, -hh, hh), dz*qr });
    }
    Vector3 q = { Clamp(l.x, -e->half.x, e->half.x), Clamp(l.y, -e->half.y, e->half.y), Clamp(l.z, -e->half.z, e->half.z) };
    if (q.x == l.x && q.y == l.y && q.z == l.z)          // inside the box: leave through the nearest face
    {
        *inside = true;
        int best = 0; float bestD = 1e30f;
        for (int i = 0; i < 3; i++)
        {
            float d = Axis(e->half, i) - fabsf(Axis(l, i));
            if (d < bestD) { bestD = d; best = i; }
        }
        *n = Vector3Scale(e->ax[best], Axis(l, best) >= 0 ? 1.0f : -1.0f);
        *depth = bestD;
        return Vector3Add(p, Vector3Scale(*n, bestD));
    }
    return WorldPoint(e, q);
}

// ----------------------------------------------------------------------------
// Queries
// ----------------------------------------------------------------------------
int Collision_OverlapSphere(Vector3 center, float radius, unsigned layers, int ignore, int *out, int max)
{
    int n = 0;
    for (int i = 0; i < entryCount && n < max; i++)
    {
        const Entry *e = &entries[i];
        if (Skip(e, layers, ignore) || !BoxNearSphere(e->box, center, radius)) continue;
        bool inside; Vector3 nn; float depth;
        Vector3 q = Closest(e, center, &inside, &nn, &depth);
        if (inside || Vector3Distance(q, center) <= radius) out[n++] = e->id;
    }
    return n;
}

// One pass over the solid colliders: the sphere moved out of each one it overlaps, in turn
static Vector3 PushOnce(Vector3 p, float r, unsigned layers, int ignore, bool *hit)
{
    for (int i = 0; i < entryCount; i++)
    {
        const Entry *e = &entries[i];
        if (e->trigger || Skip(e, layers, ignore) || !BoxNearSphere(e->box, p, r)) continue;
        bool inside; Vector3 n; float depth;
        Vector3 q = Closest(e, p, &inside, &n, &depth);
        if (inside) { p = Vector3Add(p, Vector3Scale(n, depth + r)); *hit = true; continue; }
        Vector3 d = Vector3Subtract(p, q);
        float dist = Vector3Length(d);
        if (dist >= r) continue;
        n = dist > 1e-6f ? Vector3Scale(d, 1.0f/dist) : (Vector3){ 0, 1, 0 };
        p = Vector3Add(q, Vector3Scale(n, r));
        *hit = true;
    }
    return p;
}

static Vector3 Direction(Vector3 from, Vector3 to)
{
    Vector3 d = Vector3Subtract(to, from);
    float len = Vector3Length(d);
    return len > 1e-6f ? Vector3Scale(d, 1.0f/len) : (Vector3){ 0 };
}

Vector3 Collision_PushSphere(Vector3 center, float radius, unsigned layers, int ignore, bool *hit, Vector3 *normal)
{
    bool any = false;
    Vector3 p = center;
    for (int pass = 0; pass < 4; pass++)        // a push out of one collider can push into another
    {
        bool moved = false;
        p = PushOnce(p, radius, layers, ignore, &moved);
        if (!moved) break;
        any = true;
    }
    if (hit) *hit = any;
    if (normal) *normal = Direction(center, p);
    return p;
}

Vector3 Collision_PushCapsule(Vector3 feet, float radius, float height, unsigned layers, int ignore, bool *hit, Vector3 *normal)
{
    // The capsule is tested as a column of overlapping spheres, from the feet to the top
    if (height < 2*radius) height = 2*radius;
    float span = height - 2*radius;
    int count = span > 1e-4f ? (int)ceilf(span/radius) + 1 : 1;
    float step = count > 1 ? span/(count - 1) : 0;
    bool any = false;
    Vector3 f = feet;
    for (int pass = 0; pass < 4; pass++)
    {
        bool moved = false;
        for (int k = 0; k < count; k++)
        {
            Vector3 c = { f.x, f.y + radius + k*step, f.z };
            bool h = false;
            Vector3 c2 = PushOnce(c, radius, layers, ignore, &h);
            if (h) { f = Vector3Add(f, Vector3Subtract(c2, c)); moved = true; }
        }
        if (!moved) break;
        any = true;
    }
    if (hit) *hit = any;
    if (normal) *normal = Direction(feet, f);
    return f;
}

// Ray against one collider, in its frame. Rays starting inside do not hit.
static bool RayEntry(const Entry *e, Vector3 o, Vector3 d, float *tOut, Vector3 *nOut)
{
    if (e->kind == COLLIDER_SPHERE)
    {
        Vector3 oc = Vector3Subtract(o, e->c);
        float R = e->half.x, b = Vector3DotProduct(oc, d), c = Vector3DotProduct(oc, oc) - R*R;
        if (c < 0) return false;
        float disc = b*b - c;
        if (disc < 0) return false;
        float t = -b - sqrtf(disc);
        if (t < 0) return false;
        *tOut = t;
        *nOut = Direction(e->c, Vector3Add(o, Vector3Scale(d, t)));
        return true;
    }
    Vector3 lo = ToLocal(e, o), ld = LocalDir(e, d);
    if (e->kind == COLLIDER_CAPSULE)
    {
        float R = e->half.x, hh = e->half.y;
        float cy = Clamp(lo.y, -hh, hh);
        if (lo.x*lo.x + (lo.y - cy)*(lo.y - cy) + lo.z*lo.z < R*R) return false;     // starts inside
        float best = 1e30f; Vector3 n = { 0 };
        float a = ld.x*ld.x + ld.z*ld.z;
        if (a > 1e-12f)                         // the side, between the caps
        {
            float b = lo.x*ld.x + lo.z*ld.z, c = lo.x*lo.x + lo.z*lo.z - R*R, disc = b*b - a*c;
            if (disc >= 0)
            {
                float t = (-b - sqrtf(disc))/a;
                if (t >= 0 && fabsf(lo.y + ld.y*t) <= hh) { best = t; n = (Vector3){ (lo.x + ld.x*t)/R, 0, (lo.z + ld.z*t)/R }; }
            }
        }
        for (int s = -1; s <= 1; s += 2)        // the two half spheres
        {
            Vector3 oc = { lo.x, lo.y - s*hh, lo.z };
            float b = Vector3DotProduct(oc, ld), c = Vector3DotProduct(oc, oc) - R*R, disc = b*b - c;
            if (disc < 0) continue;
            float t = -b - sqrtf(disc);
            if (t >= 0 && t < best) { best = t; n = Vector3Scale(Vector3Add(oc, Vector3Scale(ld, t)), 1.0f/R); }
        }
        if (best >= 1e30f) return false;
        *tOut = best;
        *nOut = WorldDir(e, n);
        return true;
    }
    if (e->kind == COLLIDER_CYLINDER)
    {
        float R = e->half.x, hh = e->half.y;
        if (lo.x*lo.x + lo.z*lo.z < R*R && fabsf(lo.y) < hh) return false;
        float best = 1e30f; Vector3 n = { 0 };
        float a = ld.x*ld.x + ld.z*ld.z;
        if (a > 1e-12f)                         // the side
        {
            float b = lo.x*ld.x + lo.z*ld.z, c = lo.x*lo.x + lo.z*lo.z - R*R, disc = b*b - a*c;
            if (disc >= 0)
            {
                float t = (-b - sqrtf(disc))/a;
                if (t >= 0 && fabsf(lo.y + ld.y*t) <= hh) { best = t; n = (Vector3){ (lo.x + ld.x*t)/R, 0, (lo.z + ld.z*t)/R }; }
            }
        }
        if (fabsf(ld.y) > 1e-9f)                // the caps
            for (int s = -1; s <= 1; s += 2)
            {
                float t = (s*hh - lo.y)/ld.y;
                float x = lo.x + ld.x*t, z = lo.z + ld.z*t;
                if (t >= 0 && t < best && x*x + z*z <= R*R) { best = t; n = (Vector3){ 0, (float)s, 0 }; }
            }
        if (best >= 1e30f) return false;
        *tOut = best;
        *nOut = WorldDir(e, n);
        return true;
    }
    float tmin = -1e30f, tmax = 1e30f, sgn = 0; int axis = -1;
    for (int i = 0; i < 3; i++)
    {
        float oi = Axis(lo, i), di = Axis(ld, i), h = Axis(e->half, i);
        if (fabsf(di) < 1e-9f) { if (fabsf(oi) > h) return false; continue; }
        float t1 = (-h - oi)/di, t2 = (h - oi)/di, s = di > 0 ? -1.0f : 1.0f;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
        if (t1 > tmin) { tmin = t1; axis = i; sgn = s; }
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
    }
    if (axis < 0 || tmin < 0) return false;     // behind the ray, or the ray starts inside
    *tOut = tmin;
    *nOut = Vector3Scale(e->ax[axis], sgn);
    return true;
}

bool Collision_Raycast(Ray ray, float maxDist, unsigned layers, int ignore, CollisionHit *hit)
{
    float len = Vector3Length(ray.direction);
    if (len < 1e-9f) return false;
    Vector3 d = Vector3Scale(ray.direction, 1.0f/len);
    float best = maxDist;
    bool found = false;
    for (int i = 0; i < entryCount; i++)
    {
        const Entry *e = &entries[i];
        if (e->trigger || Skip(e, layers, ignore)) continue;
        float t; Vector3 n;
        if (!RayEntry(e, ray.position, d, &t, &n) || t > best) continue;
        best = t;
        found = true;
        if (hit) *hit = (CollisionHit){ e->id, Vector3Add(ray.position, Vector3Scale(d, t)), n, t };
    }
    return found;
}

// ----------------------------------------------------------------------------
// Editor support
// ----------------------------------------------------------------------------
static int AddSeg(Vector3 *out, int n, int max, Vector3 a, Vector3 b)
{
    if (n + 2 > max) return n;
    out[n] = a; out[n + 1] = b;
    return n + 2;
}

static int AddCircle(Vector3 *out, int n, int max, Vector3 c, Vector3 u, Vector3 v, float r)
{
    const int SEG = 24;
    for (int k = 0; k < SEG; k++)
    {
        float a0 = 2*PI*k/SEG, a1 = 2*PI*(k + 1)/SEG;
        Vector3 p0 = Vector3Add(c, Vector3Add(Vector3Scale(u, cosf(a0)*r), Vector3Scale(v, sinf(a0)*r)));
        Vector3 p1 = Vector3Add(c, Vector3Add(Vector3Scale(u, cosf(a1)*r), Vector3Scale(v, sinf(a1)*r)));
        n = AddSeg(out, n, max, p0, p1);
    }
    return n;
}

int Collision_Wireframe(int id, Vector3 *out, int max)
{
    const Object *o = Scene_Get(id);
    const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
    Entry e;
    if (!cd || !MakeEntry(id, cd, &e)) return 0;
    int n = 0;
    if (e.kind == COLLIDER_SPHERE)
    {
        n = AddCircle(out, n, max, e.c, e.ax[0], e.ax[1], e.half.x);
        n = AddCircle(out, n, max, e.c, e.ax[1], e.ax[2], e.half.x);
        n = AddCircle(out, n, max, e.c, e.ax[0], e.ax[2], e.half.x);
    }
    else if (e.kind == COLLIDER_CAPSULE)
    {
        Vector3 up = Vector3Scale(e.ax[1], e.half.y), top = Vector3Add(e.c, up), bottom = Vector3Subtract(e.c, up);
        float R = e.half.x;
        n = AddCircle(out, n, max, top, e.ax[0], e.ax[2], R);
        n = AddCircle(out, n, max, bottom, e.ax[0], e.ax[2], R);
        for (int k = 0; k < 4; k++)
        {
            Vector3 side = k < 2 ? e.ax[0] : e.ax[2];
            float sg = k % 2 ? -1.0f : 1.0f;
            n = AddSeg(out, n, max, Vector3Add(top, Vector3Scale(side, sg*R)), Vector3Add(bottom, Vector3Scale(side, sg*R)));
        }
        for (int k = 0; k < 2; k++)             // the caps: half circles over each end, in two planes
        {
            Vector3 side = k ? e.ax[2] : e.ax[0];
            for (int i = 0; i < 12; i++)
            {
                float a0 = PI*i/12, a1 = PI*(i + 1)/12;
                for (int s = -1; s <= 1; s += 2)
                {
                    Vector3 c = s > 0 ? top : bottom, ax = Vector3Scale(e.ax[1], (float)s*R);
                    Vector3 p0 = Vector3Add(c, Vector3Add(Vector3Scale(side, cosf(a0)*R), Vector3Scale(ax, sinf(a0))));
                    Vector3 p1 = Vector3Add(c, Vector3Add(Vector3Scale(side, cosf(a1)*R), Vector3Scale(ax, sinf(a1))));
                    n = AddSeg(out, n, max, p0, p1);
                }
            }
        }
    }
    else if (e.kind == COLLIDER_CYLINDER)
    {
        Vector3 up = Vector3Scale(e.ax[1], e.half.y);
        n = AddCircle(out, n, max, Vector3Add(e.c, up), e.ax[0], e.ax[2], e.half.x);
        n = AddCircle(out, n, max, Vector3Subtract(e.c, up), e.ax[0], e.ax[2], e.half.x);
        for (int k = 0; k < 4; k++)
        {
            Vector3 side = Vector3Scale(k < 2 ? e.ax[0] : e.ax[2], (k % 2 ? -1.0f : 1.0f)*e.half.x);
            n = AddSeg(out, n, max, Vector3Add(Vector3Add(e.c, side), up), Vector3Subtract(Vector3Add(e.c, side), up));
        }
    }
    else
    {
        Vector3 corner[8];
        for (int i = 0; i < 8; i++)
            corner[i] = WorldPoint(&e, (Vector3){ (i & 1) ? e.half.x : -e.half.x, (i & 2) ? e.half.y : -e.half.y, (i & 4) ? e.half.z : -e.half.z });
        static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        for (int k = 0; k < 12; k++) n = AddSeg(out, n, max, corner[edges[k][0]], corner[edges[k][1]]);
    }
    return n;
}

bool Collision_FitToGeometry(int id)
{
    Object *o = Scene_Get(id);
    ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
    if (!cd) return false;
    bool geometry = false;      // Scene_SubtreeBounds falls back to a 1 m box when there is none
    for (int i = 0; i < Scene_Capacity() && !geometry; i++)
        geometry = Scene_Get(i) && (i == id || Scene_IsAncestor(id, i)) && Scene_EffectiveVisible(i) && Scene_HasGeometry(i);
    if (!geometry) return false;
    BoundingBox b = Scene_SubtreeBounds(id);
    Vector3 ext = Vector3Subtract(b.max, b.min);
    if (ext.x <= 1e-4f && ext.y <= 1e-4f && ext.z <= 1e-4f) return false;
    cd->center = Vector3Scale(Vector3Add(b.min, b.max), 0.5f);
    if (cd->kind == COLLIDER_SPHERE)
    {
        float d = fmaxf(ext.x, fmaxf(ext.y, ext.z));
        cd->size = (Vector3){ d, d, d };
    }
    else if (cd->kind == COLLIDER_CYLINDER || cd->kind == COLLIDER_CAPSULE)
    {
        float d = fmaxf(ext.x, ext.z);
        cd->size = (Vector3){ d, fmaxf(ext.y, cd->kind == COLLIDER_CAPSULE ? d : 0.0f), d };
    }
    else cd->size = ext;
    return true;
}
