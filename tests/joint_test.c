// Joint test: the Joint component. Hinges, balls, sliders, ropes and welds to the world and to other
// bodies; limits, motors and springs (and scripts changing them while playing); breaking and the
// on_joint_break hook; joints on child nodes and on nodes made while playing; bad connect_to
// names; save/load and the Lua functions.
#include "test.h"

static char logText[16384];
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

static int Box(const char *name, Vector3 pos)
{
    int id = Make(name, Scene_Root(), pos, COLLIDER_BOX, (Vector3){ 0.5f, 0.5f, 0.5f });
    ((RigidBodyData *)Obj_AddComp(Scene_Get(id), COMP_RIGIDBODY))->mass = 10;
    return id;
}

static JointData *AddJoint(int id, int type, const char *to, Vector3 anchor)
{
    JointData *j = (JointData *)Obj_AddComp(Scene_Get(id), COMP_JOINT);
    j->type = type;
    snprintf(j->connectTo, OBJ_NAME, "%s", to);
    j->anchor = anchor;
    j->useLimit = j->useMotor = j->useSpring = false;
    return j;
}

static void Run(int n) { for (int i = 0; i < n; i++) { Script_Update(1.0f/60, false); Scene_Sync(); } }

static Vector3 Pos(int id) { return Scene_WorldPos(id); }

static void Fresh(void)
{
    Script_End();
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
}

static void Begin(void)
{
    Scene_Sync();
    logText[0] = 0; errors = 0;
    Script_Begin();
}

