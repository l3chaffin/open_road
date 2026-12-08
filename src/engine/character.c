// Character controller: the CharacterController component, Character_Move (a capsule mover on
// Box3D's mover queries: gather the touching planes, solve them, sweep) and the "character" Lua table.
#include "physics_internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <float.h>

// ----------------------------------------------------------------------------
// The component
// ----------------------------------------------------------------------------
static const PropDesc propsCharacter[] = {
    { "char_radius", "Radius", PT_FLOAT, PROP_OFFSET(CharacterData, radius), 0.05f, 10, 0.01f, NULL, 0, 0 },
    { "char_height", "Height", PT_FLOAT, PROP_OFFSET(CharacterData, height), 0.1f, 20, 0.05f, NULL, 0, 0 },
    { "step_height", "Step Height", PT_FLOAT, PROP_OFFSET(CharacterData, stepHeight), 0, 2, 0.01f, NULL, 0, 0 },
    { "max_slope", "Max Slope (deg)", PT_FLOAT, PROP_OFFSET(CharacterData, maxSlope), 0, 89, 1, NULL, 0, 0 },
    { "ground_snap", "Ground Snap", PT_FLOAT, PROP_OFFSET(CharacterData, snap), 0, 2, 0.01f, NULL, 0, 0 },
    { "push_strength", "Push Strength", PT_FLOAT, PROP_OFFSET(CharacterData, push), 0, 1000, 1, NULL, 0, 0 },
    { "char_layer", "Layer", PT_INT, PROP_OFFSET(CharacterData, layer), 0, 31, 1, NULL, 0, 0 },
};

static void CharacterDefaults(void *d)
{
    *(CharacterData *)d = (CharacterData){ .radius = 0.35f, .height = 1.8f, .stepHeight = 0.35f, .maxSlope = 50, .snap = 0.3f, .push = 20, .layer = 0 };
}

static void CharacterDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const CharacterData *cd = (const CharacterData *)data;
    int l = cd->layer & 31;
    const char *name = Project_Get()->layerNames[l];
    unsigned mask = Project_LayerMask(l);
    snprintf(buf, size, "Capsule %.2f x %.2f on the node's origin.\nLayer %d%s%s%s, collides with %s layers.\nScripts move it: character.move(node, delta).",
             cd->radius, cd->height, l, name[0] ? " (" : "", name, name[0] ? ")" : "", mask == 0xFFFFFFFFu ? "all" : "some");
}

const ComponentInfo Engine_CharacterComponent = {
    .name = "CharacterController", .desc = "A capsule that scripts walk around (character.move): slides along walls, climbs steps and slopes, stays on the ground and rides moving platforms.",
    .size = sizeof(CharacterData), .props = propsCharacter, .propCount = sizeof(propsCharacter)/sizeof(propsCharacter[0]), .addable = true,
    .defaults = CharacterDefaults, .describe = CharacterDescribe,
};

b3Capsule Character_Capsule(const CharacterData *cd)
{
    float r = fmaxf(cd->radius, 0.01f), h = fmaxf(cd->height, 2*r);
    return (b3Capsule){ { 0, r, 0 }, { 0, h - r, 0 }, r };
}

// ----------------------------------------------------------------------------
// Per-character state (not saved): what the last move found
// ----------------------------------------------------------------------------
#define MAX_CHARACTERS 256
typedef struct CharState {
    int id, gen;                // node, Scene_Generation (0 id: unused when gen is 0)
    bool grounded, wall, ceiling;
    Vector3 normal;
    int ground;                 // node stood on, -1: none or the ground
    Matrix groundWorld;         // its world transform at the last move (platforms carry by its change)
} CharState;

static CharState chars[MAX_CHARACTERS];

void Character_Begin(void) { memset(chars, 0, sizeof(chars)); }

static CharState *Find(int id, bool make)
{
    int gen = Scene_Generation() + 1, free = -1;
    for (int i = 0; i < MAX_CHARACTERS; i++)
    {
        if (chars[i].gen == gen && chars[i].id == id) return &chars[i];
        if (free < 0 && (chars[i].gen != gen || !Scene_Get(chars[i].id) || !CHARACTER_DATA(Scene_Get(chars[i].id)))) free = i;
    }
    if (!make || free < 0) return NULL;
    chars[free] = (CharState){ .id = id, .gen = gen, .normal = { 0, 1, 0 }, .ground = -1 };
    return &chars[free];
}

