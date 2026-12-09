// Ragdoll test: capsule colliders (queries and physics), ball joint twist limits, and the Ragdoll
// and RagdollBone components: building parts from the robot's skeleton, fitting, overlaps,
// mirroring, parts following the animation, going limp and back, two ragdolls with the same part
// names, Start Limp, the Lua table, and save/load.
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
static void Run(int n) { for (int i = 0; i < n; i++) { Script_Update(1.0f/60, false); Scene_Sync(); } }
static Vector3 Pos(int id) { return Scene_WorldPos(id); }

static void Fresh(void)
{
    Script_End();
    Anim_SetRestPreview(-1);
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

static int Robot(const char *name, Vector3 pos)
{
    int id = Scene_Create(CLS_MODEL, Scene_Root());
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    snprintf(MODEL_DATA(o)->path, OBJ_NAME, "models/robot.glb");
    o->pos = pos;
    Obj_AddComp(o, COMP_ANIMATOR);
    Obj_AddComp(o, COMP_RAGDOLL);
    return id;
}

static int Part(int model, const char *bone) { return Ragdoll_PartFor(model, bone); }

static Vector3 BonePos(int model, const char *bone)
{
    Matrix m;
    if (!Anim_BoneWorld(model, Anim_BoneIndex(Anim_Model(model), bone), &m)) return (Vector3){ 1e9f, 1e9f, 1e9f };
    return (Vector3){ m.m12, m.m13, m.m14 };
}

int main(void)
{
    Test_Open("ragdoll_test");
    Script_SetLogFunc(LogCb);

    CHECK(Comp_ByName("Ragdoll") == COMP_RAGDOLL && Comp_ByName("RagdollBone") == COMP_RAGDOLL_BONE, "components registered");
    CHECK(Comp_Info(COMP_RAGDOLL_BONE)->attach && Comp_Info(COMP_RAGDOLL_BONE)->choices, "a part follows a bone and offers bone names");

    // ---- capsule colliders ----
    Fresh();
    int cap = Scene_Create(CLS_NODE3D, Scene_Root());
    Scene_Get(cap)->pos = (Vector3){ 0, 3, 0 };
    ColliderData *cc = (ColliderData *)Obj_AddComp(Scene_Get(cap), COMP_COLLIDER);
    cc->kind = COLLIDER_CAPSULE; cc->size = (Vector3){ 1, 3, 1 };
    Scene_Sync();
    CollisionHit h;
    CHECK(Collision_Raycast((Ray){ { 0, 10, 0 }, { 0, -1, 0 } }, 20, 0, -1, &h) && Near(h.point.y, 4.5f, 0.01f) && Near(h.normal.y, 1, 0.01f), "ray down hits the top cap (y %.3f)", h.point.y);
    CHECK(Collision_Raycast((Ray){ { 5, 3, 0 }, { -1, 0, 0 } }, 20, 0, -1, &h) && Near(h.point.x, 0.5f, 0.01f), "ray from the side hits the body (x %.3f)", h.point.x);
    CHECK(!Collision_Raycast((Ray){ { 0.45f, 10, 0 }, { 0, -1, 0 } }, 4.0f, 0, -1, NULL), "the cap is round: a ray near its edge passes the top");
    CHECK(Collision_Raycast((Ray){ { 0.45f, 10, 0 }, { 0, -1, 0 } }, 20, 0, -1, &h) && h.point.y < 4.4f && h.point.y > 3.5f, "and hits lower down (y %.3f)", h.point.y);
    int ov[4];
    CHECK(Collision_OverlapSphere((Vector3){ 0, 4.9f, 0 }, 0.45f, 0, -1, ov, 4) == 1, "a sphere over the cap overlaps it");
    CHECK(Collision_OverlapSphere((Vector3){ 0.7f, 4.7f, 0 }, 0.3f, 0, -1, ov, 4) == 0, "a sphere beside the round cap does not");
    Vector3 wire[256];
    CHECK(Collision_Wireframe(cap, wire, 256) > 100, "draws a wireframe");
    bool hit;
    Vector3 pushed = Collision_PushSphere((Vector3){ 0.6f, 3, 0 }, 0.3f, 0, -1, &hit, NULL);
    CHECK(hit && Near(pushed.x, 0.8f, 0.01f), "pushes a sphere out (x %.3f)", pushed.x);
    // As a physics body: a lying capsule falls and rests on its side
    Scene_Get(cap)->rot = (Vector3){ 0, 0, 90 };
    RigidBodyData *crb = (RigidBodyData *)Obj_AddComp(Scene_Get(cap), COMP_RIGIDBODY);
    crb->mass = 5;
    Begin();
    Run(180);
    CHECK(Near(Pos(cap).y, 0.5f, 0.05f), "a capsule body rests on its side (y %.3f)", Pos(cap).y);
    CHECK(Near(Physics_Mass(cap), 5, 0.01f), "with its mass (%.2f)", Physics_Mass(cap));
    Script_End();

    // ---- ball joint twist limit ----
    Fresh();
    int arm = Scene_Create(CLS_NODE3D, Scene_Root());
    Scene_Get(arm)->pos = (Vector3){ 0, 5, 0 };
    snprintf(Scene_Get(arm)->name, OBJ_NAME, "Arm");
    ColliderData *ac = (ColliderData *)Obj_AddComp(Scene_Get(arm), COMP_COLLIDER);
    ac->kind = COLLIDER_CAPSULE; ac->size = (Vector3){ 0.2f, 1, 0.2f }; ac->center = (Vector3){ 0, -0.5f, 0 };
    RigidBodyData *arb = (RigidBodyData *)Obj_AddComp(Scene_Get(arm), COMP_RIGIDBODY);
    arb->mass = 2; arb->gravityScale = 0;
    JointData *aj = (JointData *)Obj_AddComp(Scene_Get(arm), COMP_JOINT);
    aj->type = JOINT_BALL; aj->axis = 1; aj->useLimit = true; aj->limitMax = 30; aj->useMotor = false; aj->useSpring = false;
    aj->useTwist = true; aj->twistMin = -20; aj->twistMax = 20;
    Begin();
    Run(2);
    Physics_SetAngularVelocity(arm, (Vector3){ 0, 6, 0 });     // spin around its own length
    float most = 0;
    for (int i = 0; i < 60; i++) { Run(1); most = fmaxf(most, fabsf(Physics_JointTwist(arm))); }
    CHECK(most > 10 && most < 24, "twist stops at the limit (most %.1f deg)", most);
    JOINT_DATA(Scene_Get(arm))->useTwist = false;
    Run(1);
    Physics_SetAngularVelocity(arm, (Vector3){ 0, 6, 0 });
    most = 0;
    for (int i = 0; i < 30; i++) { Run(1); most = fmaxf(most, fabsf(Physics_JointTwist(arm))); }
    CHECK(most > 40, "turning the limit off while playing frees it (most %.1f deg)", most);
    Script_End();

    // ---- building from the robot's skeleton ----
    Fresh();
    int bot = Robot("Bot", (Vector3){ 0, 0, 0 });
    Scene_Sync();
    int made = Ragdoll_Build(bot);
    Scene_Sync();
    CHECK(made == 11, "11 parts for the robot (%d)", made);
    int parts[64];
    int np = Ragdoll_Parts(bot, parts, 64);
    CHECK(np == 11, "listed (%d)", np);
    int pelvis = Part(bot, "hips"), spine = Part(bot, "spine"), head = Part(bot, "head");
    int uarmL = Part(bot, "arm_l"), farmL = Part(bot, "forearm_l"), uarmR = Part(bot, "arm_r"), farmR = Part(bot, "forearm_r");
    int thighL = Part(bot, "leg_l"), shinL = Part(bot, "shin_l"), shinR = Part(bot, "shin_r");
    CHECK(pelvis >= 0 && spine >= 0 && head >= 0 && uarmL >= 0 && farmL >= 0 && uarmR >= 0 && farmR >= 0 && thighL >= 0 && shinL >= 0 && shinR >= 0, "a part for each bone");
    CHECK(!JOINT_DATA(Scene_Get(pelvis)), "the pelvis has no joint");
    const JointData *jf = JOINT_DATA(Scene_Get(farmL)), *js = JOINT_DATA(Scene_Get(shinL)), *ju = JOINT_DATA(Scene_Get(uarmL)), *jsp = JOINT_DATA(Scene_Get(spine));
    CHECK(jf && jf->type == JOINT_HINGE && jf->axis == 0 && strcmp(jf->connectTo, Scene_Get(uarmL)->name) == 0, "forearm: hinge to the upper arm (%s)", jf ? jf->connectTo : "-");
    CHECK(js && js->type == JOINT_HINGE && strcmp(js->connectTo, Scene_Get(thighL)->name) == 0, "shin: hinge to the thigh");
    CHECK(ju && ju->type == JOINT_BALL && ju->useTwist && strcmp(ju->connectTo, Scene_Get(spine)->name) == 0, "upper arm: ball with twist to the spine");
    CHECK(jsp && strcmp(jsp->connectTo, Scene_Get(pelvis)->name) == 0, "spine to the pelvis");
    CHECK(COLLIDER_DATA(Scene_Get(farmL))->kind == COLLIDER_CAPSULE && COLLIDER_DATA(Scene_Get(spine))->kind == COLLIDER_BOX, "capsule limbs, box trunk");
    float mass = 0;
    for (int i = 0; i < np; i++) mass += RIGIDBODY_DATA(Scene_Get(parts[i]))->mass;
    CHECK(Near(mass, 70, 0.1f), "the parts share the total mass (%.2f)", mass);
    CHECK(RIGIDBODY_DATA(Scene_Get(spine))->mass > RIGIDBODY_DATA(Scene_Get(farmL))->mass, "the trunk is heavier than a forearm");
    // Each part sits on its bone, its Y axis along the bone
    CHECK(Vector3Distance(Pos(farmL), BonePos(bot, "forearm_l")) < 0.01f, "the forearm part is at its bone");
    Anim_SetRestPreview(bot);                                // the rest pose, as the editor shows it while tuning
    Scene_Sync();
    CHECK(Vector3Distance(Pos(farmL), BonePos(bot, "forearm_l")) < 0.01f, "still at its bone in the rest pose");
    Matrix fw = Scene_World(farmL);
    Anim_SetRestPreview(-1);
    Scene_Sync();
    CHECK(Near(fw.m5, -1, 0.01f), "and points down the arm (y axis %.2f %.2f %.2f)", fw.m4, fw.m5, fw.m6);
    // The fitted shapes are about the size of the robot's blocks
    const ColliderData *fc = COLLIDER_DATA(Scene_Get(farmL));
    CHECK(fc->size.y > 0.15f && fc->size.y < 0.5f && fc->size.x > 0.04f && fc->size.x < 0.3f, "forearm fitted (%.3f x %.3f)", fc->size.x, fc->size.y);
    const ColliderData *tc = COLLIDER_DATA(Scene_Get(spine));
    CHECK(tc->size.x > 0.2f && tc->size.y > 0.2f, "trunk fitted (%.2f %.2f %.2f)", tc->size.x, tc->size.y, tc->size.z);
    // Moving a part on its bone moves its shape; refitting follows its new place
    Vector3 before = Pos(head);
    Scene_Get(head)->pos.y += 0.05f;
    Scene_Sync();
    CHECK(Near(Pos(head).y - before.y, 0.05f, 0.001f), "a part moves relative to its bone");
    Scene_Get(head)->pos.y -= 0.05f;
    Scene_Sync();

    // ---- overlaps ----
    COLLIDER_DATA(Scene_Get(uarmL))->size.x = 0.9f;          // a fat upper arm reaches into the head
    int pairs[64];
    int over = Ragdoll_Overlaps(bot, pairs, 32);
    CHECK(over >= 1, "a fat arm overlaps something (%d)", over);
    CHECK(Ragdoll_FixOverlaps(bot) >= 1 && Ragdoll_Overlaps(bot, pairs, 32) == 0, "fixed (%d left)", Ragdoll_Overlaps(bot, pairs, 32));
    CHECK(COLLIDER_DATA(Scene_Get(uarmL))->size.x < 0.9f, "by thinning the arm (%.2f)", COLLIDER_DATA(Scene_Get(uarmL))->size.x);

    // ---- mirroring ----
    COLLIDER_DATA(Scene_Get(farmL))->size.x = 0.123f;
    COLLIDER_DATA(Scene_Get(farmL))->center.x = 0.02f;
    JOINT_DATA(Scene_Get(uarmL))->limitMax = 77;
    JOINT_DATA(Scene_Get(uarmL))->twistMin = -10; JOINT_DATA(Scene_Get(uarmL))->twistMax = 40;
    Scene_Get(farmL)->pos.z += 0.03f;                       // moved forward on its bone
    Scene_Sync();
    CHECK(Ragdoll_Mirror(farmL) == farmR, "mirror the forearm to its pair");
    CHECK(Ragdoll_Mirror(uarmL) == uarmR, "and the upper arm");
    Scene_Sync();
    CHECK(Near(COLLIDER_DATA(Scene_Get(farmR))->size.x, 0.123f, 1e-4f) && Near(COLLIDER_DATA(Scene_Get(farmR))->center.x, -0.02f, 1e-4f), "shape mirrored");
    const JointData *jr = JOINT_DATA(Scene_Get(uarmR));
    CHECK(jr->limitMax == 77 && Near(jr->twistMin, -40, 1e-3f) && Near(jr->twistMax, 10, 1e-3f), "cone copied, twist mirrored (%g %g)", jr->twistMin, jr->twistMax);
    CHECK(strcmp(JOINT_DATA(Scene_Get(farmR))->connectTo, Scene_Get(uarmR)->name) == 0, "the mirrored forearm joins the right upper arm");
    Vector3 pl = Pos(farmL), pr = Pos(farmR);
    CHECK(Near(pl.x, -pr.x, 0.002f) && Near(pl.y, pr.y, 0.002f) && Near(pl.z, pr.z, 0.002f), "placed as a mirror image (%.3f %.3f %.3f / %.3f %.3f %.3f)", pl.x, pl.y, pl.z, pr.x, pr.y, pr.z);
    Scene_Get(farmL)->pos.z -= 0.03f;
    Ragdoll_Mirror(farmL);
    CHECK(Ragdoll_AddChildPart(farmL) == -1, "no child part below a forearm without children");

    // ---- playing: parts follow the animation, then go limp ----
    int bot2 = Robot("Bot2", (Vector3){ 5, 0, 0 });
    Scene_Sync();
    Ragdoll_Build(bot2);                                      // the same part names as Bot's
    Begin();
    Run(30);
    CHECK(Physics_JointCount() == 20, "joints for both ragdolls (%d)", Physics_JointCount());
    CHECK(Physics_BodyType(farmL) == BODY_KINEMATIC && !Ragdoll_IsLimp(bot), "parts start kinematic");
    CHECK(Anim_IsPlaying(bot), "the robot animates");
    CHECK(Vector3Distance(Pos(farmL), BonePos(bot, "forearm_l")) < 0.02f, "parts follow their animated bones (%.3f)", Vector3Distance(Pos(farmL), BonePos(bot, "forearm_l")));
    Vector3 hips0 = Pos(pelvis);
    CHECK(Ragdoll_Enable(bot) && Ragdoll_IsLimp(bot), "goes limp");
    CHECK(Physics_BodyType(farmL) == BODY_DYNAMIC, "parts are dynamic");
    CHECK(Vector3Distance(Pos(farmL), BonePos(bot, "forearm_l")) < 0.02f, "nothing jumps when it goes limp");
    float worstElbow = 0;
    for (int i = 0; i < 180; i++) { Run(1); worstElbow = fmaxf(worstElbow, Physics_JointValue(farmL)); }
    CHECK(Pos(pelvis).y < hips0.y - 0.4f, "it collapses (pelvis %.2f -> %.2f)", hips0.y, Pos(pelvis).y);
    CHECK(Pos(head).y > -0.05f && Pos(pelvis).y > -0.05f, "and lies on the ground (head %.2f)", Pos(head).y);
    CHECK(Vector3Distance(BonePos(bot, "hips"), Pos(pelvis)) < 0.02f, "the hips bone follows its part (%.3f)", Vector3Distance(BonePos(bot, "hips"), Pos(pelvis)));
    CHECK(Vector3Distance(BonePos(bot, "forearm_l"), Pos(farmL)) < 0.02f, "and the forearm bone (%.3f)", Vector3Distance(BonePos(bot, "forearm_l"), Pos(farmL)));
    CHECK(worstElbow < 152, "the elbow stays within its limit (%.1f)", worstElbow);
    for (int i = 0; i < np; i++)
        if (JOINT_DATA(Scene_Get(parts[i]))) CHECK(Physics_JointActive(parts[i]), "joint of %s holds", Scene_Get(parts[i])->name);
    CHECK(Near(Pos(Part(bot2, "hips")).y, BonePos(bot2, "hips").y, 0.02f) && Pos(Part(bot2, "hips")).x > 4, "the other ragdoll still follows its animation");
    // Back to the animation, blending
    Ragdoll_Disable(bot, 0.25f);
    CHECK(!Ragdoll_IsLimp(bot) && Physics_BodyType(farmL) == BODY_KINEMATIC, "back to kinematic");
    Run(1);
    CHECK(Vector3Distance(BonePos(bot, "hips"), Pos(pelvis)) < 0.1f, "starts from the ragdoll's pose");
    Run(40);
    CHECK(Near(BonePos(bot, "hips").y, hips0.y, 0.1f), "and blends back to the animation (hips %.2f, was %.2f)", BonePos(bot, "hips").y, hips0.y);
    CHECK(Vector3Distance(Pos(pelvis), BonePos(bot, "hips")) < 0.05f, "parts follow the bones again");
    Script_End();
    CHECK(Physics_BodyType(farmL) == -1 && Near(Pos(pelvis).y, hips0.y, 0.2f), "play stopped: parts back on the bones");

    // ---- Start Limp, the Lua table, a character switched off ----
    RAGDOLL_DATA(Scene_Get(bot2))->startLimp = true;
    Obj_AddComp(Scene_Get(bot), COMP_CHARACTER);
    SaveFileText(Data_Path("scripts/_ragdoll_t.lua"), (char *)
        "function on_start(self) self.n = 0 end\n"
        "function on_update(self, dt)\n"
        "  self.n = self.n + 1\n"
        "  if self.n == 5 then\n"
        "    local p = ragdoll.part(self.node, 'head')\n"
        "    log(string.format('PARTS %d head %s limp %s', #ragdoll.parts(self.node), tostring(p and p.name), tostring(ragdoll.is_limp(self.node))))\n"
        "    local hit = ragdoll.hit(self.node, vec3(5, 1.5, 0), vec3(0, 0, 40))\n"
        "    log('HIT ' .. tostring(hit and hit.name) .. ' limp ' .. tostring(ragdoll.is_limp(self.node)))\n"
        "  end\n"
        "  if self.n == 60 then ragdoll.disable(self.node, 0) log('OFF ' .. tostring(ragdoll.is_limp(self.node))) end\n"
        "  if self.n == 61 then log('MISSING ' .. tostring(ragdoll.part(self.node, 'tail'))) end\n"
        "end\n");
    Scene_Get(bot2)->pos = (Vector3){ 5, 0, 0 };
    Begin();
    Run(2);
    CHECK(Ragdoll_IsLimp(bot2), "Start Limp: limp from the start");
    CHECK(Ragdoll_Enable(bot), "goes limp with a CharacterController");
    Run(150);
    CHECK(Pos(pelvis).y < hips0.y - 0.5f, "and is not held up by its own capsule (pelvis %.2f)", Pos(pelvis).y);
    Ragdoll_Disable(bot, 0);
    Script_End();
    Fresh();
    bot = Robot("Lua", (Vector3){ 5, 0, 0 });
    Scene_Sync();
    Ragdoll_Build(bot);
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(bot), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_ragdoll_t.lua");
    Begin();
    Run(65);
    CHECK(errors == 0, "the script runs without errors\n%s", logText);
    CHECK(strstr(logText, "PARTS 11 head Ragdoll Head limp false") != NULL, "parts, part, is_limp\n%s", logText);
    CHECK(strstr(logText, "HIT Ragdoll ") != NULL && strstr(logText, "limp true") != NULL, "hit makes it limp and returns a part\n%s", logText);
    CHECK(strstr(logText, "OFF false") != NULL && strstr(logText, "MISSING nil") != NULL, "disable, missing bone\n%s", logText);
    Script_End();

    // ---- the sample robot's setup: a standing Collider on the model and a script walking it ----
    Fresh();
    int walker = Robot("Walker", (Vector3){ 0, 3, 0 });          // in the air
    ColliderData *wc = (ColliderData *)Obj_AddComp(Scene_Get(walker), COMP_COLLIDER);
    wc->kind = COLLIDER_CYLINDER; wc->center = (Vector3){ 0, 0.95f, 0 }; wc->size = (Vector3){ 0.6f, 1.9f, 0.6f };
    SaveFileText(Data_Path("scripts/_ragdoll_walk.lua"), (char *)
        "function on_update(self, dt) local n = self.node n.position = n.position + vec3(0, 0, 1.6 * dt) end\n");
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(walker), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_ragdoll_walk.lua");
    Scene_Sync();
    Ragdoll_Build(walker);
    RAGDOLL_DATA(Scene_Get(walker))->startLimp = true;
    Begin();
    int wp = Part(walker, "hips");
    Vector3 w0 = Pos(wp);
    Run(90);
    CHECK(fabsf(Pos(wp).z - w0.z) < 0.4f, "falls straight down: the walking collider does not shove it (z moved %.2f)", Pos(wp).z - w0.z);
    Run(150);
    float fastest = 0;
    int wparts[64];
    int wn = Ragdoll_Parts(walker, wparts, 64);
    for (int i = 0; i < 60; i++)
    {
        Run(1);
        for (int k = 0; k < wn; k++) fastest = fmaxf(fastest, Vector3Length(Physics_Velocity(wparts[k])));
    }
    CHECK(fastest < 0.3f, "lies still on the ground while the node keeps walking (fastest part %.2f m/s)", fastest);
    CHECK(Physics_BodyOf(walker) == walker, "the model's own collider is still a body");
    Ragdoll_Disable(walker, 0);
    Run(2);
    CollisionHit wh;
    CHECK(Physics_RaycastEx((Ray){ { Pos(walker).x + 2, Pos(walker).y + 1.5f, Pos(walker).z }, { -1, 0, 0 } }, 4, 0, wp, &wh) && wh.id == walker,
          "switched back on when the ragdoll gets up");
    Script_End();
    remove(Data_Path("scripts/_ragdoll_walk.lua"));
    bot = Robot("Lua", (Vector3){ 5, 0, 0 });
    Scene_Sync();
    Ragdoll_Build(bot);

    // ---- save and load ----
    RagdollData *rd = RAGDOLL_DATA(Scene_Get(bot));
    rd->startLimp = true; rd->blendTime = 0.7f; rd->selfCollide = true; rd->mass = 55; rd->friction = 3;
    RagdollData want = *rd;
    CHECK(Scene_Save(Data_Path("_ragdoll.scene")), "save");
    Scene_Clear();
    CHECK(Scene_Load(Data_Path("_ragdoll.scene")), "load");
    int lb = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Lua") == 0) lb = i;
    CHECK(lb >= 0 && RAGDOLL_DATA(Scene_Get(lb)) && memcmp(RAGDOLL_DATA(Scene_Get(lb)), &want, sizeof(want)) == 0, "Ragdoll saved");
    CHECK(lb >= 0 && Ragdoll_Parts(lb, parts, 64) == 11 && Ragdoll_PartFor(lb, "shin_r") >= 0, "parts saved with their bones");
    remove(Data_Path("_ragdoll.scene"));
    remove(Data_Path("scripts/_ragdoll_t.lua"));
    Scene_Clear();
    return Test_Close("ragdoll_test");
}
