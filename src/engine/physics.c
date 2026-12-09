// Physics: the RigidBody component and the play session's Box3D world. Bodies are made from the
// scene's Collider components (see engine.h), stepped at a fixed rate, and written back to the nodes.
#include "physics_internal.h"

// ----------------------------------------------------------------------------
// The RigidBody component
// ----------------------------------------------------------------------------
static const char *const bodyTypes[BODY_TYPE_COUNT] = { "Dynamic", "Kinematic", "Static" };

static const PropDesc propsBody[] = {
    { "body_type", "Type", PT_ENUM, PROP_OFFSET(RigidBodyData, type), 0, 0, 0, bodyTypes, BODY_TYPE_COUNT, 0 },
    { "mass", "Mass (kg)", PT_FLOAT, PROP_OFFSET(RigidBodyData, mass), 0.01f, 100000, 0.1f, NULL, 0, 0 },
    { "friction", "Friction", PT_FLOAT, PROP_OFFSET(RigidBodyData, friction), 0, 2, 0.01f, NULL, 0, 0 },
    { "bounciness", "Bounciness", PT_FLOAT, PROP_OFFSET(RigidBodyData, bounciness), 0, 1, 0.01f, NULL, 0, 0 },
    { "linear_damping", "Linear Damping", PT_FLOAT, PROP_OFFSET(RigidBodyData, linearDamping), 0, 10, 0.01f, NULL, 0, 0 },
    { "angular_damping", "Angular Damping", PT_FLOAT, PROP_OFFSET(RigidBodyData, angularDamping), 0, 10, 0.01f, NULL, 0, 0 },
    { "gravity_scale", "Gravity Scale", PT_FLOAT, PROP_OFFSET(RigidBodyData, gravityScale), -5, 5, 0.05f, NULL, 0, 0 },
    { "lock_rotation", "Lock Rotation", PT_BOOL, PROP_OFFSET(RigidBodyData, lockRotation), 0, 0, 0, NULL, 0, 0 },
    { "continuous", "Fast Mover (CCD)", PT_BOOL, PROP_OFFSET(RigidBodyData, continuous), 0, 0, 0, NULL, 0, 0 },
    { "start_asleep", "Start Asleep", PT_BOOL, PROP_OFFSET(RigidBodyData, startAsleep), 0, 0, 0, NULL, 0, 0 },
};

static void BodyDefaults(void *d)
{
    *(RigidBodyData *)d = (RigidBodyData){ .type = BODY_DYNAMIC, .mass = 10, .friction = 0.6f, .angularDamping = 0.05f, .gravityScale = 1 };
}

// Colliders that become shapes of the body on id: id's own and those below it, down to the next RigidBody
static int CountShapes(int id, int depth)
{
    const Object *o = Scene_Get(id);
    if (!o || depth > 64) return 0;
    const ColliderData *cd = COLLIDER_DATA(o);
    int n = cd && cd->enabled ? 1 : 0;
    int kids[256];
    int k = Scene_Children(id, kids, 256);
    for (int i = 0; i < k; i++)
        if (Scene_Get(kids[i]) && !RIGIDBODY_DATA(Scene_Get(kids[i]))) n += CountShapes(kids[i], depth + 1);
    return n;
}

static void BodyDescribe(const Object *o, const void *data, char *buf, int size)
{
    const RigidBodyData *rb = (const RigidBodyData *)data;
    int n = CountShapes(o->id, 0);
    static const char *const what[BODY_TYPE_COUNT] = {
        "Falls and is pushed: physics moves this node while playing.",
        "Moved by scripts or animation; pushes dynamic bodies.",
        "Never moves." };
    if (n == 0) snprintf(buf, size, "No colliders: add a Collider to this node\nor to a node below it.");
    else snprintf(buf, size, "%s\nShapes: %d collider%s.", what[rb->type % BODY_TYPE_COUNT], n, n == 1 ? "" : "s");
}

const ComponentInfo Engine_RigidBodyComponent = {
    .name = "RigidBody", .desc = "Makes the node a physics body built from its Colliders (and those of the nodes below it). Dynamic bodies fall, tumble and are pushed while the game runs.",
    .size = sizeof(RigidBodyData), .props = propsBody, .propCount = sizeof(propsBody)/sizeof(propsBody[0]), .addable = true,
    .defaults = BodyDefaults, .describe = BodyDescribe,
};

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
enum { PB_NONE, PB_PENDING, PB_BODY, PB_SKIP };    // per node id
typedef struct PBody {
    unsigned char state;
    int type;                   // BodyType (an automatic static body becomes kinematic when it moves)
    bool autoStatic;            // a Collider with no RigidBody
    bool character;             // a CharacterController's capsule (kinematic)
    bool enabled;               // follows the node's visibility
    bool suspended;             // switched off by the engine (a ragdoll's own character capsule)
    b3BodyId body;
    Vector3 prevP, currP;       // dynamic: the body before and after the latest step (interpolated between)
    Quaternion prevQ, currQ;
    bool wrote;                 // dynamic: physics wrote wrotePos / wroteRot into the node
    Vector3 wrotePos, wroteRot;
    Matrix lastWorld;           // kinematic and static: the node's world transform at the last update
} PBody;

static PBody pb[MAX_OBJECTS];
static int pbHigh;                     // pb is written below this id only (the most nodes since Physics_Begin)
static int owner[MAX_OBJECTS];         // collider node -> node whose body holds its shape
static int dyn[MAX_OBJECTS], dynCount; // ids of dynamic bodies
static bool dynDirty;
static b3WorldId world;
static bool running = false;
static float accum;
static int bodyCount;
#define MAX_FIELDS 32
static b3HeightFieldData *fields[MAX_FIELDS];
static int fieldCount;