// ----------------------------------------------------------------------------
// Moving
// ----------------------------------------------------------------------------
#define MAX_PLANES 32
#define MAX_PUSHED 8

typedef struct MoveCtx {
    int self;
    float walkCos;
    bool flatten;               // standing: steep surfaces are walls (their normals made level)
    b3CollisionPlane planes[MAX_PLANES];
    int n;
    Vector3 origin;             // where the planes were gathered
    bool wall, ceiling;
    int pushed[MAX_PUSHED];     // dynamic bodies touched, with their plane normal and point
    Vector3 pushN[MAX_PUSHED], pushP[MAX_PUSHED];
    int pushCount;
} MoveCtx;

// A shape the character moves against: not its own (nor of a node below it), not a sensor
static bool Accepts(b3ShapeId s, int self)
{
    if (b3Shape_IsSensor(s)) return false;
    int id = Physics_ShapeNode(s), body = Physics_ShapeBody(s);
    if (id == self || body == self) return false;
    return id < 0 || !Scene_IsAncestor(self, id);
}

static bool MoverFilter(b3ShapeId s, void *ctx) { return Accepts(s, *(int *)ctx); }

static bool PlaneFcn(b3ShapeId s, const b3PlaneResult *pr, int count, void *ctx)
{
    MoveCtx *c = (MoveCtx *)ctx;
    if (!Accepts(s, c->self)) return true;
    bool dynamic = Physics_ShapeIsDynamic(s);
    for (int i = 0; i < count && c->n < MAX_PLANES; i++)
    {
        b3Plane pl = pr[i].plane;
        if (c->flatten && pl.normal.y < c->walkCos && pl.normal.y > -0.1f)
        {
            Vector3 flat = { pl.normal.x, 0, pl.normal.z };
            float l = Vector3Length(flat);
            if (l > 1e-4f) pl.normal = B3(Vector3Scale(flat, 1.0f/l));
        }
        if (pl.normal.y < -0.5f) c->ceiling = true;
        else if (pl.normal.y < c->walkCos) c->wall = true;
        c->planes[c->n++] = (b3CollisionPlane){ pl, FLT_MAX, 0, true };
        if (dynamic && c->pushCount < MAX_PUSHED)
        {
            int body = Physics_ShapeBody(s), k = 0;
            while (k < c->pushCount && c->pushed[k] != body) k++;
            if (k == c->pushCount)
            {
                c->pushed[k] = body;
                c->pushN[k] = V3(pl.normal);
                c->pushP[k] = Vector3Add(c->origin, V3(pr[i].point));
                c->pushCount++;
            }
        }
    }
    return true;
}

// Moves the capsule from pos by delta, sliding along what it touches; returns where it ends
static Vector3 Slide(MoveCtx *c, const b3Capsule *cap, Vector3 pos, Vector3 delta, b3QueryFilter f)
{
    b3WorldId w = Physics_World();
    Vector3 target = Vector3Add(pos, delta);
    for (int it = 0; it < 5; it++)
    {
        c->n = 0;
        c->origin = pos;
        b3World_CollideMover(w, B3(pos), cap, f, PlaneFcn, c);
        b3PlaneSolverResult r = b3SolvePlanes(B3(Vector3Subtract(target, pos)), c->planes, c->n);
        float frac = b3World_CastMover(w, B3(pos), cap, r.delta, f, MoverFilter, &c->self);
        Vector3 step = Vector3Scale(V3(r.delta), frac);
        pos = Vector3Add(pos, step);
        if (Vector3LengthSqr(step) < 0.005f*0.005f) break;
    }
    return pos;
}

typedef struct ProbeCtx { int self; bool hit; b3ShapeId shape; Vector3 point, normal; float fraction; } ProbeCtx;

static float ProbeFcn(b3ShapeId s, b3Pos point, b3Vec3 normal, float fraction, uint64_t material, int tri, int child, void *ctx)
{
    (void)material; (void)tri; (void)child;
    ProbeCtx *c = (ProbeCtx *)ctx;
    if (!Accepts(s, c->self)) return -1;
    if (!c->hit || fraction < c->fraction) { c->hit = true; c->shape = s; c->point = V3(point); c->normal = V3(normal); c->fraction = fraction; }
    return fraction;
}

