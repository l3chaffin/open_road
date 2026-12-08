// Debug drawing (lines, spheres, boxes, points and text over the 3D view, collider wireframes) and the
// profiler (named CPU zones per frame, script costs, and an overlay with the session's counts).
#include "script_internal.h"

// ----------------------------------------------------------------------------
// Debug shapes
// ----------------------------------------------------------------------------
#define MAX_DEBUG_SHAPES 4096
#define MAX_DEBUG_TEXTS  256
#define DEBUG_TEXT_LEN   64
enum { DBG_LINE, DBG_SPHERE, DBG_BOX };

typedef struct DbgShape { int kind; Vector3 a, b; float r; Color c; float left; bool drawn; } DbgShape;
typedef struct DbgText { Vector3 at; Color c; float left; bool drawn; char text[DEBUG_TEXT_LEN]; } DbgText;

static DbgShape shapes[MAX_DEBUG_SHAPES];
static int shapeCount = 0;
static DbgText texts[MAX_DEBUG_TEXTS];
static int textCount = 0;
static bool showColliders = false;

// A free slot: when full, shapes that were drawn and ran out make room first
static DbgShape *NewShape(void)
{
    if (shapeCount >= MAX_DEBUG_SHAPES)
    {
        int j = 0;
        for (int i = 0; i < shapeCount; i++) if (!(shapes[i].drawn && shapes[i].left <= 0)) shapes[j++] = shapes[i];
        shapeCount = j;
        if (shapeCount >= MAX_DEBUG_SHAPES) return NULL;
    }
    return &shapes[shapeCount++];
}

static void AddShape(int kind, Vector3 a, Vector3 b, float r, Color c, float seconds)
{
    DbgShape *s = NewShape();
    if (s) *s = (DbgShape){ kind, a, b, r, c, fmaxf(seconds, 0.0f), false };
}

void DebugDraw_Line(Vector3 a, Vector3 b, Color c, float seconds) { AddShape(DBG_LINE, a, b, 0, c, seconds); }
void DebugDraw_Sphere(Vector3 center, float radius, Color c, float seconds) { AddShape(DBG_SPHERE, center, center, fabsf(radius), c, seconds); }
void DebugDraw_Box(Vector3 center, Vector3 size, Color c, float seconds) { AddShape(DBG_BOX, center, size, 0, c, seconds); }

void DebugDraw_Text(Vector3 at, const char *text, Color c, float seconds)
{
    if (textCount >= MAX_DEBUG_TEXTS)
    {
        int j = 0;
        for (int i = 0; i < textCount; i++) if (!(texts[i].drawn && texts[i].left <= 0)) texts[j++] = texts[i];
        textCount = j;
        if (textCount >= MAX_DEBUG_TEXTS) return;
    }
    DbgText *t = &texts[textCount++];
    *t = (DbgText){ at, c, fmaxf(seconds, 0.0f), false, "" };
    snprintf(t->text, sizeof(t->text), "%s", text ? text : "");
}

void DebugDraw_Colliders(bool on) { showColliders = on; }
bool DebugDraw_CollidersOn(void) { return showColliders; }
int DebugDraw_Count(void) { return shapeCount + textCount; }
void DebugDraw_Clear(void) { shapeCount = textCount = 0; }

void DebugDraw_Tick(float dt)
{
    int j = 0;
    for (int i = 0; i < shapeCount; i++)
    {
        DbgShape *s = &shapes[i];
        if (s->drawn && s->left <= 0) continue;
        if (s->drawn) s->left -= dt;
        shapes[j++] = *s;
    }
    shapeCount = j;
    j = 0;
    for (int i = 0; i < textCount; i++)
    {
        DbgText *t = &texts[i];
        if (t->drawn && t->left <= 0) continue;
        if (t->drawn) t->left -= dt;
        texts[j++] = *t;
    }
    textCount = j;
}

static void DrawColliderWires(void)
{
    static Vector3 pts[256];
    int cap = Scene_Capacity();
    for (int i = 0; i < cap; i++)
    {
        const Object *o = Scene_Get(i);
        const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
        if (!cd || !Scene_EffectiveVisible(i)) continue;
        Color c = !cd->enabled ? (Color){ 150, 150, 150, 160 } : cd->trigger ? (Color){ 255, 215, 70, 255 } : (Color){ 80, 220, 255, 255 };
        int n = Collision_Wireframe(i, pts, 256);
        for (int k = 0; k + 1 < n; k += 2) DrawLine3D(pts[k], pts[k + 1], c);
    }
}

