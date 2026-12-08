// Camera rigs: the Camera class (CameraRig component), switching with blends, shakes, lock-on, and
// the "camera" Lua table. Play_Update hands its own camera to Camera_Update, which returns the
// camera to show.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

// ----------------------------------------------------------------------------
// The component and class
// ----------------------------------------------------------------------------
static const char *const rigModes[CAMRIG_MODE_COUNT] = { "Fixed", "Follow", "Orbit" };

static const PropDesc propsRig[] = {
    { "cam_mode", "Mode", PT_ENUM, PROP_OFFSET(CameraRigData, mode), 0, 0, 0, rigModes, CAMRIG_MODE_COUNT, 0 },
    { "cam_target", "Target", PT_STRING, PROP_OFFSET(CameraRigData, target), 0, 0, 0, NULL, 0, 0 },
    { "cam_offset", "Follow Offset", PT_VEC3, PROP_OFFSET(CameraRigData, offset), -1000, 1000, 0.1f, NULL, 0, 0 },
    { "cam_distance", "Orbit Distance", PT_FLOAT, PROP_OFFSET(CameraRigData, distance), 0.5f, 500, 0.1f, NULL, 0, 0 },
    { "look_height", "Look Height", PT_FLOAT, PROP_OFFSET(CameraRigData, lookHeight), -100, 100, 0.05f, NULL, 0, 0 },
    { "cam_fov", "Field of View", PT_FLOAT, PROP_OFFSET(CameraRigData, fov), 5, 150, 0.5f, NULL, 0, 0 },
    { "cam_lag", "Lag (s)", PT_FLOAT, PROP_OFFSET(CameraRigData, lag), 0, 5, 0.01f, NULL, 0, 0 },
    { "cam_collide", "Avoid Walls", PT_BOOL, PROP_OFFSET(CameraRigData, collide), 0, 0, 0, NULL, 0, 0 },
    { "cam_start_active", "Active On Start", PT_BOOL, PROP_OFFSET(CameraRigData, startActive), 0, 0, 0, NULL, 0, 0 },
};

static void RigDefaults(void *d)
{
    *(CameraRigData *)d = (CameraRigData){ .mode = CAMRIG_FIXED, .offset = { 0, 2.5f, -5 }, .distance = 6, .lookHeight = 1.5f, .fov = 60, .lag = 0.1f, .collide = true };
}

static void RigDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const CameraRigData *cd = (const CameraRigData *)data;
    static const char *const what[CAMRIG_MODE_COUNT] = {
        "Stays at the node, looking along its +Z axis (at the target if set).",
        "Stays behind the target at the offset, in the target's frame.",
        "Circles the target (or the node); the mouse turns it." };
    snprintf(buf, size, "%s\nScripts switch to it: camera.activate(node, blend).", what[cd->mode % CAMRIG_MODE_COUNT]);
}

// The target property offers the scene's node names
static int RigChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)data;
    if (strcmp(key, "cam_target") != 0) return 0;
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

const ComponentInfo Engine_CameraRigComponent = {
    .name = "CameraRig", .desc = "A viewpoint the game switches to: fixed, following or orbiting a target, with blends between cameras.",
    .size = sizeof(CameraRigData), .props = propsRig, .propCount = sizeof(propsRig)/sizeof(propsRig[0]), .addable = true,
    .defaults = RigDefaults, .describe = RigDescribe, .choices = RigChoices, .icon = "camera",
    .usePickBox = true, .pickBox = { { -0.3f, -0.3f, -0.3f }, { 0.3f, 0.3f, 0.3f } },
};

static const int cameraClassComps[] = { COMP_CAMERA_RIG };
const ClassInfo Engine_CameraClass = {
    .name = "Camera", .icon = "camera", .parent = CLS_NODE3D, .components = cameraClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A camera the game can switch to (camera.activate), blending from the one before."
};

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
typedef struct Pose { Vector3 pos, look; float fov; } Pose;

