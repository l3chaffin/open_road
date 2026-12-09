// Combat test: the sample game's weapons and hostile robot (scripts/weapons.lua, bad_robot.lua,
// player.lua; prefabs/player.prefab, bad_robot.prefab) with fake input actions - the inventory,
// switching, shooting through the crosshair, ammo and reloading, a robot that chases, flinches,
// dies with its death clip and goes limp as a ragdoll, a robot's attack hurting the player, and the
// player going down and getting up again.
#include "test.h"
#include "lua.h"
#include "lauxlib.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int FindUnder(int root, const char *name)
{
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0 && Scene_IsAncestor(root, i)) return i;
    return -1;
}
static void *Prop(int id, const char *key) { const PropDesc *p; return Scene_Get(id) ? Obj_FindProp(Scene_Get(id), key, &p) : NULL; }
static float F(int id, const char *key) { float *f = (float *)Prop(id, key); return f ? *f : -999; }
static int I(int id, const char *key) { int *v = (int *)Prop(id, key); return v ? *v : -999; }
static bool B(int id, const char *key) { bool *b = (bool *)Prop(id, key); return b && *b; }

// Fake input actions for the test copies of the scripts (input2.*)
static char down[64], pressed[64];
static bool IsDown(lua_State *L, int i) { return strstr(down, TextFormat(",%s,", luaL_checkstring(L, i))) != NULL; }
static int FakeDown(lua_State *L) { lua_pushboolean(L, IsDown(L, 1)); return 1; }
static int FakeAxis(lua_State *L) { lua_pushnumber(L, (IsDown(L, 2) ? 1 : 0) - (IsDown(L, 1) ? 1 : 0)); return 1; }
static int FakePressed(lua_State *L) { lua_pushboolean(L, strstr(pressed, TextFormat(",%s,", luaL_checkstring(L, 1))) != NULL); return 1; }

static void CopyScript(const char *from, const char *to)
{
    char *t = LoadFileText(Data_Path(from));
    char *r = TextReplaceAlloc(t, "input.", "input2.");
    SaveFileText(Data_Path(to), r);
    MemFree(r);
    UnloadFileText(t);
}

static PlaySession s;
static int player = -1;
static Vector3 aimAt;
static bool aiming;

// The camera turned each frame (as the mouse would) so the crosshair, on the line through the
// orbit centre (over the shoulder while aiming), points at aimAt
static void Aim(void)
{
    if (!aiming) return;
    Vector3 d = Vector3Subtract(aimAt, s.camTarget);
    s.camYaw = atan2f(d.x, d.z);
    s.camPitch = -atan2f(d.y, sqrtf(d.x*d.x + d.z*d.z));
}
static void Run(float secs)
{
    for (int f = 0; f < (int)(secs*60 + 0.5f); f++) { Aim(); Play_Update(&s, 1.0f/60, true); pressed[0] = 0; }
}
static void Press(const char *action) { snprintf(pressed, sizeof(pressed), ",%s,", action); Run(1.0f/60); }

