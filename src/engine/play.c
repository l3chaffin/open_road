// Play: a ready-made way to run a scene. Daylight sky from the time of day, an orbit camera that
// follows a node (or flies freely), the scene's Lua scripts, a small HUD, and a sample world.
// Used by the default game module (default_module.c) and by player.exe; games may use it too.
// Scripts can switch to another scene file (game.load_scene); game.state survives the switch.
#include "internal.h"
#include "lua.h"
#include "lauxlib.h"

static PlaySession *active = NULL;      // the running session, for the Lua functions

// ----------------------------------------------------------------------------
// Sky and rendering
// ----------------------------------------------------------------------------
// Physical units: the curves above scaled to real light levels, then exposed. One unit of the
// engine's scale is about 21,900 cd/m2 by day (the noon sun: about 113,000 lux, the sky about 25,000)
// and about 4.5 cd/m2 by night (the moon: about 1 lux); in between, the scale moves in log space.
#define LUM_DAY        21900.0f
#define LUM_NIGHT      4.5f
// The automatic exposure is an incident light meter (EV100 = log2(E*100/250)) on the light reaching
// the ground, minus this bias: it makes noon look as it does without physical units
#define AUTO_EV_BIAS   1.4f

static float Lum3(Vector3 c) { return 0.2126f*c.x + 0.7152f*c.y + 0.0722f*c.z; }

static void PhysicalLight(Env *e, float day, const EnvironmentData *ed)
{
    float k = expf(logf(LUM_NIGHT) + (logf(LUM_DAY) - logf(LUM_NIGHT))*day);
    // illuminance on level ground (lux): the sun at its angle and the sky dome (pi folded into both)
    float lux = PI*k*(Lum3(e->sunColor)*fmaxf(-e->sunDir.y, 0.0f) + Lum3(e->ambSky));
    float ev = log2f(fmaxf(lux, 1e-4f)*100.0f/250.0f) - AUTO_EV_BIAS;
    ev = fmaxf(ev, ed->minEv) - ed->exposureComp;
    e->physical = true;
    e->ev100 = ev;
    e->preExposure = 1.0f/(1.2f*powf(2.0f, ev));
    float s = k*e->preExposure;         // luminance, then exposed
    e->sunColor = Vector3Scale(e->sunColor, s);
    e->ambSky = Vector3Scale(e->ambSky, s);
    e->ambGround = Vector3Scale(e->ambGround, s);
}

Env Play_SkyEnv(float hour)
{
    Env e = { 0 };
    float a = (hour - 6.0f)/24.0f*2*PI;
    Vector3 toSun = Vector3Normalize((Vector3){ cosf(a)*0.85f, sinf(a)*0.9f, 0.38f });
    e.toSun = toSun;
    float day = SmoothStep01(-0.10f, 0.22f, toSun.y);
    float warm = 1.0f - SmoothStep01(0.05f, 0.45f, toSun.y);
    e.night = 1.0f - day;

    Vector3 lightFrom = toSun.y >= 0.0f ? toSun : Vector3Negate(toSun);
    lightFrom.y = fmaxf(lightFrom.y, 0.16f);
    lightFrom = Vector3Normalize(lightFrom);
    e.sunDir = Vector3Negate(lightFrom);

    Vector3 sunDay = { 1.65f, 1.55f, 1.40f }, sunWarm = { 1.6f, 0.85f, 0.42f }, moon = { 0.07f, 0.09f, 0.17f };
    Vector3 sunC = Vector3Lerp(sunDay, sunWarm, warm);
    float sunI = SmoothStep01(-0.02f, 0.12f, toSun.y);
    float moonI = SmoothStep01(0.0f, 0.15f, -toSun.y);
    e.sunColor = Vector3Add(Vector3Scale(sunC, sunI), Vector3Scale(moon, moonI));

    Vector3 skyTopDay = { 0.22f, 0.48f, 0.92f }, skyTopWarm = { 0.30f, 0.32f, 0.62f }, skyTopNight = { 0.015f, 0.025f, 0.07f };
    Vector3 horDay = { 0.70f, 0.84f, 0.98f }, horWarm = { 1.0f, 0.62f, 0.36f }, horNight = { 0.05f, 0.07f, 0.14f };
    Vector3 top = Vector3Lerp(skyTopDay, skyTopWarm, warm*day);
    Vector3 hor = Vector3Lerp(horDay, horWarm, warm*day);
    e.skyTop = Vector3Lerp(skyTopNight, top, day);
    e.skyHorizon = Vector3Lerp(horNight, hor, day);
    e.fogColor = e.skyHorizon;
    e.fogDensity = 0.0021f;
    const EnvironmentData *ed = Scene_Environment();       // the scene's WorldEnvironment, if any
    if (ed)
    {
        e.fogDensity = ed->fogDensity;
        e.sunColor = Vector3Scale(e.sunColor, ed->sunIntensity);
    }

    Vector3 ambDay = { 0.26f, 0.33f, 0.46f }, ambWarm = { 0.32f, 0.24f, 0.28f }, ambNight = { 0.018f, 0.024f, 0.05f };
    e.ambSky = Vector3Lerp(ambNight, Vector3Lerp(ambDay, ambWarm, warm), day);
    Vector3 gDay = { 0.16f, 0.15f, 0.10f }, gNight = { 0.015f, 0.015f, 0.02f };
    e.ambGround = Vector3Lerp(gNight, gDay, day);
    if (ed) { e.ambSky = Vector3Scale(e.ambSky, ed->ambientIntensity); e.ambGround = Vector3Scale(e.ambGround, ed->ambientIntensity); }
    e.time = (float)GetTime();
    e.preExposure = 1.0f;
    if (ed && ed->physicalUnits) PhysicalLight(&e, day, ed);
    return e;
}