void DebugDraw_Render(void)
{
    if (Render_InShadowPass()) return;
    if (!shapeCount && !showColliders) return;
    rlDrawRenderBatchActive();
    for (int i = 0; i < shapeCount; i++)
    {
        DbgShape *s = &shapes[i];
        s->drawn = true;
        switch (s->kind)
        {
            case DBG_LINE: DrawLine3D(s->a, s->b, s->c); break;
            case DBG_SPHERE: DrawSphereWires(s->a, s->r, 6, 12, s->c); break;
            case DBG_BOX: DrawCubeWiresV(s->a, s->b, s->c); break;
        }
    }
    if (showColliders) DrawColliderWires();
    rlDrawRenderBatchActive();
}

void DebugDraw_RenderText(Camera3D cam, Rectangle view)
{
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    for (int i = 0; i < textCount; i++)
    {
        DbgText *t = &texts[i];
        t->drawn = true;
        if (Vector3DotProduct(Vector3Subtract(t->at, cam.position), fwd) <= 0.1f) continue;    // behind the camera
        Vector2 p = GetWorldToScreenEx(t->at, cam, (int)view.width, (int)view.height);
        int w = MeasureText(t->text, 16);
        int x = (int)(view.x + p.x) - w/2, y = (int)(view.y + p.y) - 8;
        DrawText(t->text, x + 1, y + 1, 16, Fade(BLACK, 0.7f));
        DrawText(t->text, x, y, 16, t->c);
    }
}

// ----------------------------------------------------------------------------
// Profiler
// ----------------------------------------------------------------------------
#define PROFILE_STACK 16
#define PROFILE_SMOOTH 0.08            // weight of the newest frame in the averages (about half a second at 60 fps)

static ProfileZone zones[PROFILE_ZONES];
static int zoneCount = 0;
static struct { int zone; double t0; } stack[PROFILE_STACK];
static int stackDepth = 0;
static int stackOverflow = 0;           // Profile_Begin calls past the stack's depth (their Profile_End is ignored)
static bool shown = false;
static double scriptMs[MAX_SCRIPT_FILES], scriptAvg[MAX_SCRIPT_FILES];
static double lastFrameAt = 0, frameAvg = 0;
static long drawsAvg = 0;

static int ZoneIndex(const char *name)
{
    for (int i = 0; i < zoneCount; i++) if (strcmp(zones[i].name, name) == 0) return i;
    if (zoneCount >= PROFILE_ZONES) return -1;
    ProfileZone *z = &zones[zoneCount];
    memset(z, 0, sizeof(*z));
    snprintf(z->name, sizeof(z->name), "%s", name);
    z->depth = stackDepth;
    return zoneCount++;
}

void Profile_Begin(const char *name)
{
    if (stackDepth >= PROFILE_STACK) { stackOverflow++; return; }
    int z = ZoneIndex(name ? name : "?");
    stack[stackDepth].zone = z;
    stack[stackDepth].t0 = GetTime();
    stackDepth++;
}

void Profile_End(void)
{
    if (stackOverflow > 0) { stackOverflow--; return; }
    if (stackDepth <= 0) return;
    stackDepth--;
    int z = stack[stackDepth].zone;
    if (z >= 0) zones[z].ms += (GetTime() - stack[stackDepth].t0)*1000.0;
}

void Profile_ScriptTime(int fileIndex, double ms)
{
    if (fileIndex >= 0 && fileIndex < MAX_SCRIPT_FILES) scriptMs[fileIndex] += ms;
}

void Profile_FrameEnd(void)
{
    while (stackDepth > 0) Profile_End();       // zones a script left open
    stackOverflow = 0;
    double now = GetTime();
    if (lastFrameAt > 0)
    {
        double f = (now - lastFrameAt)*1000.0;
        frameAvg = frameAvg <= 0 ? f : frameAvg + (f - frameAvg)*PROFILE_SMOOTH;
    }
    lastFrameAt = now;
    for (int i = 0; i < zoneCount; i++)
    {
        zones[i].avg += (zones[i].ms - zones[i].avg)*PROFILE_SMOOTH;
        zones[i].ms = 0;
    }
    for (int i = 0; i < MAX_SCRIPT_FILES; i++)
    {
        scriptAvg[i] += (scriptMs[i] - scriptAvg[i])*PROFILE_SMOOTH;
        scriptMs[i] = 0;
    }
    if (shown) drawsAvg = Render_TakeDrawCount();      // only while shown: player.exe's benchmark reads it too
}

