// UI layouts in play sessions: the open layouts, their actions and scripts, the Lua table "ui" and
// the UICanvas component. Layout data and drawing are in ui_layout.c and ui_draw.c.
#include "script_internal.h"

typedef struct OpenUi {
    bool used;
    char path[OBJ_NAME];
    UiLayout *l;                // the open copy (ui.show and friends change it)
    UiDrawState st;
    int layer;
    long seq;                   // opening order: later on top within a layer
    int env;                    // registry ref of the layout script's environment, LUA_NOREF: none
    int openedFrame;            // UiRun_Draw count when opened: keys that opened it do not also press its widgets
} OpenUi;

static OpenUi opened[UI_MAX_OPEN];
static long seqCounter = 0;
static bool quitRequested = false;
static bool uiInput = true;     // the host passes input (Script_Update)
static int drawFrame = 0;

typedef struct PendingAction { char path[OBJ_NAME], widget[UI_NAME], action[UI_ACTION]; double value; } PendingAction;
#define MAX_PENDING 32
static PendingAction pending[MAX_PENDING];
static int pendingCount = 0;

static OpenUi *FindOpen(const char *path)
{
    for (int i = 0; i < UI_MAX_OPEN; i++) if (opened[i].used && !strcmp(opened[i].path, path)) return &opened[i];
    return NULL;
}

static void Report(int level, const char *fmt, const char *a, const char *b)
{
    char m[640];
    snprintf(m, sizeof(m), fmt, a, b);
    if (level == LOG_ERROR) Script_ReportError(-1, m);
    else Script_Log(level, m);
}

// Calls fn of an open layout's script with (path, extra number if given); false if it has no such function
static bool CallLayoutFn(OpenUi *o, const char *fn, int nargs)
{
    lua_State *S = Script_State();
    if (!S || o->env == LUA_NOREF) { if (S) lua_pop(S, nargs); return false; }
    lua_rawgeti(S, LUA_REGISTRYINDEX, o->env);
    lua_getfield(S, -1, fn);
    lua_remove(S, -2);
    if (!lua_isfunction(S, -1)) { lua_pop(S, 1 + nargs); return false; }
    lua_insert(S, -1 - nargs);
    char err[256];
    if (!Script_PCall(S, nargs, err, sizeof(err))) Report(LOG_ERROR, "%s (in the UI script of %s)", err, o->path);
    return true;
}

static void CallHook(OpenUi *o, const char *fn, bool withDt, float dt)
{
    lua_State *S = Script_State();
    if (!S || o->env == LUA_NOREF) return;
    lua_pushstring(S, o->path);
    if (withDt) lua_pushnumber(S, dt);
    CallLayoutFn(o, fn, withDt ? 2 : 1);
    lua_settop(S, 0);
}

bool UiRun_Open(const char *path, int layer)
{
    if (!path || !path[0]) return false;
    OpenUi *o = FindOpen(path);
    if (o) return true;                 // already open
    for (int i = 0; i < UI_MAX_OPEN && !o; i++) if (!opened[i].used) o = &opened[i];
    if (!o) { Report(LOG_WARNING, "cannot open %s: %s layouts are open already", path, TextFormat("%d", UI_MAX_OPEN)); return false; }
    UiLayout *l = (UiLayout *)malloc(sizeof(UiLayout));
    if (!l) return false;
    char err[256];
    if (!UiLayout_Load(l, path, err, sizeof(err))) { Report(LOG_WARNING, "UI: %s%s", err, ""); free(l); return false; }
    if (err[0]) Report(LOG_WARNING, "UI %s: %s", path, err);
    memset(o, 0, sizeof(*o));
    o->used = true;
    snprintf(o->path, OBJ_NAME, "%s", path);
    o->l = l;
    UiDrawState_Init(&o->st);
    o->layer = layer < -999 ? l->layer : layer;
    o->seq = ++seqCounter;
    o->env = LUA_NOREF;
    o->openedFrame = drawFrame;
    lua_State *S = Script_State();
    if (S && l->script[0])
    {
        o->env = Script_RunFileIn(S, l->script, err, sizeof(err));
        if (o->env == LUA_NOREF) Report(LOG_ERROR, "%s (the UI script of %s)", err, path);
    }
    CallHook(o, "on_open", false, 0);
    return true;
}