typedef struct PEvent { int kind; int a, b; Vector3 point, normal; float speed; } PEvent;   // a, b: collider nodes (-1: ground)
enum { EV_BEGIN, EV_END, EV_HIT, EV_TRIGGER_IN, EV_TRIGGER_OUT };
#define MAX_EVENTS 1024
static PEvent events[MAX_EVENTS];
static int eventCount;

static b3Quat B3Q(Quaternion q) { return (b3Quat){ { q.x, q.y, q.z }, q.w }; }
static Quaternion RQ(b3Quat q) { return (Quaternion){ q.v.x, q.v.y, q.v.z, q.s }; }
static void *Tag(int id) { return (void *)(intptr_t)(id + 1); }
static int Untag(b3ShapeId s) { return b3Shape_IsValid(s) ? (int)(intptr_t)b3Shape_GetUserData(s) - 1 : -1; }

// The rotation part of a matrix: its basis columns made unit length, no translation
static Matrix RemoveScale(Matrix w)
{
    Vector3 c[3] = { { w.m0, w.m1, w.m2 }, { w.m4, w.m5, w.m6 }, { w.m8, w.m9, w.m10 } };
    for (int i = 0; i < 3; i++) { float l = Vector3Length(c[i]); c[i] = l > 1e-6f ? Vector3Scale(c[i], 1.0f/l) : (Vector3){ i == 0, i == 1, i == 2 }; }
    Matrix r = MatrixIdentity();
    r.m0 = c[0].x; r.m1 = c[0].y; r.m2 = c[0].z;
    r.m4 = c[1].x; r.m5 = c[1].y; r.m6 = c[1].z;
    r.m8 = c[2].x; r.m9 = c[2].y; r.m10 = c[2].z;
    return r;
}
// The rotation of a world matrix (scale removed) and its position
static Quaternion RotationOf(Matrix w) { return QuaternionNormalize(QuaternionFromMatrix(RemoveScale(w))); }
static Vector3 PosOf(Matrix w) { return (Vector3){ w.m12, w.m13, w.m14 }; }
static Matrix RigidMatrix(Vector3 p, Quaternion q) { return MatrixMultiply(QuaternionToMatrix(q), MatrixTranslate(p.x, p.y, p.z)); }
static bool SameMatrix(Matrix a, Matrix b)
{
    const float *x = (const float *)&a, *y = (const float *)&b;
    for (int i = 0; i < 16; i++) if (fabsf(x[i] - y[i]) > 1e-4f) return false;
    return true;
}

static bool HasBody(int id) { return running && id >= 0 && id < MAX_OBJECTS && pb[id].state == PB_BODY; }
static bool IsDynamic(int id) { return HasBody(id) && pb[id].type == BODY_DYNAMIC; }

// ----------------------------------------------------------------------------
// Making bodies
// ----------------------------------------------------------------------------
// The collider of node c as a shape of a body whose rigid world transform inverts to inv
typedef struct ShapeGeo { int kind; b3Transform xf; Vector3 half; float radius, height; } ShapeGeo;

static ShapeGeo Geometry(int c, const ColliderData *cd, Matrix inv)
{
    Matrix m = MatrixMultiply(Scene_World(c), inv);      // the collider node in body space
    Vector3 col[3] = { { m.m0, m.m1, m.m2 }, { m.m4, m.m5, m.m6 }, { m.m8, m.m9, m.m10 } };
    float s[3] = { Vector3Length(col[0]), Vector3Length(col[1]), Vector3Length(col[2]) };
    ShapeGeo g = { .kind = cd->kind };
    g.xf.p = B3(Vector3Transform(cd->center, m));
    g.xf.q = B3Q(RotationOf(m));
    if (cd->kind == COLLIDER_SPHERE) g.radius = fmaxf(cd->size.x*0.5f*fmaxf(s[0], fmaxf(s[1], s[2])), 0.005f);
    else if (cd->kind == COLLIDER_CYLINDER || cd->kind == COLLIDER_CAPSULE)
    {
        g.radius = fmaxf(cd->size.x*0.5f*fmaxf(s[0], s[2]), 0.005f);
        g.height = fmaxf(cd->size.y*s[1], cd->kind == COLLIDER_CAPSULE ? 2*g.radius : 0.01f);
    }
    else
    {
        g.kind = COLLIDER_BOX;
        g.half = (Vector3){ fmaxf(cd->size.x*0.5f*s[0], 0.005f), fmaxf(cd->size.y*0.5f*s[1], 0.005f), fmaxf(cd->size.z*0.5f*s[2], 0.005f) };
    }
    return g;
}

static float Volume(const ShapeGeo *g)
{
    if (g->kind == COLLIDER_SPHERE) return 4.0f/3.0f*PI*g->radius*g->radius*g->radius;
    if (g->kind == COLLIDER_CYLINDER) return PI*g->radius*g->radius*g->height;
    if (g->kind == COLLIDER_CAPSULE) return PI*g->radius*g->radius*(g->height - 2*g->radius) + 4.0f/3.0f*PI*g->radius*g->radius*g->radius;
    return 8.0f*g->half.x*g->half.y*g->half.z;
}

static void CreateShape(b3BodyId body, const ShapeGeo *g, b3ShapeDef *def)
{
    if (g->kind == COLLIDER_SPHERE)
    {
        b3Sphere sp = { g->xf.p, g->radius };
        b3CreateSphereShape(body, def, &sp);
    }
    else if (g->kind == COLLIDER_CAPSULE)
    {
        Quaternion q = RQ(g->xf.q);
        Vector3 c = V3(g->xf.p), up = Vector3RotateByQuaternion((Vector3){ 0, fmaxf(g->height*0.5f - g->radius, 0.0f), 0 }, q);
        b3Capsule cap = { B3(Vector3Subtract(c, up)), B3(Vector3Add(c, up)), g->radius };
        b3CreateCapsuleShape(body, def, &cap);
    }
    else if (g->kind == COLLIDER_CYLINDER)
    {
        b3HullData *hull = b3CreateCylinder(g->height, g->radius, -g->height*0.5f, 16);
        if (!hull) return;
        b3CreateTransformedHullShape(body, def, hull, g->xf, (b3Vec3){ 1, 1, 1 });
        b3DestroyHull(hull);
    }
    else
    {
        b3BoxHull box = b3MakeTransformedBoxHull(g->half.x, g->half.y, g->half.z, g->xf);
        b3CreateHullShape(body, def, &box.base);
    }
}