int Profile_Zones(const ProfileZone **out) { if (out) *out = zones; return zoneCount; }

double Profile_ZoneAvg(const char *name)
{
    for (int i = 0; i < zoneCount; i++) if (strcmp(zones[i].name, name) == 0) return zones[i].avg;
    return 0;
}

void Profile_Show(bool on) { shown = on; }
bool Profile_Shown(void) { return shown; }

int Profile_TopScripts(const char **names, double *ms, int max)
{
    int n = 0;
    for (int f = 0; f < MAX_SCRIPT_FILES; f++)
    {
        if (scriptAvg[f] < 0.0005 || !scriptFiles[f].path[0] || max <= 0) continue;
        if (n < max) n++;
        else if (scriptAvg[f] <= ms[n - 1]) continue;
        ms[n - 1] = scriptAvg[f];                   // the new one replaces the last, then moves up (largest first)
        names[n - 1] = scriptFiles[f].path;
        for (int k = n - 1; k > 0 && ms[k - 1] < ms[k]; k--)
        {
            double tm = ms[k]; ms[k] = ms[k - 1]; ms[k - 1] = tm;
            const char *tn = names[k]; names[k] = names[k - 1]; names[k - 1] = tn;
        }
    }
    return n;
}

void Profile_Draw(Rectangle view)
{
    if (!shown) return;
    int fs = 15, lh = 18, w = 300;
    int x = (int)(view.x + view.width) - w - 10, y = (int)view.y + 84;
    const char *top[5]; double topMs[5];
    int nTop = Profile_TopScripts(top, topMs, 5);
    int rows = 2 + zoneCount + 1 + 5 + (nTop ? 1 + nTop : 0);
    DrawRectangle(x, y, w, rows*lh + 14, Fade(BLACK, 0.6f));
    int cy = y + 7, cx = x + 10;
    double budget = 1000.0/60.0;
    DrawText(TextFormat("Frame %.2f ms  (%d fps)", frameAvg, frameAvg > 0 ? (int)(1000.0/frameAvg + 0.5) : 0), cx, cy, fs, RAYWHITE); cy += lh;
    DrawText("CPU ms per frame (bar: 1/60 s)", cx, cy, 12, LIGHTGRAY); cy += lh;
    for (int i = 0; i < zoneCount; i++)
    {
        const ProfileZone *z = &zones[i];
        int indent = z->depth*10;
        DrawText(z->name, cx + indent, cy, fs, RAYWHITE);
        DrawText(TextFormat("%.2f", z->avg), cx + 140, cy, fs, RAYWHITE);
        float bw = (float)Clamp((float)(z->avg/budget), 0.0f, 1.0f)*(w - 200);
        Color bc = z->avg > budget*0.5 ? (Color){ 240, 100, 90, 255 } : z->avg > budget*0.2 ? (Color){ 240, 190, 90, 255 } : (Color){ 110, 200, 120, 255 };
        DrawRectangle(cx + 185, cy + 3, (int)bw, lh - 8, bc);
        cy += lh;
    }
    cy += lh/2;
    lua_State *S = Script_State();
    int luaKb = S ? lua_gc(S, LUA_GCCOUNT, 0) : 0;
    DrawText(TextFormat("Draw calls %ld   Nodes %d", drawsAvg, Scene_Capacity()), cx, cy, fs, LIGHTGRAY); cy += lh;
    int ig, in, id;
    Scene_InstanceStats(&ig, &in, &id);
    DrawText(TextFormat("Instanced %d in %d groups (drawn %d)", in, ig, id), cx, cy, fs, LIGHTGRAY); cy += lh;
    DrawText(TextFormat("Scripts %d   Tasks %d", Script_InstanceCount(), Script_TaskCount()), cx, cy, fs, LIGHTGRAY); cy += lh;
    DrawText(TextFormat("Bodies %d   Particles %d", Physics_BodyCount(), Particles_Total()), cx, cy, fs, LIGHTGRAY); cy += lh;
    DrawText(TextFormat("Lua memory %d KB   Time x%.2f", luaKb, Time_Scale()), cx, cy, fs, LIGHTGRAY); cy += lh;
    if (nTop)
    {
        DrawText("Slowest scripts (ms)", cx, cy, 12, LIGHTGRAY); cy += lh;
        for (int i = 0; i < nTop; i++)
        {
            DrawText(TextFormat("%.2f  %s", topMs[i], GetFileName(top[i])), cx, cy, fs, RAYWHITE);
            cy += lh;
        }
    }
}