// The ground under the capsule standing at pos, within dist below its feet: *gap is how far below
// (negative: sunk in), *normal its normal, *node the shape's node. A slightly thinner sphere at the
// bottom of the capsule is swept down, so walls beside it are not ground. Resting on an edge (a
// ledge, a step) the sphere's normal leans; the surface just inside the edge gives the normal then.
static bool Probe(int self, const b3Capsule *cap, Vector3 pos, float dist, b3QueryFilter f, float *gap, Vector3 *normal, int *node)
{
    const float lift = 0.05f;
    float r = cap->radius*0.9f;
    b3Vec3 pt = { 0, r, 0 };
    b3ShapeProxy proxy = { &pt, 1, r };
    ProbeCtx c = { .self = self };
    float len = lift + dist;
    b3World_CastShape(Physics_World(), B3((Vector3){ pos.x, pos.y + lift, pos.z }), &proxy, (b3Vec3){ 0, -len, 0 }, f, ProbeFcn, &c);
    if (!c.hit) return false;
    *gap = c.fraction*len - lift;
    *normal = Vector3LengthSqr(c.normal) > 0.5f ? c.normal : (Vector3){ 0, 1, 0 };   // started overlapping: no normal
    *node = Physics_ShapeNode(c.shape);
    Vector3 side = { normal->x, 0, normal->z };
    if (normal->y < 0.99f && Vector3LengthSqr(side) > 1e-6f)
    {
        side = Vector3Scale(Vector3Normalize(side), -0.02f);           // into the surface under the edge
        ProbeCtx under = { .self = self };
        Vector3 from = { c.point.x + side.x, c.point.y + 0.05f, c.point.z + side.z };
        b3World_CastRay(Physics_World(), B3(from), (b3Vec3){ 0, -0.1f, 0 }, f, ProbeFcn, &under);
        if (under.hit && under.normal.y > normal->y) *normal = under.normal;
    }
    return true;
}

static float Horizontal(Vector3 a, Vector3 b, Vector3 dir) { return (b.x - a.x)*dir.x + (b.z - a.z)*dir.z; }

