// Physics test: the RigidBody component and the Box3D world of the play session. Falling onto the
// ground and onto colliders, shape placement (rotation convention against collision.c), parented
// bodies, impulses, gravity, kinematic bodies pushing, moving colliders, teleporting, triggers and
// contact hooks, deleting and hiding nodes, raycasts, save/load and the Lua physics table.
#include "test.h"

static char logText[8192];
static int errors;
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    if (level >= LOG_ERROR) errors++;
    size_t n = strlen(logText);
    snprintf(logText + n, sizeof(logText) - n, "%s\n", t);
}

static bool Near(float a, float b, float e) { return fabsf(a - b) < e; }

static int Make(const char *name, int parent, Vector3 pos, int kind, Vector3 size)
{
    int id = Scene_Create(CLS_NODE3D, parent);
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    if (kind >= 0)
    {
        ColliderData *c = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
        c->kind = kind;
        c->size = size;
    }
    return id;
}

static RigidBodyData *AddBody(int id) { return (RigidBodyData *)Obj_AddComp(Scene_Get(id), COMP_RIGIDBODY); }

// Runs the session for n frames of 1/60 s (synced like Play_Update)
static void Run(int n) { for (int i = 0; i < n; i++) { Script_Update(1.0f/60, false); Scene_Sync(); } }

static void Fresh(void)
{
    Script_End();
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);         // the root (Scene_Root is the first node without a parent)
    Scene_SetGroundFunc(NULL);
}

static double LogNum(const char *key)
{
    const char *p = strstr(logText, key);
    return p ? strtod(p + strlen(key), NULL) : -999;
}