// The collider nodes of the body on id (id itself, then below it down to the next RigidBody)
static int CollectColliders(int id, bool withChildren, int *out, int n, int max, int depth)
{
    const Object *o = Scene_Get(id);
    if (!o || depth > 64) return n;
    const ColliderData *cd = COLLIDER_DATA(o);
    if (cd && cd->enabled && n < max) out[n++] = id;
    if (!withChildren) return n;
    int kids[256];
    int k = Scene_Children(id, kids, 256);
    for (int i = 0; i < k; i++)
        if (Scene_Get(kids[i]) && !RIGIDBODY_DATA(Scene_Get(kids[i]))) n = CollectColliders(kids[i], true, out, n, max, depth + 1);
    return n;
}

static void MakeBody(int id, int type, const RigidBodyData *rb)
{
    const Object *o = Scene_Get(id);
    Matrix w = Scene_World(id);
    Vector3 p = PosOf(w);
    Quaternion q = RotationOf(w);
    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = type == BODY_DYNAMIC ? b3_dynamicBody : type == BODY_KINEMATIC ? b3_kinematicBody : b3_staticBody;
    bd.position = B3(p);
    bd.rotation = B3Q(q);
    bd.name = o->name;
    bd.userData = Tag(id);
    if (rb)
    {
        bd.linearDamping = rb->linearDamping;
        bd.angularDamping = rb->angularDamping;
        bd.gravityScale = rb->gravityScale;
        bd.isAwake = !rb->startAsleep;
        if (rb->lockRotation) bd.motionLocks = (b3MotionLocks){ .angularX = true, .angularY = true, .angularZ = true };
    }
    b3BodyId body = b3CreateBody(world, &bd);
    if (rb && rb->continuous) b3Body_SetBullet(body, true);

    static int cols[MAX_OBJECTS];
    int n = CollectColliders(id, rb != NULL, cols, 0, MAX_OBJECTS, 0);
    Matrix inv = MatrixInvert(RigidMatrix(p, q));
    static ShapeGeo geo[MAX_OBJECTS];
    float volume = 0;
    for (int i = 0; i < n; i++)
    {
        geo[i] = Geometry(cols[i], COLLIDER_DATA(Scene_Get(cols[i])), inv);
        if (!COLLIDER_DATA(Scene_Get(cols[i]))->trigger) volume += Volume(&geo[i]);
    }
    float density = rb && volume > 0 ? rb->mass/volume : 1000.0f;
    for (int i = 0; i < n; i++)
    {
        const ColliderData *cd = COLLIDER_DATA(Scene_Get(cols[i]));
        b3ShapeDef sd = b3DefaultShapeDef();
        sd.density = cd->trigger ? 0.0f : density;
        sd.baseMaterial.friction = rb ? rb->friction : 0.6f;
        sd.baseMaterial.restitution = rb ? rb->bounciness : 0.0f;
        sd.filter.categoryBits = 1ull << (cd->layer & 31);
        sd.filter.maskBits = Project_LayerMask(cd->layer & 31);
        sd.isSensor = cd->trigger;
        sd.enableSensorEvents = true;
        sd.enableContactEvents = !cd->trigger;
        sd.enableHitEvents = !cd->trigger && type == BODY_DYNAMIC;
        sd.updateBodyMass = false;
        sd.userData = Tag(cols[i]);
        CreateShape(body, &geo[i], &sd);
        owner[cols[i]] = id;
    }
    if (type == BODY_DYNAMIC) b3Body_ApplyMassFromShapes(body);

    PBody *b = &pb[id];
    *b = (PBody){ .state = PB_BODY, .type = type, .autoStatic = rb == NULL, .enabled = true, .body = body,
                  .prevP = p, .currP = p, .prevQ = q, .currQ = q, .lastWorld = w };
    if (!Scene_EffectiveVisible(id)) { b3Body_Disable(body); b->enabled = false; }
    if (type == BODY_DYNAMIC) dynDirty = true;
    bodyCount++;
}

