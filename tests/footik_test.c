// Foot IK test: the FootIK component on the sample robot: legs found by name, flat ground, a step
// under one foot, a drop under one foot (the hips go down), a slope (the foot tilts, up to
// foot_max_slope), ragdoll parts are not ground and a limp ragdoll switches it off, a character in the
// air, the Lua functions and weight property, save/load, its keys apart from a
// CharacterController's, and files with its old key names.
#include "test.h"
#include "internal.h"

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

static int Robot(const char *name, Vector3 pos)
{
    int id = Scene_Create(CLS_MODEL, Scene_Root());
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    snprintf(MODEL_DATA(o)->path, OBJ_NAME, "models/robot.glb");
    MODEL_DATA(o)->snap = false;
    o->pos = pos;
    Obj_AddComp(o, COMP_ANIMATOR);
    Obj_AddComp(o, COMP_FOOT_IK);
    return id;
}

static int Block(Vector3 at, Vector3 size, Vector3 rot)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    Scene_Get(id)->pos = at;
    Scene_Get(id)->rot = rot;
    ColliderData *c = (ColliderData *)Obj_AddComp(Scene_Get(id), COMP_COLLIDER);
    c->kind = COLLIDER_BOX; c->size = size;
    return id;
}

static int Bone(int id, const char *name) { return Anim_BoneIndex(Anim_Model(id), name); }
static Vector3 BonePos(int id, const char *bone)
{
    Matrix m;
    if (!Anim_BoneWorld(id, Bone(id, bone), &m)) return (Vector3){ 1e9f, 1e9f, 1e9f };
    return (Vector3){ m.m12, m.m13, m.m14 };
}
static Vector3 BoneUp(int id, const char *bone)
{
    Matrix m;
    Anim_BoneWorld(id, Bone(id, bone), &m);
    return Vector3Normalize((Vector3){ m.m4, m.m5, m.m6 });
}
// Where the animation alone puts the bone, and its up axis
static Vector3 AnimPos(int id, const char *bone)
{
    Vector3 p = { 1e9f, 1e9f, 1e9f };
    Anim_AnimatedPoint(id, Bone(id, bone), (Vector3){ 0 }, &p);
    return p;
}
static Vector3 AnimUp(int id, const char *bone)
{
    Vector3 a = { 0 }, b = { 0 };
    Anim_AnimatedPoint(id, Bone(id, bone), (Vector3){ 0 }, &a);
    Anim_AnimatedPoint(id, Bone(id, bone), (Vector3){ 0, 1, 0 }, &b);
    return Vector3Normalize(Vector3Subtract(b, a));
}
static float Off(int id, int side) { float o = -99; FootIK_Foot(id, side, &o, NULL); return o; }
static float Deg(Vector3 a, Vector3 b) { return Vector3Angle(a, b)*RAD2DEG; }

