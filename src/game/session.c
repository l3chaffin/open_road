// Game session: follow camera, lighting environment, HUD and the game's Lua functions.
// The player and the cars are scripted nodes (prefabs); see game_files/scripts.
// Used by the standalone game and by the editor's "Play in Viewport" mode.
#include "game.h"
#include "lua.h"
#include "lauxlib.h"

static GameSession *active = NULL;      // the running session, for the game's Lua functions

Env Game_MakeEnv(float hour)
{
    const EnvData *eo = Game_Environment();
    float sunMul = eo ? eo->sunIntensity : 1.0f, ambMul = eo ? eo->ambientIntensity : 1.0f;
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
    e.sunColor = Vector3Scale(Vector3Add(Vector3Scale(sunC, sunI), Vector3Scale(moon, moonI)), sunMul);

    Vector3 skyTopDay = { 0.22f, 0.48f, 0.92f }, skyTopWarm = { 0.30f, 0.32f, 0.62f }, skyTopNight = { 0.015f, 0.025f, 0.07f };
    Vector3 horDay = { 0.70f, 0.84f, 0.98f }, horWarm = { 1.0f, 0.62f, 0.36f }, horNight = { 0.05f, 0.07f, 0.14f };
    Vector3 top = Vector3Lerp(skyTopDay, skyTopWarm, warm*day);
    Vector3 hor = Vector3Lerp(horDay, horWarm, warm*day);
    e.skyTop = Vector3Lerp(skyTopNight, top, day);
    e.skyHorizon = Vector3Lerp(horNight, hor, day);
    e.fogColor = e.skyHorizon;
    e.fogDensity = eo ? eo->fogDensity : 0.0021f;

    Vector3 ambDay = { 0.26f, 0.33f, 0.46f }, ambWarm = { 0.32f, 0.24f, 0.28f }, ambNight = { 0.018f, 0.024f, 0.05f };
    e.ambSky = Vector3Scale(Vector3Lerp(ambNight, Vector3Lerp(ambDay, ambWarm, warm), day), ambMul);
    Vector3 gDay = { 0.16f, 0.15f, 0.10f }, gNight = { 0.015f, 0.015f, 0.02f };
    e.ambGround = Vector3Scale(Vector3Lerp(gNight, gDay, day), ambMul);
    e.time = (float)GetTime();
    return e;
}

static Color FromV3(Vector3 v) { return (Color){ (unsigned char)Clamp(v.x*255, 0, 255), (unsigned char)Clamp(v.y*255, 0, 255), (unsigned char)Clamp(v.z*255, 0, 255), 255 }; }


static void DrawWorld(const Env *env, Vector3 camPos)
{
    World_DrawOpaque();
    Scene_Draw(camPos, SmoothStep01(0.25f, 0.7f, env->night));     // also runs the Character and Car draw hooks
    World_DrawTransparent(env->night);
}

// Shadow pass + sky + lit 3D scene into the given screen rectangle
void Game_RenderView(Camera3D cam, Rectangle view, Env *env, Vector3 shadowCenter)
{
    Car_AddLights(env);
    Scene_AddLights(env, shadowCenter, SmoothStep01(0.25f, 0.7f, env->night), 160);    // Light nodes (street lamps)

    Render_ShadowBegin(shadowCenter, env->sunDir);
    DrawWorld(env, cam.position);
    Render_ShadowEnd();

    DrawRectangleRec(view, FromV3(env->skyHorizon));
    DrawRectangleGradientV((int)view.x, (int)view.y, (int)view.width, (int)(view.height*0.55f), FromV3(env->skyTop), FromV3(env->skyHorizon));

    Render_SetViewport(view);
    Render_MainBegin(cam, env);
    {
        Vector3 toSun = env->toSun;
        if (toSun.y > -0.1f)
            DrawSphere(Vector3Add(cam.position, Vector3Scale(toSun, 1500.0f)), 45.0f,
                       FromV3(Vector3Lerp((Vector3){ 1, 0.98f, 0.9f }, (Vector3){ 1, 0.6f, 0.3f }, 1 - SmoothStep01(0.0f, 0.4f, toSun.y))));
        if (toSun.y < 0.1f)
            DrawSphere(Vector3Add(cam.position, Vector3Scale(Vector3Negate(toSun), 1500.0f)), 30.0f, (Color){ 225, 230, 245, 255 });
        DrawWorld(env, cam.position);
    }
    Render_MainEnd();
    Render_ClearViewport();
}