static Color FromV3(Vector3 v) { return (Color){ (unsigned char)Clamp(v.x*255, 0, 255), (unsigned char)Clamp(v.y*255, 0, 255), (unsigned char)Clamp(v.z*255, 0, 255), 255 }; }

void Play_RenderView(Camera3D cam, Rectangle view, Env *env, Vector3 lightCenter)
{
    float glow = SmoothStep01(0.25f, 0.7f, env->night);
    Scene_AddLights(env, lightCenter, glow, 160);

    const EnvironmentData *ed = Scene_Environment();
    PostFx fx = { 0 };
    if (ed)
        fx = (PostFx){ ed->bloom, ed->bloomIntensity, ed->bloomThreshold, ed->bloomSpread,
                       ed->ssao, ed->ssaoRadius, ed->ssaoIntensity, ed->ssaoSamples, ed->ssaoDistance };
    Render_SetPostFx(&fx);
    Probes_Prepare(env, cam.position);         // the scene's baked light probe volumes nearest the camera
    Reflections_Prepare(env, cam.position);    // and its reflection probes

    Rectangle tv = Render_ViewBegin(view);
    Profile_Begin("render: shadows");
    int cascades = Render_ShadowCascades(cam, view.width/fmaxf(view.height, 1.0f), env->sunDir);
    for (int i = 0; i < cascades; i++)
    {
        Render_ShadowBeginCascade(i);
        Scene_Draw(cam.position, glow);
        Render_ShadowEnd();
    }
    Profile_End();
    Profile_Begin("render: main");

    DrawRectangleRec(tv, FromV3(env->skyHorizon));
    DrawRectangleGradientV((int)tv.x, (int)tv.y, (int)tv.width, (int)(tv.height*0.55f), FromV3(env->skyTop), FromV3(env->skyHorizon));

    Render_MainBegin(cam, env);
    {
        Vector3 toSun = env->toSun;
        if (toSun.y > -0.1f)
            DrawSphere(Vector3Add(cam.position, Vector3Scale(toSun, 1500.0f)), 45.0f,
                       FromV3(Vector3Lerp((Vector3){ 1, 0.98f, 0.9f }, (Vector3){ 1, 0.6f, 0.3f }, 1 - SmoothStep01(0.0f, 0.4f, toSun.y))));
        if (toSun.y < 0.1f)
            DrawSphere(Vector3Add(cam.position, Vector3Scale(Vector3Negate(toSun), 1500.0f)), 30.0f, (Color){ 225, 230, 245, 255 });
        Scene_Draw(cam.position, glow);
        Scene_DrawBlended(cam.position);       // alpha blend materials
        Scene_DrawTransparent(env);            // clouds and water
        Particles_Draw(cam);                   // after everything opaque: particles do not write depth
        DebugDraw_Render();                    // debug shapes and collider wireframes
    }
    Render_MainEnd();
    Profile_End();
    Profile_Begin("render: post");
    Render_ViewEnd();
    Profile_End();
}