// A static height field for a terrain (id >= 0) or for the ground over the scene's extent (id -1)
static void MakeGround(int id)
{
    if (fieldCount >= MAX_FIELDS) return;
    int n;
    float size, x0, z0;
    if (id >= 0)
    {
        const TerrainData *td = TERRAIN_DATA(Scene_Get(id));
        Vector3 c = Scene_WorldPos(id);
        n = td->resolution < 2 ? 2 : td->resolution > 1024 ? 1024 : td->resolution;
        size = fmaxf(td->size, 1.0f);
        x0 = c.x - size*0.5f; z0 = c.z - size*0.5f;
    }
    else
    {
        n = 256;
        size = 2*Scene_Extent();
        x0 = z0 = -Scene_Extent();
    }
    int pts = n + 1;
    float step = size/n;
    float *h = (float *)malloc(sizeof(float)*pts*pts);
    if (!h) return;
    float lo = 1e30f, hi = -1e30f;
    for (int j = 0; j < pts; j++)
        for (int i = 0; i < pts; i++)
        {
            float x = x0 + i*step, z = z0 + j*step, v;
            if (id < 0 || !Terrain_HeightAt(x, z, &v)) v = Scene_GroundHeight(x, z);
            h[j*pts + i] = v;
            lo = fminf(lo, v); hi = fmaxf(hi, v);
        }
    if (hi - lo < 0.01f) { lo -= 0.5f; hi += 0.5f; }
    b3HeightFieldDef def = { .heights = h, .scale = { step, 1, step }, .countX = pts, .countZ = pts,
                             .globalMinimumHeight = lo, .globalMaximumHeight = hi };
    b3HeightFieldData *hf = b3CreateHeightField(&def);
    free(h);
    if (!hf) return;
    fields[fieldCount++] = hf;
    b3BodyDef bd = b3DefaultBodyDef();
    bd.position = (b3Vec3){ x0, 0, z0 };
    bd.userData = Tag(id);
    b3BodyId body = b3CreateBody(world, &bd);
    b3ShapeDef sd = b3DefaultShapeDef();
    sd.userData = Tag(id);
    sd.enableSensorEvents = true;
    sd.filter.categoryBits = 1;
    sd.filter.maskBits = Project_LayerMask(0);
    b3CreateHeightFieldShape(body, &sd, hf);
    if (id >= 0) { pb[id] = (PBody){ .state = PB_BODY, .type = BODY_STATIC, .enabled = true, .body = body, .lastWorld = Scene_World(id) }; owner[id] = id; bodyCount++; }
}

// A CharacterController's capsule: a kinematic body the node's moves carry along
static void MakeCharacter(int id)
{
    const CharacterData *cd = CHARACTER_DATA(Scene_Get(id));
    Matrix w = Scene_World(id);
    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_kinematicBody;
    bd.position = B3(PosOf(w));
    bd.name = Scene_Get(id)->name;
    bd.userData = Tag(id);
    b3BodyId body = b3CreateBody(world, &bd);
    b3ShapeDef sd = b3DefaultShapeDef();
    int layer = cd->layer & 31;
    sd.filter.categoryBits = 1ull << layer;
    sd.filter.maskBits = Project_LayerMask(layer);
    sd.enableSensorEvents = true;
    sd.enableContactEvents = true;
    sd.userData = Tag(id);
    b3Capsule cap = Character_Capsule(cd);
    b3CreateCapsuleShape(body, &sd, &cap);
    owner[id] = id;
    pb[id] = (PBody){ .state = PB_BODY, .type = BODY_KINEMATIC, .character = true, .enabled = true, .body = body,
                      .prevP = PosOf(w), .currP = PosOf(w), .prevQ = QuaternionIdentity(), .currQ = QuaternionIdentity(), .lastWorld = w };
    if (!Scene_EffectiveVisible(id)) { b3Body_Disable(body); pb[id].enabled = false; }
    bodyCount++;
}

static bool UnderRigidBody(int id)
{
    const Object *o = Scene_Get(id);
    for (int d = 0; o && o->parent >= 0 && d < 128; d++)
    {
        o = Scene_Get(o->parent);
        if (o && RIGIDBODY_DATA(o)) return true;
    }
    return false;
}

static void CreateFor(int id)
{
    const Object *o = Scene_Get(id);
    pb[id].state = PB_SKIP;
    if (!o) return;
    const RigidBodyData *rb = RIGIDBODY_DATA(o);
    if (rb) MakeBody(id, rb->type % BODY_TYPE_COUNT, rb);
    else if (CHARACTER_DATA(o)) MakeCharacter(id);
    else if (TERRAIN_DATA(o) && Scene_EffectiveVisible(id)) MakeGround(id);
    else if (COLLIDER_DATA(o) && COLLIDER_DATA(o)->enabled && !UnderRigidBody(id)) MakeBody(id, BODY_STATIC, NULL);
}

static void DestroyFor(int id)
{
    if (pb[id].state != PB_BODY) { pb[id].state = PB_SKIP; return; }
    if (b3Body_IsValid(pb[id].body)) b3DestroyBody(pb[id].body);
    if (pb[id].type == BODY_DYNAMIC) dynDirty = true;
    pb[id].state = PB_SKIP;
    bodyCount--;
    for (int i = 0; i < pbHigh; i++) if (owner[i] == id) owner[i] = -1;
}

// ----------------------------------------------------------------------------
// Session
// ----------------------------------------------------------------------------
static void LogFcn(const char *msg) { TraceLog(LOG_WARNING, "BOX3D: %s", msg); }

void Physics_Begin(void)
{
    Physics_End();
    b3SetLogFcn(LogFcn);
    b3WorldDef wd = b3DefaultWorldDef();
    wd.gravity = B3(Project_Get()->gravity);
    wd.workerCount = 1;
    world = b3CreateWorld(&wd);
    running = true;
    Character_Begin();
    accum = 0;
    bodyCount = 0;
    dynCount = 0;
    eventCount = 0;
    // Only what the last session wrote: clearing all of pb would touch (and keep) its every page
    memset(pb, 0, sizeof(PBody)*(size_t)pbHigh);
    int cap = Scene_Capacity();
    pbHigh = cap < MAX_OBJECTS ? cap : MAX_OBJECTS;
    for (int i = 0; i < pbHigh; i++) owner[i] = -1;
    bool terrain = false;
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        if (!Scene_Get(id)) { pb[id].state = PB_SKIP; continue; }
        CreateFor(id);
        if (pb[id].state == PB_BODY && TERRAIN_DATA(Scene_Get(id))) terrain = true;
    }
    if (!terrain) MakeGround(-1);
    Joints_Begin();
    TraceLog(LOG_INFO, "PHYSICS: %d bodies, %d joints, ground: %s", bodyCount, Physics_JointCount(), terrain ? "terrain" : "flat or game ground");
    dynDirty = true;
}

