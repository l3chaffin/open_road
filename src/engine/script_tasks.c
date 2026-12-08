// Scripting: tasks (Lua coroutines resumed each update), timers, tweens and easing curves, and the
// time scale of play sessions (the session's, a hit-stop's, and per node).
//
// The task scheduler is plain Lua (taskPrelude), run once per session. It gets four C functions:
// the node whose hook is running (a new task belongs to it), whether a node's script is still
// alive, a node's time scale, and the error reporter. Script_Update calls its update function once
// per update, after on_update.
#include "script_internal.h"

// ----------------------------------------------------------------------------
// Time scale
// ----------------------------------------------------------------------------
static float sessionScale = 1.0f;
static float hitStopLeft = 0.0f, hitStopScale = 0.0f;      // real seconds left of a hit-stop, and its scale
static float nodeScale[MAX_OBJECTS];                      // only the first nodeScaleHigh are set
static int nodeScaleHigh = 0;
static int nodeScaleCount = 0;                             // nodes whose own scale is not 1
static double gameTime = 0;
static float lastGameDt = 0, lastRealDt = 0;

void Time_SetScale(float s) { sessionScale = Clamp(s, 0.0f, 100.0f); }
float Time_Scale(void) { return sessionScale*(hitStopLeft > 0 ? hitStopScale : 1.0f); }
void Time_HitStop(float seconds, float scale)
{
    hitStopLeft = fmaxf(seconds, 0.0f);
    hitStopScale = Clamp(scale, 0.0f, 100.0f);
}

void Time_SetNodeScale(int id, float s)
{
    if (id < 0 || id >= MAX_OBJECTS) return;
    while (nodeScaleHigh <= id) nodeScale[nodeScaleHigh++] = 1.0f;
    s = Clamp(s, 0.0f, 100.0f);
    bool was = nodeScale[id] != 1.0f, is = s != 1.0f;
    nodeScale[id] = s;
    nodeScaleCount += (is ? 1 : 0) - (was ? 1 : 0);
}

float Time_OwnNodeScale(int id) { return (id >= 0 && id < nodeScaleHigh) ? nodeScale[id] : 1.0f; }

float Time_NodeScale(int id)
{
    if (nodeScaleCount <= 0) return 1.0f;
    float s = 1.0f;
    for (int depth = 0; depth < 256; depth++)
    {
        const Object *o = Scene_Get(id);
        if (!o) break;
        s *= Time_OwnNodeScale(id);
        id = o->parent;
    }
    return s;
}

double Time_Game(void) { return gameTime; }

void Time_Reset(void)
{
    sessionScale = 1.0f;
    hitStopLeft = 0.0f;
    nodeScaleHigh = 0;
    nodeScaleCount = 0;
    gameTime = 0;
    lastGameDt = lastRealDt = 0;
}

// Called once per update with the real frame time; returns the session's game dt
float Time_Advance(float realDt)
{
    float scale = Time_Scale();             // the hit-stop's scale for this whole frame, even if it ends in it
    if (hitStopLeft > 0) hitStopLeft -= realDt;
    float dt = realDt*scale;
    gameTime += dt;
    lastGameDt = dt;
    lastRealDt = realDt;
    return dt;
}

// The scales start at 1 even before any session (editor previews call Time_NodeScale)
__attribute__((constructor)) static void TimeInit(void) { Time_Reset(); }

// ----------------------------------------------------------------------------
// Lua: the time table (time.now is in script_api_game.c)
// ----------------------------------------------------------------------------
static int LScale(lua_State *S) { lua_pushnumber(S, Time_Scale()); return 1; }
static int LSetScale(lua_State *S) { Time_SetScale((float)luaL_checknumber(S, 1)); return 0; }
static int LNodeScale(lua_State *S) { lua_pushnumber(S, Time_OwnNodeScale(Script_ToNode(S, 1))); return 1; }
static int LSetNodeScale(lua_State *S) { int id = Script_ToNode(S, 1); Time_SetNodeScale(id, (float)luaL_checknumber(S, 2)); return 0; }
static int LHitStop(lua_State *S) { Time_HitStop((float)luaL_checknumber(S, 1), (float)luaL_optnumber(S, 2, 0)); return 0; }
static int LGame(lua_State *S) { lua_pushnumber(S, gameTime); return 1; }
static int LDt(lua_State *S) { lua_pushnumber(S, lastGameDt); return 1; }
static int LRealDt(lua_State *S) { lua_pushnumber(S, lastRealDt); return 1; }