#define MAX_RIG_RUNS 64
typedef struct RigRun {
    int id, gen;                // gen 0: unused
    bool init;                  // pos, look, yaw and pitch are set
    Vector3 pos, look;          // smoothed
    float yaw, pitch;           // orbit
    int target;                 // set by script, -1: the target name
} RigRun;

#define MAX_SHAKES 8
typedef struct Shake { float strength, duration, left, frequency, seed; } Shake;

static struct {
    int active, prev;           // Camera nodes; -1: the host's camera; prev -2: the snapshot from
    Pose from;                  // blending from here when prev is -2
    float t, dur;
    float (*ease)(float);
    int lock;
    Shake shakes[MAX_SHAKES];
    float clock;                // real seconds, for the shake noise
    RigRun runs[MAX_RIG_RUNS];
    Camera3D out;
} cam = { .active = -1, .prev = -1, .lock = -1 };

static float EaseInOutQuad(float t) { return t < 0.5f ? 2*t*t : 1 - 2*(1 - t)*(1 - t); }

static RigRun *Run(int id)
{
    int gen = Scene_Generation() + 1, free = -1;
    for (int i = 0; i < MAX_RIG_RUNS; i++)
    {
        if (cam.runs[i].gen == gen && cam.runs[i].id == id) return &cam.runs[i];
        if (free < 0 && (cam.runs[i].gen != gen || !Scene_Get(cam.runs[i].id))) free = i;
    }
    if (free < 0) free = 0;
    cam.runs[free] = (RigRun){ .id = id, .gen = gen, .target = -1 };
    return &cam.runs[free];
}

static bool IsRig(int id) { const Object *o = Scene_Get(id); return o && CAMERA_RIG_DATA(o); }

static int FindNamed(const char *name)
{
    if (!name || !name[0]) return -1;
    for (int i = 0; i < Scene_Capacity(); i++) { const Object *o = Scene_Get(i); if (o && strcmp(o->name, name) == 0) return i; }
    return -1;
}

void Camera_Begin(void)
{
    memset(&cam, 0, sizeof(cam));
    cam.active = cam.prev = cam.lock = -1;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const CameraRigData *cd = o ? CAMERA_RIG_DATA(o) : NULL;
        if (cd && cd->startActive) { cam.active = i; break; }
    }
}

void Camera_End(void)
{
    memset(&cam, 0, sizeof(cam));
    cam.active = cam.prev = cam.lock = -1;
}

int Camera_Active(void) { return IsRig(cam.active) ? cam.active : -1; }
bool Camera_Blending(void) { return cam.dur > 0 && cam.t < cam.dur; }
int Camera_LockTarget(void) { return Scene_Get(cam.lock) ? cam.lock : -1; }
void Camera_LockOn(int id) { cam.lock = Scene_Get(id) ? id : -1; }
Camera3D Camera_Current(void) { return cam.out; }

void Camera_SetTarget(int id, int target)
{
    if (!IsRig(id)) return;
    Run(id)->target = Scene_Get(target) ? target : -1;
}

bool Camera_Activate(int id, float blend, float (*ease)(float))
{
    if (id >= 0 && !IsRig(id)) return false;
    if (id == Camera_Active()) return true;
    cam.prev = -2;                      // blend from what shows now
    cam.from = (Pose){ cam.out.position, cam.out.target, cam.out.fovy };
    if (cam.out.fovy <= 0) blend = 0;   // nothing shown yet
    cam.active = id;
    cam.t = 0;
    cam.dur = fmaxf(blend, 0.0f);
    cam.ease = ease ? ease : EaseInOutQuad;
    if (id >= 0) Run(id)->init = false; // starts where it belongs, not where it was last
    return true;
}

void Camera_Shake(float strength, float duration, float frequency)
{
    if (strength <= 0 || duration <= 0) return;
    int k = 0;
    for (int i = 1; i < MAX_SHAKES; i++) if (cam.shakes[i].left < cam.shakes[k].left) k = i;    // the weakest one makes room
    cam.shakes[k] = (Shake){ strength, duration, duration, frequency > 0 ? frequency : 15, (float)GetRandomValue(0, 10000) };
}