int main(void)
{
    Test_Open("physics_test");
    Script_SetLogFunc(LogCb);

    // ---- the component ----
    int rbType = Comp_ByName("RigidBody");
    CHECK(rbType == COMP_RIGIDBODY, "registered (%d)", rbType);
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    int lone = Make("Lone", Scene_Root(), (Vector3){ 0 }, -1, (Vector3){ 0 });
    RigidBodyData *rb = AddBody(lone);
    CHECK(rb && rb->type == BODY_DYNAMIC && rb->mass == 10 && rb->gravityScale == 1, "defaults");
    char desc[256];
    Comp_Info(COMP_RIGIDBODY)->describe(Scene_Get(lone), rb, desc, sizeof(desc));
    CHECK(strstr(desc, "No colliders") != NULL, "describe without colliders: '%s'", desc);
    CHECK(!Physics_Running() && Physics_BodyCount() == 0 && !Physics_HasBody(lone), "no world outside a session");

    // ---- a box falls onto the flat ground and rests ----
    Fresh();
    int box = Make("Box", Scene_Root(), (Vector3){ 0, 5, 0 }, COLLIDER_BOX, (Vector3){ 1, 1, 1 });
    AddBody(box);
    Scene_Sync();
    Script_Begin();
    CHECK(Physics_Running() && Physics_HasBody(box) && Physics_Owns(box), "session made the body");
    CHECK(Near(Physics_Mass(box), 10, 0.01f), "mass %.3f", Physics_Mass(box));
    Run(30);
    CHECK(Scene_Get(box)->pos.y < 4.0f && Physics_Velocity(box).y < -2, "falling (y %.2f, vy %.2f)", Scene_Get(box)->pos.y, Physics_Velocity(box).y);
    Run(240);
    CHECK(Near(Scene_Get(box)->pos.y, 0.5f, 0.05f), "rests on the ground (y %.3f)", Scene_Get(box)->pos.y);
    CHECK(Near(Scene_Get(box)->rot.x, 0, 1) && Near(Scene_Get(box)->rot.z, 0, 1), "upright (%.2f %.2f)", Scene_Get(box)->rot.x, Scene_Get(box)->rot.z);
    CHECK(!Physics_IsAwake(box), "asleep after resting");
    CHECK(!Scene_SnapsToGround(box), "not snapped while physics owns it");

    // Impulse wakes it and throws it up; teleport by setting the position
    Physics_ApplyImpulse(box, (Vector3){ 0, 80, 0 }, NULL);
    Run(10);
    CHECK(Scene_Get(box)->pos.y > 1.0f, "impulse (y %.2f)", Scene_Get(box)->pos.y);
    Scene_Get(box)->pos = (Vector3){ 20, 10, 0 };
    Run(1);
    CHECK(Near(Scene_Get(box)->pos.x, 20, 0.01f) && Scene_Get(box)->pos.y > 9.5f, "teleported (%.2f %.2f)", Scene_Get(box)->pos.x, Scene_Get(box)->pos.y);
    Physics_SetGravity((Vector3){ 0 });
    Physics_SetVelocity(box, (Vector3){ 0, 0, 0 });
    Run(30);
    CHECK(Scene_Get(box)->pos.y > 9.5f && Physics_Gravity().y == 0, "no gravity (y %.2f)", Scene_Get(box)->pos.y);
    Script_End();
    CHECK(!Physics_Running(), "world gone with the session");

    // ---- shapes match collision.c: a rotated, scaled box on a parent ----
    Fresh();
    int par = Make("Par", Scene_Root(), (Vector3){ 3, 2, -1 }, -1, (Vector3){ 0 });
    Scene_Get(par)->rot = (Vector3){ 0, 30, 0 };
    int rot = Make("Rot", par, (Vector3){ 1, 3, 0 }, COLLIDER_BOX, (Vector3){ 2, 1, 0.5f });
    Scene_Get(rot)->rot = (Vector3){ 20, 35, 10 };
    Scene_Get(rot)->scale = (Vector3){ 1.5f, 1, 2 };
    COLLIDER_DATA(Scene_Get(rot))->center = (Vector3){ 0.2f, 0, 0.1f };
    int sph = Make("Sph", Scene_Root(), (Vector3){ -6, 2, 0 }, COLLIDER_SPHERE, (Vector3){ 1.5f, 1.5f, 1.5f });
    int cyl = Make("Cyl", Scene_Root(), (Vector3){ 8, 1, 4 }, COLLIDER_CYLINDER, (Vector3){ 1, 2, 1 });
    Scene_Get(cyl)->rot = (Vector3){ 0, 0, 90 };
    Scene_Sync();
    Script_Begin();
    CHECK(Physics_HasBody(rot) && !Physics_Owns(rot) && Physics_BodyOf(rot) == rot, "a collider alone is a static body");
    Vector3 c = Scene_WorldPos(rot);
    int same = 0, tries = 0;
    for (int i = 0; i < 26; i++)
    {
        Vector3 d = { (float)(i%3) - 1, (float)((i/3)%3) - 1, (float)(i/9) - 1 };
        if (i >= 13) d = (Vector3){ sinf(i*1.7f), cosf(i*2.3f), sinf(i*0.9f) };
        if (Vector3Length(d) < 0.1f) continue;
        d = Vector3Normalize(d);
        Ray r = { Vector3Add(c, Vector3Scale(d, 6)), Vector3Negate(d) };
        CollisionHit a = { .id = -1 }, b = { .id = -1 };
        bool ha = Collision_Raycast(r, 12, 0, -1, &a), hb = Physics_Raycast(r, 12, 1 << 0, &b);
        tries++;
        if (ha && hb && a.id == rot && b.id == rot && Near(a.distance, b.distance, 0.02f)) same++;
        else printf("  ray %d: collision %d %.3f, physics %d %.3f\n", i, ha ? a.id : -1, a.distance, hb ? b.id : -1, b.distance);
    }
    CHECK(same == tries, "raycasts agree on the rotated box (%d of %d)", same, tries);
    CollisionHit a = { .id = -1 }, b = { .id = -1 };
    Ray rs = { (Vector3){ -6, 2, 5 }, (Vector3){ 0, 0, -1 } };
    bool ha = Collision_Raycast(rs, 10, 0, -1, &a), hb = Physics_Raycast(rs, 10, 0, &b);
    CHECK(ha && hb && b.id == sph && Near(a.distance, b.distance, 0.02f), "sphere %d %.3f, %d %.3f", a.id, a.distance, b.id, b.distance);
    Ray rc = { (Vector3){ 8, 5, 4 }, (Vector3){ 0, -1, 0 } };      // the cylinder lies along X: its side faces up
    ha = Collision_Raycast(rc, 10, 0, -1, &a); hb = Physics_Raycast(rc, 10, 0, &b);
    CHECK(ha && hb && b.id == cyl && Near(a.distance, b.distance, 0.03f), "cylinder %d %.3f, %d %.3f", a.id, a.distance, b.id, b.distance);
    Ray rg = { (Vector3){ 30, 5, 30 }, (Vector3){ 0, -1, 0 } };
    CHECK(Physics_Raycast(rg, 10, 0, &b) && b.id == -1 && Near(b.distance, 5, 0.02f) && Near(b.normal.y, 1, 0.01f), "ground (id %d, %.3f)", b.id, b.distance);
    CHECK(!Physics_Raycast(rs, 10, 1 << 3, &b), "layer mask");

    // ---- parented dynamic body: local values come back unchanged without gravity ----
    Fresh();
    int base = Make("Base", Scene_Root(), (Vector3){ 2, 3, 1 }, -1, (Vector3){ 0 });
    Scene_Get(base)->rot = (Vector3){ 10, 40, -5 };
    Scene_Get(base)->scale = (Vector3){ 2, 2, 2 };
    int kid = Make("Kid", base, (Vector3){ 1, 0.5f, -1 }, COLLIDER_BOX, (Vector3){ 1, 1, 1 });
    Scene_Get(kid)->rot = (Vector3){ 15, -60, 25 };
    int sub = Make("Sub", kid, (Vector3){ 0, 1, 0 }, COLLIDER_SPHERE, (Vector3){ 0.5f, 0.5f, 0.5f });
    AddBody(kid);
    Scene_Sync();
    Script_Begin();
    Physics_SetGravity((Vector3){ 0 });
    Run(5);
    Object *k = Scene_Get(kid);
    CHECK(Vector3Distance(k->pos, (Vector3){ 1, 0.5f, -1 }) < 0.01f, "local position kept (%.3f %.3f %.3f)", k->pos.x, k->pos.y, k->pos.z);
    CHECK(Vector3Distance(k->rot, (Vector3){ 15, -60, 25 }) < 0.1f, "local rotation kept (%.2f %.2f %.2f)", k->rot.x, k->rot.y, k->rot.z);
    CHECK(Physics_BodyOf(sub) == kid && !Physics_HasBody(sub), "a child collider is a shape of the body");
    Comp_Info(COMP_RIGIDBODY)->describe(k, RIGIDBODY_DATA(k), desc, sizeof(desc));
    CHECK(strstr(desc, "2 colliders") != NULL, "describe counts shapes: '%s'", desc);

    // ---- dynamic stacks on a collider, kinematic and moving colliders push, hooks ----
    Fresh();
    SaveFileText(Data_Path("scripts/phys_hooks_t.lua"),
        "local hits, begins, ends, tin, tout = 0, 0, 0, 0, 0\n"
        "function on_collision(self, other) begins = begins + 1; log('begin', other and other.name or 'ground') end\n"
        "function on_collision_end(self, other) ends = ends + 1 end\n"
        "function on_hit(self, other, point, normal, speed) hits = hits + 1; log('hit_speed', speed, 'normal_y', normal.y) end\n"
        "function on_trigger_enter(self, other) tin = tin + 1; log('enter', other and other.name or '?') end\n"
        "function on_trigger_exit(self, other) tout = tout + 1; log('exit') end\n"
        "function on_stop(self) log('counts', begins, ends, hits, tin, tout) end\n");
    int table = Make("Table", Scene_Root(), (Vector3){ 0, 1, 0 }, COLLIDER_BOX, (Vector3){ 4, 2, 4 });
    int crate = Make("Crate", Scene_Root(), (Vector3){ 0, 6, 0 }, COLLIDER_BOX, (Vector3){ 1, 1, 1 });
    AddBody(crate)->bounciness = 0;
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(crate), COMP_SCRIPT))->path, OBJ_NAME, "scripts/phys_hooks_t.lua");
    int zone = Make("Zone", Scene_Root(), (Vector3){ 0, 4, 0 }, COLLIDER_BOX, (Vector3){ 3, 1, 3 });
    COLLIDER_DATA(Scene_Get(zone))->trigger = true;
    int pusher = Make("Pusher", Scene_Root(), (Vector3){ 10, 0.5f, 0 }, COLLIDER_BOX, (Vector3){ 1, 1, 3 });
    int ball = Make("Ball", Scene_Root(), (Vector3){ 13, 0.5f, 0 }, COLLIDER_SPHERE, (Vector3){ 1, 1, 1 });
    AddBody(ball)->mass = 1;
    Scene_Sync();
    logText[0] = 0;
    Script_Begin();
    Run(180);
    BoundingBox tb = Physics_Bounds(table);
    CHECK(Near(tb.max.y, 2, 0.05f), "table top %.3f (bottom %.3f)", tb.max.y, tb.min.y);
    CHECK(Near(Scene_Get(crate)->pos.y, 2.5f, 0.05f), "crate rests on the table (y %.3f)", Scene_Get(crate)->pos.y);
    CHECK(strstr(logText, "begin Table") && strstr(logText, "enter Zone") && strstr(logText, "exit"), "hooks: collision and trigger\n%s", logText);
    // the normal points away from what was hit
    CHECK(LogNum("hit_speed ") > 3 && LogNum("normal_y ") > 0.9, "on_hit speed %.2f normal %.2f", LogNum("hit_speed "), LogNum("normal_y "));
    // the collider moves (a script or animation would): it turns kinematic and pushes the ball
    for (int i = 0; i < 120; i++) { Scene_Get(pusher)->pos.x += 0.05f; Scene_Sync(); Script_Update(1.0f/60, false); Scene_Sync(); }
    CHECK(Scene_Get(ball)->pos.x > 16.5f, "moving collider pushed the ball (x %.2f)", Scene_Get(ball)->pos.x);
    CHECK(Near(Scene_Get(pusher)->pos.x, 16, 0.01f), "the collider itself is not moved by physics");
    // hiding and deleting
    int count = Physics_BodyCount();
    Scene_Get(crate)->visible = false;
    Scene_Sync();
    Run(2);
    CHECK(!Physics_Owns(crate) && Physics_HasBody(crate), "hidden: body disabled");
    Scene_Get(crate)->visible = true;
    Scene_Sync();
    Scene_Get(ball)->alive = false;
    Run(2);
    CHECK(!Physics_HasBody(ball) && Physics_BodyCount() == count - 1, "deleted node: body gone (%d -> %d)", count, Physics_BodyCount());
    Obj_RemoveComp(Scene_Get(crate), COMP_RIGIDBODY);
    Run(2);
    CHECK(!Physics_HasBody(crate), "component removed: body gone");
    // nodes made during play get bodies on the next frame
    int late = Make("Late", Scene_Root(), (Vector3){ 30, 3, 0 }, COLLIDER_SPHERE, (Vector3){ 1, 1, 1 });
    AddBody(late);
    Scene_Sync();
    Run(3);
    CHECK(Physics_Owns(late) && Scene_Get(late)->pos.y < 3, "a node made while playing falls (y %.2f)", Scene_Get(late)->pos.y);
    Script_End();
    CHECK(strstr(logText, "counts ") != NULL && errors == 0, "no script errors");

    // ---- kinematic RigidBody driven by a script, explode, Lua table ----
    Fresh();
    SaveFileText(Data_Path("scripts/phys_lua_t.lua"),
        "local t, done = 0, false\n"
        "function on_start(self)\n"
        "  local b = scene.find('LuaBox')\n"
        "  assert(physics.has_body(b) and math.abs(physics.mass(b) - 4) < 0.01, 'mass')\n"
        "  assert(physics.gravity().y < -9, 'gravity')\n"
        "  assert(not physics.has_body(self.node), 'no body here')\n"
        "  physics.set_velocity(b, vec3(3, 0, 0))\n"
        "  assert(physics.velocity(b).x == 3)\n"
        "  physics.apply_angular_impulse(b, vec3(0, 1, 0))\n"
        "  physics.apply_impulse(b, vec3(0, 1, 0), b.position)\n"
        "  physics.apply_force(b, vec3(0, 1, 0)); physics.apply_torque(b, vec3(0, 0.1, 0)); physics.wake(b)\n"
        "  assert(physics.is_awake(b) and physics.angular_velocity(b).y > 0)\n"
        "  local h = physics.raycast(vec3(0, 10, 50), vec3(0, -1, 0), 20)\n"
        "  assert(h and h.node == nil and math.abs(h.distance - 10) < 0.01, 'ground ray')\n"
        "  assert(physics.raycast(vec3(0, 10, 50), vec3(0, 1, 0), 20) == nil)\n"
        "  assert(not pcall(physics.raycast, vec3(0, 0, 0), vec3(0, 1, 0), 0))\n"
        "  log('bodies', physics.body_count())\n"
        "end\n"
        "function on_update(self, dt) t = t + dt\n"
        "  if t > 0.3 and not done then done = true; physics.explode(vec3(-21, 0.5, 0), 10, 50) end\n"
        "end\n");
    int runner = Make("Runner", Scene_Root(), (Vector3){ 0, 0, 40 }, -1, (Vector3){ 0 });
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(runner), COMP_SCRIPT))->path, OBJ_NAME, "scripts/phys_lua_t.lua");
    int lb = Make("LuaBox", Scene_Root(), (Vector3){ 0, 0.5f, 0 }, COLLIDER_BOX, (Vector3){ 1, 1, 1 });
    AddBody(lb)->mass = 4;
    int kin = Make("Kin", Scene_Root(), (Vector3){ -30, 1, 0 }, COLLIDER_BOX, (Vector3){ 1, 2, 4 });
    AddBody(kin)->type = BODY_KINEMATIC;
    int victim = Make("Victim", Scene_Root(), (Vector3){ -20, 0.5f, 0 }, COLLIDER_BOX, (Vector3){ 1, 1, 1 });
    AddBody(victim);
    Scene_Sync();
    logText[0] = 0; errors = 0;
    Script_Begin();
    Run(2);
    CHECK(errors == 0 && LogNum("bodies ") >= 3, "Lua physics table (%s)", logText);
    CHECK(Physics_HasBody(kin) && !Physics_Owns(kin), "kinematic body is not moved by physics");
    for (int i = 0; i < 40; i++) { Scene_Get(kin)->pos.x += 0.1f; Scene_Sync(); Script_Update(1.0f/60, false); Scene_Sync(); }
    CHECK(Scene_Get(victim)->pos.x > -19.5f, "the explosion pushed the victim (x %.2f)", Scene_Get(victim)->pos.x);
    CHECK(Near(Scene_Get(kin)->pos.x, -26, 0.01f) && Physics_Velocity(kin).x > 1, "kinematic follows its node (vx %.2f)", Physics_Velocity(kin).x);
    Script_End();

    // ---- terrain becomes a height field; save and load keep the props ----
    Fresh();
    int terr = Scene_Create(CLS_NODE3D, Scene_Root());
    TerrainData *td = (TerrainData *)Obj_AddComp(Scene_Get(terr), COMP_TERRAIN);
    CHECK(td != NULL, "terrain component");
    if (td) { td->size = 40; td->resolution = 20; }
    int drop = Make("Drop", Scene_Root(), (Vector3){ 3, 4, 3 }, COLLIDER_SPHERE, (Vector3){ 1, 1, 1 });
    RigidBodyData *dr = AddBody(drop);
    dr->friction = 0.3f; dr->bounciness = 0.25f; dr->lockRotation = true; dr->continuous = true; dr->gravityScale = 2;
    Scene_Sync();
    Script_Begin();
    CHECK(Physics_HasBody(terr), "terrain has a body");
    Run(240);
    float want = Scene_GroundHeight(3, 3) + 0.5f;
    CHECK(Near(Scene_Get(drop)->pos.y, want, 0.08f), "rests on the terrain (y %.3f, want %.3f)", Scene_Get(drop)->pos.y, want);
    Script_End();
    CHECK(Scene_Save(Data_Path("_phys.scene")), "save");
    Scene_Clear();
    CHECK(Scene_Load(Data_Path("_phys.scene")), "load");
    int found = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Drop") == 0) found = i;
    const RigidBodyData *ld = found >= 0 ? RIGIDBODY_DATA(Scene_Get(found)) : NULL;
    CHECK(ld && Near(ld->friction, 0.3f, 1e-4f) && Near(ld->bounciness, 0.25f, 1e-4f) && ld->lockRotation && ld->continuous && ld->gravityScale == 2 && ld->type == BODY_DYNAMIC, "props saved and loaded");
    remove(Data_Path("_phys.scene"));
    remove(Data_Path("scripts/phys_hooks_t.lua"));
    remove(Data_Path("scripts/phys_lua_t.lua"));
    Scene_Clear();
    return Test_Close("physics_test");
}