// ----------------------------------------------------------------------------
// Lua: the "draw" and "profiler" tables
// ----------------------------------------------------------------------------
static Color OptColor(lua_State *S, int idx, Color def) { return lua_isnoneornil(S, idx) ? def : Script_ToColor(S, idx); }
static float OptSeconds(lua_State *S, int idx) { return (float)luaL_optnumber(S, idx, 0); }
#define DEBUG_YELLOW (Color){ 255, 220, 60, 255 }

static int LLine(lua_State *S) { DebugDraw_Line(Script_ToVec3(S, 1), Script_ToVec3(S, 2), OptColor(S, 3, DEBUG_YELLOW), OptSeconds(S, 4)); return 0; }
static int LRay(lua_State *S)
{
    Vector3 o = Script_ToVec3(S, 1);
    DebugDraw_Line(o, Vector3Add(o, Script_ToVec3(S, 2)), OptColor(S, 3, DEBUG_YELLOW), OptSeconds(S, 4));
    return 0;
}
static int LSphere(lua_State *S) { DebugDraw_Sphere(Script_ToVec3(S, 1), (float)luaL_checknumber(S, 2), OptColor(S, 3, DEBUG_YELLOW), OptSeconds(S, 4)); return 0; }
static int LBox(lua_State *S) { DebugDraw_Box(Script_ToVec3(S, 1), Script_ToVec3(S, 2), OptColor(S, 3, DEBUG_YELLOW), OptSeconds(S, 4)); return 0; }
static int LPoint(lua_State *S)
{
    Vector3 p = Script_ToVec3(S, 1);
    Color c = OptColor(S, 2, DEBUG_YELLOW);
    float s = OptSeconds(S, 3), h = 0.15f;
    DebugDraw_Line(Vector3Add(p, (Vector3){ -h, 0, 0 }), Vector3Add(p, (Vector3){ h, 0, 0 }), c, s);
    DebugDraw_Line(Vector3Add(p, (Vector3){ 0, -h, 0 }), Vector3Add(p, (Vector3){ 0, h, 0 }), c, s);
    DebugDraw_Line(Vector3Add(p, (Vector3){ 0, 0, -h }), Vector3Add(p, (Vector3){ 0, 0, h }), c, s);
    return 0;
}
static int LText(lua_State *S) { DebugDraw_Text(Script_ToVec3(S, 1), luaL_tolstring(S, 2, NULL), OptColor(S, 3, RAYWHITE), OptSeconds(S, 4)); return 0; }
static int LColliders(lua_State *S) { DebugDraw_Colliders(lua_toboolean(S, 1)); return 0; }

static int LShow(lua_State *S) { Profile_Show(lua_isnoneornil(S, 1) ? !Profile_Shown() : lua_toboolean(S, 1)); return 0; }
static int LBegin(lua_State *S) { Profile_Begin(luaL_checkstring(S, 1)); return 0; }
static int LFinish(lua_State *S) { (void)S; Profile_End(); return 0; }

void DebugDraw_OpenLua(lua_State *S)
{
    static const luaL_Reg drawFns[] = { { "line", LLine }, { "ray", LRay }, { "sphere", LSphere }, { "box", LBox },
        { "point", LPoint }, { "text", LText }, { "colliders", LColliders }, { NULL, NULL } };
    static const luaL_Reg profFns[] = { { "show", LShow }, { "begin", LBegin }, { "finish", LFinish }, { NULL, NULL } };
    Script_SetFuncs(S, "draw", drawFns);
    Script_SetFuncs(S, "profiler", profFns);
}
