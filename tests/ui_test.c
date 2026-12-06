// UI test: layouts (widget tree, anchors, stacks, the .ui format), values and {value} text,
// and layouts in a play session (UICanvas, actions, layout scripts, the ui table, pause)
#include "test.h"

static int errors = 0;
static void LogCb(int level, const char *t)
{
    printf("  [%d] %s\n", level, t);
    if (level >= LOG_ERROR) errors++;
}

static bool Near(float a, float b) { return fabsf(a - b) < 0.01f; }
static bool RectNear(Rectangle a, Rectangle b) { return Near(a.x, b.x) && Near(a.y, b.y) && Near(a.width, b.width) && Near(a.height, b.height); }
static void Write(const char *path, const char *text) { SaveFileText(Data_Path(path), (char *)text); }

// Each widget's parent comes before it and its children follow it as one block
static bool TreeOk(const UiLayout *l)
{
    for (int i = 0; i < l->widgetCount; i++)
    {
        int p = l->widgets[i].parent;
        if (p >= i || p < -1) return false;
        if (p >= 0 && i > p + UiLayout_ChildCount(l, p)) return false;
    }
    return true;
}

static void LayoutTests(void)
{
    UiLayout *l = (UiLayout *)malloc(sizeof(UiLayout));
    UiLayout_Init(l);
    Rectangle ref = { 0, 0, 1280, 720 }, big = { 0, 0, 1920, 1080 }, wide = { 100, 50, 2560, 720 };
    CHECK(Near(UiLayout_Scale(l, 1920, 1080), 1.5f) && Near(UiLayout_Scale(l, 2560, 720), 1.0f), "fit scale");

    // ---- anchors ----
    int a = UiLayout_Add(l, UI_BUTTON, -1);
    UiWidget *w = &l->widgets[a];
    w->anchorX = UI_ANCHOR_END; w->anchorY = UI_ANCHOR_END; w->x = 10; w->y = 20; w->w = 100; w->h = 40;
    Rectangle r[UI_MAX_WIDGETS];
    UiLayout_Rects(l, big, false, r, NULL);
    CHECK(RectNear(r[a], (Rectangle){ 1920 - 15 - 150, 1080 - 30 - 60, 150, 60 }), "bottom right at 1.5x: %.1f %.1f %.1f %.1f", r[a].x, r[a].y, r[a].width, r[a].height);
    w->anchorX = UI_ANCHOR_CENTER; w->anchorY = UI_ANCHOR_START; w->x = 0;
    UiLayout_Rects(l, wide, false, r, NULL);
    CHECK(RectNear(r[a], (Rectangle){ 100 + 1280 - 50, 50 + 20, 100, 40 }), "centered on an ultrawide view: %.1f %.1f", r[a].x, r[a].y);
    w->anchorX = UI_ANCHOR_STRETCH; w->x = 30; w->w = 50;
    UiLayout_Rects(l, ref, false, r, NULL);
    CHECK(Near(r[a].x, 30) && Near(r[a].width, 1280 - 80), "stretch: margins (%.1f %.1f)", r[a].x, r[a].width);
    // SetRect puts it where asked, for every anchor
    for (int ax = 0; ax < 4; ax++)
        for (int ay = 0; ay < 4; ay++)
        {
            w->anchorX = ax; w->anchorY = ay;
            Rectangle want = { 333, 222, 180, 63 };     // whole reference units at 1.5x
            UiLayout_SetRect(l, a, big, want);
            UiLayout_Rects(l, big, false, r, NULL);
            CHECK(RectNear(r[a], want), "SetRect anchor %d %d: %.1f %.1f %.1f %.1f", ax, ay, r[a].x, r[a].y, r[a].width, r[a].height);
        }

    // ---- stacks, padding and hidden children ----
    UiLayout_Init(l);
    int box = UiLayout_Add(l, UI_BOX, -1);
    l->widgets[box] = (UiWidget){ .name = "Menu", .type = UI_BOX, .parent = -1, .anchorX = UI_ANCHOR_START, .anchorY = UI_ANCHOR_START,
                                  .x = 100, .y = 100, .w = 300, .h = 400, .stack = UI_STACK_VERTICAL, .spacing = 10, .padding = 20 };
    int b[3];
    for (int k = 0; k < 3; k++)
    {
        b[k] = UiLayout_Add(l, UI_BUTTON, box);
        l->widgets[b[k]].anchorX = UI_ANCHOR_STRETCH; l->widgets[b[k]].x = 0; l->widgets[b[k]].w = 0; l->widgets[b[k]].h = 50;
    }
    CHECK(l->widgetCount == 4 && TreeOk(l) && strcmp(l->widgets[b[2]].name, "Button3") == 0, "added (%s)", l->widgets[b[2]].name);
    UiLayout_Rects(l, ref, false, r, NULL);
    CHECK(RectNear(r[b[0]], (Rectangle){ 120, 120, 260, 50 }) && Near(r[b[1]].y, 180) && Near(r[b[2]].y, 240), "vertical stack (%.1f %.1f)", r[b[1]].y, r[b[2]].y);
    l->widgets[b[1]].hidden = true;
    bool shown[UI_MAX_WIDGETS];
    UiLayout_Rects(l, ref, false, r, shown);
    CHECK(!shown[b[1]] && Near(r[b[2]].y, 180), "a hidden child takes no room (%.1f)", r[b[2]].y);
    l->widgets[b[1]].hidden = false;
    l->widgets[box].align = 1;      // stack centered: 3*50 + 2*10 = 170 in 360
    UiLayout_Rects(l, ref, false, r, NULL);
    CHECK(Near(r[b[0]].y, 120 + (360 - 170)*0.5f), "centered stack (%.1f)", r[b[0]].y);
    l->widgets[box].align = 0;
    // visible_if follows values
    snprintf(l->widgets[b[0]].visibleIf, UI_NAME, "show_first");
    UiVar_Clear();
    UiLayout_Rects(l, ref, true, r, shown);
    CHECK(!shown[b[0]] && Near(r[b[1]].y, 120), "visible_if false");
    UiVar_SetBool("show_first", true);
    UiLayout_Rects(l, ref, true, r, shown);
    CHECK(shown[b[0]] && Near(r[b[1]].y, 180), "visible_if true");
    l->widgets[b[0]].visibleIf[0] = 0;

    // ---- the tree: duplicate, move, reparent, remove ----
    int inner = UiLayout_Add(l, UI_PANEL, box);
    int label = UiLayout_Add(l, UI_LABEL, inner);
    CHECK(TreeOk(l) && l->widgets[label].parent == inner && UiLayout_ChildCount(l, box) == 5, "nested");
    int copy = UiLayout_Duplicate(l, inner);
    CHECK(copy == inner + 2 && TreeOk(l) && l->widgets[copy + 1].parent == copy && strcmp(l->widgets[copy].name, "Panel2") == 0
          && strcmp(l->widgets[copy + 1].name, "Label2") == 0, "duplicate with children (%s %s)", l->widgets[copy].name, l->widgets[copy + 1].name);
    int moved = UiLayout_Move(l, copy, -1);
    CHECK(moved == inner && strcmp(l->widgets[inner].name, "Panel2") == 0 && TreeOk(l) && strcmp(l->widgets[inner + 1].name, "Label2") == 0, "move up a block");
    moved = UiLayout_Move(l, UiLayout_Find(l, "Button"), -1);
    CHECK(moved == UiLayout_Find(l, "Button") && moved == box + 1, "the first child stays first");
    int lab = UiLayout_Find(l, "Label");
    int np = UiLayout_SetParent(l, lab, -1);
    CHECK(np == l->widgetCount - 1 && l->widgets[np].parent == -1 && TreeOk(l), "to the screen");
    CHECK(UiLayout_SetParent(l, box, UiLayout_Find(l, "Panel")) < 0, "not into its own child");
    CHECK(UiLayout_SetParent(l, box, UiLayout_Find(l, "Label")) < 0, "not into a label");
    int before = l->widgetCount;
    UiLayout_Remove(l, UiLayout_Find(l, "Panel2"));
    CHECK(l->widgetCount == before - 2 && UiLayout_Find(l, "Label2") < 0 && TreeOk(l), "remove with children");

    // ---- the text format ----
    UiLayout_Init(l);
    l->theme = UI_THEME_AMBER; l->pause = l->modal = l->cursor = true; l->layer = 7;
    l->backdrop = (Color){ 1, 2, 3, 4 };
    snprintf(l->back, UI_ACTION, "call:back; close");
    int p = UiLayout_Add(l, UI_PANEL, -1);
    snprintf(l->widgets[p].text, UI_TEXT, "Line one\nwith \\ and = and # and {score:%%d}");
    l->widgets[p].stack = UI_STACK_HORIZONTAL;
    int s = UiLayout_Add(l, UI_SLIDER, p);
    l->widgets[s].min = -2; l->widgets[s].max = 8; l->widgets[s].step = 0.25f;
    snprintf(l->widgets[s].bind, UI_NAME, "volume");
    snprintf(l->widgets[s].action, UI_ACTION, "event:changed");
    char *text = UiLayout_ToText(l);
    UiLayout *l2 = (UiLayout *)malloc(sizeof(UiLayout));
    char err[256];
    CHECK(UiLayout_FromText(l2, text, err, sizeof(err)) && !err[0], "read back (%s)", err);
    char *text2 = UiLayout_ToText(l2);
    CHECK(strcmp(text, text2) == 0, "the same text after a round trip:\n%s\n---\n%s", text, text2);
    CHECK(strcmp(l2->widgets[0].text, l->widgets[0].text) == 0 && l2->widgets[1].parent == 0 && l2->pause && l2->layer == 7 && l2->theme == UI_THEME_AMBER, "fields");
    free(text); free(text2);
    // unknown things are reported, the rest still loads; a child listed before its parent is put after it
    CHECK(UiLayout_FromText(l2, "layout\nsize = 800 600\nbogus = 1\nwidget Label\nname = A\nparent = B\nwidget Box\nname = B\nwidget Gizmo\nname = C\n", err, sizeof(err)), "loads");
    CHECK(err[0] && l2->width == 800 && l2->widgetCount == 2 && l2->widgets[0].type == UI_BOX && l2->widgets[1].parent == 0, "partial file (%s)", err);
    CHECK(UiLayout_Save(l, "ui/_t.ui") && UiLayout_Load(l2, "ui/_t.ui", err, sizeof(err)) && l2->widgetCount == 2, "save and load");
    CHECK(!UiLayout_Load(l2, "ui/_none.ui", err, sizeof(err)), "missing file");
    remove(Data_Path("ui/_t.ui"));
    free(l); free(l2);
}