// ----------------------------------------------------------------------------
// Session
// ----------------------------------------------------------------------------
// The camera and the time of day for the scene as it is now (synced): its WorldEnvironment sets
// the hour, else the hour stays as it is
static void StartScene(PlaySession *s)
{
    s->follow = -1;
    const EnvironmentData *ed = Scene_Environment();
    if (ed) { s->timeOfDay = fmodf(fmodf(ed->startHour, 24.0f) + 24.0f, 24.0f); s->dayMinutes = ed->dayMinutes; s->timePaused = !ed->timeFlows; }
    s->camYaw = PI*0.75f;
    s->camPitch = 0.35f; s->camDist = 14.0f;
    s->camTarget = (Vector3){ 0, Scene_GroundHeight(0, 0) + 1.5f, 0 };
    s->cam.up = (Vector3){ 0, 1, 0 };
    s->cam.fovy = s->fovTarget = 60.0f;
    s->followOffset = (Vector3){ 0 };
    s->cam.projection = CAMERA_PERSPECTIVE;
    s->cam.target = s->camTarget;
    s->cam.position = Vector3Add(s->camTarget, (Vector3){ 0, 0, -s->camDist });
}

// game.state in the session's Lua state: the table text (Save_Encode) decodes to, or a new table
static void SetGameState(const char *text, char *err, int errSize)
{
    lua_State *L = Script_State();
    if (!L) return;
    if (lua_getglobal(L, "game") != LUA_TTABLE)
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, "game");
    }
    if (!text || !Save_Decode(L, text, err, errSize) || !lua_istable(L, -1))
    {
        if (text && lua_gettop(L) > 0 && !lua_istable(L, -1)) lua_pop(L, 1);
        lua_newtable(L);
    }
    lua_setfield(L, -2, "state");
    lua_pop(L, 1);
}