// ----------------------------------------------------------------------------
// Session
// ----------------------------------------------------------------------------
// The followed node's Car component, or NULL (then the camera follows someone on foot)
static CarData *FollowedCar(const GameSession *g) { Object *o = Scene_Get(g->follow); return o ? CAR_DATA(o) : NULL; }

// Until a script calls game.follow: the first character, else the first car
static int DefaultFollow(void)
{
    int id = Scene_FindComp(COMP_CHARACTER);
    return id >= 0 ? id : Scene_FindComp(COMP_CAR);
}

static int NearbyCar(Vector3 p, float range)
{
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        if (o && CAR_DATA(o) && Scene_EffectiveVisible(i) && Vector3Distance(Scene_WorldPos(i), p) < range) return i;
    }
    return -1;
}

void Game_Begin(GameSession *g)
{
    memset(g, 0, sizeof(*g));
    Scene_Sync();
    float roadYaw = 0;
    Vector3 start = World_RoadStart(&roadYaw);
    g->follow = DefaultFollow();
    const Object *f = Scene_Get(g->follow);

    const EnvData *eo = Game_Environment();
    g->timeOfDay = eo ? eo->startHour : 16.3f;
    g->timePaused = eo ? !eo->timeFlows : false;

    g->camYaw = f ? f->rot.y*DEG2RAD : roadYaw;
    g->camPitch = 0.28f; g->camDist = 6.0f;
    g->camTarget = Vector3Add(f ? Scene_WorldPos(g->follow) : start, (Vector3){ 0, 1.6f, 0 });
    g->cam.up = (Vector3){ 0, 1, 0 };
    g->cam.fovy = 60.0f;
    g->cam.projection = CAMERA_PERSPECTIVE;
    g->cam.target = g->camTarget;
    g->cam.position = Vector3Subtract(g->camTarget, (Vector3){ sinf(g->camYaw)*6, -2, cosf(g->camYaw)*6 });
    g->cursorLocked = true;
    active = g;
    Character_ResetAnimation();
    Script_Begin();
}

void Game_End(GameSession *g)
{
    Script_End();
    if (active == g) active = NULL;
}