static void ValueTests(void)
{
    UiVar_Clear();
    UiVar_SetNum("score", 41.6);
    UiVar_SetText("who", "Ann");
    UiVar_SetBool("on", true);
    char out[128];
    Ui_FormatText("{who}: {score:%d} pts ({score:%.1f}) {on} {missing}!", out, sizeof(out), false);
    CHECK(strcmp(out, "Ann: 42 pts (41.6) true !") == 0, "format '%s'", out);
    Ui_FormatText("{missing} {score", out, sizeof(out), true);
    CHECK(strcmp(out, "{missing} {score") == 0, "editor keeps names '%s'", out);
    CHECK(UiVar_True("on") && !UiVar_True("!on") && !UiVar_True("missing") && UiVar_True("!missing") && UiVar_True("who"), "truth");
    double d = 0;
    UiVar_SetText("num_text", "12.5");
    CHECK(UiVar_GetNum("num_text", &d) && d == 12.5 && !UiVar_GetNum("who", &d), "numbers from text");
    UiVar_Remove("score");
    CHECK(!UiVar_Has("score") && UiVar_Has("$fps") && UiVar_Has("$time"), "remove, engine values");
    Ui_FormatText("%d {$scene}", out, sizeof(out), false);
    CHECK(strcmp(out, "%d ") == 0, "a percent sign outside braces is kept '%s'", out);
}