static void CloseSlot(OpenUi *o)
{
    if (!o->used) return;
    CallHook(o, "on_close", false, 0);
    lua_State *S = Script_State();
    if (S && o->env != LUA_NOREF) luaL_unref(S, LUA_REGISTRYINDEX, o->env);
    free(o->l);
    memset(o, 0, sizeof(*o));
}

void UiRun_Close(const char *path) { OpenUi *o = path ? FindOpen(path) : NULL; if (o) CloseSlot(o); }
void UiRun_CloseAll(void) { for (int i = 0; i < UI_MAX_OPEN; i++) CloseSlot(&opened[i]); }
bool UiRun_IsOpen(const char *path) { return path && FindOpen(path) != NULL; }
void UiRun_Toggle(const char *path) { if (UiRun_IsOpen(path)) UiRun_Close(path); else UiRun_Open(path, -1000); }
int UiRun_OpenCount(void) { int n = 0; for (int i = 0; i < UI_MAX_OPEN; i++) n += opened[i].used; return n; }
UiLayout *UiRun_Layout(const char *path) { OpenUi *o = path ? FindOpen(path) : NULL; return o ? o->l : NULL; }
bool UiRun_QuitRequested(void) { return quitRequested; }

static bool Any(int what)
{
    for (int i = 0; i < UI_MAX_OPEN; i++)
        if (opened[i].used && ((what == 0 && opened[i].l->pause) || (what == 1 && opened[i].l->modal) || (what == 2 && opened[i].l->cursor))) return true;
    return false;
}
bool UiRun_Paused(void) { return Any(0); }
bool UiRun_CapturesInput(void) { return Any(1); }
bool UiRun_WantsCursor(void) { return Any(2); }

// Open layouts bottom to top
static int Sorted(int *out)
{
    int n = 0;
    for (int i = 0; i < UI_MAX_OPEN; i++) if (opened[i].used) out[n++] = i;
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0; b--)
        {
            OpenUi *x = &opened[out[b - 1]], *y = &opened[out[b]];
            if (x->layer > y->layer || (x->layer == y->layer && x->seq > y->seq)) { int t = out[b]; out[b] = out[b - 1]; out[b - 1] = t; }
            else break;
        }
    return n;
}

static void Queue(const char *path, const char *widget, const char *action, double value)
{
    if (!action || !action[0] || pendingCount >= MAX_PENDING) return;
    PendingAction *p = &pending[pendingCount++];
    snprintf(p->path, OBJ_NAME, "%s", path);
    snprintf(p->widget, UI_NAME, "%s", widget);
    snprintf(p->action, UI_ACTION, "%s", action);
    p->value = value;
}

// Calls game.<fn>(arg) if the game table has it (Play adds it); false if not
static bool CallGame(const char *fn, const char *arg)
{
    lua_State *S = Script_State();
    if (!S) return false;
    if (lua_getglobal(S, "game") != LUA_TTABLE) { lua_settop(S, 0); return false; }
    lua_getfield(S, -1, fn);
    if (!lua_isfunction(S, -1)) { lua_settop(S, 0); return false; }
    int n = 0;
    if (arg) { lua_pushstring(S, arg); n = 1; }
    char err[256];
    if (!Script_PCall(S, n, err, sizeof(err))) Report(LOG_ERROR, "%s (game.%s from a UI action)", err, fn);
    lua_settop(S, 0);
    return true;
}