// ----------------------------------------------------------------------------
// Poses
// ----------------------------------------------------------------------------
static Vector3 OrbitDir(float yaw, float pitch) { return (Vector3){ cosf(pitch)*sinf(yaw), -sinf(pitch), cosf(pitch)*cosf(yaw) }; }
static float WrapAngle(float a) { a = fmodf(a + PI, 2*PI); return a < 0 ? a + PI : a - PI; }

bool Camera_LockOnAngles(Vector3 focus, float *yaw, float *pitch, float dt)
{
    int lock = Camera_LockTarget();
    if (lock < 0) return false;
    Vector3 d = Vector3Subtract(Scene_WorldPos(lock), focus);
    if (d.x*d.x + d.z*d.z < 0.01f) return true;
    float want = atan2f(d.x, d.z), k = 1 - expf(-8*dt);
    *yaw += WrapAngle(want - *yaw)*k;
    *pitch += (0.3f - *pitch)*k;
    return true;
}

// Moves pos toward look until a sphere fits between them (walls between the camera and its subject)
static Vector3 AvoidWalls(Vector3 look, Vector3 pos, int ignore)
{
    Vector3 d = Vector3Subtract(pos, look);
    float len = Vector3Length(d);
    if (len < 0.01f) return pos;
    CollisionHit h;
    if (Physics_Running())
    {
        QueryShape q = { .kind = QSHAPE_SPHERE, .radius = 0.2f };
        if (!Physics_ShapeCast(&q, look, pos, 0, ignore, &h)) return pos;
    }
    else if (!Collision_Raycast((Ray){ look, d }, len, 0, ignore, &h)) return pos;
    return Vector3Add(look, Vector3Scale(d, fmaxf(h.distance - 0.1f, 0.2f)/len));
}

static Vector3 Forward(Matrix w)
{
    Vector3 f = { w.m8, w.m9, w.m10 };
    float l = Vector3Length(f);
    return l > 1e-6f ? Vector3Scale(f, 1.0f/l) : (Vector3){ 0, 0, 1 };
}

static Pose RigPose(int id, float dt, Vector2 look)
{
    const CameraRigData *cd = CAMERA_RIG_DATA(Scene_Get(id));
    RigRun *r = Run(id);
    int target = Scene_Get(r->target) ? r->target : FindNamed(cd->target);
    Matrix w = Scene_World(id);
    Vector3 me = { w.m12, w.m13, w.m14 }, up = { 0, cd->lookHeight, 0 };
    Vector3 tpos = target >= 0 ? Scene_WorldPos(target) : me;
    int lock = Camera_LockTarget();
    Vector3 pos, at;
    int mode = cd->mode % CAMRIG_MODE_COUNT;
    if (mode == CAMRIG_FOLLOW && target < 0) mode = CAMRIG_FIXED;      // nothing to follow
    if (mode == CAMRIG_FOLLOW)
    {
        Vector3 f = Forward(Scene_World(target));
        if (lock >= 0) f = Vector3Subtract(Scene_WorldPos(lock), tpos);      // behind the target, facing the locked node
        f.y = 0;
        f = Vector3LengthSqr(f) > 1e-6f ? Vector3Normalize(f) : (Vector3){ 0, 0, 1 };
        Vector3 right = { -f.z, 0, f.x };
        pos = Vector3Add(tpos, Vector3Add(Vector3Scale(right, cd->offset.x), Vector3Add((Vector3){ 0, cd->offset.y, 0 }, Vector3Scale(f, cd->offset.z))));
        at = Vector3Add(tpos, up);
    }
    else if (mode == CAMRIG_ORBIT)
    {
        if (!r->init)
        {
            Vector3 f = Forward(w);
            r->yaw = atan2f(f.x, f.z);
            r->pitch = Clamp(asinf(Clamp(-f.y, -1, 1)), -0.35f, 1.3f);
        }
        r->yaw -= look.x*0.0028f;
        r->pitch = Clamp(r->pitch + look.y*0.0028f, -0.35f, 1.3f);
        Camera_LockOnAngles(tpos, &r->yaw, &r->pitch, dt);
        at = Vector3Add(tpos, up);
        pos = Vector3Subtract(at, Vector3Scale(OrbitDir(r->yaw, r->pitch), cd->distance));
    }
    else
    {
        pos = me;
        at = target >= 0 ? Vector3Add(tpos, up) : Vector3Add(me, Forward(w));
    }
    if (lock >= 0 && mode != CAMRIG_FIXED && target >= 0)
        at = Vector3Lerp(at, Vector3Add(Scene_WorldPos(lock), (Vector3){ 0, cd->lookHeight*0.6f, 0 }), 0.35f);
    if (cd->collide && target >= 0 && mode != CAMRIG_FIXED) pos = AvoidWalls(at, pos, target);
    if (!r->init || cd->lag <= 0) { r->pos = pos; r->look = at; }
    else
    {
        float k = 1 - expf(-dt/cd->lag);
        r->pos = Vector3Lerp(r->pos, pos, k);
        r->look = Vector3Lerp(r->look, at, k);
    }
    r->init = true;
    return (Pose){ r->pos, r->look, cd->fov };
}