void Game_Update(GameSession *g, float dt, bool input)
{
    const EnvData *eo = Game_Environment();
    float dayMin = eo ? fmaxf(eo->dayMinutes, 0.1f) : 12.0f;

    if (input)
    {
        if (IsKeyPressed(KEY_TAB)) { g->cursorLocked = !g->cursorLocked; if (g->cursorLocked) DisableCursor(); else EnableCursor(); }
        if (IsKeyPressed(KEY_P)) g->timePaused = !g->timePaused;
        if (IsKeyPressed(KEY_RIGHT_BRACKET)) g->timeOfDay += 1.0f;
        if (IsKeyPressed(KEY_LEFT_BRACKET)) g->timeOfDay -= 1.0f;
    }
    float timeRate = (input && IsKeyDown(KEY_T)) ? 1.5f : (g->timePaused ? 0.0f : 24.0f/(dayMin*60.0f));
    g->timeOfDay = fmodf(g->timeOfDay + dt*timeRate + 24.0f, 24.0f);

    Vector2 md = (input && g->cursorLocked) ? MouseLookDelta() : (Vector2){ 0 };
    g->camYaw -= md.x*0.0028f;
    g->camPitch = Clamp(g->camPitch + md.y*0.0028f, -0.35f, 1.3f);
    if (input) g->camDist = Clamp(g->camDist - GetMouseWheelMove()*0.8f, 3.0f, 18.0f);
    if (fabsf(md.x) + fabsf(md.y) > 0.5f) g->camIdle = 0; else g->camIdle += dt;

    // Node scripts move the player and the cars; Scene_Sync applies what they changed
    Script_Update(dt, input && g->cursorLocked);
    Scene_Sync();
    Character_Animate(dt);

    // Follow camera
    if (!Scene_Get(g->follow)) g->follow = DefaultFollow();
    const Object *f = Scene_Get(g->follow);
    const CarData *car = FollowedCar(g);
    if (f)
    {
        Vector3 desired = Vector3Add(Scene_WorldPos(g->follow), (Vector3){ 0, car ? 1.35f : 1.55f, 0 });
        if (car && g->camIdle > 1.2f && fabsf(car->speed) > 1.5f)
        {
            float yaw = f->rot.y*DEG2RAD;
            float wantYaw = car->speed >= 0 ? yaw : yaw + PI;
            g->camYaw += AngleWrap(wantYaw - g->camYaw)*(1.0f - expf(-2.5f*dt));
            g->camPitch += (0.22f - g->camPitch)*(1.0f - expf(-1.5f*dt));
        }
        g->camTarget = Vector3Lerp(g->camTarget, desired, 1.0f - expf(-(car ? 14.0f : 18.0f)*dt));
    }
    Vector3 fwd = { cosf(g->camPitch)*sinf(g->camYaw), -sinf(g->camPitch), cosf(g->camPitch)*cosf(g->camYaw) };
    Vector3 cpos = Vector3Subtract(g->camTarget, Vector3Scale(fwd, g->camDist));
    float ch = World_Height(cpos.x, cpos.z) + 0.6f;
    if (cpos.y < ch) cpos.y = ch;
    g->cam.position = cpos;
    g->cam.target = g->camTarget;
    float fovT = car ? 60.0f + Clamp(fabsf(car->speed) - 15.0f, 0, 35)*0.35f : 60.0f;
    g->cam.fovy += (fovT - g->cam.fovy)*(1.0f - expf(-3.0f*dt));
}