static void RunOne(const char *path, const char *widget, const char *a, double value)
{
    const char *arg = strchr(a, ':');
    char verb[24];
    int vn = arg ? (int)(arg - a) : (int)strlen(a);
    if (vn > 23) vn = 23;
    memcpy(verb, a, vn); verb[vn] = 0;
    if (arg) arg++;
    if (!strcmp(verb, "close")) UiRun_Close(arg && arg[0] ? arg : path);
    else if (!strcmp(verb, "open") && arg) UiRun_Open(arg, -1000);
    else if (!strcmp(verb, "swap") && arg) { UiRun_Close(path); UiRun_Open(arg, -1000); }
    else if (!strcmp(verb, "toggle") && arg) UiRun_Toggle(arg);
    else if (!strcmp(verb, "quit")) quitRequested = true;
    else if (!strcmp(verb, "scene") && arg) { if (!CallGame("load_scene", arg)) Report(LOG_WARNING, "UI action %s: no game.load_scene in this session%s", a, ""); }
    else if (!strcmp(verb, "reload")) { if (!CallGame("reload_scene", NULL)) Report(LOG_WARNING, "UI action %s: no game.reload_scene in this session%s", a, ""); }
    else if (!strcmp(verb, "event") && arg) Script_BroadcastUi(arg, widget, path);
    else if (!strcmp(verb, "call") && arg)
    {
        lua_State *S = Script_State();
        if (!S) return;
        OpenUi *o = FindOpen(path);
        lua_pushstring(S, widget);
        lua_pushnumber(S, value);
        lua_pushstring(S, path);
        if (o && CallLayoutFn(o, arg, 3)) { lua_settop(S, 0); return; }
        lua_settop(S, 0);
        if (lua_getglobal(S, arg) != LUA_TFUNCTION) { lua_settop(S, 0); Report(LOG_WARNING, "UI action call:%s: no such function in %s or its script", arg, path); return; }
        lua_pushstring(S, widget);
        lua_pushnumber(S, value);
        lua_pushstring(S, path);
        char err[256];
        if (!Script_PCall(S, 3, err, sizeof(err))) Report(LOG_ERROR, "%s (call:%s from a UI action)", err, arg);
        lua_settop(S, 0);
    }
    else Report(LOG_WARNING, "UI: unknown action '%s' in %s", a, path);
}

// Runs "a; b; c" in order
void UiRun_RunAction(const char *path, const char *widget, const char *action, double value)
{
    char buf[UI_ACTION];
    snprintf(buf, sizeof(buf), "%s", action);
    char *s = buf;
    while (s && *s)
    {
        char *semi = strchr(s, ';');
        if (semi) *semi = 0;
        while (*s == ' ') s++;
        int n = (int)strlen(s);
        while (n > 0 && s[n - 1] == ' ') s[--n] = 0;
        if (*s) RunOne(path, widget, s, value);
        s = semi ? semi + 1 : NULL;
    }
}

void UiRun_Draw(Rectangle view)
{
    drawFrame++;
    int order[UI_MAX_OPEN], n = Sorted(order);
    int topModal = -1;
    for (int k = 0; k < n; k++) if (opened[order[k]].l->modal) topModal = k;
    for (int k = 0; k < n; k++)
    {
        OpenUi *o = &opened[order[k]];
        int flags = 0;
        if (!uiInput || k < topModal) flags |= UI_DRAW_LOCKED;
        if (k == topModal && o->openedFrame != drawFrame - 1 && o->openedFrame != drawFrame) flags |= UI_DRAW_NAV;
        UiEvent ev[16];
        bool back = false;
        int ne = UiLayout_Draw(o->l, view, &o->st, flags, ev, 16, &back);
        for (int e = 0; e < ne; e++)
        {
            const UiWidget *w = &o->l->widgets[ev[e].widget];
            double v = 0;
            UiVar_GetNum(w->bind[0] ? w->bind : w->name, &v);
            Queue(o->path, w->name, w->action, v);
        }
        if (back) Queue(o->path, "", o->l->back, 0);
    }
    // actions change which layouts are open: run them after drawing
    int count = pendingCount;
    pendingCount = 0;
    for (int i = 0; i < count; i++) UiRun_RunAction(pending[i].path, pending[i].widget, pending[i].action, pending[i].value);
}

