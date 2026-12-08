// Sequences: the data (tracks, keys in order), the .seq text format, sampling (eases, smooth paths,
// relative transforms, properties, visibility), and plays in a session from C and Lua: role
// bindings, animation / camera / event keys, the camera put back, finish and event callbacks,
// actor hooks, skipping (final pose, events marked skipped), seeking, wait(handle), and Lua
// sequences (seq.run) whose skip cancels their tasks and skips the timelines they started.
#include "test.h"
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

#define DT (1.0f/60)

static int errors = 0;
static void LogCb(int level, const char *t) { if (level == LOG_ERROR) { errors++; printf("  [ERR] %s\n", t); } }
static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }
static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static void Step(int frames) { for (int i = 0; i < frames; i++) { Script_Update(DT, false); Scene_Sync(); } }

static int events = 0, skippedEvents = 0, finishes = 0, skippedFinishes = 0;
static char lastEvent[OBJ_NAME], lastArg[OBJ_NAME];
static void Listener(int h, const char *name, const char *arg, bool skipped)
{
    (void)h;
    if (name) { events++; if (skipped) skippedEvents++; snprintf(lastEvent, sizeof(lastEvent), "%s", name); snprintf(lastArg, sizeof(lastArg), "%s", arg); }
    else { finishes++; if (skipped) skippedFinishes++; }
}

static double Global(const char *name)
{
    lua_State *L = Script_State();
    lua_getglobal(L, name);
    double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : (lua_isboolean(L, -1) ? lua_toboolean(L, -1) : NAN);
    lua_pop(L, 1);
    return v;
}
static const char *GlobalStr(const char *name)
{
    static char buf[128];
    lua_State *L = Script_State();
    lua_getglobal(L, name);
    snprintf(buf, sizeof(buf), "%s", lua_isstring(L, -1) ? lua_tostring(L, -1) : "(nil)");
    lua_pop(L, 1);
    return buf;
}
static bool Lua(const char *code)
{
    lua_State *L = Script_State();
    if (luaL_dostring(L, code) == LUA_OK) return true;
    printf("  lua: %s\n", lua_tostring(L, -1));
    lua_pop(L, 1);
    return false;
}

static int Node(int parent, int cls, const char *name)
{
    int id = Scene_Create(cls, parent);
    snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", name);
    return id;
}

static const char *seqText =
    "open-road sequence 1\n"
    "length 2\n"
    "# the hero walks 4 m along x, turning, while the shot camera looks on\n"
    "track transform role=\"Hero\"\n"
    "key 0 pos=0,0,0 rot=0,0,0 scale=1,1,1 ease=linear\n"
    "key 1 pos=4,0,0 rot=0,90,0 scale=1,1,1 ease=linear\n"
    "track camera\n"
    "key 0.5 camera=\"Shot\" blend=0 ease=in_out\n"
    "track event role=\"Hero\"\n"
    "key 0.25 name=\"first\" arg=\"a b\"\n"
    "key 1.5 name=\"second\"\n"
    "track visible role=\"Prop\"\n"
    "key 0 shown=0\n"
    "key 1.2 shown=1\n"
    "track property role=\"Lamp\" prop=\"intensity\"\n"
    "key 0 value=0,0,0,0 ease=linear\n"
    "key 2 value=10,0,0,0 ease=linear\n"
    "track animation role=\"Bot\"\n"
    "key 0.1 clip=\"walk\" fade=0 loop=1\n"
    "key 1.0 clip=\"wave\" fade=0.1 loop=0\n";