Vector3 Character_Move(int id, Vector3 delta)
{
    Object *o = Scene_Get(id);
    if (!o) return (Vector3){ 0 };
    const CharacterData *cd = CHARACTER_DATA(o);
    Vector3 start = Scene_WorldPos(id);
    CharState *st = cd && Physics_Running() && Physics_HasBody(id) ? Find(id, true) : NULL;
    if (!st) { Scene_SetWorldPos(id, Vector3Add(start, delta)); return delta; }

    // A moving platform carries what stands on it
    Vector3 pos = start;
    if (st->ground >= 0 && Scene_Get(st->ground))
    {
        Matrix now = Scene_World(st->ground);
        if (memcmp(&now, &st->groundWorld, sizeof(Matrix)) != 0)
        {
            pos = Vector3Transform(Vector3Transform(pos, MatrixInvert(st->groundWorld)), now);
            Vector3 f0 = Vector3Transform((Vector3){ 0, 0, 1 }, st->groundWorld), f1 = Vector3Transform((Vector3){ 0, 0, 1 }, now);
            Vector3 o0 = Vector3Transform((Vector3){ 0 }, st->groundWorld), o1 = Vector3Transform((Vector3){ 0 }, now);
            f0 = Vector3Subtract(f0, o0); f1 = Vector3Subtract(f1, o1);
            if (fabsf(f0.x) + fabsf(f0.z) > 1e-4f && fabsf(f1.x) + fabsf(f1.z) > 1e-4f)
                o->rot.y += (atan2f(f1.x, f1.z) - atan2f(f0.x, f0.z))*RAD2DEG;    // turns with it
        }
    }
    Vector3 carried = pos;

    int layer = cd->layer & 31;
    b3QueryFilter f = b3DefaultQueryFilter();
    f.categoryBits = 1ull << layer;
    f.maskBits = Project_LayerMask(layer);
    b3Capsule cap = Character_Capsule(cd);
    float walkCos = cosf(Clamp(cd->maxSlope, 0, 89.5f)*DEG2RAD);
    bool wasGrounded = st->grounded, movingUp = delta.y > 1e-5f;
    Vector3 want = delta;
    if (wasGrounded && want.y < 0) want.y = 0;          // the ground holds it; snapping follows it down

    MoveCtx c = { .self = id, .walkCos = walkCos, .flatten = wasGrounded };
    Vector3 p = Slide(&c, &cap, pos, want, f);

    // Blocked while walking: try climbing a step (up, across, down onto walkable ground)
    Vector3 horiz = { want.x, 0, want.z };
    float hl = Vector3Length(horiz);
    if (cd->stepHeight > 0 && wasGrounded && hl > 1e-4f)
    {
        Vector3 dir = Vector3Scale(horiz, 1.0f/hl);
        float made = Horizontal(pos, p, dir);
        if (made < hl*0.7f)
        {
            float fu = b3World_CastMover(Physics_World(), B3(pos), &cap, (b3Vec3){ 0, cd->stepHeight, 0 }, f, MoverFilter, &c.self);
            Vector3 up = { pos.x, pos.y + cd->stepHeight*fu, pos.z };
            MoveCtx c2 = { .self = id, .walkCos = walkCos, .flatten = true };
            Vector3 across = Slide(&c2, &cap, up, horiz, f);
            float gap; Vector3 n; int node;
            if (Horizontal(pos, across, dir) > made + 0.002f && Probe(id, &cap, across, across.y - pos.y + 0.02f, f, &gap, &n, &node) && n.y >= walkCos)
            {
                Vector3 landed = { across.x, across.y - fmaxf(gap - 0.005f, 0.0f), across.z };
                if (landed.y - pos.y <= cd->stepHeight + 0.01f) { p = landed; c.wall = c2.wall; }
            }
        }
    }

    // Shove dynamic bodies it walked into
    for (int k = 0; k < c.pushCount && cd->push > 0; k++)
    {
        float into = -Vector3DotProduct(want, c.pushN[k]);
        if (into > 0) Physics_ApplyImpulse(c.pushed[k], Vector3Scale(c.pushN[k], -into*cd->push), &c.pushP[k]);
    }

    // The ground: found close under the feet, or within ground_snap while standing (it snaps down)
    st->grounded = false; st->normal = (Vector3){ 0, 1, 0 }; st->ground = -1;
    float gap; Vector3 n; int node;
    float reach = 0.02f + (wasGrounded ? cd->snap : 0);
    if (!movingUp && Probe(id, &cap, p, reach, f, &gap, &n, &node) && n.y >= walkCos)
    {
        if (gap > 0.005f) p.y -= gap - 0.005f;
        st->grounded = true;
        st->normal = n;
        st->ground = node >= 0 && Scene_Get(node) ? node : -1;
    }
    st->groundWorld = st->ground >= 0 ? Scene_World(st->ground) : MatrixIdentity();
    st->wall = c.wall;
    st->ceiling = c.ceiling && movingUp;
    Scene_SetWorldPos(id, p);
    return Vector3Subtract(p, carried);
}

bool Character_Grounded(int id) { CharState *st = Find(id, false); return st && st->grounded; }
Vector3 Character_GroundNormal(int id) { CharState *st = Find(id, false); return st && st->grounded ? st->normal : (Vector3){ 0, 1, 0 }; }
int Character_Ground(int id) { CharState *st = Find(id, false); return st && st->grounded && Scene_Get(st->ground) ? st->ground : -1; }
bool Character_HitWall(int id) { CharState *st = Find(id, false); return st && st->wall; }
bool Character_HitCeiling(int id) { CharState *st = Find(id, false); return st && st->ceiling; }

// ----------------------------------------------------------------------------
// Lua API: character
// ----------------------------------------------------------------------------
static int LMove(lua_State *S) { Script_PushVec3(S, Character_Move(Script_ToNode(S, 1), Script_ToVec3(S, 2))); return 1; }
static int LGrounded(lua_State *S) { lua_pushboolean(S, Character_Grounded(Script_ToNode(S, 1))); return 1; }
static int LGroundNormal(lua_State *S) { Script_PushVec3(S, Character_GroundNormal(Script_ToNode(S, 1))); return 1; }
static int LGround(lua_State *S) { Script_PushNode(S, Character_Ground(Script_ToNode(S, 1))); return 1; }
static int LHitWall(lua_State *S) { lua_pushboolean(S, Character_HitWall(Script_ToNode(S, 1))); return 1; }
static int LHitCeiling(lua_State *S) { lua_pushboolean(S, Character_HitCeiling(Script_ToNode(S, 1))); return 1; }

void Character_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "move", LMove }, { "grounded", LGrounded }, { "ground_normal", LGroundNormal }, { "ground", LGround },
        { "hit_wall", LHitWall }, { "hit_ceiling", LHitCeiling }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "character");
}