int main(void)
{
    Test_Open("footik_test");
    Script_SetLogFunc(LogCb);

    CHECK(Comp_ByName("FootIK") == COMP_FOOT_IK, "component registered");
    CHECK(Comp_Info(COMP_FOOT_IK)->choices && Comp_Info(COMP_FOOT_IK)->addable, "offers bone names, can be added");

    // ---- the legs, found by name ----
    Fresh();
    int bot = Robot("Bot", (Vector3){ 0, 0, 0 });
    Scene_Sync();
    const FootIKData *fd = FOOT_IK_DATA(Scene_Get(bot));
    CHECK(fd->weight == 1 && fd->stepHeight > 0 && fd->reach > 0 && fd->alignFeet, "defaults");
    char desc[512];
    Comp_Info(COMP_FOOT_IK)->describe(Scene_Get(bot), fd, desc, sizeof(desc));
    CHECK(strstr(desc, "leg_l > shin_l > foot_l") && strstr(desc, "leg_r > shin_r > foot_r") && strstr(desc, "Hips: hips"), "legs found\n%s", desc);
    int pelvis, thigh[2], shin[2], foot[2];
    CHECK(Skel_Legs(bot, "", "", "", &pelvis, thigh, shin, foot) && thigh[0] == Bone(bot, "leg_l") && foot[1] == Bone(bot, "foot_r") && pelvis == Bone(bot, "hips"), "Skel_Legs");
    CHECK(!Skel_Legs(bot, "leg_l", "shin_l", "", &pelvis, thigh, shin, foot), "a thigh below the other is refused");
    CHECK(Skel_Legs(bot, "leg_l", "leg_r", "spine", &pelvis, thigh, shin, foot) && pelvis == -1, "hips not above both thighs: none");
    snprintf(FOOT_IK_DATA(Scene_Get(bot))->leftLeg, OBJ_NAME, "head");
    Comp_Info(COMP_FOOT_IK)->describe(Scene_Get(bot), fd, desc, sizeof(desc));
    CHECK(strstr(desc, "No two legs") != NULL, "a leg with no shin is reported\n%s", desc);
    FOOT_IK_DATA(Scene_Get(bot))->leftLeg[0] = 0;

    // ---- flat ground: the animation is kept ----
    float thighLen = Vector3Distance(BonePos(bot, "leg_l"), BonePos(bot, "shin_l"));
    Begin();
    Run(30);
    bool grounded = false;
    CHECK(FootIK_Foot(bot, 0, NULL, &grounded) && grounded, "ground found under the foot");
    CHECK(Near(Off(bot, 0), 0, 0.005f) && Near(Off(bot, 1), 0, 0.005f) && Near(FootIK_Hips(bot), 0, 0.005f), "flat: no offsets (%.3f %.3f)", Off(bot, 0), Off(bot, 1));
    CHECK(Vector3Distance(BonePos(bot, "foot_l"), AnimPos(bot, "foot_l")) < 0.005f, "flat: the foot stays where the animation has it");
    Script_End();

    // ---- a step under the left foot ----
    Block((Vector3){ 0.26f, 0.1f, 0 }, (Vector3){ 0.48f, 0.2f, 1 }, (Vector3){ 0 });
    Begin();
    Run(60);
    CHECK(Near(Off(bot, 0), 0.2f, 0.01f) && Near(Off(bot, 1), 0, 0.01f), "step: the left foot goes up 0.2 (%.3f %.3f)", Off(bot, 0), Off(bot, 1));
    CHECK(Near(FootIK_Hips(bot), 0, 0.005f), "the hips stay (%.3f)", FootIK_Hips(bot));
    Vector3 want = Vector3Add(AnimPos(bot, "foot_l"), (Vector3){ 0, 0.2f, 0 });
    CHECK(Vector3Distance(BonePos(bot, "foot_l"), want) < 0.01f, "the ankle reaches it (off by %.4f)", Vector3Distance(BonePos(bot, "foot_l"), want));
    CHECK(Vector3Distance(BonePos(bot, "foot_r"), AnimPos(bot, "foot_r")) < 0.01f, "the other foot stays");
    CHECK(Near(Vector3Distance(BonePos(bot, "leg_l"), BonePos(bot, "shin_l")), thighLen, 0.001f), "bones keep their length");
    CHECK(BonePos(bot, "shin_l").z > AnimPos(bot, "shin_l").z + 0.02f, "the knee bends forward (%.3f)", BonePos(bot, "shin_l").z - AnimPos(bot, "shin_l").z);
    CHECK(Deg(BoneUp(bot, "foot_l"), AnimUp(bot, "foot_l")) < 1, "flat step: the foot keeps its animated angle (%.2f deg)", Deg(BoneUp(bot, "foot_l"), AnimUp(bot, "foot_l")));

    // ---- parts of a ragdoll are not ground; a limp ragdoll switches foot IK off ----
    Script_End();
    Obj_AddComp(Scene_Get(bot), COMP_RAGDOLL);
    Scene_Sync();
    CHECK(Ragdoll_Build(bot) > 0, "ragdoll built");
    Begin();
    Run(60);
    CHECK(Near(Off(bot, 0), 0.2f, 0.01f), "the ragdoll's own parts are not ground (%.3f)", Off(bot, 0));
    Ragdoll_Enable(bot);
    Run(60);
    CHECK(!Anim_HasFootIK(bot) && Near(Off(bot, 0), 0, 0.001f), "limp: foot IK fades out (%.3f)", Off(bot, 0));
    Ragdoll_Disable(bot, 0);
    Run(60);
    CHECK(Anim_HasFootIK(bot) && Near(Off(bot, 0), 0.2f, 0.01f), "back to the animation: back on (%.3f)", Off(bot, 0));
    Script_End();

    // ---- a drop under the left foot: the hips go down ----
    Fresh();
    bot = Robot("Bot", (Vector3){ 0, 0.25f, 0 });
    Block((Vector3){ -0.26f, 0.125f, 0 }, (Vector3){ 0.48f, 0.25f, 1 }, (Vector3){ 0 });     // the right foot stands on it
    Begin();
    Run(60);
    CHECK(Near(Off(bot, 0), -0.25f, 0.01f) && Near(Off(bot, 1), 0, 0.01f), "drop: the left foot goes down (%.3f %.3f)", Off(bot, 0), Off(bot, 1));
    CHECK(Near(FootIK_Hips(bot), -0.25f, 0.01f), "the hips go down with it (%.3f)", FootIK_Hips(bot));
    CHECK(Near(BonePos(bot, "hips").y, AnimPos(bot, "hips").y - 0.25f, 0.01f), "the hips bone moved (%.3f)", BonePos(bot, "hips").y - AnimPos(bot, "hips").y);
    want = Vector3Add(AnimPos(bot, "foot_l"), (Vector3){ 0, -0.25f, 0 });
    CHECK(Vector3Distance(BonePos(bot, "foot_l"), want) < 0.01f, "the low foot reaches the ground (off by %.4f)", Vector3Distance(BonePos(bot, "foot_l"), want));
    CHECK(Vector3Distance(BonePos(bot, "foot_r"), AnimPos(bot, "foot_r")) < 0.01f, "the high foot stays on its block (off by %.4f)", Vector3Distance(BonePos(bot, "foot_r"), AnimPos(bot, "foot_r")));
    // ground farther down than Reach Down is not found: the foot keeps its animated place (a ledge)
    FOOT_IK_DATA(Scene_Get(bot))->reach = 0.1f;
    Run(60);
    CHECK(FootIK_Foot(bot, 0, NULL, &grounded) && !grounded && Near(Off(bot, 0), 0, 0.01f) && Near(FootIK_Hips(bot), 0, 0.01f),
          "beyond Reach Down: no ground, nothing moves (%.3f)", Off(bot, 0));
    Script_End();

    // ---- a slope: the foot tilts to it, up to foot_max_slope ----
    Fresh();
    bot = Robot("Bot", (Vector3){ 0, 0, 0 });
    int ramp = Block((Vector3){ 0.26f, 0, 0 }, (Vector3){ 0.48f, 0.2f, 1 }, (Vector3){ 0, 0, 20 });
    Begin();
    Run(60);
    float tilt = Deg(BoneUp(bot, "foot_l"), AnimUp(bot, "foot_l"));
    CHECK(Near(tilt, 20, 1.5f), "the foot tilts to a 20 degree slope (%.2f)", tilt);
    CHECK(Off(bot, 0) > 0.02f, "and steps up onto it (%.3f)", Off(bot, 0));
    CHECK(Deg(BoneUp(bot, "foot_r"), AnimUp(bot, "foot_r")) < 1, "the other foot stays flat");
    Script_End();
    Scene_Get(ramp)->rot.z = 50;
    Scene_Get(ramp)->pos.y = 0.15f;
    Begin();
    Run(60);
    tilt = Deg(BoneUp(bot, "foot_l"), AnimUp(bot, "foot_l"));
    CHECK(Near(tilt, FOOT_IK_DATA(Scene_Get(bot))->maxSlope, 1.5f), "a steeper slope tilts it foot_max_slope (%.2f)", tilt);
    Script_End();
    FOOT_IK_DATA(Scene_Get(bot))->alignFeet = false;
    Begin();
    Run(60);
    CHECK(Deg(BoneUp(bot, "foot_l"), AnimUp(bot, "foot_l")) < 1, "Align To Slope off: no tilt");
    Script_End();

    // ---- a character in the air: off until it lands ----
    Fresh();
    bot = Robot("Jumper", (Vector3){ 0, 1, 0 });
    Obj_AddComp(Scene_Get(bot), COMP_CHARACTER);
    Begin();
    Character_Move(bot, (Vector3){ 0, -0.01f, 0 });
    Run(3);
    CHECK(!Character_Grounded(bot) && !Anim_HasFootIK(bot), "in the air: off");
    for (int i = 0; i < 120; i++) { Character_Move(bot, (Vector3){ 0, -0.05f, 0 }); Run(1); }
    CHECK(Character_Grounded(bot) && Anim_HasFootIK(bot), "landed: on (y %.2f)", Scene_WorldPos(bot).y);
    CHECK(Near(Off(bot, 0), 0, 0.02f) && Near(Off(bot, 1), 0, 0.02f), "its own capsule is not ground (%.3f %.3f)", Off(bot, 0), Off(bot, 1));
    Script_End();

    // ---- Lua: anim.foot, anim.hips_offset, the weight property ----
    Fresh();
    bot = Robot("Lua", (Vector3){ 0, 0, 0 });
    Block((Vector3){ 0.26f, 0.1f, 0 }, (Vector3){ 0.48f, 0.2f, 1 }, (Vector3){ 0 });
    SaveFileText(Data_Path("scripts/_footik_t.lua"), (char *)
        "function on_start(self) self.n = 0 end\n"
        "function on_update(self, dt)\n"
        "  self.n = self.n + 1\n"
        "  if self.n == 60 then\n"
        "    local o, g = anim.foot(self.node, 'left')\n"
        "    log(string.format('LEFT %.2f %s HIPS %.2f W %.1f', o, tostring(g), math.abs(anim.hips_offset(self.node)), self.node.foot_ik_weight))\n"
        "    self.node.foot_ik_weight = 0\n"
        "  end\n"
        "  if self.n == 120 then log('OFF ' .. string.format('%.2f', anim.foot(self.node, 'right'))) end\n"
        "  if self.n == 121 then log('BAD ' .. tostring(pcall(anim.foot, self.node, 'middle'))) end\n"
        "end\n");
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(bot), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_footik_t.lua");
    Begin();
    Run(125);
    CHECK(errors == 0, "the script runs without errors\n%s", logText);
    CHECK(strstr(logText, "LEFT 0.20 true HIPS 0.00 W 1.0") != NULL, "anim.foot, anim.hips_offset, foot_ik_weight\n%s", logText);
    CHECK(strstr(logText, "OFF 0.00") != NULL && !Anim_HasFootIK(bot), "weight 0: off\n%s", logText);
    CHECK(strstr(logText, "BAD false") != NULL, "a bad side is an error\n%s", logText);
    Script_End();
    remove(Data_Path("scripts/_footik_t.lua"));
    CHECK(!Anim_HasFootIK(bot), "nothing left after play");

    // ---- save and load ----
    FootIKData *wd = FOOT_IK_DATA(Scene_Get(bot));
    snprintf(wd->leftLeg, OBJ_NAME, "leg_l"); snprintf(wd->hips, OBJ_NAME, "hips");
    wd->weight = 0.5f; wd->stepHeight = 0.3f; wd->reach = 0.7f; wd->speed = 8; wd->alignFeet = false; wd->maxSlope = 22;
    FootIKData saved = *wd;
    CHECK(Scene_Save(Data_Path("_footik.scene")), "save");
    Scene_Clear();
    CHECK(Scene_Load(Data_Path("_footik.scene")), "load");
    int lb = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Lua") == 0) lb = i;
    const FootIKData *ld = lb >= 0 ? FOOT_IK_DATA(Scene_Get(lb)) : NULL;
    CHECK(ld && !strcmp(ld->leftLeg, saved.leftLeg) && !strcmp(ld->rightLeg, saved.rightLeg) && !strcmp(ld->hips, saved.hips) && ld->weight == saved.weight &&
          ld->stepHeight == saved.stepHeight && ld->reach == saved.reach && ld->speed == saved.speed && ld->alignFeet == saved.alignFeet && ld->maxSlope == saved.maxSlope, "FootIK saved");
    remove(Data_Path("_footik.scene"));

    // ---- its keys do not clash with a CharacterController's (both on one character) ----
    CharacterData *cd = (CharacterData *)Obj_AddComp(Scene_Get(lb), COMP_CHARACTER);
    cd->stepHeight = 0.25f; cd->maxSlope = 45;
    const PropDesc *pd;
    float *fsh = (float *)Obj_FindProp(Scene_Get(lb), "foot_step_height", &pd), *csh = (float *)Obj_FindProp(Scene_Get(lb), "step_height", &pd);
    float *fms = (float *)Obj_FindProp(Scene_Get(lb), "foot_max_slope", &pd), *cms = (float *)Obj_FindProp(Scene_Get(lb), "max_slope", &pd);
    CHECK(fsh && *fsh == 0.3f && csh && *csh == 0.25f, "foot_step_height and step_height reach their own components");
    CHECK(fms && *fms == 22 && cms && *cms == 45, "foot_max_slope and max_slope too");
    // A file from before the rename: step_height and max_slope in a FootIK section go to FootIK
    SaveFileText(Data_Path("_footik_old.scene"), (char *)
        "; scene file\n[scene format=2]\n\n[node id=0 class=\"Node\" parent=-1 order=1]\nname = \"Root\"\n\n"
        "[node id=1 class=\"Model\" parent=0 order=2]\nname = \"Old\"\n[component type=\"Model\"]\nmodel = \"models/robot.glb\"\n"
        "[component type=\"Animator\"]\nclip = \"idle\"\n"
        "[component type=\"CharacterController\"]\nstep_height = 0.2\nmax_slope = 40\n"
        "[component type=\"FootIK\"]\nstep_height = 0.8\nmax_slope = 12\n");
    CHECK(Scene_Load(Data_Path("_footik_old.scene")), "load a file with the old keys");
    int old = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Old") == 0) old = i;
    const FootIKData *od = old >= 0 ? FOOT_IK_DATA(Scene_Get(old)) : NULL;
    const CharacterData *oc = old >= 0 ? CHARACTER_DATA(Scene_Get(old)) : NULL;
    CHECK(od && od->stepHeight == 0.8f && od->maxSlope == 12, "the old FootIK keys load into FootIK (%.2f, %.0f)", od ? od->stepHeight : -1, od ? od->maxSlope : -1);
    CHECK(oc && oc->stepHeight == 0.2f && oc->maxSlope == 40, "and the CharacterController keeps its own");
    remove(Data_Path("_footik_old.scene"));
    Scene_Clear();
    return Test_Close("footik_test");
}