int main(void)
{
    Test_Open("sequence_test");
    Script_SetLogFunc(LogCb);
    MakeDirectory(Data_Path("scripts"));
    MakeDirectory(Data_Path("sequences"));

    // ---- Data: keys stay in time order, a key at the same time replaces the old one
    Sequence *s = Seq_New();
    CHECK(s && s->length == 5 && s->trackCount == 0, "new sequence");
    int ti = Seq_AddTrack(s, SEQ_TRANSFORM, "Hero");
    SeqTrack *t = &s->tracks[ti];
    SeqKey k = Seq_DefaultKey(SEQ_TRANSFORM, 2);
    k.pos = (Vector3){ 2, 0, 0 };
    Seq_AddKey(t, &k);
    k.time = 0; k.pos = (Vector3){ 0, 0, 0 };
    Seq_AddKey(t, &k);
    k.time = 1; k.pos = (Vector3){ 1, 5, 0 };
    CHECK(Seq_AddKey(t, &k) == 1 && t->keyCount == 3, "inserted in the middle");
    k.pos.y = 0;
    Seq_AddKey(t, &k);
    CHECK(t->keyCount == 3 && t->keys[1].pos.y == 0, "same time replaces");
    CHECK(Seq_KeyBefore(t, -1) == -1 && Seq_KeyBefore(t, 0) == 0 && Seq_KeyBefore(t, 1.5f) == 1 && Seq_KeyBefore(t, 9) == 2, "key before");
    t->keys[0].time = 1.5f;
    int moved = Seq_ResortKey(t, 0);
    CHECK(moved == 1 && t->keys[0].time == 1 && t->keys[1].time == 1.5f && t->keys[2].time == 2, "resort after a time change (now %d)", moved);
    t->keys[1].time = 0;
    Seq_ResortKey(t, 1);
    CHECK(Seq_LastKeyTime(s) == 2, "last key time");

    // ---- Sampling: linear, eased, before the first key, held after the last, smooth paths
    Vector3 p, r, sc;
    CHECK(Seq_SampleTransform(t, 0.5f, &p, &r, &sc) && Near(p.x, 0.5, 1e-5), "linear halfway %.3f", p.x);
    CHECK(Seq_SampleTransform(t, 5, &p, &r, &sc) && Near(p.x, 2, 1e-5), "held after the last key");
    t->keys[0].ease = SEQ_EASE_IN;
    Seq_SampleTransform(t, 0.5f, &p, &r, &sc);
    CHECK(Near(p.x, 0.125, 1e-5), "ease in: %.4f", p.x);
    t->keys[0].ease = SEQ_EASE_STEP;
    Seq_SampleTransform(t, 0.99f, &p, &r, &sc);
    CHECK(Near(p.x, 0, 1e-5), "step holds until the next key");
    t->keys[0].ease = SEQ_EASE_LINEAR;
    t->keys[1].pos.z = 3;           // a bend at the middle key
    t->smooth = true;
    Seq_SampleTransform(t, 1, &p, &r, &sc);
    CHECK(Near(p.x, 1, 1e-4) && Near(p.z, 3, 1e-4), "a smooth path passes through its keys");
    Seq_SampleTransform(t, 0.5f, &p, &r, &sc);
    Vector3 lin = { 0.5f, 0, 1.5f };
    CHECK(fabsf(p.z - lin.z) > 0.05f, "a smooth path bends (z %.3f vs straight %.3f)", p.z, lin.z);
    CHECK(Near(Seq_Ease(SEQ_EASE_IN_OUT, 0.5f), 0.5, 1e-6) && Seq_Ease(SEQ_EASE_OUT, 0.5f) > 0.5f, "eases");
    SeqTrack empty = { .type = SEQ_TRANSFORM };
    CHECK(!Seq_SampleTransform(&empty, 1, &p, &r, &sc), "no keys: nothing to apply");
    Seq_SampleTransform(t, -0.5f, &p, &r, &sc);
    t->keys[1].time = 0.5f;
    CHECK(!Seq_SampleTransform(t, -0.1f, &p, &r, &sc) || t->keys[0].time <= -0.1f, "before the first key: nothing");

    // ---- Text: round trip, quoting, errors
    Seq_RemoveTrack(s, 0);
    ti = Seq_AddTrack(s, SEQ_EVENT, "Big \"Boss\" Room");
    k = Seq_DefaultKey(SEQ_EVENT, 1.25f);
    snprintf(k.text, OBJ_NAME, "say");
    snprintf(k.arg, OBJ_NAME, "hello there \"you\"");
    Seq_AddKey(&s->tracks[ti], &k);
    int pi = Seq_AddTrack(s, SEQ_PROPERTY, "Lamp");
    snprintf(s->tracks[pi].prop, OBJ_NAME, "color");
    k = Seq_DefaultKey(SEQ_PROPERTY, 0.5f);
    k.value[0] = 255; k.value[3] = 128; k.ease = SEQ_EASE_OUT;
    Seq_AddKey(&s->tracks[pi], &k);
    s->tracks[pi].muted = true;
    s->length = 7.5f;
    char *text = Seq_ToText(s);
    char err[200];
    Sequence *back = Seq_Parse(text, err, sizeof(err));
    CHECK(back != NULL, "parse what was written: %s", err);
    if (back)
    {
        CHECK(back->length == 7.5f && back->trackCount == 2, "length and tracks");
        CHECK(strcmp(back->tracks[0].role, "Big \"Boss\" Room") == 0, "quoted role: %s", back->tracks[0].role);
        CHECK(strcmp(back->tracks[0].keys[0].arg, "hello there \"you\"") == 0 && back->tracks[0].keys[0].time == 1.25f, "quoted argument: %s", back->tracks[0].keys[0].arg);
        CHECK(strcmp(back->tracks[1].prop, "color") == 0 && back->tracks[1].muted && back->tracks[1].keys[0].value[3] == 128 && back->tracks[1].keys[0].ease == SEQ_EASE_OUT, "property track");
        char *again = Seq_ToText(back);
        CHECK(strcmp(text, again) == 0, "written the same twice");
        MemFree(again);
        Seq_Free(back);
    }
    MemFree(text);
    CHECK(!Seq_Parse("hello\n", err, sizeof(err)) && strstr(err, "not a sequence"), "not a sequence: %s", err);
    CHECK(!Seq_Parse("open-road sequence 1\ntrack wobble\n", err, sizeof(err)) && strstr(err, "line 2"), "bad track: %s", err);
    CHECK(!Seq_Parse("open-road sequence 1\nkey 1\n", err, sizeof(err)) && strstr(err, "before any track"), "key before a track: %s", err);
    Sequence *c = Seq_Clone(s);
    CHECK(c && c->tracks[0].keys != s->tracks[0].keys && c->tracks[0].keyCount == 1, "clone copies keys");
    Seq_Free(c);
    Seq_MoveTrack(s, 1, 0);
    CHECK(s->tracks[0].type == SEQ_PROPERTY && s->tracks[1].type == SEQ_EVENT, "move track");
    Seq_Free(s);

    // ---- A scene with actors
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int hero = Node(root, CLS_NODE3D, "Hero");
    int prop = Node(root, CLS_NODE3D, "Prop");
    int lamp = Node(root, CLS_LIGHT, "Lamp");
    int shot = Node(root, CLS_CAMERA, "Shot");
    int other = Node(root, CLS_NODE3D, "Stunt");
    int bot = Node(root, CLS_MODEL, "Bot");
    snprintf(MODEL_DATA(Scene_Get(bot))->path, OBJ_NAME, "models/robot.glb");
    MODEL_DATA(Scene_Get(bot))->snap = false;
    Obj_AddComp(Scene_Get(bot), COMP_ANIMATOR);
    Scene_Get(shot)->pos = (Vector3){ 0, 3, -6 };
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(hero), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "scripts/_seq_hero.lua");
    Write("scripts/_seq_hero.lua", "function on_sequence_event(self, name, arg) _G.hook_name = name; _G.hook_arg = arg; _G.hooks = (_G.hooks or 0) + 1 end\n");
    Write("sequences/_walk.seq", seqText);
    Scene_Sync();

    // Relative transforms: keys on top of where the actor starts
    Sequence *ws = Seq_Load("sequences/_walk.seq", err, sizeof(err));
    CHECK(ws && ws->trackCount == 6, "load the file: %s", err);
    if (!ws) return Test_Close("sequence_test");
    Scene_Get(other)->pos = (Vector3){ 10, 0, 0 };
    Scene_Get(other)->rot = (Vector3){ 0, 90, 0 };
    SeqBase base = Seq_BaseOf(other);
    ws->tracks[0].relative = true;
    Seq_ApplyTrack(&ws->tracks[0], other, &base, 1);
    Vector3 op = Scene_Get(other)->pos, orr = Scene_Get(other)->rot;
    CHECK(Near(op.x, 10, 1e-3) && Near(op.z, -4, 1e-3), "relative position turns with the actor (%.2f %.2f %.2f)", op.x, op.y, op.z);
    CHECK(Near(orr.y, 180, 1e-2) || Near(orr.y, -180, 1e-2), "relative rotation adds (%.2f)", orr.y);
    ws->tracks[0].relative = false;
    Seq_ApplyTrack(&ws->tracks[3], prop, NULL, 0.5f);
    CHECK(!Scene_Get(prop)->visible, "visible track at 0.5: hidden");
    Seq_ApplyTrack(&ws->tracks[3], prop, NULL, 1.5f);
    CHECK(Scene_Get(prop)->visible, "visible track at 1.5: shown");
    Seq_ApplyTrack(&ws->tracks[4], lamp, NULL, 1);
    CHECK(Near(LIGHT_DATA(Scene_Get(lamp))->intensity, 5, 1e-4), "property track: intensity %.3f", LIGHT_DATA(Scene_Get(lamp))->intensity);
    Scene_Get(lamp)->visible = true;

    // ---- Playing from C
    Seq_SetListener(Listener);
    Script_Begin();
    CHECK(Seq_PlayingCount() == 0 && Camera_Active() == -1, "nothing playing at the start");
    int h = Seq_PlayData(ws, NULL, NULL, 0, NULL);
    CHECK(Seq_Playing(h) && Seq_Length(h) == 2, "playing");
    CHECK(!Scene_Get(prop)->visible, "keys at 0 act at once");
    Step(15);       // 0.25 s
    CHECK(Near(Scene_Get(hero)->pos.x, 1, 0.02), "hero moves: %.3f", Scene_Get(hero)->pos.x);
    CHECK(events == 1 && strcmp(lastEvent, "first") == 0 && strcmp(lastArg, "a b") == 0, "event at 0.25 (%d, %s)", events, lastEvent);
    CHECK(Global("hooks") == 1 && strcmp(GlobalStr("hook_arg"), "a b") == 0, "the actor's on_sequence_event");
    CHECK(Anim_Clip(bot) >= 0 && Anim_IsPlaying(bot), "animation key started a clip");
    Step(30);       // 0.75 s
    CHECK(Camera_Active() == shot, "camera key switched to the shot (%d)", Camera_Active());
    Step(18);       // 1.05 s
    CHECK(Near(Scene_Get(hero)->pos.x, 4, 1e-4) && Near(Scene_Get(hero)->rot.y, 90, 1e-3), "held at the last key");
    int wave = Anim_ClipIndex(Anim_Model(bot), "wave");
    CHECK(Anim_Clip(bot) == wave, "second clip (%d vs %d)", Anim_Clip(bot), wave);
    Step(60);       // past the end
    CHECK(!Seq_Playing(h) && finishes == 1 && skippedFinishes == 0, "finished (%d)", finishes);
    CHECK(events == 2 && Scene_Get(prop)->visible, "every key crossed (%d events)", events);
    CHECK(Camera_Active() == -1, "the camera before the sequence shows again (%d)", Camera_Active());
    CHECK(Seq_Time(h) == 0 && Seq_Length(h) == 0, "an old handle reads nothing");

    // Skip: the final pose at once, events fire marked skipped, the finish too
    Scene_Get(hero)->pos = (Vector3){ 0, 0, 0 };
    events = skippedEvents = finishes = skippedFinishes = 0;
    h = Seq_PlayData(ws, NULL, NULL, 0, NULL);
    Step(6);
    Seq_Skip(h);
    CHECK(!Seq_Playing(h) && Near(Scene_Get(hero)->pos.x, 4, 1e-4) && Near(LIGHT_DATA(Scene_Get(lamp))->intensity, 10, 1e-3), "skip: final pose");
    CHECK(Camera_Active() == -1, "skip: camera restored");
    Step(1);
    CHECK(events == 2 && skippedEvents == 2 && finishes == 1 && skippedFinishes == 1, "skip: events %d (%d skipped), finish %d", events, skippedEvents, finishes);

    // Bindings: the role goes to another node; seek forward and back
    const char *roles[] = { "Hero" };
    int nodes[] = { other };
    Scene_Get(other)->pos = (Vector3){ 9, 9, 9 };
    Scene_Get(hero)->pos = (Vector3){ 0, 0, 0 };
    h = Seq_PlayData(ws, roles, nodes, 1, NULL);
    CHECK(Seq_Actor(h, "Hero") == other && Seq_Actor(h, "Prop") == prop, "bound role, and a role by name");
    Seq_Seek(h, 0.5f);
    CHECK(Near(Scene_Get(other)->pos.x, 2, 1e-4) && Scene_Get(hero)->pos.x == 0, "seek moves the bound node only");
    Seq_Seek(h, 0.1f);
    CHECK(Near(Scene_Get(other)->pos.x, 0.4, 1e-4) && Near(Seq_Time(h), 0.1, 1e-6), "seek back");
    Seq_SetPaused(h, true);
    Step(10);
    CHECK(Near(Seq_Time(h), 0.1, 1e-6), "paused");
    Seq_SetPaused(h, false);
    Seq_SetSpeed(h, 2);
    Step(6);
    CHECK(Near(Seq_Time(h), 0.3, 1e-3), "double speed: %.3f", Seq_Time(h));
    Seq_Stop(h);
    CHECK(!Seq_Playing(h) && Camera_Active() == -1, "stopped");
    Script_End();
    Seq_SetListener(NULL);

    // ---- Lua: seq.play with callbacks, wait(handle), skip, seq.run
    Scene_Get(hero)->pos = (Vector3){ 0, 0, 0 };
    Script_Begin();
    CHECK(Lua("got = {}\n"
              "h = seq.play('sequences/_walk.seq', { Hero = scene.find('Stunt') }, {\n"
              "  on_event = function(name, arg, s, skipped) got[#got + 1] = name end,\n"
              "  on_finish = function(s, skipped) fin = true; fin_skipped = skipped end })\n"
              "task.start(function() wait(h); waited_at = h:time(); waited = true end)\n"
              "len = h:length()\n"), "seq.play");
    CHECK(Global("len") == 2 && Seq_PlayingCount() == 1, "length from Lua");
    Step(130);
    CHECK(Global("fin") == 1 && Global("fin_skipped") == 0 && Global("waited") == 1, "on_finish and wait(handle)");
    CHECK(Lua("ngot = #got; g1 = got[1]"), "events") ;
    CHECK(Global("ngot") == 2 && strcmp(GlobalStr("g1"), "first") == 0, "on_event saw both");
    CHECK(Near(Scene_Get(other)->pos.x, 4, 1e-4) && Scene_Get(hero)->pos.x == 0, "the binding moved the stunt double");
    CHECK(!Lua("seq.play('sequences/_nope.seq')"), "a missing file raises an error");
    CHECK(!Lua("seq.play('sequences/_walk.seq', nil, { skip_action = 'no_such_action' })"), "an unknown skip action raises an error");

    // seq.run: a Lua sequence; skipping cancels its tasks and skips the timeline it started
    CHECK(Lua("steps = 0\n"
              "lamp = scene.find('Lamp')\n"
              "lamp.intensity = 1\n"
              "run = seq.run(function(g)\n"
              "  tween(lamp, 'intensity', 50, 10)\n"
              "  steps = 1\n"
              "  inner = seq.play('sequences/_walk.seq')\n"
              "  wait(inner)\n"
              "  steps = 2\n"
              "  wait(5)\n"
              "  steps = 3\n"
              "end, { on_skip = function(g) skipped_to_end = true; lamp.intensity = 77 end,\n"
              "       on_finish = function(g, skipped) run_finished = skipped end })\n"
              "active = seq.active()\n"), "seq.run");
    CHECK(Global("active") == 2, "seq.active counts the run and its timeline (%g)", Global("active"));
    Step(30);
    CHECK(Global("steps") == 1 && LIGHT_DATA(Scene_Get(lamp))->intensity > 1, "running: tween going (%.2f)", LIGHT_DATA(Scene_Get(lamp))->intensity);
    CHECK(Lua("run:skip(); after_skip = seq.active(); done_now = run:done()"), "skip");
    CHECK(Global("after_skip") == 0 && Global("done_now") == 1 && Global("skipped_to_end") == 1 && Global("run_finished") == 1, "skip: done, on_skip, on_finish(skipped)");
    CHECK(Near(Scene_Get(hero)->pos.x, 4, 1e-4), "the inner timeline jumped to its end");
    Step(30);
    CHECK(Global("steps") == 1 && Near(LIGHT_DATA(Scene_Get(lamp))->intensity, 77, 1e-3), "its tasks stopped (steps %g, intensity %.2f)", Global("steps"), LIGHT_DATA(Scene_Get(lamp))->intensity);

    // A run that ends by itself; wait() on it from another task
    CHECK(Lua("r2 = seq.run(function() wait(0.2); r2_end = true end)\n"
              "task.start(function() wait(r2); r2_waited = true end)"), "seq.run 2");
    Step(20);
    CHECK(Global("r2_end") == 1 && Global("r2_waited") == 1 && Lua("r2_done = r2:done()") && Global("r2_done") == 1, "a run ends when its function returns");
    CHECK(Lua("h3 = seq.play('sequences/_walk.seq'); seq.skip_all(); h3_done = h3:done()") && Global("h3_done") == 1, "seq.skip_all");
    CHECK(!Lua("wait({})"), "wait with a table without done() is an error");
    Script_End();
    CHECK(Seq_PlayingCount() == 0, "nothing plays after the session");
    CHECK(errors == 0, "no script errors (%d)", errors);

    Seq_Free(ws);
    remove(Data_Path("sequences/_walk.seq"));
    remove(Data_Path("scripts/_seq_hero.lua"));
    return Test_Close("sequence_test");
}
