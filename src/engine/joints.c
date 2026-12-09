// Joints: the Joint component, which ties two physics bodies together with a Box3D joint (hinge,
// ball, slider, distance or weld) while the game plays. See engine.h.
#include "physics_internal.h"
#include <float.h>

// ----------------------------------------------------------------------------
// The component
// ----------------------------------------------------------------------------
static const char *const jointTypes[JOINT_TYPE_COUNT] = { "Fixed", "Hinge", "Ball", "Slider", "Distance" };
static const char *const jointAxes[3] = { "X", "Y", "Z" };

static const PropDesc propsJoint[] = {
    { "joint_type", "Type", PT_ENUM, PROP_OFFSET(JointData, type), 0, 0, 0, jointTypes, JOINT_TYPE_COUNT, 0 },
    { "connect_to", "Connect To", PT_STRING, PROP_OFFSET(JointData, connectTo), 0, 0, 0, NULL, 0, 0 },
    { "joint_anchor", "Anchor", PT_VEC3, PROP_OFFSET(JointData, anchor), -100, 100, 0.05f, NULL, 0, 0 },
    { "joint_axis", "Axis", PT_ENUM, PROP_OFFSET(JointData, axis), 0, 0, 0, jointAxes, 3, 0 },
    { "joint_collide", "Bodies Collide", PT_BOOL, PROP_OFFSET(JointData, collide), 0, 0, 0, NULL, 0, 0 },
    { "use_limit", "Limit", PT_BOOL, PROP_OFFSET(JointData, useLimit), 0, 0, 0, NULL, 0, 0 },
    { "limit_min", "Limit Min", PT_FLOAT, PROP_OFFSET(JointData, limitMin), -1000, 1000, 1, NULL, 0, 0 },
    { "limit_max", "Limit Max", PT_FLOAT, PROP_OFFSET(JointData, limitMax), -1000, 1000, 1, NULL, 0, 0 },
    { "use_motor", "Motor", PT_BOOL, PROP_OFFSET(JointData, useMotor), 0, 0, 0, NULL, 0, 0 },
    { "motor_speed", "Motor Speed", PT_FLOAT, PROP_OFFSET(JointData, motorSpeed), -10000, 10000, 1, NULL, 0, 0 },
    { "motor_strength", "Motor Strength", PT_FLOAT, PROP_OFFSET(JointData, motorStrength), 0, 1000000, 10, NULL, 0, 0 },
    { "use_spring", "Spring", PT_BOOL, PROP_OFFSET(JointData, useSpring), 0, 0, 0, NULL, 0, 0 },
    { "spring_hertz", "Spring Stiffness (Hz)", PT_FLOAT, PROP_OFFSET(JointData, springHertz), 0, 60, 0.1f, NULL, 0, 0 },
    { "spring_damping", "Spring Damping", PT_FLOAT, PROP_OFFSET(JointData, springDamping), 0, 10, 0.05f, NULL, 0, 0 },
    { "spring_target", "Spring Target", PT_FLOAT, PROP_OFFSET(JointData, springTarget), -1000, 1000, 1, NULL, 0, 0 },
    { "joint_length", "Length", PT_FLOAT, PROP_OFFSET(JointData, length), 0, 1000, 0.05f, NULL, 0, 0 },
    { "break_force", "Break Force (N)", PT_FLOAT, PROP_OFFSET(JointData, breakForce), 0, 10000000, 100, NULL, 0, 0 },
    { "use_twist", "Twist Limit", PT_BOOL, PROP_OFFSET(JointData, useTwist), 0, 0, 0, NULL, 0, 0 },
    { "twist_min", "Twist Min", PT_FLOAT, PROP_OFFSET(JointData, twistMin), -178, 178, 1, NULL, 0, 0 },
    { "twist_max", "Twist Max", PT_FLOAT, PROP_OFFSET(JointData, twistMax), -178, 178, 1, NULL, 0, 0 },
};