void Physics_End(void)
{
    if (!running) return;
    Joints_End();
    b3DestroyWorld(world);
    for (int i = 0; i < fieldCount; i++) b3DestroyHeightField(fields[i]);
    fieldCount = 0;
    running = false;
    Character_Begin();
    bodyCount = 0;
    dynCount = 0;
}

bool Physics_Running(void) { return running; }
b3WorldId Physics_World(void) { return world; }
int Physics_ShapeNode(b3ShapeId s) { return Untag(s); }
bool Physics_ShapeIsDynamic(b3ShapeId s) { return b3Shape_IsValid(s) && b3Body_GetType(b3Shape_GetBody(s)) == b3_dynamicBody; }
int Physics_ShapeBody(b3ShapeId s) { return b3Shape_IsValid(s) ? (int)(intptr_t)b3Body_GetUserData(b3Shape_GetBody(s)) - 1 : -1; }
bool Physics_HasBody(int id) { return HasBody(id); }
bool Physics_Owns(int id) { return IsDynamic(id) && pb[id].enabled; }
int Physics_BodyOf(int id) { return running && id >= 0 && id < pbHigh ? owner[id] : -1; }
int Physics_BodyCount(void) { return running ? bodyCount : 0; }
b3BodyId Physics_Body(int bodyNode) { return HasBody(bodyNode) ? pb[bodyNode].body : b3_nullBodyId; }
b3Quat Physics_Quat(Quaternion q) { return B3Q(q); }
Quaternion Physics_RlQuat(b3Quat q) { return RQ(q); }

int Physics_NodeBody(int id, bool *wait)
{
    *wait = false;
    for (int d = 0; running && Scene_Get(id) && d < 128; d++)
    {
        if (id >= pbHigh || pb[id].state == PB_NONE || pb[id].state == PB_PENDING) { *wait = true; return -1; }
        if (pb[id].state == PB_BODY) return id;
        id = Scene_Get(id)->parent;
    }
    return -1;
}

void Physics_SetBodyType(int id, int type)
{
    if (!HasBody(id) || pb[id].character || pb[id].type == type || type == BODY_STATIC) return;
    PBody *b = &pb[id];
    b3Vec3 v = b3Body_GetLinearVelocity(b->body), w = b3Body_GetAngularVelocity(b->body);
    b3Body_SetType(b->body, type == BODY_DYNAMIC ? b3_dynamicBody : b3_kinematicBody);
    b3WorldTransform t = b3Body_GetTransform(b->body);
    b->type = type;
    b->prevP = b->currP = V3(t.p);
    b->prevQ = b->currQ = RQ(t.q);
    b->wrote = false;
    b->lastWorld = Scene_World(id);
    if (type == BODY_DYNAMIC)
    {
        b3Body_ApplyMassFromShapes(b->body);
        b3Body_SetLinearVelocity(b->body, v);
        b3Body_SetAngularVelocity(b->body, w);
        b3Body_SetAwake(b->body, true);
    }
    else
    {
        b3Body_SetLinearVelocity(b->body, (b3Vec3){ 0, 0, 0 });
        b3Body_SetAngularVelocity(b->body, (b3Vec3){ 0, 0, 0 });
    }
    dynDirty = true;
}

int Physics_BodyType(int id) { return HasBody(id) ? pb[id].type : -1; }

void Physics_SetGroup(int id, int group)
{
    if (!HasBody(id)) return;
    b3ShapeId shapes[64];
    int n = b3Body_GetShapes(pb[id].body, shapes, 64);
    for (int i = 0; i < n; i++)
    {
        b3Filter f = b3Shape_GetFilter(shapes[i]);
        if (f.groupIndex == group) continue;
        f.groupIndex = group;
        b3Shape_SetFilter(shapes[i], f, true);
    }
}

void Physics_Suspend(int id, bool on)
{
    if (!HasBody(id) || pb[id].suspended == on) return;
    pb[id].suspended = on;
    bool vis = Scene_EffectiveVisible(id) && !on;
    if (vis != pb[id].enabled)
    {
        if (vis) b3Body_Enable(pb[id].body); else b3Body_Disable(pb[id].body);
        pb[id].enabled = vis;
    }
}

static void RebuildDynList(void)
{
    dynCount = 0;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++) if (IsDynamic(id)) dyn[dynCount++] = id;
    dynDirty = false;
}

// The world transform the node's local values give now (its parent as of the last Scene_Sync)
static Matrix WorldFromLocal(const Object *o)
{
    Matrix local = MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), RotYXZ(o->rot)), MatrixTranslate(o->pos.x, o->pos.y, o->pos.z));
    return Scene_Get(o->parent) ? MatrixMultiply(local, Scene_World(o->parent)) : local;
}