// A smooth wobble, -1..1
static float Wobble(float seed, float t)
{
    int i = (int)floorf(t);
    float f = t - i, a = Hash2(i, (int)seed)*2 - 1, b = Hash2(i + 1, (int)seed)*2 - 1;
    f = f*f*(3 - 2*f);
    return a + (b - a)*f;
}

static Vector3 Rotate(Vector3 v, Vector3 axis, float angle) { return Vector3RotateByAxisAngle(v, axis, angle); }

void Camera_Update(float dt, Vector2 look, Camera3D *c)
{
    float gdt = dt*Time_Scale();
    Pose host = { c->position, c->target, c->fovy };
    int active = Camera_Active();
    Pose to = active >= 0 ? RigPose(active, gdt, look) : host;
    if (Camera_Blending())
    {
        cam.t += gdt;
        Pose from = cam.prev == -2 ? cam.from : cam.prev >= 0 && IsRig(cam.prev) ? RigPose(cam.prev, gdt, (Vector2){ 0 }) : host;
        float k = cam.ease(Clamp(cam.t/cam.dur, 0, 1));
        to = (Pose){ Vector3Lerp(from.pos, to.pos, k), Vector3Lerp(from.look, to.look, k), from.fov + (to.fov - from.fov)*k };
    }
    c->position = to.pos;
    c->target = to.look;
    c->fovy = to.fov;
    c->up = (Vector3){ 0, 1, 0 };

    // Shakes: the view turns a little about its right and up axes and rolls
    cam.clock += dt;
    float sx = 0, sy = 0, sr = 0;
    for (int i = 0; i < MAX_SHAKES; i++)
    {
        Shake *s = &cam.shakes[i];
        if (s->left <= 0) continue;
        s->left -= dt;
        float a = Clamp(s->left/s->duration, 0, 1);
        a = a*a*s->strength*DEG2RAD;
        float t = cam.clock*s->frequency;
        sx += Wobble(s->seed, t)*a;
        sy += Wobble(s->seed + 101, t)*a;
        sr += Wobble(s->seed + 202, t)*a*0.5f;
    }
    if (sx != 0 || sy != 0 || sr != 0)
    {
        Vector3 f = Vector3Subtract(c->target, c->position);
        float len = Vector3Length(f);
        if (len > 1e-4f)
        {
            Vector3 fn = Vector3Scale(f, 1.0f/len);
            Vector3 right = Vector3Normalize(Vector3CrossProduct(fn, (Vector3){ 0, 1, 0 }));
            if (Vector3LengthSqr(right) < 0.5f) right = (Vector3){ 1, 0, 0 };
            fn = Rotate(Rotate(fn, right, sx), (Vector3){ 0, 1, 0 }, sy);
            c->target = Vector3Add(c->position, Vector3Scale(fn, len));
            c->up = Rotate((Vector3){ 0, 1, 0 }, fn, sr);
        }
    }
    cam.out = *c;
}