static void JointDefaults(void *d)
{
    *(JointData *)d = (JointData){ .type = JOINT_HINGE, .axis = 1, .limitMin = -45, .limitMax = 45, .motorSpeed = 90, .motorStrength = 100,
                                   .springHertz = 2, .springDamping = 0.5f,
                                   .twistMin = -45, .twistMax = 45 };
}

int Joint_FindNamed(const char *name)
{
    if (!name || !name[0]) return -1;
    for (int i = 0; i < Scene_Capacity(); i++) { const Object *o = Scene_Get(i); if (o && strcmp(o->name, name) == 0) return i; }
    return -1;
}

int Joint_FindNear(int from, const char *name)
{
    if (!name || !name[0]) return -1;
    int best = -1, bestUp = 1 << 30;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        if (!o || strcmp(o->name, name) != 0) continue;
        // How far up from from the closest common ancestor is
        int up = 0, a = from;
        for (; Scene_Get(a) && up < 256; a = Scene_Get(a)->parent, up++) if (a == i || Scene_IsAncestor(a, i)) break;
        if (!Scene_Get(a)) up = 1 << 29;
        if (up < bestUp) { best = i; bestUp = up; }
    }
    return best;
}

// The node of the RigidBody at or above id, -1: none
static int RigidBodyAbove(int id)
{
    for (int d = 0; Scene_Get(id) && d < 128; d++, id = Scene_Get(id)->parent)
        if (RIGIDBODY_DATA(Scene_Get(id))) return id;
    return -1;
}

static void JointDescribe(const Object *o, const void *data, char *buf, int size)
{
    const JointData *jd = (const JointData *)data;
    static const char *const what[JOINT_TYPE_COUNT] = {
        "Welds the two bodies together.",
        "Turns around the axis. Limits and target in degrees, motor in degrees/s.",
        "Turns freely around the pivot. Limit Max is a cone around the axis, Twist the turn around it (degrees). The motor resists turning up to its strength (joint friction).",
        "Slides along the axis. Limits and target in units, motor in units/s.",
        "A rope from this node to the pivot. Limits: shortest and longest (units)." };
    int body = RigidBodyAbove(o->id);
    int other = Joint_FindNear(o->id, jd->connectTo);
    const char *warn = body < 0 && other < 0 ? "\nNo RigidBody here or above, and nothing to connect to."
                     : jd->connectTo[0] && other < 0 ? "\nNo node has the Connect To name."
                     : other >= 0 && (other == o->id || Scene_IsAncestor(o->id, other)) && RigidBodyAbove(other) == body ? "\nConnect To is part of this body." : "";
    snprintf(buf, size, "%s\nTies %s to %s.%s", what[jd->type % JOINT_TYPE_COUNT], body >= 0 ? Scene_Get(body)->name : "this node's body",
             jd->connectTo[0] ? jd->connectTo : "the world", warn);
}

// The connect_to property offers the scene's node names
static int JointChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    if (strcmp(key, "connect_to") != 0) return 0;
    int n = 0;
    for (int i = 0; i < Scene_Capacity() && n < max; i++)
    {
        const Object *x = Scene_Get(i);
        if (!x || x == o || !x->name[0] || !Scene_Class(x->cls)->hasTransform) continue;
        bool dup = false;
        for (int k = 0; k < n && !dup; k++) dup = strcmp(out[k], x->name) == 0;
        if (!dup) snprintf(out[n++], OBJ_NAME, "%s", x->name);
    }
    return n;
}

const ComponentInfo Engine_JointComponent = {
    .name = "Joint", .desc = "Ties this node's physics body to another body (or to the world) with a hinge, ball, slider, rope or weld, with optional limits, motor, spring and breaking.",
    .size = sizeof(JointData), .props = propsJoint, .propCount = sizeof(propsJoint)/sizeof(propsJoint[0]), .addable = true,
    .defaults = JointDefaults, .describe = JointDescribe, .choices = JointChoices, .icon = "joint",
};