// Bodies follow the scene: new and deleted nodes, visibility, scripts moving nodes
static void FollowScene(float frameTime)
{
    int cap = Scene_Capacity();
    if (cap > pbHigh)
    {
        int high = cap < MAX_OBJECTS ? cap : MAX_OBJECTS;
        for (int i = pbHigh; i < high; i++) owner[i] = -1;
        pbHigh = high;
    }
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        PBody *b = &pb[id];
        Object *o = Scene_Get(id);
        if (b->state == PB_SKIP) continue;
        if (!o) { DestroyFor(id); continue; }
        if (b->state == PB_NONE) { b->state = PB_PENDING; continue; }    // made since the last sync: next frame
        if (b->state == PB_PENDING) { CreateFor(id); continue; }
        // A body whose component went away
        bool keep = b->character ? CHARACTER_DATA(o) != NULL && !RIGIDBODY_DATA(o)
                  : b->autoStatic ? COLLIDER_DATA(o) != NULL : (RIGIDBODY_DATA(o) != NULL || TERRAIN_DATA(o) != NULL);
        if (!keep) { DestroyFor(id); continue; }
        bool vis = Scene_EffectiveVisible(id) && !b->suspended;
        if (vis != b->enabled)
        {
            if (vis) b3Body_Enable(b->body); else b3Body_Disable(b->body);
            b->enabled = vis;
        }
        if (!vis) continue;
        if (b->type == BODY_DYNAMIC)
        {
            if (b->wrote && (!Vector3Equals(o->pos, b->wrotePos) || !Vector3Equals(o->rot, b->wroteRot)))
            {
                Matrix w = WorldFromLocal(o);           // a script moved the node: teleport
                Vector3 p = PosOf(w);
                Quaternion q = RotationOf(w);
                b3Body_SetTransform(b->body, B3(p), B3Q(q));
                b->prevP = b->currP = p;
                b->prevQ = b->currQ = q;
                b->wrote = false;
            }
            continue;
        }
        if (TERRAIN_DATA(o) && !RIGIDBODY_DATA(o)) continue;
        Matrix w = Scene_World(id);
        bool moved = !SameMatrix(w, b->lastWorld);
        if (moved && b->type == BODY_STATIC)
        {
            if (!b->autoStatic) { b3Body_SetTransform(b->body, B3(PosOf(w)), B3Q(RotationOf(w))); b->lastWorld = w; continue; }
            b3Body_SetType(b->body, b3_kinematicBody);      // a collider the game moves pushes dynamic bodies
            b->type = BODY_KINEMATIC;
        }
        if (b->type != BODY_KINEMATIC || frameTime <= 0) continue;     // no step this frame: the motion adds up for the next
        if (moved)
        {
            b3WorldTransform t = { B3(PosOf(w)), b->character ? (b3Quat){ { 0, 0, 0 }, 1 } : B3Q(RotationOf(w)) };   // a capsule stays upright
            b3Body_SetTargetTransform(b->body, t, frameTime, true);
        }
        else
        {
            b3Body_SetLinearVelocity(b->body, (b3Vec3){ 0, 0, 0 });
            b3Body_SetAngularVelocity(b->body, (b3Vec3){ 0, 0, 0 });
        }
        b->lastWorld = w;
    }
}

static void Queue(int kind, int a, int b, Vector3 p, Vector3 n, float speed)
{
    if (eventCount < MAX_EVENTS) events[eventCount++] = (PEvent){ kind, a, b, p, n, speed };
}

static void GatherEvents(void)
{
    b3ContactEvents ce = b3World_GetContactEvents(world);
    for (int i = 0; i < ce.beginCount; i++) Queue(EV_BEGIN, Untag(ce.beginEvents[i].shapeIdA), Untag(ce.beginEvents[i].shapeIdB), (Vector3){ 0 }, (Vector3){ 0 }, 0);
    for (int i = 0; i < ce.endCount; i++)
    {
        if (!b3Shape_IsValid(ce.endEvents[i].shapeIdA) || !b3Shape_IsValid(ce.endEvents[i].shapeIdB)) continue;   // a shape was destroyed
        Queue(EV_END, Untag(ce.endEvents[i].shapeIdA), Untag(ce.endEvents[i].shapeIdB), (Vector3){ 0 }, (Vector3){ 0 }, 0);
    }
    for (int i = 0; i < ce.hitCount; i++)
    {
        const b3ContactHitEvent *h = &ce.hitEvents[i];
        Queue(EV_HIT, Untag(h->shapeIdA), Untag(h->shapeIdB), V3(h->point), V3(h->normal), h->approachSpeed);
    }
    b3SensorEvents se = b3World_GetSensorEvents(world);
    for (int i = 0; i < se.beginCount; i++) Queue(EV_TRIGGER_IN, Untag(se.beginEvents[i].sensorShapeId), Untag(se.beginEvents[i].visitorShapeId), (Vector3){ 0 }, (Vector3){ 0 }, 0);
    for (int i = 0; i < se.endCount; i++)
    {
        if (!b3Shape_IsValid(se.endEvents[i].sensorShapeId) || !b3Shape_IsValid(se.endEvents[i].visitorShapeId)) continue;
        Queue(EV_TRIGGER_OUT, Untag(se.endEvents[i].sensorShapeId), Untag(se.endEvents[i].visitorShapeId), (Vector3){ 0 }, (Vector3){ 0 }, 0);
    }
}

// Contacts go to the scripts of the nodes that own the bodies (both sides)
static void DispatchEvents(void)
{
    static const char *const hooks[] = { "on_collision", "on_collision_end", "on_hit", "on_trigger_enter", "on_trigger_exit" };
    int n = eventCount;
    eventCount = 0;
    for (int i = 0; i < n; i++)
    {
        PEvent e = events[i];
        int a = e.a >= 0 ? owner[e.a] : -1, b = e.b >= 0 ? owner[e.b] : -1;
        if (a == b) continue;
        const char *hook = hooks[e.kind];
        if (e.kind == EV_HIT)
        {
            Vector3 flip = Vector3Negate(e.normal);         // Box3D's normal points from A to B: give each side the one pointing at it
            if (a >= 0) Script_CallContactHook(a, hook, b, &e.point, &flip, e.speed);
            if (b >= 0) Script_CallContactHook(b, hook, a, &e.point, &e.normal, e.speed);
        }
        else
        {
            if (a >= 0) Script_CallContactHook(a, hook, b, NULL, NULL, 0);
            if (b >= 0) Script_CallContactHook(b, hook, a, NULL, NULL, 0);
        }
    }
}