// ----------------------------------------------------------------------------
// Tasks
// ----------------------------------------------------------------------------
static const char *taskPrelude =
    "local owner_now, alive, node_scale, report, C = ...\n"
    "local tasks = {}\n"
    "local current = nil\n"
    "local pass = 0          -- scheduler passes so far: a wait begun before this pass ran starts counting at the next\n"
    "local H = {}\n"
    "H.__index = H\n"
    "H.__name = 'task'\n"
    "function H:cancel() self.dead = true end\n"
    "function H:done() return self.dead end\n"
    "H.__tostring = function(h) return h.dead and 'task (done)' or 'task (running)' end\n"
    "\n"
    "local function run(t, ...)\n"
    "    local prev = current\n"
    "    current = t\n"
    "    local ok, err = coroutine.resume(t.co, ...)\n"
    "    current = prev\n"
    "    if not ok then\n"
    "        t.dead = true\n"
    "        report(t.owner, tostring(err))\n"
    "    elseif coroutine.status(t.co) == 'dead' then\n"
    "        t.dead = true\n"
    "    end\n"
    "end\n"
    "\n"
    "local function spawn(group, fn, ...)\n"
    "    local owner\n"
    "    if current then owner = current.owner else owner = owner_now() end\n"
    "    local t = setmetatable({ owner = owner, dead = false, co = coroutine.create(fn), group = group }, H)\n"
    "    tasks[#tasks + 1] = t\n"
    "    run(t, ...)\n"
    "    return t\n"
    "end\n"
    "local function start(fn, ...)\n"
    "    if type(fn) ~= 'function' then error('task.start: expected a function, got ' .. type(fn), 2) end\n"
    "    return spawn(current and current.group, fn, ...)   -- a task started by a task joins its group (seq.run)\n"
    "end\n"
    "task = { start = start }\n"
    "function task._group() return current and current.group end\n"
    "function task._start_in(group, fn, ...) return spawn(group, fn, ...) end\n"
    "function task._cancel_group(group)\n"
    "    for i = 1, #tasks do if tasks[i].group == group then tasks[i].dead = true end end\n"
    "end\n"
    "\n"
    "local function me(name)\n"
    "    local t = current\n"
    "    if not t or coroutine.running() ~= t.co then\n"
    "        error(name .. ' works only inside a task (start one with task.start, after or every)', 3)\n"
    "    end\n"
    "    return t\n"
    "end\n"
    "\n"
    "function wait(x)\n"
    "    local t = me('wait')\n"
    "    t.since = pass\n"
    "    if x == nil then t.kind = 'frames'; t.left = 1\n"
    "    elseif type(x) == 'number' then\n"
    "        if x <= 0 then t.kind = 'frames'; t.left = 1 else t.kind = 'time'; t.left = x end\n"
    "    elseif getmetatable(x) == H then\n"
    "        if x.dead then return 0 end\n"
    "        t.kind = 'handle'; t.on = x\n"
    "    elseif (type(x) == 'table' or type(x) == 'userdata') and type(x.done) == 'function' then\n"
    "        if x:done() then return 0 end\n"
    "        t.kind = 'poll'; t.on = x       -- anything with done(): sequences, agents...\n"
    "    else error('wait: expected seconds, a task or something with a done() method, got ' .. type(x), 2) end\n"
    "    return coroutine.yield()\n"
    "end\n"
    "function wait_real(s)\n"
    "    local t = me('wait_real')\n"
    "    t.kind = 'real'; t.left = tonumber(s) or 0; t.since = pass\n"
    "    return coroutine.yield()\n"
    "end\n"
    "function wait_frames(n)\n"
    "    local t = me('wait_frames')\n"
    "    t.kind = 'frames'; t.left = math.max(1, math.floor(tonumber(n) or 1)); t.since = pass\n"
    "    return coroutine.yield()\n"
    "end\n"
    "function wait_until(fn)\n"
    "    me('wait_until')\n"
    "    if type(fn) ~= 'function' then error('wait_until: expected a function, got ' .. type(fn), 2) end\n"
    "    while not fn() do wait() end\n"
    "end\n"
    "\n"
    "function after(s, fn)\n"
    "    if type(fn) ~= 'function' then error('after: expected a function, got ' .. type(fn), 2) end\n"
    "    s = tonumber(s) or 0\n"
    "    return start(function() wait(s); fn() end)\n"
    "end\n"
    "function every(s, fn)\n"
    "    if type(fn) ~= 'function' then error('every: expected a function, got ' .. type(fn), 2) end\n"
    "    s = tonumber(s) or 0\n"
    "    if s <= 0 then error('every: the interval must be more than 0 seconds', 2) end\n"
    "    return start(function() while true do wait(s); if fn() == false then return end end end)\n"
    "end\n"
    "\n"
    "ease = {}\n"
    "local pi, sin, cos = math.pi, math.sin, math.cos\n"
    "function ease.linear(t) return t end\n"
    "function ease.in_quad(t) return t * t end\n"
    "function ease.out_quad(t) return 1 - (1 - t) * (1 - t) end\n"
    "function ease.in_out_quad(t) if t < 0.5 then return 2 * t * t end; return 1 - (-2 * t + 2) ^ 2 / 2 end\n"
    "function ease.in_cubic(t) return t * t * t end\n"
    "function ease.out_cubic(t) return 1 - (1 - t) ^ 3 end\n"
    "function ease.in_out_cubic(t) if t < 0.5 then return 4 * t * t * t end; return 1 - (-2 * t + 2) ^ 3 / 2 end\n"
    "function ease.in_sine(t) return 1 - cos(t * pi / 2) end\n"
    "function ease.out_sine(t) return sin(t * pi / 2) end\n"
    "function ease.in_out_sine(t) return -(cos(pi * t) - 1) / 2 end\n"
    "function ease.out_back(t) local c1 = 1.70158; local c3 = c1 + 1; return 1 + c3 * (t - 1) ^ 3 + c1 * (t - 1) ^ 2 end\n"
    "function ease.out_elastic(t)\n"
    "    if t <= 0 then return 0 elseif t >= 1 then return 1 end\n"
    "    return 2 ^ (-10 * t) * sin((t * 10 - 0.75) * (2 * pi / 3)) + 1\n"
    "end\n"
    "function ease.out_bounce(t)\n"
    "    local n, d = 7.5625, 2.75\n"
    "    if t < 1 / d then return n * t * t\n"
    "    elseif t < 2 / d then t = t - 1.5 / d; return n * t * t + 0.75\n"
    "    elseif t < 2.5 / d then t = t - 2.25 / d; return n * t * t + 0.9375\n"
    "    else t = t - 2.625 / d; return n * t * t + 0.984375 end\n"
    "end\n"
    "\n"
    "local function kind(v)\n"
    "    if type(v) == 'number' then return 'number' end\n"
    "    if type(v) == 'table' and getmetatable(v) == C then return 'color' end\n"
    "    if type(v) == 'table' and type(v.x) == 'number' and type(v.y) == 'number' and type(v.z) == 'number' then return 'vec3' end\n"
    "    return nil\n"
    "end\n"
    "local function blend(k, a, b, t)\n"
    "    if k == 'number' then return a + (b - a) * t end\n"
    "    if k == 'vec3' then return vec3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t) end\n"
    "    return color(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)\n"
    "end\n"
    "function tween(target, key, to, seconds, easing)\n"
    "    if target == nil then error('tween: the target is nil', 2) end\n"
    "    local e = easing or 'linear'\n"
    "    if type(e) == 'string' then\n"
    "        e = ease[e]\n"
    "        if not e then error(\"tween: unknown ease '\" .. easing .. \"'\", 2) end\n"
    "    elseif type(e) ~= 'function' then error('tween: the ease must be a name or a function', 2) end\n"
    "    local from = target[key]\n"
    "    local k = kind(from)\n"
    "    if not k then error(\"tween: '\" .. tostring(key) .. \"' is not a number, vec3 or color (it is \" .. type(from) .. ')', 2) end\n"
    "    if kind(to) ~= k then error(\"tween: '\" .. tostring(key) .. \"' is a \" .. k .. ', so the end value must be one too', 2) end\n"
    "    seconds = tonumber(seconds) or 0\n"
    "    local isnode = type(target) == 'userdata'\n"
    "    return start(function()\n"
    "        local t = 0\n"
    "        while true do\n"
    "            if isnode and not target:exists() then return end\n"
    "            if seconds <= 0 or t >= seconds then target[key] = to; return end\n"
    "            target[key] = blend(k, from, to, e(t / seconds))\n"
    "            t = t + wait()\n"
    "        end\n"
    "    end)\n"
    "end\n"
    "\n"
    "local function update(dt, rdt)\n"
    "    local n = #tasks\n"
    "    for i = 1, n do\n"
    "        local t = tasks[i]\n"
    "        if not t.dead and t.since ~= pass then\n"
    "            if t.owner and not alive(t.owner) then t.dead = true\n"
    "            else\n"
    "                local d = t.owner and dt * node_scale(t.owner) or dt\n"
    "                local k, ready = t.kind, false\n"
    "                if k == 'time' then t.left = t.left - d; ready = t.left <= 1e-6\n"
    "                elseif k == 'real' then t.left = t.left - rdt; ready = t.left <= 1e-6\n"
    "                elseif k == 'frames' then t.left = t.left - 1; ready = t.left <= 0\n"
    "                elseif k == 'handle' then ready = t.on.dead\n"
    "                elseif k == 'poll' then local ok, r = pcall(t.on.done, t.on); ready = not ok or r end\n"
    "                if ready then t.kind = nil; t.on = nil; run(t, d) end\n"
    "            end\n"
    "        end\n"
    "    end\n"
    "    local j = 0\n"
    "    for i = 1, #tasks do\n"
    "        local t = tasks[i]\n"
    "        if not t.dead then j = j + 1; tasks[j] = t end\n"
    "    end\n"
    "    for i = #tasks, j + 1, -1 do tasks[i] = nil end\n"
    "    pass = pass + 1\n"
    "end\n"
    "local function count()\n"
    "    local c = 0\n"
    "    for i = 1, #tasks do if not tasks[i].dead then c = c + 1 end end\n"
    "    return c\n"
    "end\n"
    "return update, count\n";