// ----------------------------------------------------------------------------
// The joint's frame
// ----------------------------------------------------------------------------
// Turns Box3D's joint axis (z for hinges and balls, x for sliders) onto the node's axis
static Quaternion AxisTurn(int type, int axis)
{
    axis = axis < 0 || axis > 2 ? 1 : axis;
    if (type == JOINT_SLIDER)
    {
        if (axis == 1) return QuaternionFromAxisAngle((Vector3){ 0, 0, 1 }, PI/2);
        if (axis == 2) return QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, -PI/2);
        return QuaternionIdentity();
    }
    if (axis == 0) return QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, PI/2);
    if (axis == 1) return QuaternionFromAxisAngle((Vector3){ 1, 0, 0 }, -PI/2);
    return QuaternionIdentity();
}

// The world rotation of a matrix with its scale removed
static Quaternion WorldRotation(Matrix w)
{
    Vector3 c[3] = { { w.m0, w.m1, w.m2 }, { w.m4, w.m5, w.m6 }, { w.m8, w.m9, w.m10 } };
    for (int i = 0; i < 3; i++) { float l = Vector3Length(c[i]); c[i] = l > 1e-6f ? Vector3Scale(c[i], 1.0f/l) : (Vector3){ i == 0, i == 1, i == 2 }; }
    Matrix r = MatrixIdentity();
    r.m0 = c[0].x; r.m1 = c[0].y; r.m2 = c[0].z;
    r.m4 = c[1].x; r.m5 = c[1].y; r.m6 = c[1].z;
    r.m8 = c[2].x; r.m9 = c[2].y; r.m10 = c[2].z;
    return QuaternionNormalize(QuaternionFromMatrix(r));
}