// ----------------------------------------------------------------------------
// Session hooks (Script_Begin / Update / End)
// ----------------------------------------------------------------------------
void UiRun_Begin(void)
{
    UiRun_CloseAll();
    UiVar_Clear();
    quitRequested = false;
    pendingCount = 0;
    uiInput = true;
    int cap = Scene_Capacity();
    for (int id = 0; id < cap; id++)
    {
        const Object *o = Scene_Get(id);
        const UiCanvasData *c = o ? UI_CANVAS_DATA(o) : NULL;
        if (c && c->openOnStart && c->path[0] && Scene_EffectiveVisible(id)) UiRun_Open(c->path, -1000);
    }
}

void UiRun_Update(float dt, bool input)
{
    uiInput = input;
    Ui_ApplyRequests();
    int order[UI_MAX_OPEN], n = Sorted(order);
    long seqs[UI_MAX_OPEN];
    for (int k = 0; k < n; k++) seqs[k] = opened[order[k]].seq;
    for (int k = 0; k < n; k++)       // a script may close layouts on the way
        if (opened[order[k]].used && opened[order[k]].seq == seqs[k]) CallHook(&opened[order[k]], "on_update", true, dt);
}

void UiRun_End(void) { UiRun_CloseAll(); pendingCount = 0; }

// ----------------------------------------------------------------------------
// Lua API: ui
// ----------------------------------------------------------------------------
static int LuaOpen(lua_State *S)
{
    const char *p = luaL_checkstring(S, 1);
    int layer = lua_isnoneornil(S, 2) ? -1000 : (int)luaL_checkinteger(S, 2);
    if (UiRun_Open(p, layer)) { lua_pushboolean(S, 1); return 1; }
    lua_pushboolean(S, 0);
    lua_pushfstring(S, "cannot open the layout '%s'", p);
    return 2;
}
static int LuaClose(lua_State *S) { UiRun_Close(luaL_checkstring(S, 1)); return 0; }
static int LuaToggle(lua_State *S) { UiRun_Toggle(luaL_checkstring(S, 1)); return 0; }
static int LuaIsOpen(lua_State *S) { lua_pushboolean(S, UiRun_IsOpen(luaL_checkstring(S, 1))); return 1; }
static int LuaCloseAll(lua_State *S) { (void)S; UiRun_CloseAll(); return 0; }

static void SetFromLua(lua_State *S, const char *name, int idx)
{
    switch (lua_type(S, idx))
    {
        case LUA_TNIL: case LUA_TNONE: UiVar_Remove(name); break;
        case LUA_TBOOLEAN: UiVar_SetBool(name, lua_toboolean(S, idx)); break;
        case LUA_TNUMBER: UiVar_SetNum(name, lua_tonumber(S, idx)); break;
        case LUA_TSTRING: UiVar_SetText(name, lua_tostring(S, idx)); break;
        default: UiVar_SetText(name, luaL_tolstring(S, idx, NULL)); lua_pop(S, 1); break;
    }
}
static int PushVar(lua_State *S, const char *name)
{
    char t[UI_TEXT];
    double d = 0;
    switch (UiVar_Type(name))
    {
        case UIVAR_BOOL: lua_pushboolean(S, UiVar_True(name)); break;
        case UIVAR_TEXT: UiVar_Text(name, NULL, t, sizeof(t)); lua_pushstring(S, t); break;
        case UIVAR_NUM:
            UiVar_GetNum(name, &d);
            if (d == floor(d) && fabs(d) < 9e15) lua_pushinteger(S, (lua_Integer)d); else lua_pushnumber(S, d);
            break;
        default: lua_pushnil(S); break;
    }
    return 1;
}
static int LuaSet(lua_State *S) { SetFromLua(S, luaL_checkstring(S, 1), 2); return 0; }
static int LuaGet(lua_State *S) { return PushVar(S, luaL_checkstring(S, 1)); }
static int VarsIndex(lua_State *S) { return PushVar(S, luaL_checkstring(S, 2)); }
static int VarsNewIndex(lua_State *S) { SetFromLua(S, luaL_checkstring(S, 2), 3); return 0; }