// game.state as text, NULL if it is not a table or cannot be saved (err says why)
static char *GetGameState(char *err, int errSize)
{
    lua_State *L = Script_State();
    if (!L) return NULL;
    char *text = NULL;
    if (lua_getglobal(L, "game") == LUA_TTABLE)
    {
        lua_getfield(L, -1, "state");
        if (lua_istable(L, -1)) text = Save_Encode(L, -1, err, errSize);
        else if (!lua_isnil(L, -1)) snprintf(err, errSize, "game.state is a %s, not a table", luaL_typename(L, -1));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return text;
}

void Play_Begin(PlaySession *s)
{
    memset(s, 0, sizeof(*s));
    Scene_Sync();
    s->timeOfDay = 15.0f;
    s->dayMinutes = 12.0f;
    StartScene(s);
    s->cursorLocked = true;
    active = s;
    Script_Begin();
    char err[256];
    SetGameState(NULL, err, sizeof(err));
    const Project *pj = Project_Get();
    if (pj->hud[0]) UiRun_Open(pj->hud, -1000);
    if (pj->startMenu[0]) UiRun_Open(pj->startMenu, -1000);
}

void Play_End(PlaySession *s)
{
    Script_End();
    if (active == s) active = NULL;
}

// The scene game.load_scene asked for: the scripts stop (on_stop), the file replaces the scene,
// and the scripts of the new scene start with the same game.state
static void SwitchScene(PlaySession *s)
{
    char path[OBJ_NAME], stateErr[256] = "", msg[400] = "";
    snprintf(path, sizeof(path), "%s", s->nextScene);
    s->nextScene[0] = 0;
    char *state = GetGameState(stateErr, sizeof(stateErr));
    Script_End();
    if (!Scene_Load(Data_Path(path))) snprintf(msg, sizeof(msg), "game.load_scene: cannot read the scene %s", path);
    Scene_Sync();
    StartScene(s);
    s->sceneLoads++;
    Script_Begin();             // clears the HUD's error: report after it
    if (Project_Get()->hud[0]) UiRun_Open(Project_Get()->hud, -1000);
    char decodeErr[256] = "";
    SetGameState(state, decodeErr, sizeof(decodeErr));
    free(state);
    if (msg[0]) Script_Log(LOG_ERROR, msg);
    if (stateErr[0]) { snprintf(msg, sizeof(msg), "game.state was not kept: %s", stateErr); Script_Log(LOG_ERROR, msg); }
    if (decodeErr[0]) { snprintf(msg, sizeof(msg), "game.state was not kept: %s", decodeErr); Script_Log(LOG_ERROR, msg); }
    if (Script_Running()) Script_Log(LOG_INFO, TextFormat("Loaded scene %s", path));
}

void Play_Update(PlaySession *s, float dt, bool input)
{
    // UI layouts: a menu may show the mouse, take the keys or pause the game
    bool uiCursor = UiRun_WantsCursor(), uiKeys = UiRun_CapturesInput(), paused = UiRun_Paused();
    bool keys = input && !uiKeys;
    if (input)
    {
        if (IsKeyPressed(KEY_TAB) && !uiCursor) { s->cursorLocked = !s->cursorLocked; if (s->cursorLocked) DisableCursor(); else EnableCursor(); }
        if (uiCursor) { if (IsCursorHidden()) EnableCursor(); }         // a menu always has a visible mouse
        else if (s->uiCursorShown && s->cursorLocked) DisableCursor();  // the menu closed: back to mouse look
        s->uiCursorShown = uiCursor;
    }
    if (input)
    {
        if (IsKeyPressed(KEY_F3)) Profile_Show(!Profile_Shown());               // the profiler overlay
        if (IsKeyPressed(KEY_F4)) DebugDraw_Colliders(!DebugDraw_CollidersOn());  // collider wireframes
    }
    if (keys)
    {
        if (IsKeyPressed(KEY_P)) s->timePaused = !s->timePaused;
        if (IsKeyPressed(KEY_RIGHT_BRACKET)) s->timeOfDay += 1.0f;
        if (IsKeyPressed(KEY_LEFT_BRACKET)) s->timeOfDay -= 1.0f;
    }
    float timeRate = (keys && IsKeyDown(KEY_T)) ? 1.5f : (s->timePaused || paused ? 0.0f : Time_Scale()*24.0f/(fmaxf(s->dayMinutes, 0.1f)*60.0f));
    s->timeOfDay = fmodf(s->timeOfDay + dt*timeRate + 24.0f, 24.0f);
    int hh = (int)s->timeOfDay, mm = (int)((s->timeOfDay - hh)*60);
    UiVar_SetNum("$hour", s->timeOfDay);
    UiVar_SetText("$clock", TextFormat("%02d:%02d", hh, mm));

    bool look = input && s->cursorLocked && !uiCursor;
    Vector2 md = look ? MouseLookDelta() : (Vector2){ 0 };
    s->camYaw -= md.x*0.0028f;
    s->camPitch = Clamp(s->camPitch + md.y*0.0028f, -0.35f, 1.3f);
    if (look) s->camDist = Clamp(s->camDist - GetMouseWheelMove()*0.8f, 2.0f, 60.0f);
    if (fabsf(md.x) + fabsf(md.y) > 0.5f) s->camIdle = 0; else s->camIdle += dt;

    // Node scripts move things; Scene_Sync applies what they changed. Spatial sounds are heard from the camera.
    Audio_SetListener(s->cam.position, Vector3Subtract(s->cam.target, s->cam.position));
    Script_Update(dt, input && s->cursorLocked);
    // the project's pause menu: its input action ("pause") opens it, and closes it again
    const Project *pj = Project_Get();
    int pauseAction = pj->pauseMenu[0] ? Input_ActionIndex("pause") : -1;
    if (pauseAction >= 0 && input && s->cursorLocked && Input_ActionPressed(pauseAction))
    {
        if (UiRun_IsOpen(pj->pauseMenu)) UiRun_Close(pj->pauseMenu);
        else if (!UiRun_CapturesInput()) UiRun_Open(pj->pauseMenu, -1000);   // not over another menu
    }
    if (s->nextScene[0]) SwitchScene(s);
    Profile_Begin("scene sync");
    Scene_Sync();
    Profile_End();

    // Orbit camera: around the followed node, else a free target moved with WASD (Q/E down/up)
    if (s->follow >= 0 && !Scene_Get(s->follow)) s->follow = -1;
    if (s->follow >= 0)
    {
        Vector3 desired = Vector3Add(Scene_WorldPos(s->follow), (Vector3){ 0, 1.5f + s->followOffset.y, 0 });
        Vector3 ahead = { sinf(s->camYaw), 0, cosf(s->camYaw) }, right = { -cosf(s->camYaw), 0, sinf(s->camYaw) };
        desired = Vector3Add(desired, Vector3Add(Vector3Scale(right, s->followOffset.x), Vector3Scale(ahead, s->followOffset.z)));
        s->camTarget = Vector3Lerp(s->camTarget, desired, 1.0f - expf(-18.0f*dt));
        Camera_LockOnAngles(s->camTarget, &s->camYaw, &s->camPitch, dt*Time_Scale());     // camera.lock_on
    }
    else if (keys && s->cursorLocked && !paused)
    {
        Vector3 fwd = { sinf(s->camYaw), 0, cosf(s->camYaw) }, right = { -cosf(s->camYaw), 0, sinf(s->camYaw) };
        Vector3 move = { 0 };
        if (IsKeyDown(KEY_W)) move = Vector3Add(move, fwd);
        if (IsKeyDown(KEY_S)) move = Vector3Subtract(move, fwd);
        if (IsKeyDown(KEY_D)) move = Vector3Add(move, right);
        if (IsKeyDown(KEY_A)) move = Vector3Subtract(move, right);
        if (IsKeyDown(KEY_E)) move.y += 1;
        if (IsKeyDown(KEY_Q)) move.y -= 1;
        float speed = (IsKeyDown(KEY_LEFT_SHIFT) ? 30.0f : 10.0f)*dt;
        if (Vector3Length(move) > 0) s->camTarget = Vector3Add(s->camTarget, Vector3Scale(Vector3Normalize(move), speed));
    }
    Vector3 fwd = { cosf(s->camPitch)*sinf(s->camYaw), -sinf(s->camPitch), cosf(s->camPitch)*cosf(s->camYaw) };
    Vector3 cpos = Vector3Subtract(s->camTarget, Vector3Scale(fwd, s->camDist));
    float ch = Scene_GroundHeight(cpos.x, cpos.z) + 0.4f;
    if (cpos.y < ch) cpos.y = ch;
    if (s->follow >= 0 && Physics_Running())        // in front of walls between the camera and the followed node
    {
        CollisionHit h;
        QueryShape q = { .kind = QSHAPE_SPHERE, .radius = 0.2f };
        float len = Vector3Distance(s->camTarget, cpos);
        if (len > 0.5f && Physics_ShapeCast(&q, s->camTarget, cpos, 0, s->follow, &h))
            cpos = Vector3Lerp(s->camTarget, cpos, fmaxf(h.distance - 0.1f, 0.5f)/len);
    }
    s->cam.position = cpos;
    s->cam.target = s->camTarget;
    s->cam.fovy += (s->fovTarget - s->cam.fovy)*(1.0f - expf(-3.0f*dt));
    Camera_Update(dt, md, &s->cam);                 // a Camera node, blends and shakes (camera.c)
}

// The built-in help and clock (when the game shows no UI layouts of its own)
static void DrawBuiltinHud(const PlaySession *s, int x0, int y0, int sw)
{
    const char *lines[4] = {
        s->follow >= 0 ? "Mouse look   Wheel zoom" : "WASD move   Q/E down/up   Shift fast",
        s->follow >= 0 ? "" : "Mouse look   Wheel zoom",
        "[ ] change hour   T fast-forward   P pause time",
        "Tab mouse   Esc quit   F3 profiler   F4 colliders",
    };
    int panelW = 0;
    for (int i = 0; i < 4; i++) panelW = (int)fmaxf((float)panelW, (float)MeasureText(lines[i], 16) + 28);     // the widest line
    DrawRectangle(x0 + 10, y0 + 10, panelW, 100, Fade(BLACK, 0.45f));
    for (int i = 0, y = y0 + 18; i < 4; i++)
    {
        if (!lines[i][0]) continue;
        DrawText(lines[i], x0 + 22, y, 16, i < 2 ? RAYWHITE : LIGHTGRAY);
        y += 20;
    }
    int hh = (int)s->timeOfDay, mm = (int)((s->timeOfDay - hh)*60);
    DrawText(TextFormat("%02d:%02d%s", hh, mm, s->timePaused ? " (paused)" : ""), x0 + sw - 190, y0 + 16, 26, RAYWHITE);
    DrawFPS(x0 + sw - 100, y0 + 50);
}

void Play_Render(PlaySession *s, Rectangle v)
{
    Env env = Play_SkyEnv(s->timeOfDay);
    Vector3 fwd = Vector3Subtract(s->cam.target, s->cam.position);
    Vector3 flat = Vector3Normalize((Vector3){ fwd.x, 0, fwd.z });
    Play_RenderView(s->cam, v, &env, Vector3Add(s->camTarget, Vector3Scale(flat, 30.0f)));

    int x0 = (int)v.x, y0 = (int)v.y, sw = (int)v.width, sh = (int)v.height;
    if (UiRun_OpenCount() == 0) DrawBuiltinHud(s, x0, y0, sw);
    DebugDraw_RenderText(s->cam, v);            // draw.text labels
    Script_DrawHud(v);
    UiRun_Draw(v);                              // menus and HUD layouts, over the scripts' drawing

    // The latest script error, for a few seconds (the full text is in the log)
    float age;
    const char *err = Script_LastError(&age);
    if (err[0] && age < 8.0f)
    {
        int fs = 18, w = MeasureText(err, fs);
        if (w > sw - 60) w = sw - 60;
        DrawRectangle(x0 + 10, y0 + sh - 48, w + 24, 34, Fade((Color){ 120, 20, 20, 255 }, 0.8f));
        BeginScissorMode(x0 + 10, y0 + sh - 48, w + 24, 34);
        DrawText(err, x0 + 22, y0 + sh - 40, fs, (Color){ 255, 220, 220, 255 });
        EndScissorMode();
    }
    Profile_Draw(v);                            // F3
    Profile_FrameEnd();
}

// ----------------------------------------------------------------------------
// Lua functions, in the table "game"
// ----------------------------------------------------------------------------
static int LuaPlayerPosition(lua_State *L)       // the followed node, else the camera's target
{
    Vector3 p = !active ? (Vector3){ 0 } : Scene_Get(active->follow) ? Scene_WorldPos(active->follow) : active->camTarget;
    Script_PushVec3(L, p);
    return 1;
}
static int LuaHour(lua_State *L) { lua_pushnumber(L, active ? active->timeOfDay : 12); return 1; }
static int LuaSetHour(lua_State *L)
{
    float h = (float)luaL_checknumber(L, 1);
    if (active) active->timeOfDay = fmodf(fmodf(h, 24.0f) + 24.0f, 24.0f);
    return 0;
}
static int LuaFollow(lua_State *L)               // game.follow(node[, distance]); nil: free camera
{
    int id = lua_isnoneornil(L, 1) ? -1 : Script_ToNode(L, 1);
    if (active)
    {
        active->follow = id;
        if (!lua_isnoneornil(L, 2)) active->camDist = Clamp((float)luaL_checknumber(L, 2), 2.0f, 60.0f);
    }
    return 0;
}
static int LuaCameraYaw(lua_State *L)           // the Camera node's when one shows
{
    float yaw = active ? active->camYaw : 0;
    if (active && Camera_Active() >= 0) { Vector3 f = Vector3Subtract(active->cam.target, active->cam.position); yaw = atan2f(f.x, f.z); }
    lua_pushnumber(L, yaw);
    return 1;
}
static int LuaSetCameraYaw(lua_State *L) { float y = (float)luaL_checknumber(L, 1); if (active) active->camYaw = y; return 0; }
static int LuaCameraPitch(lua_State *L) { lua_pushnumber(L, active ? active->camPitch : 0); return 1; }
static int LuaSetCameraPitch(lua_State *L) { float p = (float)luaL_checknumber(L, 1); if (active) active->camPitch = Clamp(p, -0.35f, 1.3f); return 0; }
static int LuaCameraIdle(lua_State *L) { lua_pushnumber(L, active ? active->camIdle : 0); return 1; }
static int LuaSetFollowOffset(lua_State *L)    // game.set_follow_offset(v): x right, y up, z ahead
{
    Vector3 v = Script_ToVec3(L, 1);
    if (active) active->followOffset = (Vector3){ Clamp(v.x, -10, 10), Clamp(v.y, -10, 10), Clamp(v.z, -10, 10) };
    return 0;
}
static int LuaFollowOffset(lua_State *L) { Script_PushVec3(L, active ? active->followOffset : (Vector3){ 0 }); return 1; }
static int LuaSetFov(lua_State *L) { float f = (float)luaL_checknumber(L, 1); if (active) active->fovTarget = Clamp(f, 20.0f, 120.0f); return 0; }

// Asks for a scene switch at the end of this update: true, or false and a message
static int RequestScene(lua_State *L, const char *path)
{
    const char *why = NULL;
    if (!active) why = "no play session is running";
    else if (!path[0]) why = "the scene has no file (it was generated or never saved)";
    else if (strlen(path) >= OBJ_NAME) why = "the path is too long";
    else if (!Data_FileExists(Data_Path(path))) why = "no such file in the project folder";
    if (why)
    {
        lua_pushboolean(L, 0);
        lua_pushfstring(L, "cannot load scene '%s': %s", path, why);
        Script_Log(LOG_WARNING, lua_tostring(L, -1));
        return 2;
    }
    snprintf(active->nextScene, sizeof(active->nextScene), "%s", path);
    lua_pushboolean(L, 1);
    return 1;
}
static int LuaLoadScene(lua_State *L) { return RequestScene(L, luaL_checkstring(L, 1)); }   // game.load_scene(path)
static int LuaReloadScene(lua_State *L) { return RequestScene(L, Scene_Path()); }           // game.reload_scene()
static int LuaScene(lua_State *L) { lua_pushstring(L, Scene_Path()); return 1; }            // game.scene()

void Play_Init(void)
{
    static bool added = false;
    if (added) return;
    Script_AddFunction("game", "player_position", LuaPlayerPosition);
    Script_AddFunction("game", "hour", LuaHour);
    Script_AddFunction("game", "set_hour", LuaSetHour);
    Script_AddFunction("game", "follow", LuaFollow);
    Script_AddFunction("game", "set_follow_offset", LuaSetFollowOffset);
    Script_AddFunction("game", "follow_offset", LuaFollowOffset);
    Script_AddFunction("game", "camera_yaw", LuaCameraYaw);
    Script_AddFunction("game", "set_camera_yaw", LuaSetCameraYaw);
    Script_AddFunction("game", "camera_pitch", LuaCameraPitch);
    Script_AddFunction("game", "set_camera_pitch", LuaSetCameraPitch);
    Script_AddFunction("game", "camera_idle", LuaCameraIdle);
    Script_AddFunction("game", "set_fov", LuaSetFov);
    Script_AddFunction("game", "load_scene", LuaLoadScene);
    Script_AddFunction("game", "reload_scene", LuaReloadScene);
    Script_AddFunction("game", "scene", LuaScene);
    added = true;
}

// ----------------------------------------------------------------------------
// Sample world: a ground slab and a few of the prefabs in game_files/prefabs. Missing prefab
// files are skipped; a project without the sample's prefabs (a new project) gets a starting
// scene instead: a WorldEnvironment and the ground slab.
// ----------------------------------------------------------------------------
static Object *Named(int cls, int parent, const char *name)
{
    Object *o = Scene_Get(Scene_Create(cls, parent));
    if (o) snprintf(o->name, OBJ_NAME, "%s", name);
    return o;
}

static Object *Place(const char *prefab, int parent, const char *name, Vector3 pos, float yaw)
{
    Object *o = Scene_Get(Prefab_Instantiate(prefab, parent));
    if (!o) return NULL;
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    o->rot.y = yaw;
    return o;
}

void Play_DefaultScene(void)
{
    Scene_Clear();
    int root = Named(CLS_NODE3D, -1, "World")->id;

    // Ground: a flat slab with its top at y = 0
    Object *g = Named(CLS_SHAPE, root, "Ground");
    g->pos.y = -0.5f;
    ShapeData *gs = SHAPE_DATA(g);
    gs->size = (Vector3){ 120, 1, 120 };
    gs->color = (Color){ 96, 140, 70, 255 };
    ColliderData *gc = (ColliderData *)Obj_AddComp(g, COMP_COLLIDER);
    if (gc) gc->size = gs->size;
    if (!Data_FileExists(Data_Path("prefabs/house.prefab")))     // not the sample project: a starting scene
    {
        Named(CLS_ENVIRONMENT, root, "Environment");
        Scene_Sync();
        return;
    }

    int scenery = Named(CLS_NODE3D, root, "Scenery")->id;
    Place("prefabs/windmill.prefab", scenery, "Windmill", (Vector3){ 14, 0, -12 }, -40);
    Place("prefabs/house.prefab", scenery, "House1", (Vector3){ -16, 0, -10 }, 30);
    static const Vector3 trees[] = { { -24, 0, 8 }, { -20, 0, 16 }, { 22, 0, 10 }, { 6, 0, -26 }, { -8, 0, -28 }, { 28, 0, -4 } };
    for (int i = 0; i < (int)(sizeof(trees)/sizeof(trees[0])); i++)
        Place(i % 2 ? "prefabs/broadleaf_tree.prefab" : "prefabs/pine_tree.prefab", scenery, TextFormat("Tree%d", i + 1), trees[i], i*47.0f);
    Place("prefabs/rock.prefab", scenery, "Rock1", (Vector3){ 8, 0, 12 }, 20);
    Place("prefabs/bush.prefab", scenery, "Bush1", (Vector3){ -10, 0, 4 }, 0);
    Place("prefabs/flowers.prefab", scenery, "Flowers1", (Vector3){ -6, 0, 10 }, 0);

    int lamps = Named(CLS_NODE3D, root, "StreetLamps")->id;
    for (int i = 0; i < 4; i++) Place("prefabs/street_lamp.prefab", lamps, TextFormat("StreetLamp%d", i + 1), (Vector3){ -15.0f + i*10, 0, 2 }, 0);

    // A stack of crates; the top one overrides its prefab: no collision, and a Script that makes it hop
    int models = Named(CLS_NODE3D, root, "Models")->id;
    static const Vector3 stack[3] = { { 2.4f, 0, 5 }, { 3.6f, 0, 5.1f }, { 3, 1, 5 } };
    for (int k = 0; k < 3; k++)
    {
        Object *o = Place("prefabs/crate.prefab", models, TextFormat("Crate%d", k + 1), stack[k], k == 2 ? 25.0f : k*6.0f);
        if (!o || k < 2) continue;
        if (COLLIDER_DATA(o)) COLLIDER_DATA(o)->enabled = false;
        ScriptData *sd = (ScriptData *)Obj_AddComp(o, COMP_SCRIPT);
        if (sd) snprintf(sd->path, OBJ_NAME, "scripts/hop.lua");
    }

    // A car to drive and the player beside it (both are prefabs moved by their scripts)
    Place("prefabs/car.prefab", root, "Car", (Vector3){ -2, 0, 14 }, -90);
    Place("prefabs/player.prefab", root, "Player", (Vector3){ 1, 0, 12 }, 200);
    Scene_Sync();
}

// A generated world (scripts/world.lua by default), else the sample world
bool Play_GenerateScene(const char *script)
{
    if (script && script[0] && Data_FileExists(Data_Path(script)))
    {
        Scene_Clear();
        double t0 = GetTime();
        if (Script_RunGenerator(script))
        {
            Scene_Sync();
            TraceLog(LOG_INFO, "PLAY: %s built %d nodes in %.1f s", script, Scene_Capacity(), GetTime() - t0);
            return true;
        }
        TraceLog(LOG_WARNING, "PLAY: %s failed; using the sample world", script);
    }
    Play_DefaultScene();
    return false;
}