bool Joint_Frame(int id, Vector3 *pivot, Vector3 *axis)
{
    const Object *o = Scene_Get(id);
    const JointData *jd = o ? JOINT_DATA(o) : NULL;
    if (!jd) return false;
    Matrix w = Scene_World(id);
    if (pivot) *pivot = Vector3Transform(jd->anchor, w);
    if (axis)
    {
        Vector3 local[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        *axis = Vector3RotateByQuaternion(local[jd->axis >= 0 && jd->axis < 3 ? jd->axis : 1], WorldRotation(w));
    }
    return true;
}

// A world pose as a frame local to a body at bp, bq
static b3Transform FrameIn(Vector3 bp, Quaternion bq, Vector3 p, Quaternion q)
{
    Quaternion inv = QuaternionInvert(bq);
    Vector3 lp = Vector3RotateByQuaternion(Vector3Subtract(p, bp), inv);
    return (b3Transform){ B3(lp), Physics_Quat(QuaternionNormalize(QuaternionMultiply(inv, q))) };
}

// A world pose as a frame local to a body where it is now
static b3Transform LocalFrame(b3BodyId body, Vector3 p, Quaternion q)
{
    b3WorldTransform t = b3Body_GetTransform(body);
    return FrameIn(V3(t.p), Physics_RlQuat(t.q), p, q);
}

// The same for the body of node bodyNode, measured in its rest pose when it is a ragdoll part (the
// joint's own frame is then in the rest pose too, so limits count from the model's rest pose)
static b3Transform PartFrame(int bodyNode, b3BodyId body, bool rest, Vector3 p, Quaternion q)
{
    Matrix r;
    if (rest && bodyNode >= 0 && Ragdoll_RestWorld(bodyNode, &r)) return FrameIn((Vector3){ r.m12, r.m13, r.m14 }, WorldRotation(r), p, q);
    return LocalFrame(body, p, q);
}

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
enum { J_NONE, J_ACTIVE, J_DONE };     // per node: not made yet (or waiting for a body), holding, gone
#define MAX_JOINTS 4096
typedef struct PJoint {
    int id;                     // the joint node
    int other;                  // the node of the other body, -1: the world
    int type;
    b3JointId joint;
    JointData applied;          // the values last given to Box3D (scripts change the live ones)
    float placedLength;         // distance: as placed
} PJoint;

static unsigned char jstate[MAX_OBJECTS];
static PJoint joints[MAX_JOINTS];
static int jointCount;
static b3BodyId anchorBody;     // the world's end of joints with no connect_to: a static body at the origin
static bool haveAnchor;
typedef struct JBreak { int id, other; } JBreak;
static JBreak breaks[MAX_JOINTS];
static int breakCount;

static void *Tag(int id) { return (void *)(intptr_t)(id + 1); }

static PJoint *Find(int id)
{
    if (id < 0 || id >= MAX_OBJECTS || jstate[id] != J_ACTIVE) return NULL;
    for (int i = 0; i < jointCount; i++) if (joints[i].id == id) return b3Joint_IsValid(joints[i].joint) ? &joints[i] : NULL;
    return NULL;
}

static void Forget(int index)
{
    joints[index] = joints[--jointCount];
}

// Puts our part of a joint definition into a type's default one (keeping its tuning and validation)
static void FillBase(b3JointDef *dst, const b3JointDef *src)
{
    dst->userData = src->userData;
    dst->bodyIdA = src->bodyIdA;
    dst->bodyIdB = src->bodyIdB;
    dst->localFrameA = src->localFrameA;
    dst->localFrameB = src->localFrameB;
    dst->collideConnected = src->collideConnected;
}

static float Rad(float deg) { return deg*DEG2RAD; }
static float AngleLimit(float deg) { return Clamp(Rad(deg), -0.99f*PI, 0.99f*PI); }

// Gives Box3D the values scripts may change while playing
static void Apply(PJoint *j, const JointData *jd)
{
    b3JointId k = j->joint;
    float lo = fminf(jd->limitMin, jd->limitMax), hi = fmaxf(jd->limitMin, jd->limitMax);
    float hz = fmaxf(jd->springHertz, 0.0f), damp = fmaxf(jd->springDamping, 0.0f), strength = fmaxf(jd->motorStrength, 0.0f);
    b3Joint_SetCollideConnected(k, jd->collide);
    b3Joint_SetForceThreshold(k, jd->breakForce > 0 ? jd->breakForce : FLT_MAX);
    b3Joint_SetTorqueThreshold(k, jd->breakForce > 0 ? jd->breakForce : FLT_MAX);
    switch (j->type)
    {
    case JOINT_HINGE:
        b3RevoluteJoint_EnableLimit(k, jd->useLimit);
        b3RevoluteJoint_SetLimits(k, AngleLimit(lo), AngleLimit(hi));
        b3RevoluteJoint_EnableMotor(k, jd->useMotor);
        b3RevoluteJoint_SetMotorSpeed(k, Rad(jd->motorSpeed));
        b3RevoluteJoint_SetMaxMotorTorque(k, strength);
        b3RevoluteJoint_EnableSpring(k, jd->useSpring);
        b3RevoluteJoint_SetSpringHertz(k, hz);
        b3RevoluteJoint_SetSpringDampingRatio(k, damp);
        b3RevoluteJoint_SetTargetAngle(k, AngleLimit(jd->springTarget));
        break;
    case JOINT_SLIDER:
        b3PrismaticJoint_EnableLimit(k, jd->useLimit);
        b3PrismaticJoint_SetLimits(k, lo, hi);
        b3PrismaticJoint_EnableMotor(k, jd->useMotor);
        b3PrismaticJoint_SetMotorSpeed(k, jd->motorSpeed);
        b3PrismaticJoint_SetMaxMotorForce(k, strength);
        b3PrismaticJoint_EnableSpring(k, jd->useSpring);
        b3PrismaticJoint_SetSpringHertz(k, hz);
        b3PrismaticJoint_SetSpringDampingRatio(k, damp);
        b3PrismaticJoint_SetTargetTranslation(k, jd->springTarget);
        break;
    case JOINT_BALL:
        b3SphericalJoint_EnableConeLimit(k, jd->useLimit);
        b3SphericalJoint_SetConeLimit(k, Clamp(Rad(fabsf(jd->limitMax)), 0.0f, PI));
        b3SphericalJoint_EnableTwistLimit(k, jd->useTwist);
        b3SphericalJoint_SetTwistLimits(k, AngleLimit(fminf(jd->twistMin, jd->twistMax)), AngleLimit(fmaxf(jd->twistMin, jd->twistMax)));
        b3SphericalJoint_EnableMotor(k, jd->useMotor);         // held at rest up to motor_strength: friction
        b3SphericalJoint_SetMotorVelocity(k, (b3Vec3){ 0, 0, 0 });
        b3SphericalJoint_SetMaxMotorTorque(k, strength);
        b3SphericalJoint_EnableSpring(k, jd->useSpring);
        b3SphericalJoint_SetSpringHertz(k, hz);
        b3SphericalJoint_SetSpringDampingRatio(k, damp);
        break;
    case JOINT_DISTANCE:
    {
        float len = jd->length > 0 ? jd->length : j->placedLength;
        b3DistanceJoint_SetLength(k, len);
        b3DistanceJoint_EnableLimit(k, jd->useLimit);
        b3DistanceJoint_SetLengthRange(k, fmaxf(lo, 0.0f), fmaxf(hi, 0.0f));
        b3DistanceJoint_EnableMotor(k, jd->useMotor);
        b3DistanceJoint_SetMotorSpeed(k, jd->motorSpeed);
        b3DistanceJoint_SetMaxMotorForce(k, strength);
        // A rope with a limit and no spring is slack between its limits: Box3D's spring at 0 Hz
        b3DistanceJoint_EnableSpring(k, jd->useSpring || jd->useLimit);
        b3DistanceJoint_SetSpringHertz(k, jd->useSpring ? hz : 0.0f);
        b3DistanceJoint_SetSpringDampingRatio(k, damp);
        break;
    }
    default:                        // fixed: 0 Hz is fully stiff
        b3WeldJoint_SetLinearHertz(k, jd->useSpring ? hz : 0.0f);
        b3WeldJoint_SetAngularHertz(k, jd->useSpring ? hz : 0.0f);
        b3WeldJoint_SetLinearDampingRatio(k, damp);
        b3WeldJoint_SetAngularDampingRatio(k, damp);
        break;
    }
    b3Joint_WakeBodies(k);
    j->applied = *jd;
}

// Makes node id's joint when its bodies exist; leaves it J_NONE to try again next frame while one is new
static void TryMake(int id)
{
    const Object *o = Scene_Get(id);
    const JointData *jd = o ? JOINT_DATA(o) : NULL;
    if (!jd) return;
    bool wait;
    int bodyNode = Physics_NodeBody(id, &wait);
    if (wait) return;
    int target = Joint_FindNear(id, jd->connectTo), otherNode = -1;
    if (jd->connectTo[0] && target < 0)
    {
        TraceLog(LOG_WARNING, "PHYSICS: joint on '%s': no node named '%s'", o->name, jd->connectTo);
        jstate[id] = J_DONE;
        return;
    }
    if (target >= 0)
    {
        otherNode = Physics_NodeBody(target, &wait);
        if (wait) return;
        if (otherNode < 0)
        {
            TraceLog(LOG_WARNING, "PHYSICS: joint on '%s': '%s' has no body (add a RigidBody or a Collider)", o->name, jd->connectTo);
            jstate[id] = J_DONE;
            return;
        }
    }
    jstate[id] = J_DONE;
    if (bodyNode < 0) { TraceLog(LOG_WARNING, "PHYSICS: joint on '%s': no body (add a RigidBody to it or above it)", o->name); return; }
    if (bodyNode == otherNode) { TraceLog(LOG_WARNING, "PHYSICS: joint on '%s': '%s' is the same body", o->name, jd->connectTo); return; }
    if (jointCount >= MAX_JOINTS) { TraceLog(LOG_WARNING, "PHYSICS: more than %d joints", MAX_JOINTS); return; }
    if (otherNode < 0 && !haveAnchor)
    {
        b3BodyDef bd = b3DefaultBodyDef();
        bd.name = "joint anchor";
        anchorBody = b3CreateBody(Physics_World(), &bd);
        haveAnchor = true;
    }

    int type = jd->type % JOINT_TYPE_COUNT;
    b3BodyId bodyB = Physics_Body(bodyNode), bodyA = otherNode >= 0 ? Physics_Body(otherNode) : anchorBody;
    Matrix w = Scene_World(id);
    bool rest = Ragdoll_RestWorld(id, &w);      // a ragdoll part: frames from the model's rest pose
    Vector3 pivot = Vector3Transform(jd->anchor, w);
    Quaternion q = QuaternionNormalize(QuaternionMultiply(WorldRotation(w), AxisTurn(type, jd->axis)));
    b3JointDef base = { 0 };
    base.userData = Tag(id);
    base.bodyIdA = bodyA;
    base.bodyIdB = bodyB;
    base.localFrameA = PartFrame(otherNode, bodyA, rest, pivot, q);
    base.localFrameB = PartFrame(bodyNode, bodyB, rest, pivot, q);
    base.collideConnected = jd->collide;
    float placed = 0;
    b3JointId k;
    switch (type)
    {
    case JOINT_HINGE:  { b3RevoluteJointDef d = b3DefaultRevoluteJointDef(); FillBase(&d.base, &base); k = b3CreateRevoluteJoint(Physics_World(), &d); break; }
    case JOINT_BALL:   { b3SphericalJointDef d = b3DefaultSphericalJointDef(); FillBase(&d.base, &base); k = b3CreateSphericalJoint(Physics_World(), &d); break; }
    case JOINT_SLIDER: { b3PrismaticJointDef d = b3DefaultPrismaticJointDef(); FillBase(&d.base, &base); k = b3CreatePrismaticJoint(Physics_World(), &d); break; }
    case JOINT_DISTANCE:
    {
        // The rope runs from the node's origin (on this body) to the pivot (held by the other)
        Vector3 origin = { w.m12, w.m13, w.m14 };
        placed = fmaxf(Vector3Distance(origin, pivot), 0.01f);
        base.localFrameB = PartFrame(bodyNode, bodyB, rest, origin, q);
        b3DistanceJointDef d = b3DefaultDistanceJointDef();
        FillBase(&d.base, &base);
        d.length = placed;
        d.maxLength = placed;
        k = b3CreateDistanceJoint(Physics_World(), &d);
        break;
    }
    default:           { b3WeldJointDef d = b3DefaultWeldJointDef(); FillBase(&d.base, &base); k = b3CreateWeldJoint(Physics_World(), &d); break; }
    }
    if (!b3Joint_IsValid(k)) { TraceLog(LOG_WARNING, "PHYSICS: joint on '%s' could not be made", o->name); return; }
    PJoint *j = &joints[jointCount++];
    *j = (PJoint){ .id = id, .other = otherNode >= 0 ? target : -1, .type = type, .joint = k, .placedLength = placed };
    Apply(j, jd);
    jstate[id] = J_ACTIVE;
}

// ----------------------------------------------------------------------------
// Session (called by physics.c)
// ----------------------------------------------------------------------------
void Joints_Begin(void)
{
    memset(jstate, 0, sizeof(jstate));
    jointCount = breakCount = 0;
    haveAnchor = false;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
        if (Scene_Get(id) && JOINT_DATA(Scene_Get(id))) TryMake(id);
}

void Joints_End(void)
{
    jointCount = breakCount = 0;
    haveAnchor = false;
}

void Joints_Follow(void)
{
    // Joints that went away: their node or component was deleted, or Box3D removed them with a body
    for (int i = jointCount - 1; i >= 0; i--)
    {
        PJoint *j = &joints[i];
        const Object *o = Scene_Get(j->id);
        const JointData *jd = o ? JOINT_DATA(o) : NULL;
        if (!b3Joint_IsValid(j->joint)) { jstate[j->id] = J_DONE; Forget(i); continue; }
        if (!jd)
        {
            b3DestroyJoint(j->joint, true);
            jstate[j->id] = o ? J_DONE : J_NONE;    // a deleted node's id may come back as another node
            Forget(i);
            continue;
        }
        if (memcmp(jd, &j->applied, sizeof(JointData)) != 0) Apply(j, jd);
    }
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        if (jstate[id] != J_NONE) { if (jstate[id] == J_DONE && !Scene_Get(id)) jstate[id] = J_NONE; continue; }
        const Object *o = Scene_Get(id);
        if (o && JOINT_DATA(o)) TryMake(id);
    }
}