// A play session: a UICanvas node, a node script using the ui table, a layout script and actions
static void SessionTests(void)
{
    Script_SetLogFunc(LogCb);
    MakeDirectory(Data_Path("ui"));
    Write("ui/_menu.ui",
        "layout\nmodal = true\ncursor = true\npause = true\nback = close\nscript = scripts/_ui_menu.lua\n"
        "widget Button\nname = Go\naction = call:go\n"
        "widget Slider\nname = Vol\nbind = vol\nvalue = 0.25\n");
    Write("ui/_hud.ui", "layout\nwidget Label\nname = Score\ntext = {score}\nwidget Meter\nname = Bar\nbind = hp\n");
    Write("scripts/_ui_menu.lua",
        "opened = 0\n"
        "function on_open(layout) ui.set('menu_opened', layout) end\n"
        "function on_close(layout) ui.set('menu_closed', true) end\n"
        "function go(widget, value, layout) ui.set('went', widget .. '@' .. layout) end\n");
    Write("scripts/_ui_node.lua",
        "function on_start(self) self.n = 0; ui.set('score', 5); ui.vars.hp = 0.5; assert(ui.get('hp') == 0.5); assert(ui.vars.score == 5)\n"
        "  assert(ui.is_open('ui/_hud.ui'), 'canvas opened'); assert(ui.top() == 'ui/_hud.ui')\n"
        "  assert(ui.show('ui/_hud.ui', 'Bar', false)); assert(not ui.show('ui/_hud.ui', 'Nope', false))\n"
        "  assert(ui.set_text('ui/_hud.ui', 'Score', 'S {score}'))\n"
        "  local ok, msg = ui.open('ui/_nothing.ui'); assert(not ok and msg)\n"
        "  ui.set('flag', true); assert(ui.get('flag') == true); ui.set('flag', nil); assert(ui.get('flag') == nil)\n"
        "  ui.set('name', 'x'); assert(ui.get('name') == 'x')\n"
        "end\n"
        "function on_update(self, dt) self.n = self.n + 1; ui.set('updates', self.n) end\n"
        "function on_ui(self, event, widget, layout) ui.set('event', event .. ':' .. widget .. ':' .. layout) end\n");

    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int n = Scene_Create(CLS_NODE3D, root);
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(n), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "scripts/_ui_node.lua");
    UiCanvasData *c = (UiCanvasData *)Obj_AddComp(Scene_Get(n), COMP_UI_CANVAS);
    CHECK(c && c->openOnStart, "UICanvas defaults");
    snprintf(c->path, OBJ_NAME, "ui/_hud.ui");
    Scene_Sync();

    errors = 0;
    Script_Begin();
    CHECK(UiRun_IsOpen("ui/_hud.ui") && UiRun_OpenCount() == 1, "the canvas layout opens when play starts");
    for (int f = 0; f < 3; f++) Script_Update(1.0f/60, true);
    double d = 0;
    CHECK(errors == 0, "no script errors");
    CHECK(UiVar_GetNum("updates", &d) && d == 3, "node script ran (%g)", d);
    UiLayout *hud = UiRun_Layout("ui/_hud.ui");
    CHECK(hud && hud->widgets[1].hidden && strcmp(hud->widgets[0].text, "S {score}") == 0, "ui.show / ui.set_text change the open copy");

    // a pausing, modal menu with a script
    CHECK(UiRun_Open("ui/_menu.ui", -1000) && UiRun_Layout("ui/_menu.ui")->layer == 0, "open the menu");
    char t[64];
    UiVar_Text("menu_opened", NULL, t, sizeof(t));
    CHECK(strcmp(t, "ui/_menu.ui") == 0, "on_open ran ('%s')", t);
    CHECK(UiRun_Paused() && UiRun_CapturesInput() && UiRun_WantsCursor(), "menu flags");
    for (int f = 0; f < 3; f++) Script_Update(1.0f/60, true);
    CHECK(UiVar_GetNum("updates", &d) && d == 3, "scripts stop while paused (%g)", d);
    UiRun_RunAction("ui/_menu.ui", "Go", "call:go", 0);
    UiVar_Text("went", NULL, t, sizeof(t));
    CHECK(strcmp(t, "Go@ui/_menu.ui") == 0, "call: reaches the layout script ('%s')", t);
    UiRun_RunAction("ui/_menu.ui", "Go", "event:hello", 0);
    UiVar_Text("event", NULL, t, sizeof(t));
    CHECK(strcmp(t, "hello:Go:ui/_menu.ui") == 0, "event: reaches on_ui ('%s')", t);
    UiRun_RunAction("ui/_menu.ui", "Go", "call:no_such_fn", 0);     // a warning, no error
    CHECK(errors == 0, "an unknown function is only a warning");

    // drawing (hidden window): values start from the widgets, the layout draws without input
    BeginDrawing();
    UiRun_Draw((Rectangle){ 0, 0, 320, 240 });
    EndDrawing();
    CHECK(UiVar_GetNum("vol", &d) && Near((float)d, 0.25f), "a bound value starts at the widget's value (%g)", d);
    CHECK(UiVar_GetNum("Go", &d) == false, "a button has no value");

    UiRun_RunAction("ui/_menu.ui", "", "close; open:ui/_hud.ui", 0);
    CHECK(!UiRun_IsOpen("ui/_menu.ui") && UiVar_True("menu_closed") && !UiRun_Paused(), "close (and on_close)");
    for (int f = 0; f < 2; f++) Script_Update(1.0f/60, true);
    CHECK(UiVar_GetNum("updates", &d) && d == 5, "scripts run again (%g)", d);
    UiRun_RunAction("ui/_hud.ui", "", "swap:ui/_menu.ui", 0);
    CHECK(!UiRun_IsOpen("ui/_hud.ui") && UiRun_IsOpen("ui/_menu.ui"), "swap");
    UiRun_RunAction("ui/_menu.ui", "", "toggle:ui/_menu.ui", 0);
    CHECK(!UiRun_IsOpen("ui/_menu.ui"), "toggle");
    CHECK(!UiRun_QuitRequested(), "no quit yet");
    UiRun_RunAction("ui/_hud.ui", "", "quit", 0);
    CHECK(UiRun_QuitRequested(), "quit");
    Script_End();
    CHECK(UiRun_OpenCount() == 0, "everything closes when play stops");
    Script_Begin();
    CHECK(!UiRun_QuitRequested() && UiRun_IsOpen("ui/_hud.ui"), "a new session starts clean");
    Script_End();

    remove(Data_Path("ui/_menu.ui")); remove(Data_Path("ui/_hud.ui"));
    remove(Data_Path("scripts/_ui_menu.lua")); remove(Data_Path("scripts/_ui_node.lua"));
    Scene_Clear();
}

// The sample project's layouts read without problems and their files exist
static void SampleTests(void)
{
    static const char *files[] = { "ui/hud.ui", "ui/main_menu.ui", "ui/pause_menu.ui", "ui/settings.ui" };
    UiLayout *l = (UiLayout *)malloc(sizeof(UiLayout));
    for (int i = 0; i < 4; i++)
    {
        char err[256];
        bool ok = UiLayout_Load(l, files[i], err, sizeof(err));
        CHECK(ok && !err[0] && l->widgetCount > 0, "%s (%s)", files[i], err);
        if (l->script[0]) CHECK(FileExists(Data_Path(l->script)), "%s: script %s", files[i], l->script);
        for (int k = 0; k < l->widgetCount; k++)
        {
            const char *a = l->widgets[k].action, *o = strstr(a, "open:");
            if (o) { char p[OBJ_NAME]; sscanf(o + 5, "%47[^; ]", p); CHECK(FileExists(Data_Path(p)), "%s: %s opens %s", files[i], l->widgets[k].name, p); }
        }
    }
    free(l);
}

int main(void)
{
    Test_Open("ui_test");
    LayoutTests();
    ValueTests();
    SessionTests();
    SampleTests();
    return Test_Close("ui_test");
}