static lua_State *taskState = NULL;     // the session state the refs below belong to
static int updateRef = LUA_NOREF, countRef = LUA_NOREF;

static int LOwnerNow(lua_State *S)
{
    if (scriptHookOwner >= 0) lua_pushinteger(S, scriptHookOwner); else lua_pushnil(S);
    return 1;
}
static int LAlive(lua_State *S) { lua_pushboolean(S, Script_InstanceAlive((int)luaL_checkinteger(S, 1))); return 1; }
static int LTaskNodeScale(lua_State *S) { lua_pushnumber(S, Time_NodeScale((int)luaL_checkinteger(S, 1))); return 1; }
static int LReport(lua_State *S)
{
    int owner = lua_isinteger(S, 1) ? (int)lua_tointeger(S, 1) : -1;
    const char *err = luaL_checkstring(S, 2);
    const Object *o = Scene_Get(owner);
    char msg[1024];
    if (o) snprintf(msg, sizeof(msg), "%.400s (in a task of '%s'; the task stopped)", err, o->name);
    else snprintf(msg, sizeof(msg), "%.400s (in a task; the task stopped)", err);
    Script_ReportError(Script_InstanceFile(owner), msg);
    return 0;
}

void Script_OpenTaskApi(lua_State *S)
{
    static const luaL_Reg timeFns[] = { { "scale", LScale }, { "set_scale", LSetScale }, { "node_scale", LNodeScale },
        { "set_node_scale", LSetNodeScale }, { "hit_stop", LHitStop }, { "game", LGame }, { "dt", LDt }, { "real_dt", LRealDt }, { NULL, NULL } };
    Script_SetFuncs(S, "time", timeFns);
    if (luaL_loadbuffer(S, taskPrelude, strlen(taskPrelude), "=tasks") != LUA_OK) TraceLog(LOG_FATAL, "SCRIPT: %s", lua_tostring(S, -1));
    lua_pushcfunction(S, LOwnerNow);
    lua_pushcfunction(S, LAlive);
    lua_pushcfunction(S, LTaskNodeScale);
    lua_pushcfunction(S, LReport);
    luaL_getmetatable(S, SCRIPT_COLOR_MT);
    lua_call(S, 5, 2);
    countRef = luaL_ref(S, LUA_REGISTRYINDEX);
    updateRef = luaL_ref(S, LUA_REGISTRYINDEX);
    taskState = S;
}

void Script_TasksUpdate(lua_State *S, float dt, float realDt)
{
    if (S != taskState || updateRef == LUA_NOREF) return;
    lua_rawgeti(S, LUA_REGISTRYINDEX, updateRef);
    lua_pushnumber(S, dt);
    lua_pushnumber(S, realDt);
    char err[256];
    if (!Script_PCall(S, 2, err, sizeof(err))) Script_ReportError(-1, err);     // the scheduler itself (a runaway wait_until is caught per task)
}

void Script_TasksEnd(void) { taskState = NULL; updateRef = countRef = LUA_NOREF; }

int Script_TaskCount(void)
{
    lua_State *S = taskState;
    if (!S || S != Script_State() || countRef == LUA_NOREF) return 0;
    lua_rawgeti(S, LUA_REGISTRYINDEX, countRef);
    lua_call(S, 0, 1);
    int n = (int)lua_tointeger(S, -1);
    lua_pop(S, 1);
    return n;
}