void Joints_AfterStep(void)
{
    b3JointEvents ev = b3World_GetJointEvents(Physics_World());
    for (int e = 0; e < ev.count; e++)
    {
        int id = (int)(intptr_t)ev.jointEvents[e].userData - 1;
        for (int i = 0; i < jointCount; i++)
        {
            if (joints[i].id != id || !b3Joint_IsValid(joints[i].joint)) continue;
            if (joints[i].applied.breakForce <= 0) break;
            if (breakCount < MAX_JOINTS) breaks[breakCount++] = (JBreak){ id, joints[i].other };
            b3DestroyJoint(joints[i].joint, true);
            jstate[id] = J_DONE;
            Forget(i);
            break;
        }
    }
}

void Joints_Dispatch(void)
{
    int n = breakCount;
    breakCount = 0;
    for (int i = 0; i < n; i++)
        if (Scene_Get(breaks[i].id)) Script_CallContactHook(breaks[i].id, "on_joint_break", Scene_Get(breaks[i].other) ? breaks[i].other : -1, NULL, NULL, 0);
}

// ----------------------------------------------------------------------------
// Queries and control
// ----------------------------------------------------------------------------
bool Physics_JointActive(int id) { return Physics_Running() && Find(id) != NULL; }
int Physics_JointCount(void) { return Physics_Running() ? jointCount : 0; }