// Dynamic nodes take the body's place, interpolated between the last two steps
static void WriteNodes(float alpha)
{
    for (int k = 0; k < dynCount; k++)
    {
        int id = dyn[k];
        PBody *b = &pb[id];
        Object *o = Scene_Get(id);
        if (!o || !b->enabled || b->state != PB_BODY) continue;
        Vector3 p = Vector3Lerp(b->prevP, b->currP, alpha);
        Quaternion q = QuaternionSlerp(b->prevQ, b->currQ, alpha);
        Matrix w = MatrixMultiply(MatrixMultiply(MatrixScale(o->scale.x, o->scale.y, o->scale.z), QuaternionToMatrix(q)), MatrixTranslate(p.x, p.y, p.z));
        Matrix local = Scene_Get(o->parent) ? MatrixMultiply(w, MatrixInvert(Scene_World(o->parent))) : w;
        Vector3 s = o->scale;
        Matrix rot = MatrixMultiply(MatrixScale(fabsf(s.x) > 1e-6f ? 1/s.x : 1, fabsf(s.y) > 1e-6f ? 1/s.y : 1, fabsf(s.z) > 1e-6f ? 1/s.z : 1), local);
        rot.m12 = rot.m13 = rot.m14 = 0;
        rot = RemoveScale(rot);             // the parent's scale
        o->pos = (Vector3){ local.m12, local.m13, local.m14 };
        o->rot = EulerYXZFromMatrix(rot);
        b->wrotePos = o->pos;
        b->wroteRot = o->rot;
        b->wrote = true;
    }
}

void Physics_Update(float dt)
{
    if (!running) return;
    int steps = (int)((accum + dt)/PHYSICS_STEP + 1e-3f);       // 1e-3: frames of exactly one step despite rounding
    if (steps > 4) steps = 4;
    FollowScene(steps*PHYSICS_STEP);
    Joints_Follow();
    if (dynDirty) RebuildDynList();
    accum += dt;
    for (int s = 0; s < steps; s++)
    {
        for (int k = 0; k < dynCount; k++) { PBody *b = &pb[dyn[k]]; b->prevP = b->currP; b->prevQ = b->currQ; }
        b3World_Step(world, PHYSICS_STEP, PHYSICS_SUBSTEPS);
        accum -= PHYSICS_STEP;
        for (int k = 0; k < dynCount; k++)
        {
            PBody *b = &pb[dyn[k]];
            b3WorldTransform t = b3Body_GetTransform(b->body);
            b->currP = V3(t.p);
            b->currQ = RQ(t.q);
        }
        GatherEvents();
        Joints_AfterStep();
    }
    if (accum >= PHYSICS_STEP) accum = fmodf(accum, PHYSICS_STEP);   // more than 4 steps behind: drop the time
    if (accum < 0) accum = 0;
    WriteNodes(Clamp(accum/PHYSICS_STEP, 0.0f, 1.0f));
    DispatchEvents();
    Joints_Dispatch();
}

// ----------------------------------------------------------------------------
// Queries and control
// ----------------------------------------------------------------------------
Vector3 Physics_Velocity(int id) { return HasBody(id) ? V3(b3Body_GetLinearVelocity(pb[id].body)) : (Vector3){ 0 }; }
Vector3 Physics_AngularVelocity(int id) { return HasBody(id) ? V3(b3Body_GetAngularVelocity(pb[id].body)) : (Vector3){ 0 }; }
void Physics_SetVelocity(int id, Vector3 v) { if (IsDynamic(id)) { b3Body_SetLinearVelocity(pb[id].body, B3(v)); b3Body_SetAwake(pb[id].body, true); } }
void Physics_SetAngularVelocity(int id, Vector3 w) { if (IsDynamic(id)) { b3Body_SetAngularVelocity(pb[id].body, B3(w)); b3Body_SetAwake(pb[id].body, true); } }
void Physics_ApplyForce(int id, Vector3 f, const Vector3 *point)
{
    if (!IsDynamic(id)) return;
    if (point) b3Body_ApplyForce(pb[id].body, B3(f), B3(*point), true);
    else b3Body_ApplyForceToCenter(pb[id].body, B3(f), true);
}
void Physics_ApplyImpulse(int id, Vector3 j, const Vector3 *point)
{
    if (!IsDynamic(id)) return;
    b3Body_SetAwake(pb[id].body, true);         // impulses are ignored by sleeping bodies
    if (point) b3Body_ApplyLinearImpulse(pb[id].body, B3(j), B3(*point), true);
    else b3Body_ApplyLinearImpulseToCenter(pb[id].body, B3(j), true);
}
void Physics_ApplyTorque(int id, Vector3 t) { if (IsDynamic(id)) b3Body_ApplyTorque(pb[id].body, B3(t), true); }
void Physics_ApplyAngularImpulse(int id, Vector3 j) { if (IsDynamic(id)) { b3Body_SetAwake(pb[id].body, true); b3Body_ApplyAngularImpulse(pb[id].body, B3(j), true); } }
float Physics_Mass(int id) { return IsDynamic(id) ? b3Body_GetMass(pb[id].body) : 0.0f; }
bool Physics_IsAwake(int id) { return HasBody(id) && b3Body_IsAwake(pb[id].body); }
void Physics_Wake(int id) { if (IsDynamic(id)) b3Body_SetAwake(pb[id].body, true); }
BoundingBox Physics_Bounds(int id)
{
    if (!HasBody(id) || b3Body_GetShapeCount(pb[id].body) == 0) return (BoundingBox){ 0 };
    b3AABB a = b3Body_ComputeAABB(pb[id].body);
    return (BoundingBox){ V3(a.lowerBound), V3(a.upperBound) };
}
void Physics_SetGravity(Vector3 g) { if (running) b3World_SetGravity(world, B3(g)); }
Vector3 Physics_Gravity(void) { return running ? V3(b3World_GetGravity(world)) : Project_Get()->gravity; }