void Game_Render(GameSession *g, Rectangle v)
{
    Env env = Game_MakeEnv(g->timeOfDay);
    Vector3 fwd = Vector3Subtract(g->cam.target, g->cam.position);
    Vector3 flat = Vector3Normalize((Vector3){ fwd.x, 0, fwd.z });
    Vector3 shadowCenter = Vector3Add(g->camTarget, Vector3Scale(flat, 40.0f));
    Game_RenderView(g->cam, v, &env, shadowCenter);

    // HUD
    int x0 = (int)v.x, y0 = (int)v.y, sw = (int)v.width, sh = (int)v.height;
    const CarData *car = FollowedCar(g);
    bool driving = car != NULL;
    Vector3 fp = Scene_Get(g->follow) ? Scene_WorldPos(g->follow) : g->camTarget;
    int panelW = MeasureText("[ ] change hour   T fast-forward   P pause time", 16) + 28;   // widest line
    DrawRectangle(x0 + 10, y0 + 10, panelW, driving ? 150 : 130, Fade(BLACK, 0.45f));
    DrawText(driving ? "DRIVING" : "ON FOOT", x0 + 22, y0 + 18, 20, driving ? ORANGE : SKYBLUE);
    if (driving)
    {
        DrawText("W/S throttle/brake   A/D steer", x0 + 22, y0 + 46, 16, RAYWHITE);
        DrawText("Space handbrake   H headlights   C paint", x0 + 22, y0 + 66, 16, RAYWHITE);
        DrawText("E exit (when slow)   Mouse look", x0 + 22, y0 + 86, 16, RAYWHITE);
    }
    else
    {
        DrawText("WASD move   Shift run   Space jump", x0 + 22, y0 + 46, 16, RAYWHITE);
        DrawText("Mouse look   Wheel zoom   E enter car", x0 + 22, y0 + 66, 16, RAYWHITE);
    }
    DrawText("[ ] change hour   T fast-forward   P pause time", x0 + 22, y0 + (driving ? 106 : 86), 16, LIGHTGRAY);
    DrawText("Tab release mouse   Esc quit", x0 + 22, y0 + (driving ? 126 : 106), 16, LIGHTGRAY);

    int hh = (int)g->timeOfDay, mm = (int)((g->timeOfDay - hh)*60);
    DrawText(TextFormat("%02d:%02d%s", hh, mm, g->timePaused ? " (paused)" : ""), x0 + sw - 190, y0 + 16, 26, RAYWHITE);
    DrawFPS(x0 + sw - 100, y0 + 50);

    const Object *fo = Scene_Get(g->follow);
    if (!driving && fo && CHARACTER_DATA(fo) && NearbyCar(fp, 3.8f) >= 0)
    {
        const char *msg = "Press E to drive";
        int w = MeasureText(msg, 28);
        DrawRectangle(x0 + sw/2 - w/2 - 14, y0 + sh - 130, w + 28, 44, Fade(BLACK, 0.5f));
        DrawText(msg, x0 + sw/2 - w/2, y0 + sh - 122, 28, RAYWHITE);
    }
    if (driving)
    {
        float cx = x0 + sw - 130.0f, cy = y0 + sh - 120.0f;
        int kmh = (int)(fabsf(car->speed)*3.6f + 0.5f);
        DrawCircle((int)cx, (int)cy, 95, Fade(BLACK, 0.45f));
        DrawCircleLines((int)cx, (int)cy, 95, Fade(RAYWHITE, 0.6f));
        float frac = Clamp(fabsf(car->speed)*3.6f/200.0f, 0, 1);
        float ang = (135 + frac*270)*DEG2RAD;
        DrawLineEx((Vector2){ cx, cy }, (Vector2){ cx + cosf(ang)*80, cy + sinf(ang)*80 }, 4, (Color){ 255, 90, 40, 255 });
        for (int i = 0; i <= 10; i++)
        {
            float t = (135 + i*27)*DEG2RAD;
            DrawLineEx((Vector2){ cx + cosf(t)*82, cy + sinf(t)*82 }, (Vector2){ cx + cosf(t)*93, cy + sinf(t)*93 }, 2, RAYWHITE);
        }
        const char *s = TextFormat("%d", kmh);
        DrawText(s, (int)cx - MeasureText(s, 36)/2, (int)cy + 20, 36, RAYWHITE);
        DrawText("km/h", (int)cx - 18, (int)cy + 58, 16, LIGHTGRAY);
        if (car->airborne) DrawText("AIRBORNE!", x0 + sw/2 - MeasureText("AIRBORNE!", 34)/2, y0 + 70, 34, ORANGE);
        if (World_RoadDistance(fp.x, fp.z) > ROAD_HALF_WIDTH + 1.3f) DrawText("OFF-ROAD", (int)cx - 45, (int)cy - 130, 20, (Color){ 230, 190, 120, 255 });
    }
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
}