float Physics_JointValue(int id)
{
    PJoint *j = Physics_Running() ? Find(id) : NULL;
    if (!j) return 0;
    switch (j->type)
    {
    case JOINT_HINGE:    return b3RevoluteJoint_GetAngle(j->joint)*RAD2DEG;
    case JOINT_SLIDER:   return b3PrismaticJoint_GetTranslation(j->joint);
    case JOINT_BALL:     return b3SphericalJoint_GetConeAngle(j->joint)*RAD2DEG;
    case JOINT_DISTANCE: return b3DistanceJoint_GetCurrentLength(j->joint);
    default:             return 0;
    }
}

float Physics_JointTwist(int id)
{
    PJoint *j = Physics_Running() ? Find(id) : NULL;
    return j && j->type == JOINT_BALL ? b3SphericalJoint_GetTwistAngle(j->joint)*RAD2DEG : 0.0f;
}

float Physics_JointForce(int id)
{
    PJoint *j = Physics_Running() ? Find(id) : NULL;
    return j ? Vector3Length(V3(b3Joint_GetConstraintForce(j->joint))) : 0.0f;
}

void Physics_BreakJoint(int id)
{
    if (!Physics_Running() || id < 0 || id >= MAX_OBJECTS) return;
    for (int i = 0; i < jointCount; i++)
        if (joints[i].id == id)
        {
            if (b3Joint_IsValid(joints[i].joint)) b3DestroyJoint(joints[i].joint, true);
            Forget(i);
            break;
        }
    jstate[id] = J_DONE;
}
