// Animation test: skinned glTF import (skeleton, clips), the Animator (playback, looping, clips that
// end, crossfades, the skinned draw), BoneAttach, saving and loading, play sessions and the anim Lua table.
#include "test.h"

static char lastLog[512];
static int errors = 0;
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    snprintf(lastLog, sizeof(lastLog), "%s", t);
    if (level == LOG_ERROR) errors++;
}

static Vector3 BonePos(int id, const char *bone)
{
    Matrix w;
    if (!Anim_BoneWorld(id, Anim_BoneIndex(Anim_Model(id), bone), &w)) return (Vector3){ -999, -999, -999 };
    return (Vector3){ w.m12, w.m13, w.m14 };
}

static bool Near(float a, float b, float eps) { return fabsf(a - b) <= eps; }

// One frame of the scene drawn into the hidden window (runs the draw hooks, so the skinning)
static void DrawFrame(void)
{
    Env env = Play_SkyEnv(12);
    Camera3D cam = { { 3, 2, 3 }, { 0, 1, 0 }, { 0, 1, 0 }, 60, CAMERA_PERSPECTIVE };
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, 320, 240 }, &env, (Vector3){ 0 });
    EndDrawing();
}

int main(void)
{
    Test_Open("anim_test");
    Play_Init();
    Script_SetLogFunc(LogCb);

    // Import
    const ModelRes *r = Res_Model("models/robot.glb");
    CHECK(r->ok && r->skin, "robot.glb loads with a skeleton");
    if (!r->skin) return Test_Close("anim_test");
    CHECK(r->skin->boneCount == 11, "11 bones (%d)", r->skin->boneCount);
    CHECK(r->skin->clipCount == 3, "3 clips (%d)", r->skin->clipCount);
    CHECK(Anim_ClipIndex(r, "walk") == 1 && Anim_ClipIndex(r, "nope") == -1, "clips by name");
    CHECK(Near(r->skin->clips[Anim_ClipIndex(r, "idle")].duration, 2.0f, 0.02f), "idle lasts 2 s (%.3f)", r->skin->clips[0].duration);
    CHECK(Near(r->skin->clips[Anim_ClipIndex(r, "wave")].duration, 1.6f, 0.02f), "wave lasts 1.6 s");
    int head = Anim_BoneIndex(r, "head");
    CHECK(head >= 0 && r->skin->bones[head].parent == Anim_BoneIndex(r, "spine"), "bone hierarchy");
    CHECK(r->skin->bones[Anim_BoneIndex(r, "hips")].parent == -1, "hips is the root bone");
    CHECK(fabsf(r->bounds.min.y) < 0.01f && Near(r->bounds.max.y, 1.97f, 0.02f), "rest pose bounds (%.2f..%.2f)", r->bounds.min.y, r->bounds.max.y);
    CHECK(!Res_Model("models/crate.glb")->skin, "static models have no skin");

    // An Animator on a Model node
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int bot = Scene_Create(CLS_MODEL, root);
    Object *o = Scene_Get(bot);
    snprintf(MODEL_DATA(o)->path, OBJ_NAME, "models/robot.glb");
    MODEL_DATA(o)->snap = false;
    o->pos = (Vector3){ 10, 0, 5 };
    Scene_Sync();
    int staticVerts = Scene_VertexCount();
    CHECK(staticVerts >= r->mesh.count, "without an Animator the model is batched (%d vertices)", staticVerts);
    CHECK(Anim_Model(bot) == r, "Anim_Model");
    Vector3 hips = BonePos(bot, "hips");
    CHECK(Near(hips.x, 10, 0.01f) && Near(hips.y, 0.95f, 0.01f) && Near(hips.z, 5, 0.01f), "rest pose bone in world space (%.2f %.2f %.2f)", hips.x, hips.y, hips.z);
    AnimatorData *ad = (AnimatorData *)Obj_AddComp(o, COMP_ANIMATOR);
    CHECK(ad && ad->speed == 1 && ad->loop && ad->autoplay, "Animator defaults");
    snprintf(ad->clip, OBJ_NAME, "walk");
    Scene_Sync();
    CHECK(Scene_VertexCount() == staticVerts - r->mesh.count, "with an Animator the model is not batched (%d)", Scene_VertexCount());
    CHECK(Anim_Clip(bot) == Anim_ClipIndex(r, "walk") && !Anim_IsPlaying(bot), "outside a session: the Animator's clip, not playing");
    // walk at t = 0: the left leg is forward (+Z), the right one back
    Vector3 shinL = BonePos(bot, "shin_l"), shinR = BonePos(bot, "shin_r");
    CHECK(shinL.z > 5.12f && shinR.z < 4.88f, "walk pose at 0 s (left knee z %.2f, right %.2f)", shinL.z, shinR.z);
    Anim_Update(0.5f);
    CHECK(Anim_Time(bot) == 0, "nothing plays outside a session until asked");

    // Playback
    CHECK(Anim_Play(bot, "walk", 0, true) && Anim_IsPlaying(bot), "play");
    Anim_Update(0.25f);
    CHECK(Near(Anim_Time(bot), 0.25f, 1e-4f), "time advances (%.3f)", Anim_Time(bot));
    shinL = BonePos(bot, "shin_l");
    CHECK(Near(shinL.z, 5, 0.02f), "legs together at 0.25 s (%.3f)", shinL.z);
    Anim_Update(1.0f);
    CHECK(Near(Anim_Time(bot), 0.25f, 1e-3f), "looping wraps (%.3f)", Anim_Time(bot));
    CHECK(Anim_Play(bot, "walk", 0, true) && Near(Anim_Time(bot), 0.25f, 1e-3f), "playing the clip that plays keeps its time");
    ad->speed = 2;
    Anim_Update(0.1f);
    CHECK(Near(Anim_Time(bot), 0.45f, 1e-3f), "speed from the Animator (%.3f)", Anim_Time(bot));
    ad->speed = 1;
    Anim_SetPaused(bot, true);
    Anim_Update(0.3f);
    CHECK(!Anim_IsPlaying(bot) && Near(Anim_Time(bot), 0.45f, 1e-3f), "pause");
    Anim_SetPaused(bot, false);
    CHECK(Anim_IsPlaying(bot), "resume");
    CHECK(!Anim_Play(bot, "nope", 0, true) && Anim_Clip(bot) == 1, "an unknown clip changes nothing");
    // A clip that does not loop stops at its end
    CHECK(Anim_Play(bot, "wave", 0, false), "play wave");
    Anim_Update(1.0f);
    float handUp = BonePos(bot, "forearm_r").y;
    CHECK(handUp > 1.6f, "the arm is raised while waving (forearm at %.2f m)", handUp);
    Anim_Update(1.0f);
    CHECK(!Anim_IsPlaying(bot) && Near(Anim_Time(bot), 1.6f, 1e-3f), "a clip that does not loop ends (%.3f)", Anim_Time(bot));
    Anim_Stop(bot);
    CHECK(Anim_Time(bot) == 0 && !Anim_IsPlaying(bot), "stop rewinds");
    // Crossfade: half way through, the hips are between idle (0.95) and walk at 0.25 s (0.99)
    Anim_Play(bot, "idle", 0, true);
    Anim_Play(bot, "walk", 0.5f, true);
    Anim_Update(0.25f);
    float hy = BonePos(bot, "hips").y;
    CHECK(hy > 0.951f && hy < 0.985f, "crossfade blends the poses (hips at %.3f)", hy);
    Anim_Update(0.5f);
    CHECK(Near(BonePos(bot, "hips").y, 0.99f, 0.005f) && Anim_Clip(bot) == 1, "after the fade only walk shows (walk at 0.75 s)");
    Anim_SetTime(bot, 0.25f);
    CHECK(Near(BonePos(bot, "hips").y, 0.99f, 0.005f), "set_time (hips at %.3f)", BonePos(bot, "hips").y);
    DrawFrame();        // skins the mesh (must not crash; draws nothing in a hidden window)
    CHECK(Anim_InstanceCount() == 1, "one playback state (%d)", Anim_InstanceCount());

    // BoneAttach: a box in the right hand follows the arm
    int box = Scene_Create(CLS_SHAPE, bot);
    BoneAttachData *ba = (BoneAttachData *)Obj_AddComp(Scene_Get(box), COMP_BONE_ATTACH);
    snprintf(ba->bone, OBJ_NAME, "forearm_r");
    Scene_Get(box)->pos = (Vector3){ 0, -0.3f, 0 };
    Anim_Play(bot, "wave", 0, false);
    Anim_SetTime(bot, 1.0f);
    Scene_Sync();
    Matrix fw;
    Anim_BoneWorld(bot, Anim_BoneIndex(r, "forearm_r"), &fw);
    Vector3 hand = Vector3Transform((Vector3){ 0, -0.3f, 0 }, fw), bp = Scene_WorldPos(box);
    CHECK(Vector3Distance(hand, bp) < 0.01f && bp.y > 1.8f, "the attached node follows the bone (%.2f %.2f %.2f)", bp.x, bp.y, bp.z);
    char choices[16][OBJ_NAME];
    int nc = Comp_Info(COMP_BONE_ATTACH)->choices(Scene_Get(box), ba, "bone", choices, 16);
    CHECK(nc == 11 && strcmp(choices[0], "hips") == 0, "bone choices from the parent's model (%d)", nc);
    nc = Comp_Info(COMP_ANIMATOR)->choices(o, ad, "clip", choices, 16);
    CHECK(nc == 3 && strcmp(choices[2], "wave") == 0, "clip choices (%d)", nc);
    snprintf(ba->bone, OBJ_NAME, "nope");
    Scene_Sync();
    bp = Scene_WorldPos(box);
    CHECK(Near(bp.x, 10, 0.01f) && Near(bp.y, -0.3f, 0.01f), "an unknown bone: a plain child (%.2f %.2f)", bp.x, bp.y);
    snprintf(ba->bone, OBJ_NAME, "head");

    // Save and load
    snprintf(o->name, OBJ_NAME, "Robot");
    snprintf(Scene_Get(box)->name, OBJ_NAME, "Hat");
    ad->fade = 0.4f; ad->autoplay = true;
    CHECK(Scene_Save(Data_Path("_anim.scene")), "save");
    CHECK(Scene_Load(Data_Path("_anim.scene")), "load");
    Scene_Sync();
    int bot2 = -1, box2 = -1;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *q = Scene_Get(i);
        if (q && strcmp(q->name, "Robot") == 0) bot2 = i;
        if (q && strcmp(q->name, "Hat") == 0) box2 = i;
    }
    const AnimatorData *ad2 = bot2 >= 0 ? ANIMATOR_DATA(Scene_Get(bot2)) : NULL;
    CHECK(ad2 && strcmp(ad2->clip, "walk") == 0 && Near(ad2->fade, 0.4f, 1e-5f), "the Animator is saved");
    const BoneAttachData *ba2 = box2 >= 0 ? BONE_ATTACH_DATA(Scene_Get(box2)) : NULL;
    CHECK(ba2 && strcmp(ba2->bone, "head") == 0, "BoneAttach is saved");
    CHECK(box2 >= 0 && Near(Scene_WorldPos(box2).y, BonePos(bot2, "head").y - 0.3f, 0.01f), "the loaded node follows the head (%.2f)", box2 >= 0 ? Scene_WorldPos(box2).y : 0);
    CHECK(Anim_Clip(bot2) == 1 && Anim_Time(bot2) == 0 && !Anim_IsPlaying(bot2), "a loaded scene starts with fresh playback state");

    // Play session: autoplay and the anim table
    SaveFileText(Data_Path("scripts/_anim.lua"), (char *)
        "function on_start(self)\n"
        "  local n = self.node\n"
        "  assert(anim.is_playing(n), 'autoplay')\n"
        "  assert(anim.clip(n) == 'walk', 'clip ' .. tostring(anim.clip(n)))\n"
        "  assert(#anim.clips(n) == 3 and #anim.bones(n) == 11, 'lists')\n"
        "  assert(math.abs(anim.length(n, 'wave') - 1.6) < 0.02, 'length')\n"
        "  assert(anim.length(n, 'nope') == nil, 'length of an unknown clip')\n"
        "  assert(anim.bone_position(n, 'head').y > 1.4, 'bone position')\n"
        "  assert(anim.bone_position(n, 'nope') == nil, 'unknown bone')\n"
        "  assert(not anim.play(n, 'nope'), 'unknown clip')\n"
        "  assert(n.clip == 'walk' and n.anim_speed == 1, 'properties')\n"
        "  assert(anim.play(n, 'wave', 0, false), 'play')\n"
        "  self.ended = nil\n"
        "end\n"
        "function on_animation_end(self, clip)\n"
        "  self.ended = clip\n"
        "  log('ended ' .. clip)\n"
        "  anim.play(self.node, 'idle')\n"
        "end\n"
        "function on_update(self, dt) end\n");
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(bot2), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "scripts/_anim.lua");
    Scene_Sync();
    Script_Begin();
    CHECK(Anim_SessionRunning(), "Script_Begin starts the animation session");
    lastLog[0] = 0;
    for (int f = 0; f < 120; f++) { Script_Update(1.0f/60, false); Scene_Sync(); }     // 2 s: wave ends
    CHECK(errors == 0, "no script errors (%s)", lastLog);
    CHECK(strstr(lastLog, "ended wave") != NULL, "on_animation_end runs (last log: %s)", lastLog);
    CHECK(Anim_Clip(bot2) == 0 && Anim_IsPlaying(bot2), "the hook started idle");
    Script_End();
    CHECK(!Anim_SessionRunning() && !Anim_IsPlaying(bot2) && Anim_Time(bot2) == 0, "Script_End resets playback");

    // Removing the Animator frees the state and the model is batched again
    Obj_RemoveComp(Scene_Get(bot2), COMP_ANIMATOR);
    Anim_Update(0);
    Scene_Sync();
    CHECK(Anim_InstanceCount() == 0, "no states left (%d)", Anim_InstanceCount());
    CHECK(Scene_VertexCount() >= r->mesh.count, "the model is batched again (%d)", Scene_VertexCount());

    // Outside a session, changing the Animator's clip shows that clip (the editor's inspector)
    Obj_AddComp(Scene_Get(bot2), COMP_ANIMATOR);
    CHECK(Anim_Clip(bot2) == 0, "starts with the first clip");
    snprintf(ANIMATOR_DATA(Scene_Get(bot2))->clip, OBJ_NAME, "wave");
    CHECK(Anim_Clip(bot2) == 2 && Anim_Time(bot2) == 0, "a new clip property shows at once (%d)", Anim_Clip(bot2));

    // The sample robot prefab: walks with scripts/robot.lua, its hat on the head bone
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    int rob = Prefab_Instantiate("prefabs/robot.prefab", root);
    CHECK(rob >= 0 && ANIMATOR_DATA(Scene_Get(rob)), "robot.prefab has an Animator");
    Scene_Sync();
    Vector3 start = Scene_WorldPos(rob);
    errors = 0;
    Script_Begin();
    for (int f = 0; f < 60; f++) { Script_Update(1.0f/60, false); Scene_Sync(); }
    CHECK(errors == 0, "robot.lua runs without errors (%s)", lastLog);
    CHECK(Anim_Clip(rob) == Anim_ClipIndex(r, "walk") || Anim_Clip(rob) == Anim_ClipIndex(r, "wave"), "the robot walks or waves");
    int hat = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "Hat") == 0) hat = i;
    CHECK(hat >= 0 && Scene_WorldPos(hat).y > Scene_WorldPos(rob).y + 1.8f, "the hat sits on the head");
    if (Anim_Clip(rob) == Anim_ClipIndex(r, "walk"))
        CHECK(Vector3Distance(start, Scene_WorldPos(rob)) > 1, "the robot moved (%.2f m)", Vector3Distance(start, Scene_WorldPos(rob)));
    Script_End();
    remove(Data_Path("_anim.scene"));
    return Test_Close("anim_test");
}