void Physics_Explode(Vector3 center, float radius, float impulse)
{
    if (!running || radius <= 0) return;
    if (dynDirty) RebuildDynList();
    for (int k = 0; k < dynCount; k++)
    {
        int id = dyn[k];
        if (!pb[id].enabled) continue;
        Vector3 c = V3(b3Body_GetWorldCenterOfMass(pb[id].body));
        Vector3 d = Vector3Subtract(c, center);
        float dist = Vector3Length(d);
        if (dist >= radius) continue;
        Vector3 dir = dist > 1e-4f ? Vector3Scale(d, 1.0f/dist) : (Vector3){ 0, 1, 0 };
        Physics_ApplyImpulse(id, Vector3Scale(dir, impulse*(1.0f - dist/radius)), NULL);
    }
}

// A query filter for the layers mask (0: every layer). The query's own category is every layer, so
// a shape's collision list does not hide it from queries.
static b3QueryFilter LayerFilter(unsigned layers)
{
    b3QueryFilter f = b3DefaultQueryFilter();
    f.categoryBits = UINT64_MAX;
    f.maskBits = layers ? layers : UINT64_MAX;
    return f;
}

// Whether a query skips the shape: a sensor, or a shape of ignore or of a node below it
static bool Skipped(b3ShapeId s, int ignore)
{
    if (b3Shape_IsSensor(s)) return true;
    if (ignore < 0) return false;
    int id = Untag(s);
    return id >= 0 && (id == ignore || Scene_IsAncestor(ignore, id));
}

typedef struct CastCtx { int ignore; bool hit; b3ShapeId shape; Vector3 point, normal; float fraction; } CastCtx;

static float CastFcn(b3ShapeId s, b3Pos point, b3Vec3 normal, float fraction, uint64_t material, int tri, int child, void *ctx)
{
    (void)material; (void)tri; (void)child;
    CastCtx *c = (CastCtx *)ctx;
    if (Skipped(s, c->ignore)) return -1;
    if (!c->hit || fraction < c->fraction) { c->hit = true; c->shape = s; c->point = V3(point); c->normal = V3(normal); c->fraction = fraction; }
    return fraction;            // clip: only closer shapes from now on
}

bool Physics_RaycastEx(Ray ray, float maxDist, unsigned layers, int ignore, CollisionHit *hit)
{
    if (!running || maxDist <= 0) return false;
    Vector3 dir = Vector3Normalize(ray.direction);
    CastCtx c = { .ignore = ignore };
    b3World_CastRay(world, B3(ray.position), B3(Vector3Scale(dir, maxDist)), LayerFilter(layers), CastFcn, &c);
    if (!c.hit) return false;
    if (hit) *hit = (CollisionHit){ .id = Untag(c.shape), .point = c.point, .normal = c.normal, .distance = c.fraction*maxDist };
    return true;
}

bool Physics_Raycast(Ray ray, float maxDist, unsigned layers, CollisionHit *hit) { return Physics_RaycastEx(ray, maxDist, layers, -1, hit); }

// The shape's points relative to its center, and its radius
static b3ShapeProxy Proxy(const QueryShape *q, b3Vec3 pts[8])
{
    Matrix rot = RotYXZ(q->rotation);
    if (q->kind == QSHAPE_CAPSULE)
    {
        float r = fmaxf(q->radius, 0.001f), half = fmaxf(q->height*0.5f - r, 0.0f);
        Vector3 up = Vector3Transform((Vector3){ 0, half, 0 }, rot);
        pts[0] = B3(up); pts[1] = B3(Vector3Negate(up));
        return (b3ShapeProxy){ pts, half > 0 ? 2 : 1, r };
    }
    if (q->kind == QSHAPE_BOX)
    {
        Vector3 h = { fmaxf(q->size.x, 0.001f)*0.5f, fmaxf(q->size.y, 0.001f)*0.5f, fmaxf(q->size.z, 0.001f)*0.5f };
        for (int i = 0; i < 8; i++)
            pts[i] = B3(Vector3Transform((Vector3){ i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z }, rot));
        return (b3ShapeProxy){ pts, 8, 0 };
    }
    pts[0] = (b3Vec3){ 0, 0, 0 };
    return (b3ShapeProxy){ pts, 1, fmaxf(q->radius, 0.001f) };
}

bool Physics_ShapeCast(const QueryShape *shape, Vector3 from, Vector3 to, unsigned layers, int ignore, CollisionHit *hit)
{
    if (!running || !shape) return false;
    b3Vec3 pts[8];
    b3ShapeProxy proxy = Proxy(shape, pts);
    CastCtx c = { .ignore = ignore };
    Vector3 d = Vector3Subtract(to, from);
    b3World_CastShape(world, B3(from), &proxy, B3(d), LayerFilter(layers), CastFcn, &c);
    if (!c.hit) return false;
    if (hit) *hit = (CollisionHit){ .id = Untag(c.shape), .point = c.point, .normal = c.normal, .distance = c.fraction*Vector3Length(d) };
    return true;
}

typedef struct OverlapCtx { int ignore, *out, n, max; bool ground; } OverlapCtx;

static bool OverlapFcn(b3ShapeId s, void *ctx)
{
    OverlapCtx *c = (OverlapCtx *)ctx;
    if (Skipped(s, c->ignore)) return true;
    int id = Untag(s);
    for (int i = 0; i < c->n; i++) if (c->out[i] == id) return true;      // each node once
    if (c->n < c->max) c->out[c->n++] = id;
    return c->n < c->max;
}

int Physics_Overlap(const QueryShape *shape, Vector3 center, unsigned layers, int ignore, int *out, int max)
{
    if (!running || !shape || !out || max <= 0) return 0;
    b3Vec3 pts[8];
    b3ShapeProxy proxy = Proxy(shape, pts);
    OverlapCtx c = { .ignore = ignore, .out = out, .max = max };
    b3World_OverlapShape(world, B3(center), &proxy, LayerFilter(layers), OverlapFcn, &c);
    return c.n;
}