// ----------------------------------------------------------------------------
// Startup
// ----------------------------------------------------------------------------
// Lua functions the game adds to the engine's scripting API, in a table named "game"
static int LuaPlayerPosition(lua_State *L)       // game.player_position(): the followed node (the player, or the car being driven)
{
    Vector3 p = (active && Scene_Get(active->follow)) ? Scene_WorldPos(active->follow) : (Vector3){ 0 };
    Script_PushVec3(L, p);
    return 1;
}
static int LuaIsDriving(lua_State *L) { lua_pushboolean(L, active && FollowedCar(active)); return 1; }
static int LuaCarSpeed(lua_State *L)             // m/s of the car being driven; 0 on foot
{
    const CarData *c = active ? FollowedCar(active) : NULL;
    lua_pushnumber(L, c ? fabsf(c->speed) : 0);
    return 1;
}
static int LuaHour(lua_State *L) { lua_pushnumber(L, active ? active->timeOfDay : 12); return 1; }
static int LuaSetHour(lua_State *L)
{
    float h = (float)luaL_checknumber(L, 1);
    if (active) active->timeOfDay = fmodf(fmodf(h, 24.0f) + 24.0f, 24.0f);
    return 0;
}
static int LuaFollow(lua_State *L)               // game.follow(node[, distance]): the camera follows node
{
    int id = Script_ToNode(L, 1);
    if (active)
    {
        active->follow = id;
        if (!lua_isnoneornil(L, 2)) active->camDist = Clamp((float)luaL_checknumber(L, 2), 3.0f, 18.0f);
    }
    return 0;
}
static int LuaCameraYaw(lua_State *L) { lua_pushnumber(L, active ? active->camYaw : 0); return 1; }   // radians; 0 looks along +Z
static int LuaRoadDistance(lua_State *L)
{
    lua_pushnumber(L, World_RoadDistance((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2)));
    return 1;
}
void Game_Init(void)
{
    Classes_Register();
    World_Init();
    Classes_WriteDefaultPrefabs();
    static bool added = false;
    if (!added)
    {
        Script_AddFunction("game", "player_position", LuaPlayerPosition);
        Script_AddFunction("game", "is_driving", LuaIsDriving);
        Script_AddFunction("game", "car_speed", LuaCarSpeed);
        Script_AddFunction("game", "hour", LuaHour);
        Script_AddFunction("game", "set_hour", LuaSetHour);
        Script_AddFunction("game", "follow", LuaFollow);
        Script_AddFunction("game", "camera_yaw", LuaCameraYaw);
        Script_AddFunction("game", "road_distance", LuaRoadDistance);        added = true;
    }
}

void Game_Shutdown(void) { World_Shutdown(); }

// ----------------------------------------------------------------------------
// Game module: how the editor hosts this game
// ----------------------------------------------------------------------------
static GameSession playSession;

// Editor viewport: the world at the given hour. Characters and cars draw themselves where
// their nodes stand (their components' draw hooks).
static void RenderEditorView(Camera3D cam, Rectangle view, float hour)
{
    Env e = Game_MakeEnv(hour);
    Game_RenderView(cam, view, &e, cam.target);
}
static float DefaultPreviewHour(void) { const EnvData *e = Game_Environment(); return e ? e->startHour : 16.3f; }
static void PlayBegin(void) { Game_Begin(&playSession); }
static void PlayEnd(void) { Game_End(&playSession); }
static void PlayUpdate(float dt, bool input) { Game_Update(&playSession, dt, input); }
static void PlayRender(Rectangle view) { Game_Render(&playSession, view); }
static bool PlayCursorLocked(void) { return playSession.cursorLocked; }
static void PlaySetCursorLocked(bool locked) { playSession.cursorLocked = locked; }

static const GameModule module = {
    .name = "Open Road",
    .exeName = "game.exe",
    .sceneFile = SCENE_FILE,
    .focusClass = "Car",                // the Car component: the editor opens looking at the car
    .init = Game_Init,
    .shutdown = Game_Shutdown,
    .generateDefaultScene = Classes_GenerateDefault,
    .defaultPreviewHour = DefaultPreviewHour,
    .renderEditorView = RenderEditorView,
    .playBegin = PlayBegin,
    .playUpdate = PlayUpdate,
    .playRender = PlayRender,
    .playCursorLocked = PlayCursorLocked,
    .playSetCursorLocked = PlaySetCursorLocked,
    .playEnd = PlayEnd,
};

const GameModule *GameModule_Get(void) { return &module; }