int main(void)
{
    Test_Open("joint_test");
    Script_SetLogFunc(LogCb);

    // ---- the component ----
    int jt = Comp_ByName("Joint");
    CHECK(jt == COMP_JOINT, "registered (%d)", jt);
    const ComponentInfo *ci = Comp_Info(COMP_JOINT);
    CHECK(ci && ci->addable && ci->choices && ci->describe, "addable, offers node names, describes itself");

    // ---- hinge to the world: a pendulum keeps its arm, swings down and settles under the pivot ----
    Fresh();
    int pend = Box("Pendulum", (Vector3){ 2, 10, 0 });
    RIGIDBODY_DATA(Scene_Get(pend))->linearDamping = 1;
    JointData *hj = AddJoint(pend, JOINT_HINGE, "", (Vector3){ -2, 0, 0 });     // pivot at (0, 10, 0)
    hj->axis = 2;
    Begin();
    CHECK(Physics_JointCount() == 1 && Physics_JointActive(pend), "hinge made (%d joints)", Physics_JointCount());
    float worst = 0;
    for (int i = 0; i < 300; i++) { Run(1); worst = fmaxf(worst, fabsf(Vector3Distance(Pos(pend), (Vector3){ 0, 10, 0 }) - 2)); }
    CHECK(worst < 0.05f, "the arm keeps its length (worst error %.3f)", worst);
    Run(600);
    Vector3 p = Pos(pend);
    CHECK(Near(p.x, 0, 0.1f) && Near(p.y, 8, 0.1f) && Near(p.z, 0, 0.01f), "settles under the pivot (%.2f %.2f %.2f)", p.x, p.y, p.z);
    CHECK(Near(fabsf(Physics_JointValue(pend)), 90, 4), "hinge angle %.1f", Physics_JointValue(pend));
    CHECK(Physics_JointForce(pend) > 50, "the joint holds the weight (%.1f N)", Physics_JointForce(pend));

    // ---- a hinge limit stops the swing ----
    Fresh();
    pend = Box("Limited", (Vector3){ 2, 10, 0 });
    hj = AddJoint(pend, JOINT_HINGE, "", (Vector3){ -2, 0, 0 });
    hj->axis = 2; hj->useLimit = true; hj->limitMin = -20; hj->limitMax = 20;
    Begin();
    Run(240);
    float a = Physics_JointValue(pend);
    CHECK(a > -23 && a < -17, "limited hinge rests at its limit (%.1f deg, y %.2f)", a, Pos(pend).y);
    // scripts change the limit while playing
    JOINT_DATA(Scene_Get(pend))->limitMin = -60;
    Run(240);
    a = Physics_JointValue(pend);
    CHECK(a > -63 && a < -57, "a new limit applies while playing (%.1f deg)", a);
    Script_End();
    CHECK(Physics_JointCount() == 0 && !Physics_JointActive(pend), "the session's end removes joints");

    // ---- a hinge motor turns a door around Y ----
    Fresh();
    int door = Box("Door", (Vector3){ 1, 1, 0 });
    RIGIDBODY_DATA(Scene_Get(door))->gravityScale = 0;
    hj = AddJoint(door, JOINT_HINGE, "", (Vector3){ -1, 0, 0 });
    hj->axis = 1; hj->useMotor = true; hj->motorSpeed = 45; hj->motorStrength = 1000;
    Begin();
    Run(60);
    a = Physics_JointValue(door);
    CHECK(Near(a, 45, 6), "motor turned the door 45 degrees in a second (%.1f)", a);
    JOINT_DATA(Scene_Get(door))->motorSpeed = -45;
    Run(60);
    CHECK(Near(Physics_JointValue(door), 0, 6), "reversed motor turns it back (%.1f)", Physics_JointValue(door));
    CHECK(Near(Vector3Distance(Pos(door), (Vector3){ 0, 1, 0 }), 1, 0.02f), "the door stays on its hinge");
    // spring to a target angle (Box3D's spring sees the body's own inertia, not its inertia around
    // the pivot, so a door hinged at its edge swings softer than the Hz say: damp it well)
    JOINT_DATA(Scene_Get(door))->useMotor = false;
    JOINT_DATA(Scene_Get(door))->useSpring = true;
    JOINT_DATA(Scene_Get(door))->springHertz = 4;
    JOINT_DATA(Scene_Get(door))->springDamping = 5;
    JOINT_DATA(Scene_Get(door))->springTarget = 30;
    Run(360);
    CHECK(Near(Physics_JointValue(door), 30, 3), "spring pulls to its target (%.1f)", Physics_JointValue(door));

    // ---- ball joint: a pendulum free in every direction, with a cone limit ----
    Fresh();
    int bob = Box("Bob", (Vector3){ 0, 10, 2 });
    AddJoint(bob, JOINT_BALL, "", (Vector3){ 0, 0, -2 });
    int coned = Box("Coned", (Vector3){ 10, 8, 0 });      // hangs straight down from (10, 10, 0)
    JointData *cj = AddJoint(coned, JOINT_BALL, "", (Vector3){ 0, 2, 0 });
    cj->axis = 1; cj->useLimit = true; cj->limitMax = 15;
    Begin();
    Physics_ApplyImpulse(bob, (Vector3){ 20, 0, 0 }, NULL);
    Physics_ApplyImpulse(coned, (Vector3){ 30, 0, 0 }, NULL);
    worst = 0;
    float cone = 0;
    for (int i = 0; i < 240; i++)
    {
        Run(1);
        worst = fmaxf(worst, fabsf(Vector3Distance(Pos(bob), (Vector3){ 0, 10, 0 }) - 2));
        cone = fmaxf(cone, Physics_JointValue(coned));
    }
    CHECK(worst < 0.05f, "ball joint keeps the arm (worst %.3f)", worst);
    CHECK(fabsf(Pos(bob).x) > 0.01f || fabsf(Pos(bob).z) < 1.9f, "it swung");
    CHECK(cone > 10 && cone < 18, "the cone limit holds (max %.1f deg)", cone);

    // ---- slider: moves along its axis only, stops at its limit ----
    Fresh();
    int lift = Box("Lift", (Vector3){ 0, 5, 0 });
    JointData *sj = AddJoint(lift, JOINT_SLIDER, "", (Vector3){ 0, 0, 0 });
    sj->axis = 1; sj->useLimit = true; sj->limitMin = -1.5f; sj->limitMax = 1;
    Begin();
    Physics_ApplyImpulse(lift, (Vector3){ 30, 0, 30 }, NULL);
    Run(120);
    p = Pos(lift);
    CHECK(Near(p.x, 0, 0.02f) && Near(p.z, 0, 0.02f) && Near(p.y, 3.5f, 0.05f), "slid down to its limit and nowhere else (%.2f %.2f %.2f)", p.x, p.y, p.z);
    CHECK(Near(Physics_JointValue(lift), -1.5f, 0.05f), "slide %.2f", Physics_JointValue(lift));
    JOINT_DATA(Scene_Get(lift))->useMotor = true;
    JOINT_DATA(Scene_Get(lift))->motorSpeed = 1;
    JOINT_DATA(Scene_Get(lift))->motorStrength = 10000;
    Run(180);
    CHECK(Near(Pos(lift).y, 6, 0.05f), "the motor lifts it to the top limit (y %.2f)", Pos(lift).y);

    // ---- rope: a distance joint from the box to a pivot above it ----
    Fresh();
    int hang = Box("Hanging", (Vector3){ 0, 7, 0 });
    AddJoint(hang, JOINT_DISTANCE, "", (Vector3){ 0, 3, 0 });     // rope of 3 to (0, 10, 0)
    int slack = Box("Slack", (Vector3){ 6, 9, 0 });
    JointData *rj = AddJoint(slack, JOINT_DISTANCE, "", (Vector3){ 0, 1, 0 });
    rj->useLimit = true; rj->limitMin = 0; rj->limitMax = 4;      // a slack rope of 4 from (6, 10, 0)
    Begin();
    Physics_ApplyImpulse(hang, (Vector3){ 30, 0, 0 }, NULL);
    worst = 0;
    for (int i = 0; i < 180; i++) { Run(1); worst = fmaxf(worst, fabsf(Vector3Distance(Pos(hang), (Vector3){ 0, 10, 0 }) - 3)); }
    CHECK(worst < 0.05f, "the rope keeps its length (worst %.3f)", worst);
    CHECK(Near(Pos(slack).y, 6, 0.08f) && Near(Physics_JointValue(slack), 4, 0.08f), "a slack rope falls to its full length (y %.2f, length %.2f)", Pos(slack).y, Physics_JointValue(slack));

    // ---- fixed joint to another body, connected by name, on a child node ----
    Fresh();
    int a1 = Box("Front", (Vector3){ 0, 6, 0 });
    int b1 = Box("Back", (Vector3){ 1, 6, 0 });
    int weldNode = Make("Weld", b1, (Vector3){ -0.5f, 0, 0 }, -1, (Vector3){ 0 });
    AddJoint(weldNode, JOINT_FIXED, "Front", (Vector3){ 0 });
    RIGIDBODY_DATA(Scene_Get(a1))->angularDamping = 0;
    Begin();
    CHECK(Physics_JointActive(weldNode), "a joint on a child node joins its parent's body");
    Physics_ApplyImpulse(a1, (Vector3){ 0, 0, 40 }, &(Vector3){ 0, 6, 0.25f });
    Run(200);
    float d = Vector3Distance(Pos(a1), Pos(b1));
    CHECK(Near(d, 1, 0.03f), "welded bodies stay apart by 1 (%.3f)", d);
    CHECK(Pos(a1).y < 1, "they fell together (y %.2f)", Pos(a1).y);

    // ---- a hinge to a static collider; breaking; the hook ----
    Fresh();
    SaveFileText(Data_Path("scripts/joint_hook_t.lua"),
        "function on_joint_break(self, other) log('broke_from', other and other.name or 'world') end\n"
        "function on_update(self, dt)\n"
        "  if not self.logged then self.logged = true\n"
        "    log('active', physics.joint_active(self.node), 'value', physics.joint_value(self.node) ~= nil)\n"
        "  end\n"
        "end\n");
    Make("Beam", Scene_Root(), (Vector3){ 0, 10, 0 }, COLLIDER_BOX, (Vector3){ 4, 0.2f, 0.2f });
    int sign = Box("Sign", (Vector3){ 0, 9, 0 });
    JointData *bj = AddJoint(sign, JOINT_HINGE, "Beam", (Vector3){ 0, 0.9f, 0 });
    bj->axis = 0; bj->breakForce = 2000;
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(sign), COMP_SCRIPT))->path, OBJ_NAME, "scripts/joint_hook_t.lua");
    Begin();
    Run(60);
    CHECK(Physics_JointActive(sign) && Near(Pos(sign).y, 9, 0.05f), "the sign hangs from the beam (y %.2f)", Pos(sign).y);
    CHECK(strstr(logText, "active true value true") != NULL, "Lua: joint_active and joint_value\n%s", logText);
    Physics_ApplyImpulse(sign, (Vector3){ 0, -500, 0 }, NULL);   // a hard yank
    Run(10);
    CHECK(!Physics_JointActive(sign) && strstr(logText, "broke_from Beam"), "pulled too hard: broke, on_joint_break(other)\n%s", logText);
    Run(120);
    CHECK(Pos(sign).y < 1, "the broken sign fell (y %.2f)", Pos(sign).y);
    CHECK(errors == 0, "no script errors");
    Script_End();

    // ---- break_joint from Lua; a joint added while playing; bad names ----
    Fresh();
    SaveFileText(Data_Path("scripts/joint_lua_t.lua"),
        "local t = 0\n"
        "function on_update(self, dt) t = t + 1\n"
        "  if t == 30 then physics.break_joint(self.node); log('after_break', physics.joint_active(self.node), physics.joint_value(self.node)) end\n"
        "end\n");
    int cut = Box("Cut", (Vector3){ 0, 9, 0 });
    AddJoint(cut, JOINT_DISTANCE, "", (Vector3){ 0, 1, 0 });
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(cut), COMP_SCRIPT))->path, OBJ_NAME, "scripts/joint_lua_t.lua");
    int lost = Box("Lost", (Vector3){ 5, 9, 0 });
    AddJoint(lost, JOINT_HINGE, "NoSuchNode", (Vector3){ 0 });
    Begin();
    CHECK(!Physics_JointActive(lost) && Physics_JointCount() == 1, "a missing connect_to makes no joint (the log warns)");
    Run(60);
    CHECK(strstr(logText, "after_break false nil") != NULL && Pos(cut).y < 8, "physics.break_joint lets it fall (y %.2f)\n%s", Pos(cut).y, logText);
    int late = Box("Late", (Vector3){ 10, 9, 0 });
    AddJoint(late, JOINT_BALL, "", (Vector3){ 0, 1, 0 });
    Scene_Sync();
    Run(3);
    CHECK(Physics_JointActive(late), "a node made while playing gets its joint");
    Run(60);
    CHECK(Near(Pos(late).y, 9, 0.05f), "and hangs from it (y %.2f)", Pos(late).y);
    Obj_RemoveComp(Scene_Get(late), COMP_JOINT);
    Run(60);
    CHECK(!Physics_JointActive(late) && Pos(late).y < 8, "removing the component frees the body (y %.2f)", Pos(late).y);
    Script_End();

    // ---- save and load ----
    Fresh();
    int sv = Box("Saved", (Vector3){ 0, 3, 0 });
    JointData *svj = AddJoint(sv, JOINT_SLIDER, "Other", (Vector3){ 1, 2, 3 });
    svj->axis = 2; svj->collide = true; svj->useLimit = true; svj->limitMin = -2; svj->limitMax = 3; svj->useMotor = true;
    svj->motorSpeed = 4; svj->motorStrength = 500; svj->useSpring = true; svj->springHertz = 3; svj->springDamping = 0.7f;
    svj->springTarget = 1.5f; svj->length = 2.5f; svj->breakForce = 9000;
    JointData want = *svj;
    CHECK(Scene_Save(Data_Path("_joint.scene")), "save");
    Scene_Clear();
    CHECK(Scene_Load(Data_Path("_joint.scene")), "load");
    int found = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Saved") == 0) found = i;
    const JointData *lj = found >= 0 ? JOINT_DATA(Scene_Get(found)) : NULL;
    CHECK(lj && memcmp(lj, &want, sizeof(JointData)) == 0, "props saved and loaded");
    remove(Data_Path("_joint.scene"));
    remove(Data_Path("scripts/joint_hook_t.lua"));
    remove(Data_Path("scripts/joint_lua_t.lua"));
    Scene_Clear();
    return Test_Close("joint_test");
}