static UiWidget *CheckWidget(lua_State *S)
{
    const char *p = luaL_checkstring(S, 1), *w = luaL_checkstring(S, 2);
    UiLayout *l = UiRun_Layout(p);
    int i = l ? UiLayout_Find(l, w) : -1;
    return i >= 0 ? &l->widgets[i] : NULL;
}
static int LuaShow(lua_State *S) { UiWidget *w = CheckWidget(S); if (w) w->hidden = lua_isnone(S, 3) ? false : !lua_toboolean(S, 3); lua_pushboolean(S, w != NULL); return 1; }
static int LuaEnable(lua_State *S) { UiWidget *w = CheckWidget(S); if (w) w->disabled = lua_isnone(S, 3) ? false : !lua_toboolean(S, 3); lua_pushboolean(S, w != NULL); return 1; }
static int LuaSetText(lua_State *S)
{
    UiWidget *w = CheckWidget(S);
    if (w) snprintf(w->text, UI_TEXT, "%s", luaL_checkstring(S, 3));
    lua_pushboolean(S, w != NULL);
    return 1;
}
static int LuaFocus(lua_State *S)
{
    OpenUi *o = FindOpen(luaL_checkstring(S, 1));
    int i = o ? UiLayout_Find(o->l, luaL_checkstring(S, 2)) : -1;
    if (i >= 0) { o->st.focus = i; o->st.navUsed = true; }
    lua_pushboolean(S, i >= 0);
    return 1;
}
static int LuaTop(lua_State *S)
{
    int order[UI_MAX_OPEN], n = Sorted(order);
    if (n == 0) lua_pushnil(S); else lua_pushstring(S, opened[order[n - 1]].path);
    return 1;
}

void UiRun_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "open", LuaOpen }, { "close", LuaClose }, { "toggle", LuaToggle }, { "is_open", LuaIsOpen },
        { "close_all", LuaCloseAll }, { "set", LuaSet }, { "get", LuaGet }, { "show", LuaShow }, { "enable", LuaEnable },
        { "set_text", LuaSetText }, { "focus", LuaFocus }, { "top", LuaTop }, { NULL, NULL } };
    Script_SetFuncs(S, "ui", fns);
    lua_getglobal(S, "ui");
    lua_newtable(S);                    // ui.vars: reads and writes the named values
    lua_newtable(S);
    lua_pushcfunction(S, VarsIndex);
    lua_setfield(S, -2, "__index");
    lua_pushcfunction(S, VarsNewIndex);
    lua_setfield(S, -2, "__newindex");
    lua_setmetatable(S, -2);
    lua_setfield(S, -2, "vars");
    lua_pop(S, 1);
}

// ----------------------------------------------------------------------------
// The UICanvas component
// ----------------------------------------------------------------------------
static const PropDesc propsCanvas[] = {
    { "layout", "Layout File", PT_FILE, PROP_OFFSET(UiCanvasData, path), 0, 0, 0, Ui_Extensions, 1, 0 },
    { "open_on_start", "Open On Start", PT_BOOL, PROP_OFFSET(UiCanvasData, openOnStart), 0, 0, 0, NULL, 0, 0 },
};
static void CanvasDefaults(void *d) { *(UiCanvasData *)d = (UiCanvasData){ .openOnStart = true }; }
static void CanvasDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const UiCanvasData *c = (const UiCanvasData *)data;
    if (!c->path[0]) snprintf(buf, size, "No layout chosen.\nMake one with New UI in the ribbon, then pick it\nhere with ... .");
    else if (!Data_FileExists(Data_Path(c->path))) snprintf(buf, size, "File not found:\n%s", c->path);
    else snprintf(buf, size, "%s", c->openOnStart ? "Opens when play starts (ui.close closes it)." : "Opens when a script calls ui.open.");
}

const ComponentInfo Engine_UiCanvasComponent = {
    .name = "UICanvas", .desc = "Shows a UI layout (a menu or a HUD made in the editor) while the game runs.",
    .size = sizeof(UiCanvasData), .props = propsCanvas, .propCount = sizeof(propsCanvas)/sizeof(propsCanvas[0]), .addable = true,
    .defaults = CanvasDefaults, .describe = CanvasDescribe, .icon = NULL,
};
