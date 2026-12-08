// Tasks, timers, tweens and the time scale: wait / wait_frames / wait_until / wait(handle) / wait_real,
// after / every / cancel, tweens of numbers, colors and node properties with easing, task errors and
// runaway loops, tasks that stop with their node, and the session, hit-stop and per-node time scales.
#include "test.h"
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

#define DT (1.0f/60)

static int errors = 0, boomSeen = 0, runawaySeen = 0;
static void LogCb(int level, const char *t)
{
    if (level == LOG_ERROR) { errors++; printf("  [ERR] %s\n", t); }
    if (strstr(t, "boom")) boomSeen++;
    if (strstr(t, "ran too long")) runawaySeen++;
}

static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }

static int Attach(int parent, const char *name, const char *script)
{
    int id = Scene_Create(CLS_NODE3D, parent);
    snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", name);
    if (script)
    {
        ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(id), COMP_SCRIPT);
        snprintf(sd->path, OBJ_NAME, "%s", script);
    }
    return id;
}

static void Step(int frames) { for (int i = 0; i < frames; i++) { Script_Update(DT, false); Scene_Sync(); } }

// R.<key> as a number (NAN if missing)
static double Num(const char *key)
{
    lua_State *L = Script_State();
    double v = NAN;
    lua_getglobal(L, "R");
    if (lua_istable(L, -1)) { lua_getfield(L, -1, key); if (lua_isnumber(L, -1)) v = lua_tonumber(L, -1); lua_pop(L, 1); }
    lua_pop(L, 1);
    return v;
}
static bool Bool(const char *key)
{
    lua_State *L = Script_State();
    bool v = false;
    lua_getglobal(L, "R");
    if (lua_istable(L, -1)) { lua_getfield(L, -1, key); v = lua_toboolean(L, -1); lua_pop(L, 1); }
    lua_pop(L, 1);
    return v;
}
static double Global(const char *name)
{
    lua_State *L = Script_State();
    lua_getglobal(L, name);
    double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : NAN;
    lua_pop(L, 1);
    return v;
}
static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }

int main(void)
{
    Test_Open("tasks_test");
    Script_SetLogFunc(LogCb);
    MakeDirectory(Data_Path("scripts"));
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);

    Write("scripts/_tasks.lua",
        "function on_start(self)\n"
        "  local R = {}\n"
        "  _G.R = R\n"
        "  R.t0 = time.game()\n"
        "  task.start(function(a, b)\n"
        "    R.args = a + b\n"
        "    wait(0.5)\n"
        "    R.waited = time.game() - R.t0\n"
        "    wait_frames(3)\n"
        "    R.frames = time.game() - R.t0\n"
        "  end, 2, 3)\n"
        "  after(1.0, function() R.after = time.game() - R.t0 end)\n"
        "  R.every = 0\n"
        "  every(0.25, function() R.every = R.every + 1; if R.every == 4 then return false end end)\n"
        "  local h = after(0.2, function() R.cancelled_ran = true end)\n"
        "  h:cancel()\n"
        "  R.cancel_done = h:done()\n"
        "  R.obj = { v = 0, c = color(0, 0, 0, 255) }\n"
        "  R.tw = tween(R.obj, 'v', 10, 1.0)\n"
        "  tween(R.obj, 'c', color(200, 100, 50, 255), 0.5, 'out_quad')\n"
        "  tween(self.node, 'position', vec3(10, 0, 0), 1.0, ease.in_out_sine)\n"
        "  task.start(function() wait(R.tw); R.after_tween = time.game() - R.t0 end)\n"
        "  task.start(function() wait_until(function() return R.obj.v >= 5 end); R.half = time.game() - R.t0 end)\n"
        "  task.start(function() wait(0.1); error('boom') end)\n"
        "  task.start(function() wait(0.1); while true do end end)\n"
        "  R.outside = not pcall(wait, 1)\n"
        "  R.bad_ease = not pcall(tween, R.obj, 'v', 1, 1, 'no_such_ease')\n"
        "  R.bad_kind = not pcall(tween, R.obj, 'v', vec3(), 1)\n"
        "  R.ease_ok = math.abs(ease.out_bounce(1) - 1) < 1e-6 and math.abs(ease.out_back(1) - 1) < 1e-6 and ease.in_quad(0.5) == 0.25\n"
        "end\n"
        "function on_update(self, dt) R.updates = (R.updates or 0) + 1 end\n");
    // a task that should stop when its node is deleted
    Write("scripts/_owned.lua", "function on_start(self) task.start(function() wait(1); _G.owned_ran = true end) end\n");
    // per-node time: on_update's dt and a task's wait on a node at half speed, and on its child
    Write("scripts/_slow.lua",
        "function on_start(self) time.set_node_scale(self.node, 0.5); _G.slow_dt = 0\n"
        "  task.start(function() wait(1); _G.slow_wait = time.game() end) end\n"
        "function on_update(self, dt) _G.slow_dt = _G.slow_dt + dt end\n");
    Write("scripts/_child.lua", "function on_start(self) _G.child_dt = 0 end\nfunction on_update(self, dt) _G.child_dt = _G.child_dt + dt end\n");

    int a = Attach(root, "TaskNode", "scripts/_tasks.lua");
    int owned = Attach(root, "Owned", "scripts/_owned.lua");
    int slow = Attach(root, "Slow", "scripts/_slow.lua");
    Attach(slow, "SlowChild", "scripts/_child.lua");
    Scene_Sync();

    Script_Begin();
    CHECK(Time_Scale() == 1.0f && Time_Game() == 0, "fresh time");
    Step(1);
    CHECK(Num("args") == 5, "task arguments %g", Num("args"));
    CHECK(Bool("outside"), "wait outside a task is an error");
    CHECK(Bool("cancel_done"), "cancelled handle is done");
    CHECK(Bool("bad_ease") && Bool("bad_kind"), "bad tween arguments are errors");
    CHECK(Bool("ease_ok"), "easing curves");
    CHECK(Script_TaskCount() >= 8, "tasks alive %d", Script_TaskCount());

    Step(30);       // 0.5 s since on_start (frame 1)
    CHECK(Near(Num("waited"), 0.5, 1e-4), "wait(0.5) resumed after %.4f s", Num("waited"));
    CHECK(boomSeen > 0, "an error in a task is reported");
    CHECK(runawaySeen > 0, "a runaway loop in a task is stopped");
    Step(3);
    CHECK(Near(Num("frames"), 0.5 + 3*DT, 1e-4), "wait_frames(3): %.4f", Num("frames"));
    CHECK(Near(Num("half"), 0.5, DT + 1e-4), "wait_until when the tween passes 5: %.4f", Num("half"));
    // the node owning a task is deleted halfway through its wait
    Scene_Get(owned)->alive = false;
    Step(28);       // 1.0 s
    CHECK(Near(Num("after"), 1.0, 1e-4), "after(1.0): %.4f", Num("after"));
    CHECK(Near(Num("after_tween"), 1.0, DT + 1e-4), "wait(tween handle): %.4f", Num("after_tween"));
    Step(5);
    lua_State *L = Script_State();
    lua_getglobal(L, "R"); lua_getfield(L, -1, "obj");
    lua_getfield(L, -1, "v"); double v = lua_tonumber(L, -1); lua_pop(L, 1);
    lua_getfield(L, -1, "c"); lua_getfield(L, -1, "r"); double cr = lua_tonumber(L, -1); lua_pop(L, 1);
    lua_getfield(L, -1, "b"); double cb = lua_tonumber(L, -1); lua_pop(L, 4);
    CHECK(v == 10 && cr == 200 && cb == 50, "tween end values v %.2f color r %.1f b %.1f", v, cr, cb);
    CHECK(Near(Scene_Get(a)->pos.x, 10, 1e-4), "node position tween %.3f", Scene_Get(a)->pos.x);
    CHECK(Near(Global("slow_dt"), 0.5*Time_Game(), 1e-3), "half-speed node's dt %.4f (game %.4f)", Global("slow_dt"), Time_Game());
    CHECK(Near(Global("child_dt"), 0.5*Time_Game(), 1e-3), "its child runs at half speed too: %.4f", Global("child_dt"));
    CHECK(isnan(Global("slow_wait")), "a half-speed wait(1) has not ended after 1 s");

    Step(60);       // 2.1 s
    CHECK(Num("every") == 4, "every ran %g times (stops when it returns false)", Num("every"));
    CHECK(!Bool("cancelled_ran"), "cancelled timer never ran");
    CHECK(isnan(Global("owned_ran")), "a deleted node's task stopped");
    CHECK(Near(Global("slow_wait"), 2.0 + DT, DT + 1e-3), "half-speed wait(1) took %.4f game s", Global("slow_wait"));
    CHECK(Script_TaskCount() == 0, "every task done: %d left", Script_TaskCount());

    // Session scale: half speed
    Time_SetScale(0.5f);
    double g0 = Time_Game();
    Step(60);
    CHECK(Near(Time_Game() - g0, 0.5, 1e-4), "game time at scale 0.5: %.4f", Time_Game() - g0);
    Time_SetScale(1.0f);

    // Hit-stop: 0.25 real s frozen; a wait_real task (started from C, so it belongs to no node) ends inside it
    Time_HitStop(0.25f, 0.0f);
    g0 = Time_Game();
    CHECK(luaL_dostring(L, "task.start(function() local g = time.game(); wait_real(0.2); real_game = time.game() - g; real_done = true end)") == LUA_OK, "lua: %s", lua_tostring(L, -1));
    Step(14);
    CHECK(Near(Time_Game() - g0, 0, 1e-6), "hit-stop froze game time: %.4f", Time_Game() - g0);
    CHECK(Global("real_game") == 0, "wait_real ended during the hit-stop (game time moved %.4f)", Global("real_game"));
    Step(10);
    CHECK(Time_Game() - g0 > 0.1, "game time runs again after the hit-stop: %.4f", Time_Game() - g0);
    CHECK(Time_Scale() == 1.0f, "scale back to 1: %.2f", Time_Scale());

    // Lua access to the scales
    CHECK(luaL_dostring(L, "time.set_scale(0.25); _G.sc = time.scale(); time.set_scale(1)") == LUA_OK, "lua: %s", lua_tostring(L, -1));
    CHECK(Global("sc") == 0.25, "time.scale() %.2f", Global("sc"));
    CHECK(luaL_dostring(L, "local n = scene.find('Slow'); _G.ns = time.node_scale(n)") == LUA_OK, "lua: %s", lua_tostring(L, -1));
    CHECK(Global("ns") == 0.5, "time.node_scale %.2f", Global("ns"));

    Script_End();
    CHECK(Time_Scale() == 1.0f && Time_NodeScale(slow) == 1.0f, "scales reset when the session ends");
    CHECK(Script_TaskCount() == 0, "no tasks outside a session");

    const char *names[] = { "_tasks", "_owned", "_slow", "_child" };
    for (int i = 0; i < 4; i++) remove(TextFormat("%s/scripts/%s.lua", Data_Dir(), names[i]));
    return Test_Close("tasks_test");
}