// ----------------------------------------------------------------------------
// Lua API: camera
// ----------------------------------------------------------------------------
static float EaseLinear(float t) { return t; }
static float EaseInQuad(float t) { return t*t; }
static float EaseOutQuad(float t) { return 1 - (1 - t)*(1 - t); }
static float EaseInCubic(float t) { return t*t*t; }
static float EaseOutCubic(float t) { float u = 1 - t; return 1 - u*u*u; }
static float EaseInOutCubic(float t) { return t < 0.5f ? 4*t*t*t : 1 - powf(-2*t + 2, 3)/2; }
static float EaseSmooth(float t) { return t*t*(3 - 2*t); }

static int LActivate(lua_State *S)
{
    int id = lua_isnoneornil(S, 1) ? -1 : Script_ToNode(S, 1);
    if (id >= 0 && !IsRig(id)) return luaL_error(S, "camera.activate: the node has no CameraRig (make a Camera node)");
    float blend = (float)luaL_optnumber(S, 2, 0);
    static const char *const names[] = { "linear", "in_quad", "out_quad", "in_out_quad", "in_cubic", "out_cubic", "in_out_cubic", "smooth", NULL };
    static float (*const fns[])(float) = { EaseLinear, EaseInQuad, EaseOutQuad, EaseInOutQuad, EaseInCubic, EaseOutCubic, EaseInOutCubic, EaseSmooth };
    int e = luaL_checkoption(S, 3, "in_out_quad", names);
    lua_pushboolean(S, Camera_Activate(id, blend, fns[e]));
    return 1;
}
static int LActive(lua_State *S) { Script_PushNode(S, Camera_Active()); return 1; }
static int LBlending(lua_State *S) { lua_pushboolean(S, Camera_Blending()); return 1; }
static int LShake(lua_State *S)
{
    Camera_Shake((float)luaL_checknumber(S, 1), (float)luaL_optnumber(S, 2, 0.4), (float)luaL_optnumber(S, 3, 15));
    return 0;
}
static int LLockOn(lua_State *S) { Camera_LockOn(lua_isnoneornil(S, 1) ? -1 : Script_ToNode(S, 1)); return 0; }
static int LLockTarget(lua_State *S) { Script_PushNode(S, Camera_LockTarget()); return 1; }
static int LSetTarget(lua_State *S)
{
    int id = Script_ToNode(S, 1);
    if (!IsRig(id)) return luaL_error(S, "camera.set_target: the node has no CameraRig");
    Camera_SetTarget(id, lua_isnoneornil(S, 2) ? -1 : Script_ToNode(S, 2));
    return 0;
}
static int LPosition(lua_State *S) { Script_PushVec3(S, cam.out.position); return 1; }
static int LLookPoint(lua_State *S) { Script_PushVec3(S, cam.out.target); return 1; }
static int LForward(lua_State *S)
{
    Vector3 f = Vector3Subtract(cam.out.target, cam.out.position);
    Script_PushVec3(S, Vector3LengthSqr(f) > 1e-8f ? Vector3Normalize(f) : (Vector3){ 0, 0, 1 });
    return 1;
}
static int LFov(lua_State *S) { lua_pushnumber(S, cam.out.fovy); return 1; }
static int LYaw(lua_State *S)
{
    Vector3 f = Vector3Subtract(cam.out.target, cam.out.position);
    lua_pushnumber(S, atan2f(f.x, f.z));
    return 1;
}

void Camera_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "activate", LActivate }, { "active", LActive }, { "blending", LBlending }, { "shake", LShake },
        { "lock_on", LLockOn }, { "lock_target", LLockTarget }, { "set_target", LSetTarget }, { "position", LPosition },
        { "look_point", LLookPoint }, { "forward", LForward }, { "fov", LFov }, { "yaw", LYaw }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "camera");
}