int main(void)
{
    Test_Open("combat_test");
    Play_Init();
    Script_SetLogFunc(LogCb);
    Script_AddFunction("input2", "action", FakeDown);
    Script_AddFunction("input2", "axis", FakeAxis);
    Script_AddFunction("input2", "action_pressed", FakePressed);
    CopyScript("scripts/player.lua", "scripts/_player_c.lua");
    CopyScript("scripts/weapons.lua", "scripts/_weapons_c.lua");

    // A flat, empty world: the player at the origin facing +Z, a hostile robot 12 m ahead facing them
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
    player = Prefab_Instantiate("prefabs/player.prefab", Scene_Root());
    int robot = Prefab_Instantiate("prefabs/bad_robot.prefab", Scene_Root());
    CHECK(player >= 0 && robot >= 0, "the prefabs load");
    if (testFails) return Test_Close("combat_test");
    Scene_Get(robot)->pos = (Vector3){ 0, 0, 12 };
    Scene_Get(robot)->rot.y = 180;
    int weapons = FindUnder(player, "Weapons"), pistol = FindUnder(player, "Pistol"), shotgun = FindUnder(player, "Shotgun");
    CHECK(weapons >= 0 && pistol >= 0 && shotgun >= 0, "the player has the Weapons node and both gun models");
    snprintf(SCRIPT_DATA(Scene_Get(player))->path, OBJ_NAME, "scripts/_player_c.lua");
    snprintf(SCRIPT_DATA(Scene_Get(weapons))->path, OBJ_NAME, "scripts/_weapons_c.lua");
    int parts[32];
    CHECK(Ragdoll_Parts(robot, parts, 32) == 13, "the robot's ragdoll has 13 parts");
    Scene_Sync();
    const PropDesc *pd;
    CHECK(Obj_FindProp(Scene_Get(robot), "max_health", &pd) && !(pd->flags & PROP_RUNTIME), "max_health is a parameter");
    CHECK(Obj_FindProp(Scene_Get(robot), "pending_damage", &pd) && (pd->flags & PROP_RUNTIME), "pending_damage is a runtime parameter");

    Play_Begin(&s);
    s.timePaused = true;
    Run(0.5f);
    CHECK(errors == 0, "the scripts start without errors");
    CHECK(I(weapons, "current") == 1, "the pistol is in hand (slot %d)", I(weapons, "current"));
    CHECK(Scene_Get(pistol)->visible && !Scene_Get(shotgun)->visible, "only the pistol shows");
    CHECK(F(player, "health") == 100 && F(robot, "health") == 100, "full health");

    // ---- the robot sees the player and comes for them ----
    float d0 = Vector3Distance(Scene_WorldPos(player), Scene_WorldPos(robot));
    Run(1.0f);
    float d1 = Vector3Distance(Scene_WorldPos(player), Scene_WorldPos(robot));
    const ModelRes *rm = Anim_Model(robot);
    CHECK(d1 < d0 - 1.5f, "the robot walks at the player (%.2f -> %.2f m)", d0, d1);
    CHECK(rm && Anim_Clip(robot) == Anim_ClipIndex(rm, "walk"), "with its walk clip");

    // ---- aiming and shooting it ----
    aiming = true;
    aimAt = Vector3Add(Scene_WorldPos(robot), (Vector3){ 0, 1.25f, 0 });
    down[0] = 0; snprintf(down, sizeof(down), ",aim,");
    Run(0.3f);
    CHECK(B(weapons, "aiming") && B(weapons, "raise"), "aiming raises the gun");
    CHECK(Vector3Length(s.followOffset) > 0.5f, "the camera moves over the shoulder");
    float yawErr = fabsf(Wrap(Scene_Get(player)->rot.y - s.camYaw*RAD2DEG, -180, 180));
    CHECK(yawErr < 10, "the player turns to the aim (%.1f degrees off)", yawErr);
    aimAt = Vector3Add(Scene_WorldPos(robot), (Vector3){ 0, 1.25f, 0 });
    Press("fire");
    Run(0.05f);
    CHECK(F(robot, "health") == 75, "a pistol shot takes 25 (health %.0f)", F(robot, "health"));
    CHECK(Anim_Clip(robot) == Anim_ClipIndex(rm, "hit"), "the robot flinches");
    Run(0.3f);
    for (int k = 0; k < 3; k++) { aimAt = Vector3Add(Scene_WorldPos(robot), (Vector3){ 0, 1.25f, 0 }); Press("fire"); Run(0.3f); }
    printf("robot health after four shots: %.0f\n", F(robot, "health"));
    CHECK(B(robot, "dead"), "four pistol shots destroy it");
    CHECK(Anim_Clip(robot) == Anim_ClipIndex(rm, "death") || Ragdoll_IsLimp(robot), "it plays its death clip");
    CHECK(!Ragdoll_IsLimp(robot) || Anim_Clip(robot) == Anim_ClipIndex(rm, "death"), "before going limp");
    aiming = false; down[0] = 0;
    int pelvis = Ragdoll_PartFor(robot, "hips");
    Run(1.2f);
    CHECK(Ragdoll_IsLimp(robot), "the death clip ends in a ragdoll");
    CHECK(Physics_BodyType(pelvis) == BODY_DYNAMIC, "its parts are dynamic");
    Run(2.0f);
    CHECK(Scene_WorldPos(pelvis).y < 0.5f && Scene_WorldPos(pelvis).y > -0.1f, "and it lies on the ground (pelvis at %.2f m)", Scene_WorldPos(pelvis).y);
    CHECK(errors == 0, "no script errors while fighting");

    // ---- ammo, reloading and switching ----
    // (the pistol fired 4 of its 12)
    Press("reload");
    Run(1.3f);
    Press("weapon_2");
    Run(0.3f);
    CHECK(I(weapons, "current") == 2, "weapon_2 picks the shotgun");
    CHECK(!Scene_Get(pistol)->visible && Scene_Get(shotgun)->visible, "only the shotgun shows");
    CHECK(B(weapons, "two_handed"), "the shotgun is held with both hands");
    Press("next_weapon");
    Run(0.3f);
    CHECK(I(weapons, "current") == 1, "next_weapon cycles back to the pistol");
    // The shotgun knocks a limp body about: its pellets push the parts (from 3 m, so most hit)
    Press("weapon_2");
    Vector3 body = Scene_WorldPos(pelvis), from = Scene_WorldPos(player);
    Vector3 back = Vector3Normalize((Vector3){ from.x - body.x, 0, from.z - body.z });
    Scene_SetWorldPos(player, (Vector3){ body.x + back.x*3, 0, body.z + back.z*3 });
    Run(0.4f);
    aiming = true;
    aimAt = Scene_WorldPos(pelvis);
    Run(0.1f);
    Vector3 lie0 = Scene_WorldPos(pelvis);
    Press("fire");
    Run(0.3f);
    float moved = Vector3Distance(lie0, Scene_WorldPos(pelvis));
    printf("shotgun at %.1f m moved the pelvis %.2f m\n", Vector3Distance(Scene_WorldPos(player), lie0), moved);
    CHECK(moved > 0.05f, "a shotgun blast pushes the ragdoll (%.2f m)", moved);
    aiming = false;

    // ---- a robot's attack hurts the player ----
    int robot2 = Prefab_Instantiate("prefabs/bad_robot.prefab", Scene_Root());
    Vector3 pp = Scene_WorldPos(player);
    Scene_Get(robot2)->pos = (Vector3){ pp.x + 1.3f, 0, pp.z };
    Scene_Get(robot2)->rot.y = -90;
    Scene_Sync();
    float h0 = F(player, "health");
    float lowest = h0;
    for (int f = 0; f < 150; f++) { Run(1.0f/60); lowest = fminf(lowest, F(player, "health")); }
    CHECK(lowest < h0, "the robot's smash hurts the player (%.0f -> %.0f)", h0, lowest);
    CHECK(errors == 0, "no script errors in its attack");

    // ---- the player goes down and gets up again ----
    Scene_Get(robot2)->pos = (Vector3){ 400, 0, 400 };      // far out of sight
    Scene_Sync();
    *(float *)Prop(player, "pending_damage") = 1000;
    Run(0.2f);
    CHECK(F(player, "health") == 0, "1000 damage takes the player down");
    CHECK(!B(weapons, "raise") && !B(weapons, "aiming"), "the guns are put away");
    Run(4.5f);
    CHECK(F(player, "health") == 100, "the player gets up with full health (%.0f)", F(player, "health"));
    CHECK(Vector2Length((Vector2){ Scene_WorldPos(player).x, Scene_WorldPos(player).z }) < 0.5f, "back at the start");

    Script_End();
    CHECK(errors == 0, "no script errors (%d)", errors);
    remove(Data_Path("scripts/_player_c.lua"));
    remove(Data_Path("scripts/_weapons_c.lua"));
    return Test_Close("combat_test");
}
