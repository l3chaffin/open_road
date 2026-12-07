// Editor: UI layout documents (.ui files): the canvas, undo, widget operations, templates.
// A UI tab keeps its layout in a UiDocState (docs[i].ui); while it is the active tab the engine's
// scene is empty and the viewport shows the canvas. The canvas draws the layout with the engine's
// own renderer (raygui) into a texture at the preview resolution, then the selection on top.
#include "editor.h"

bool uiSnap = true;
static const int gridUnits = 10;                // snap grid, in reference units
static RenderTexture2D canvasRt;
static int canvasW = 0, canvasH = 0;
enum { DRAG_NONE, DRAG_MOVE, DRAG_RESIZE, DRAG_PAN, DRAG_STACK, DRAG_PENDING };
static int dragMode = DRAG_NONE, dragHandle = 0;
static Vector2 dragStartView, dragStartMouse;
static Rectangle dragStartRect;
static UiWidget clip[UI_MAX_WIDGETS];           // Ctrl+C: a widget and its children (parents relative to clip[0])
static int clipCount = 0;
static char previewMsg[160];
static double previewMsgTime = 0;

UiDocState *CurUi(void) { return docs[curDoc].kind == DOC_UI ? docs[curDoc].ui : NULL; }
bool IsUiDoc(void) { return CurUi() != NULL; }

static int ViewW(const UiDocState *u) { return u->viewW > 0 ? u->viewW : (u->lay.width > 0 ? u->lay.width : 1280); }
static int ViewH(const UiDocState *u) { return u->viewH > 0 ? u->viewH : (u->lay.height > 0 ? u->lay.height : 720); }
static Rectangle CanvasView(const UiDocState *u) { return (Rectangle){ 0, 0, (float)ViewW(u), (float)ViewH(u) }; }

// ----------------------------------------------------------------------------
// Opening, saving, undo
// ----------------------------------------------------------------------------
static void ResetHistory(UiDocState *u)
{
    for (int k = 0; k < u->histCount; k++) free(u->hist[k]);
    u->hist[0] = (UiLayout *)malloc(sizeof(UiLayout));
    // The history always holds the current state (hist[histPos] is read without checks)
    if (!u->hist[0]) TraceLog(LOG_FATAL, "EDITOR: out of memory opening a UI layout");
    *u->hist[0] = u->lay;
    u->histCount = 1; u->histPos = 0; u->savedPos = 0;
}

UiDocState *UiDoc_Open(const char *rel)
{
    UiDocState *u = (UiDocState *)calloc(1, sizeof(UiDocState));
    if (!u) return NULL;
    char err[160];
    if (!UiLayout_Load(&u->lay, rel, err, sizeof(err)))
    {
        Log(LOG_ERR_C, "%s could not be read: %s", rel, err);
        free(u);
        return NULL;
    }
    if (err[0]) Log(LOG_WARN_C, "%s: %s", rel, err);
    u->sel = -1; u->zoom = 1; u->fit = true;
    UiDrawState_Init(&u->ds);
    ResetHistory(u);
    return u;
}

void UiDoc_Free(UiDocState *u)
{
    if (!u) return;
    for (int k = 0; k < u->histCount; k++) free(u->hist[k]);
    free(u);
}

bool UiDoc_Save(EdDoc *d)
{
    UiDocState *u = d->ui;
    if (!u) return false;
    UiDoc_Track();
    if (!UiLayout_Save(&u->lay, d->rel)) { Log(LOG_ERR_C, "Could not save %s", d->path); return false; }
    u->savedPos = u->histPos;
    if (d == &docs[curDoc]) dirty = false; else d->dirty = false;
    d->modTime = GetFileModTime(d->path);
    Log(LOG_OK_C, "Saved UI layout %s", d->path);
    return true;
}

void UiDoc_Revert(EdDoc *d)
{
    UiDocState *u = d->ui;
    if (!u) return;
    char err[160];
    if (!UiLayout_Load(&u->lay, d->rel, err, sizeof(err))) { Log(LOG_ERR_C, "%s could not be read: %s", d->rel, err); return; }
    if (err[0]) Log(LOG_WARN_C, "%s: %s", d->rel, err);
    ResetHistory(u);
    u->sel = -1; u->preview = false;
    UiDrawState_Init(&u->ds);
    d->modTime = FileExists(d->path) ? GetFileModTime(d->path) : 0;
    if (d == &docs[curDoc]) dirty = false; else d->dirty = false;
    Log(LOG_OK_C, "Loaded %s", d->rel);
}

static void Snapshot(UiDocState *u)
{
    for (int k = u->histPos + 1; k < u->histCount; k++) free(u->hist[k]);
    u->histCount = u->histPos + 1;
    if (u->savedPos > u->histPos) u->savedPos = -1;     // the saved state was undone and is now replaced
    if (u->histCount == UIDOC_UNDO)
    {
        free(u->hist[0]);
        memmove(u->hist, u->hist + 1, sizeof(u->hist[0])*(UIDOC_UNDO - 1));
        u->histCount--;
        u->savedPos = u->savedPos > 0 ? u->savedPos - 1 : -1;
    }
    UiLayout *c = (UiLayout *)malloc(sizeof(UiLayout));
    if (!c) return;
    *c = u->lay;
    u->hist[u->histCount++] = c;
    u->histPos = u->histCount - 1;
}

static void FixSel(UiDocState *u) { if (u->sel >= u->lay.widgetCount) u->sel = -1; }

void UiDoc_Track(void)
{
    UiDocState *u = CurUi();
    if (!u || dragMode != DRAG_NONE || UI_MouseCaptured() || UI_IsTyping()) return;
    if (memcmp(&u->lay, u->hist[u->histPos], sizeof(UiLayout)) != 0) Snapshot(u);
    dirty = u->histPos != u->savedPos;
}

bool UiDoc_CanUndo(void) { UiDocState *u = CurUi(); return u && (u->histPos > 0 || memcmp(&u->lay, u->hist[u->histPos], sizeof(UiLayout)) != 0); }
bool UiDoc_CanRedo(void) { UiDocState *u = CurUi(); return u && u->histPos < u->histCount - 1; }

void UiDoc_Undo(void)
{
    UiDocState *u = CurUi();
    if (!u || dragMode != DRAG_NONE) return;
    UI_ClearFocus();
    UiDoc_Track();
    if (u->histPos == 0) return;
    u->lay = *u->hist[--u->histPos];
    FixSel(u);
    dirty = u->histPos != u->savedPos;
}

void UiDoc_Redo(void)
{
    UiDocState *u = CurUi();
    if (!u || dragMode != DRAG_NONE) return;
    UI_ClearFocus();
    UiDoc_Track();
    if (u->histPos >= u->histCount - 1) return;
    u->lay = *u->hist[++u->histPos];
    FixSel(u);
    dirty = u->histPos != u->savedPos;
}

// ----------------------------------------------------------------------------
// Widget operations
// ----------------------------------------------------------------------------
void UiDoc_Select(int i)
{
    UiDocState *u = CurUi();
    if (!u) return;
    if (u->sel != i) UI_ClearFocus();       // an unfinished text field belongs to the old selection
    u->sel = (i >= 0 && i < u->lay.widgetCount) ? i : -1;
}

// New widgets go into the selected container, or next to the selected widget, or on the screen
static int AddParent(const UiDocState *u)
{
    if (u->sel < 0) return -1;
    const UiWidget *s = &u->lay.widgets[u->sel];
    return UiType_IsContainer(s->type) ? u->sel : s->parent;
}

static int AddNamed(UiLayout *l, int type, int parent, const char *name, const char *text)
{
    int i = UiLayout_Add(l, type, parent);
    if (i < 0) return -1;
    if (name) { snprintf(l->widgets[i].name, UI_NAME, "%s", name); UiLayout_UniqueName(l, i); }
    if (text) snprintf(l->widgets[i].text, UI_TEXT, "%s", text);
    return i;
}

static void Place(UiWidget *w, int ax, int ay, float x, float y, float ww, float hh)
{
    w->anchorX = ax; w->anchorY = ay; w->x = x; w->y = y;
    w->w = ww;              // stretch: right / bottom margins (0 is a real value)
    w->h = hh;
}

int UiDoc_AddWidget(int type)
{
    UiDocState *u = CurUi();
    if (!u || u->preview) return -1;
    int i = UiLayout_Add(&u->lay, type, AddParent(u));
    if (i < 0) { Log(LOG_WARN_C, "A layout holds at most %d widgets.", UI_MAX_WIDGETS); return -1; }
    UiDoc_Select(i);
    return i;
}

// Ready-made groups of widgets (the palette's templates)
static const char *const templateNames[] = {
    "Menu (title + buttons)", "Health bar", "Labeled slider", "Dialog (OK / Cancel)", "Toast message",
    "Crosshair", "Counter (icon box + number)", "Settings row (checkbox)"
};
int UiDoc_TemplateCount(void) { return (int)(sizeof(templateNames)/sizeof(templateNames[0])); }
const char *UiDoc_TemplateName(int t) { return t >= 0 && t < UiDoc_TemplateCount() ? templateNames[t] : "?"; }

// Builds template t under parent; returns its root widget, -1 if the layout is full
static int BuildTemplate(UiLayout *l, int t, int parent)
{
    if (l->widgetCount + 6 > UI_MAX_WIDGETS) return -1;
    int r = -1;
    switch (t)
    {
        case 0:
        {
            r = AddNamed(l, UI_BOX, parent, "Menu", NULL);
            UiWidget *b = &l->widgets[r];
            b->stack = UI_STACK_VERTICAL; b->spacing = 14; b->padding = 0; b->align = 1;
            Place(b, UI_ANCHOR_CENTER, UI_ANCHOR_CENTER, 0, 0, 360, 330);
            int ti = AddNamed(l, UI_LABEL, r, "Title", "GAME TITLE");
            l->widgets[ti].textSize = 48; l->widgets[ti].h = 70; l->widgets[ti].w = 360;
            int b1 = AddNamed(l, UI_BUTTON, r, "Play", "Play");
            snprintf(l->widgets[b1].action, UI_ACTION, "close");
            int b2 = AddNamed(l, UI_BUTTON, r, "Settings", "Settings");
            snprintf(l->widgets[b2].action, UI_ACTION, "open:ui/settings.ui");
            int b3 = AddNamed(l, UI_BUTTON, r, "Quit", "Quit");
            snprintf(l->widgets[b3].action, UI_ACTION, "quit");
            for (int k = b1; k <= b3; k++) { l->widgets[k].w = 280; l->widgets[k].h = 52; }
            break;
        }
        case 1:
        {
            r = AddNamed(l, UI_BOX, parent, "HealthBar", NULL);
            Place(&l->widgets[r], UI_ANCHOR_START, UI_ANCHOR_END, 24, 24, 300, 30);
            l->widgets[r].padding = 0;
            int m = AddNamed(l, UI_METER, r, "Health", NULL);
            UiWidget *w = &l->widgets[m];
            Place(w, UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 0, 0, 0, 0);
            snprintf(w->bind, UI_NAME, "health");
            w->min = 0; w->max = 100; w->value = 75;
            w->color = (Color){ 210, 60, 60, 255 }; w->color2 = (Color){ 30, 20, 20, 200 };
            int lb = AddNamed(l, UI_LABEL, r, "HealthText", "{health:%d} / 100");
            Place(&l->widgets[lb], UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 0, 0, 0, 0);
            l->widgets[lb].align = 1; l->widgets[lb].textSize = 18;
            l->widgets[lb].color = WHITE;
            break;
        }
        case 2:
        {
            r = AddNamed(l, UI_BOX, parent, "VolumeRow", NULL);
            UiWidget *b = &l->widgets[r];
            b->stack = UI_STACK_HORIZONTAL; b->spacing = 12; b->padding = 0;
            Place(b, UI_ANCHOR_CENTER, UI_ANCHOR_CENTER, 0, 0, 420, 36);
            int lb = AddNamed(l, UI_LABEL, r, "VolumeLabel", "Volume");
            l->widgets[lb].w = 130; l->widgets[lb].h = 36;
            int s = AddNamed(l, UI_SLIDER, r, "Volume", NULL);
            l->widgets[s].w = 270; l->widgets[s].h = 28;
            snprintf(l->widgets[s].bind, UI_NAME, "$volume");
            break;
        }
        case 3:
        {
            r = AddNamed(l, UI_PANEL, parent, "Dialog", "Message");
            UiWidget *p = &l->widgets[r];
            Place(p, UI_ANCHOR_CENTER, UI_ANCHOR_CENTER, 0, 0, 460, 220);
            p->stack = UI_STACK_NONE;
            int tx = AddNamed(l, UI_LABEL, r, "DialogText", "Are you sure?");
            Place(&l->widgets[tx], UI_ANCHOR_STRETCH, UI_ANCHOR_START, 0, 10, 0, 60);
            l->widgets[tx].align = 1;
            int row = AddNamed(l, UI_BOX, r, "DialogButtons", NULL);
            UiWidget *b = &l->widgets[row];
            b->stack = UI_STACK_HORIZONTAL; b->spacing = 16; b->padding = 0; b->align = 1;
            Place(b, UI_ANCHOR_STRETCH, UI_ANCHOR_END, 0, 0, 0, 44);
            int ok = AddNamed(l, UI_BUTTON, row, "OK", "OK");
            snprintf(l->widgets[ok].action, UI_ACTION, "event:dialog_ok; close");
            int cancel = AddNamed(l, UI_BUTTON, row, "Cancel", "Cancel");
            snprintf(l->widgets[cancel].action, UI_ACTION, "close");
            l->widgets[ok].w = l->widgets[cancel].w = 140;
            l->widgets[ok].h = l->widgets[cancel].h = 44;
            break;
        }
        case 4:
        {
            r = AddNamed(l, UI_BOX, parent, "Toast", NULL);
            Place(&l->widgets[r], UI_ANCHOR_CENTER, UI_ANCHOR_START, 0, 40, 520, 56);
            l->widgets[r].padding = 0;
            snprintf(l->widgets[r].visibleIf, UI_NAME, "toast");
            int bg = AddNamed(l, UI_RECT, r, "ToastBack", NULL);
            Place(&l->widgets[bg], UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 0, 0, 0, 0);
            l->widgets[bg].radius = 10;
            int tx = AddNamed(l, UI_LABEL, r, "ToastText", "{toast}");
            Place(&l->widgets[tx], UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 12, 0, 12, 0);
            l->widgets[tx].align = 1; l->widgets[tx].textSize = 22; l->widgets[tx].color = WHITE;
            break;
        }
        case 5:
        {
            r = AddNamed(l, UI_BOX, parent, "Crosshair", NULL);
            Place(&l->widgets[r], UI_ANCHOR_CENTER, UI_ANCHOR_CENTER, 0, 0, 24, 24);
            l->widgets[r].padding = 0;
            int h = AddNamed(l, UI_RECT, r, "CrossH", NULL);
            Place(&l->widgets[h], UI_ANCHOR_STRETCH, UI_ANCHOR_CENTER, 0, 0, 0, 2);
            int v = AddNamed(l, UI_RECT, r, "CrossV", NULL);
            Place(&l->widgets[v], UI_ANCHOR_CENTER, UI_ANCHOR_STRETCH, 0, 0, 2, 0);
            l->widgets[h].color = l->widgets[v].color = (Color){ 255, 255, 255, 220 };
            l->widgets[h].radius = l->widgets[v].radius = 0;
            break;
        }
        case 6:
        {
            r = AddNamed(l, UI_BOX, parent, "Counter", NULL);
            Place(&l->widgets[r], UI_ANCHOR_START, UI_ANCHOR_START, 24, 24, 170, 48);
            l->widgets[r].padding = 0;
            int bg = AddNamed(l, UI_RECT, r, "CounterBack", NULL);
            Place(&l->widgets[bg], UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 0, 0, 0, 0);
            int ic = AddNamed(l, UI_RECT, r, "CounterIcon", NULL);
            Place(&l->widgets[ic], UI_ANCHOR_START, UI_ANCHOR_CENTER, 10, 0, 28, 28);
            l->widgets[ic].color = (Color){ 245, 196, 60, 255 }; l->widgets[ic].radius = 14;
            int tx = AddNamed(l, UI_LABEL, r, "CounterText", "{coins:%d}");
            Place(&l->widgets[tx], UI_ANCHOR_STRETCH, UI_ANCHOR_STRETCH, 50, 0, 10, 0);
            l->widgets[tx].textSize = 26; l->widgets[tx].color = WHITE;
            break;
        }
        case 7:
        {
            r = AddNamed(l, UI_CHECKBOX, parent, "ShowHints", "Show hints");
            Place(&l->widgets[r], UI_ANCHOR_CENTER, UI_ANCHOR_CENTER, 0, 0, 28, 28);
            l->widgets[r].value = 1;
            break;
        }
    }
    return r;
}

void UiDoc_AddTemplate(int t)
{
    UiDocState *u = CurUi();
    if (!u || u->preview) return;
    int r = BuildTemplate(&u->lay, t, AddParent(u));
    if (r < 0) { Log(LOG_WARN_C, "The layout is too full for '%s' (at most %d widgets).", UiDoc_TemplateName(t), UI_MAX_WIDGETS); return; }
    UiDoc_Select(r);
}

void UiDoc_DeleteSelected(void)
{
    UiDocState *u = CurUi();
    if (!u || u->sel < 0 || u->preview) return;
    int p = u->lay.widgets[u->sel].parent;
    UiLayout_Remove(&u->lay, u->sel);
    UiDoc_Select(p);
}

void UiDoc_DuplicateSelected(void)
{
    UiDocState *u = CurUi();
    if (!u || u->sel < 0 || u->preview) return;
    if (u->lay.widgetCount + UiLayout_ChildCount(&u->lay, u->sel) + 1 > UI_MAX_WIDGETS) { Log(LOG_WARN_C, "The layout is full (at most %d widgets).", UI_MAX_WIDGETS); return; }
    int c = UiLayout_Duplicate(&u->lay, u->sel);
    if (c < 0) return;
    UiWidget *w = &u->lay.widgets[c];
    int p = w->parent;
    if (p < 0 || u->lay.widgets[p].stack == UI_STACK_NONE)      // a little offset, so the copy is seen
    {
        w->x += w->anchorX == UI_ANCHOR_END ? -gridUnits*2.0f : gridUnits*2.0f;
        w->y += w->anchorY == UI_ANCHOR_END ? -gridUnits*2.0f : gridUnits*2.0f;
    }
    UiDoc_Select(c);
}

void UiDoc_Copy(void)
{
    UiDocState *u = CurUi();
    if (!u || u->sel < 0) return;
    int n = UiLayout_ChildCount(&u->lay, u->sel) + 1;
    for (int k = 0; k < n; k++)
    {
        clip[k] = u->lay.widgets[u->sel + k];
        clip[k].parent = k == 0 ? -1 : clip[k].parent - u->sel;
    }
    clipCount = n;
    Log(LOG_INFO_C, "Copied %s%s.", u->lay.widgets[u->sel].name, n > 1 ? TextFormat(" and %d widget%s inside it", n - 1, n == 2 ? "" : "s") : "");
}

void UiDoc_Paste(void)
{
    UiDocState *u = CurUi();
    if (!u || clipCount == 0 || u->preview) return;
    if (u->lay.widgetCount + clipCount > UI_MAX_WIDGETS) { Log(LOG_WARN_C, "The layout is full (at most %d widgets).", UI_MAX_WIDGETS); return; }
    // Widgets are added in order, each as the last child of its parent: the ones added before keep their places
    int at[UI_MAX_WIDGETS];
    int parent = AddParent(u);
    for (int k = 0; k < clipCount; k++)
    {
        int p = k == 0 ? parent : at[clip[k].parent];
        int i = UiLayout_Add(&u->lay, clip[k].type, p);
        if (i < 0) break;
        int realParent = u->lay.widgets[i].parent;
        u->lay.widgets[i] = clip[k];
        u->lay.widgets[i].parent = realParent;
        UiLayout_UniqueName(&u->lay, i);
        at[k] = i;
    }
    UiDoc_Select(at[0]);
}

void UiDoc_MoveSelected(int dir)
{
    UiDocState *u = CurUi();
    if (!u || u->sel < 0 || u->preview) return;
    UiDoc_Select(UiLayout_Move(&u->lay, u->sel, dir));
}

void UiDoc_Fit(void) { UiDocState *u = CurUi(); if (u) { u->fit = true; u->pan = (Vector2){ 0, 0 }; } }

void UiDoc_SetPreview(bool on)
{
    UiDocState *u = CurUi();
    if (!u || u->preview == on) return;
    UiDoc_Track();
    u->preview = on;
    dragMode = DRAG_NONE;
    UiVar_Clear();                  // the preview starts from the widgets' own values
    UiDrawState_Init(&u->ds);
    UI_ClearFocus();
    previewMsg[0] = 0;
    if (on) Log(LOG_INFO_C, "Previewing %s: click and type in it; actions show here instead of running. P or Esc goes back to editing.", docs[curDoc].rel);
}

// ----------------------------------------------------------------------------
// New files
// ----------------------------------------------------------------------------
bool UiDoc_WriteTemplate(const char *rel, int tmpl)
{
    UiLayout *l = (UiLayout *)malloc(sizeof(UiLayout));
    if (!l) return false;
    UiLayout_Init(l);
    if (tmpl == 0)          // HUD: a health bar, a counter and the frame rate
    {
        BuildTemplate(l, 1, -1);
        BuildTemplate(l, 6, -1);
        int f = AddNamed(l, UI_LABEL, -1, "Fps", "{$fps:%d} FPS");
        Place(&l->widgets[f], UI_ANCHOR_END, UI_ANCHOR_START, 20, 16, 140, 30);
        l->widgets[f].align = 2; l->widgets[f].color = (Color){ 255, 255, 255, 200 };
    }
    else if (tmpl == 1)     // menu: pauses the game, shows the mouse, Esc closes it
    {
        l->pause = l->modal = l->cursor = true;
        l->backdrop = (Color){ 0, 0, 0, 150 };
        l->layer = 10;
        snprintf(l->back, UI_ACTION, "close");
        BuildTemplate(l, 0, -1);
    }
    bool ok = UiLayout_Save(l, rel);
    free(l);
    if (ok) Log(LOG_OK_C, "Created %s/%s", Data_Dir(), rel);
    return ok;
}

// ----------------------------------------------------------------------------
// Menus (Add, resolution, New)
// ----------------------------------------------------------------------------
static const char *uiAddItems[UI_TYPE_COUNT + 16];
static int uiAddMap[UI_TYPE_COUNT + 16];      // >= 0 a type, <= -2 a template (-2 - t), -1 a separator
static int uiAddCount;

void UiDoc_OpenAddMenu(int menuId, Vector2 pos)
{
    int n = 0;
    for (int t = 0; t < UI_TYPE_COUNT; t++) { uiAddItems[n] = UiType_Name(t); uiAddMap[n++] = t; }
    uiAddItems[n] = "-"; uiAddMap[n++] = -1;
    for (int t = 0; t < UiDoc_TemplateCount(); t++) { uiAddItems[n] = templateNames[t]; uiAddMap[n++] = -2 - t; }
    uiAddCount = n;
    UI_OpenMenu(menuId, pos, uiAddItems, n);
}

static const int resolutions[][2] = { { 0, 0 }, { 1280, 720 }, { 1920, 1080 }, { 2560, 1440 }, { 1600, 900 }, { 1024, 768 }, { 2560, 1080 }, { 1280, 800 }, { 720, 1280 } };
static const char *const resolutionNames[] = { "Reference size (the layout's)", "1280 x 720 (16:9)", "1920 x 1080 (16:9)", "2560 x 1440 (16:9)",
                                               "1600 x 900 (16:9)", "1024 x 768 (4:3)", "2560 x 1080 (21:9)", "1280 x 800 (16:10)", "720 x 1280 (portrait)" };
void UiDoc_OpenResolutionMenu(int menuId, Vector2 pos) { UI_OpenMenu(menuId, pos, resolutionNames, (int)(sizeof(resolutionNames)/sizeof(resolutionNames[0]))); }

void UiDoc_OpenNewMenu(int menuId, Vector2 pos)
{
    static const char *const items[] = { "New HUD...", "New Menu...", "New Empty Layout..." };
    UI_OpenMenu(menuId, pos, items, 3);
}

void UiDoc_MenuResults(void)
{
    int a = UI_MenuResult(0x9500);
    if (a >= 0 && a < uiAddCount)
    {
        if (uiAddMap[a] >= 0) UiDoc_AddWidget(uiAddMap[a]);
        else if (uiAddMap[a] <= -2) UiDoc_AddTemplate(-2 - uiAddMap[a]);
    }
    int r = UI_MenuResult(0x9501);
    UiDocState *u = CurUi();
    if (r >= 0 && u) { u->viewW = resolutions[r][0]; u->viewH = resolutions[r][1]; u->fit = true; }
    int n = UI_MenuResult(0x9502);
    static const char *const sug[] = { "hud", "menu", "layout" };
    if (n >= 0 && n < 3)
    {
        if (playing) Log(LOG_WARN_C, "Stop playing before making a new file.");
        else AskName(NAME_UI, n, sug[n]);
    }
}

// ----------------------------------------------------------------------------
// Canvas
// ----------------------------------------------------------------------------
static Rectangle rects[UI_MAX_WIDGETS];         // this frame's widget rectangles, in view units
static bool shown[UI_MAX_WIDGETS];

static Vector2 Origin(const UiDocState *u)
{
    float vw = (float)ViewW(u), vh = (float)ViewH(u);
    return (Vector2){ floorf(vpRect.x + (vpRect.width - vw*u->zoom)/2 + u->pan.x), floorf(vpRect.y + (vpRect.height - vh*u->zoom)/2 + u->pan.y) };
}
static Vector2 S2V(const UiDocState *u, Vector2 m) { Vector2 o = Origin(u); return (Vector2){ (m.x - o.x)/u->zoom, (m.y - o.y)/u->zoom }; }
static Rectangle V2SRect(const UiDocState *u, Rectangle r)
{
    Vector2 o = Origin(u);
    return (Rectangle){ o.x + r.x*u->zoom, o.y + r.y*u->zoom, r.width*u->zoom, r.height*u->zoom };
}
static Rectangle ParentRect(const UiDocState *u, int i)
{
    int p = u->lay.widgets[i].parent;
    return p >= 0 ? rects[p] : CanvasView(u);
}
static bool Stacked(const UiDocState *u, int i)
{
    int p = u->lay.widgets[i].parent;
    return p >= 0 && u->lay.widgets[p].stack != UI_STACK_NONE;
}

// The 8 resize handles of a screen rectangle: corners and edge middles, clockwise from top-left
static Rectangle Handle(Rectangle r, int k)
{
    float xs[3] = { r.x, r.x + r.width/2, r.x + r.width }, ys[3] = { r.y, r.y + r.height/2, r.y + r.height };
    static const int hx[8] = { 0, 1, 2, 2, 2, 1, 0, 0 }, hy[8] = { 0, 0, 0, 1, 2, 2, 2, 1 };
    return (Rectangle){ xs[hx[k]] - 4, ys[hy[k]] - 4, 8, 8 };
}

static float SnapTo(float v, float origin, float step) { return origin + roundf((v - origin)/step)*step; }

static void DragUpdate(UiDocState *u, Vector2 m, bool alt)
{
    if (u->sel < 0) { dragMode = DRAG_NONE; return; }
    Rectangle view = CanvasView(u);
    float s = UiLayout_Scale(&u->lay, view.width, view.height);
    float grid = gridUnits*s;
    bool snap = uiSnap && !alt;
    Vector2 v = S2V(u, m);
    Vector2 d = { v.x - dragStartView.x, v.y - dragStartView.y };
    Rectangle pr = ParentRect(u, u->sel);
    if (dragMode == DRAG_PENDING)       // a click only selects; moving a few pixels starts the drag
    {
        if (Vector2Distance(m, dragStartMouse) < 4) return;
        dragMode = Stacked(u, u->sel) ? DRAG_STACK : DRAG_MOVE;
    }
    if (dragMode == DRAG_STACK)         // a stacked child moves in its stack's order
    {
        int i = u->sel, p = u->lay.widgets[i].parent;
        bool vert = u->lay.widgets[p].stack == UI_STACK_VERTICAL;
        int prev = -1, next = -1;
        for (int j = i - 1; j > p; j--) if (u->lay.widgets[j].parent == p) { prev = j; break; }
        int k = i + UiLayout_ChildCount(&u->lay, i) + 1;
        if (k < u->lay.widgetCount && u->lay.widgets[k].parent == p) next = k;
        float mv = vert ? v.y : v.x;
        if (prev >= 0 && mv < (vert ? rects[prev].y + rects[prev].height/2 : rects[prev].x + rects[prev].width/2)) u->sel = UiLayout_Move(&u->lay, i, -1);
        else if (next >= 0 && mv > (vert ? rects[next].y + rects[next].height/2 : rects[next].x + rects[next].width/2)) u->sel = UiLayout_Move(&u->lay, i, 1);
        return;
    }
    Rectangle r = dragStartRect;
    if (dragMode == DRAG_MOVE)
    {
        r.x += d.x; r.y += d.y;
        if (snap) { r.x = SnapTo(r.x, pr.x, grid); r.y = SnapTo(r.y, pr.y, grid); }
        // the parent's center pulls the widget's center (within 6 screen pixels)
        float tol = 6/u->zoom;
        float cx = pr.x + pr.width/2, cy = pr.y + pr.height/2;
        if (fabsf(dragStartRect.x + d.x + r.width/2 - cx) < tol) r.x = cx - r.width/2;
        if (fabsf(dragStartRect.y + d.y + r.height/2 - cy) < tol) r.y = cy - r.height/2;
    }
    else if (dragMode == DRAG_RESIZE)
    {
        float l = r.x, t = r.y, rr = r.x + r.width, b = r.y + r.height;
        int k = dragHandle;
        bool left = k == 0 || k == 6 || k == 7, right = k == 2 || k == 3 || k == 4;
        bool top = k == 0 || k == 1 || k == 2, bottom = k == 4 || k == 5 || k == 6;
        float minSize = 4*s;
        if (left) { l = fminf(l + d.x, rr - minSize); if (snap) l = fminf(SnapTo(l, pr.x, grid), rr - minSize); }
        if (right) { rr = fmaxf(rr + d.x, l + minSize); if (snap) rr = fmaxf(SnapTo(rr, pr.x, grid), l + minSize); }
        if (top) { t = fminf(t + d.y, b - minSize); if (snap) t = fminf(SnapTo(t, pr.y, grid), b - minSize); }
        if (bottom) { b = fmaxf(b + d.y, t + minSize); if (snap) b = fmaxf(SnapTo(b, pr.y, grid), t + minSize); }
        r = (Rectangle){ l, t, rr - l, b - t };
    }
    UiLayout_SetRect(&u->lay, u->sel, view, r);
}

// Lines from the parent's edges to the widget, for each anchor (stretch: both sides)
static void DrawAnchors(const UiDocState *u, int i)
{
    const UiWidget *w = &u->lay.widgets[i];
    Rectangle s = V2SRect(u, rects[i]), p = V2SRect(u, ParentRect(u, i));
    Color c = Fade(COL_UI_DOC, 0.8f);
    DrawRectangleLinesEx(p, 1, Fade(COL_UI_DOC, 0.35f));
    if (Stacked(u, i)) return;
    float my = s.y + s.height/2, mx = s.x + s.width/2;
    if (w->anchorX == UI_ANCHOR_START || w->anchorX == UI_ANCHOR_STRETCH) DrawLineEx((Vector2){ p.x, my }, (Vector2){ s.x, my }, 1, c);
    if (w->anchorX == UI_ANCHOR_END || w->anchorX == UI_ANCHOR_STRETCH) DrawLineEx((Vector2){ s.x + s.width, my }, (Vector2){ p.x + p.width, my }, 1, c);
    if (w->anchorX == UI_ANCHOR_CENTER) { float cx = p.x + p.width/2; DrawLineEx((Vector2){ cx, p.y }, (Vector2){ cx, p.y + 8 }, 2, c); DrawLineEx((Vector2){ cx, my }, (Vector2){ mx, my }, 1, Fade(c, 0.6f)); }
    if (w->anchorY == UI_ANCHOR_START || w->anchorY == UI_ANCHOR_STRETCH) DrawLineEx((Vector2){ mx, p.y }, (Vector2){ mx, s.y }, 1, c);
    if (w->anchorY == UI_ANCHOR_END || w->anchorY == UI_ANCHOR_STRETCH) DrawLineEx((Vector2){ mx, s.y + s.height }, (Vector2){ mx, p.y + p.height }, 1, c);
    if (w->anchorY == UI_ANCHOR_CENTER) { float cy = p.y + p.height/2; DrawLineEx((Vector2){ p.x, cy }, (Vector2){ p.x + 8, cy }, 2, c); DrawLineEx((Vector2){ mx, cy }, (Vector2){ mx, my }, 1, Fade(c, 0.6f)); }
}

static void PreviewEvents(UiDocState *u, const UiEvent *ev, int n, bool back)
{
    for (int k = 0; k < n; k++)
    {
        const UiWidget *w = &u->lay.widgets[ev[k].widget];
        if (ev[k].changed || !w->action[0]) continue;
        snprintf(previewMsg, sizeof(previewMsg), "%s: %s", w->name, w->action);
        previewMsgTime = GetTime();
        Log(LOG_INFO_C, "Preview: %s runs \"%s\"", w->name, w->action);
    }
    if (back)
    {
        if (u->lay.back[0]) Log(LOG_INFO_C, "Preview: Esc / B runs \"%s\"", u->lay.back);
        UiDoc_SetPreview(false);
    }
}

void DrawUiCanvas(float dt)
{
    (void)dt;
    UiDocState *u = CurUi();
    if (!u) return;
    int vw = ViewW(u), vh = ViewH(u);
    vw = vw < 64 ? 64 : (vw > 4096 ? 4096 : vw);
    vh = vh < 64 ? 64 : (vh > 4096 ? 4096 : vh);
    Rectangle view = { 0, 0, (float)vw, (float)vh };
    if (u->fit)
    {
        u->zoom = fminf((vpRect.width - 48)/vw, (vpRect.height - 60)/vh);
        if (u->zoom < 0.05f) u->zoom = 0.05f;
        u->pan = (Vector2){ 0, 0 };
    }
    Vector2 m = GetMousePosition();
    bool over = UI_Hover(vpRect) && !playing;
    // zoom about the mouse, pan with the middle or right button
    float wheel = over ? GetMouseWheelMove() : 0;
    if (wheel != 0)
    {
        Vector2 vp = S2V(u, m);
        float z = Clamp(u->zoom*(wheel > 0 ? 1.15f : 1/1.15f), 0.05f, 8);
        u->zoom = z; u->fit = false;
        Vector2 o0 = Origin(u);     // with the new zoom and the old pan
        u->pan.x += m.x - (o0.x + vp.x*z);
        u->pan.y += m.y - (o0.y + vp.y*z);
    }
    if (dragMode == DRAG_PAN)
    {
        Vector2 d = GetMouseDelta();
        u->pan.x += d.x; u->pan.y += d.y; u->fit = false;
        if (!IsMouseButtonDown(MOUSE_BUTTON_MIDDLE) && !IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) dragMode = DRAG_NONE;
    }
    else if (over && dragMode == DRAG_NONE && (IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))) dragMode = DRAG_PAN;

    UiLayout_Rects(&u->lay, view, false, rects, shown);
    Vector2 o = Origin(u);
    Rectangle canvas = { o.x, o.y, vw*u->zoom, vh*u->zoom };

    // ---- editing: pick, move, resize
    int hover = -1, hoverHandle = -1;
    if (!u->preview)
    {
        Vector2 v = S2V(u, m);
        if (over && u->sel >= 0 && shown[u->sel])
            for (int k = 0; k < 8; k++)
            {
                Rectangle h = Handle(V2SRect(u, rects[u->sel]), k);
                if (CheckCollisionPointRec(m, (Rectangle){ h.x - 3, h.y - 3, h.width + 6, h.height + 6 })) { hoverHandle = k; break; }
            }
        if (over && hoverHandle < 0)
            for (int i = u->lay.widgetCount - 1; i >= 0; i--)
                if (shown[i] && CheckCollisionPointRec(v, rects[i])) { hover = i; break; }
        if (over && dragMode == DRAG_NONE && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        {
            UI_ClearFocus();
            if (hoverHandle >= 0) { dragMode = DRAG_RESIZE; dragHandle = hoverHandle; }
            else if (hover >= 0)
            {
                // a click on the selection's container keeps the selection when the container is behind it
                if (!(u->sel >= 0 && CheckCollisionPointRec(v, rects[u->sel]) && UiLayout_IsAncestor(&u->lay, hover, u->sel))) UiDoc_Select(hover);
                dragMode = DRAG_PENDING;
            }
            else UiDoc_Select(-1);
            if (dragMode != DRAG_NONE && u->sel >= 0) { dragStartView = v; dragStartMouse = m; dragStartRect = rects[u->sel]; }
        }
        if (dragMode == DRAG_MOVE || dragMode == DRAG_RESIZE || dragMode == DRAG_STACK || dragMode == DRAG_PENDING)
        {
            if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) dragMode = DRAG_NONE;
            else
            {
                DragUpdate(u, m, IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT));
                UiLayout_Rects(&u->lay, view, false, rects, shown);
            }
        }
    }

    // ---- the layout, drawn by the engine into the canvas texture
    if (canvasW != vw || canvasH != vh)
    {
        if (canvasW) UnloadRenderTexture(canvasRt);
        canvasRt = LoadRenderTexture(vw, vh);
        SetTextureFilter(canvasRt.texture, TEXTURE_FILTER_BILINEAR);
        canvasW = vw; canvasH = vh;
    }
    UiEvent ev[16];
    int nev = 0;
    bool back = false;
    BeginTextureMode(canvasRt);
    ClearBackground(BLACK);
    // a stand-in for the game behind the layout: sky, horizon and ground
    DrawRectangleGradientV(0, 0, vw, vh*6/10, (Color){ 92, 136, 178, 255 }, (Color){ 176, 196, 206, 255 });
    DrawRectangleGradientV(0, vh*6/10, vw, vh - vh*6/10, (Color){ 84, 104, 72, 255 }, (Color){ 46, 58, 42, 255 });
    if (u->preview)
    {
        SetMouseOffset((int)-o.x, (int)-o.y);
        SetMouseScale(1/u->zoom, 1/u->zoom);
        int flags = (UI_IsTyping() || UI_PopupOpen() || !over) ? UI_DRAW_LOCKED : UI_DRAW_NAV;
        nev = UiLayout_Draw(&u->lay, view, &u->ds, flags, ev, 16, &back);
        SetMouseOffset(0, 0);
        SetMouseScale(1, 1);
    }
    else UiLayout_Draw(&u->lay, view, &u->ds, UI_DRAW_LOCKED | UI_DRAW_EDITOR, NULL, 0, NULL);
    EndTextureMode();

    // ---- on screen
    UI_PushClip(vpRect);
    DrawRectangleRec(vpRect, (Color){ 26, 26, 29, 255 });
    for (float gx = vpRect.x; gx < vpRect.x + vpRect.width; gx += 24)          // a faint dot grid around the canvas
        for (float gy = vpRect.y; gy < vpRect.y + vpRect.height; gy += 24) DrawRectangle((int)gx, (int)gy, 1, 1, (Color){ 52, 52, 56, 255 });
    DrawRectangle((int)canvas.x + 3, (int)canvas.y + 4, (int)canvas.width, (int)canvas.height, Fade(BLACK, 0.5f));
    DrawRectangleRec(canvas, BLACK);
    DrawTexturePro(canvasRt.texture, (Rectangle){ 0, 0, (float)vw, -(float)vh }, canvas, (Vector2){ 0, 0 }, 0, WHITE);
    DrawRectangleLinesEx((Rectangle){ canvas.x - 1, canvas.y - 1, canvas.width + 2, canvas.height + 2 }, 1, u->preview ? (Color){ 90, 200, 110, 255 } : COL_BORDER);
    float s = UiLayout_Scale(&u->lay, view.width, view.height);
    if (!u->preview)
    {
        // the snap grid, when its lines are far enough apart
        float g = gridUnits*s*u->zoom;
        if (uiSnap && g >= 7)
        {
            Color gc = Fade(WHITE, 0.06f);
            for (float x = canvas.x + g; x < canvas.x + canvas.width; x += g) DrawLineV((Vector2){ x, canvas.y }, (Vector2){ x, canvas.y + canvas.height }, gc);
            for (float y = canvas.y + g; y < canvas.y + canvas.height; y += g) DrawLineV((Vector2){ canvas.x, y }, (Vector2){ canvas.x + canvas.width, y }, gc);
        }
        // invisible containers get a faint outline, so they can be found
        for (int i = 0; i < u->lay.widgetCount; i++)
            if (shown[i] && u->lay.widgets[i].type == UI_BOX) DrawRectangleLinesEx(V2SRect(u, rects[i]), 1, Fade(WHITE, 0.18f));
        if (hover >= 0 && hover != u->sel) DrawRectangleLinesEx(V2SRect(u, rects[hover]), 1, Fade(COL_UI_DOC, 0.7f));
        if (u->sel >= 0 && shown[u->sel])
        {
            DrawAnchors(u, u->sel);
            Rectangle sr = V2SRect(u, rects[u->sel]);
            DrawRectangleLinesEx((Rectangle){ sr.x - 1, sr.y - 1, sr.width + 2, sr.height + 2 }, 2, COL_UI_DOC);
            for (int k = 0; k < 8; k++)
            {
                Rectangle h = Handle(sr, k);
                DrawRectangleRec(h, k == hoverHandle || (dragMode == DRAG_RESIZE && k == dragHandle) ? COL_UI_DOC : WHITE);
                DrawRectangleLinesEx(h, 1, (Color){ 30, 70, 120, 255 });
            }
            const UiWidget *w = &u->lay.widgets[u->sel];
            const char *tag = TextFormat("%s  %s   %.0f x %.0f%s", UiType_Name(w->type), w->name, w->w, w->h, Stacked(u, u->sel) ? "   (in a stack: drag to reorder)" : "");
            if (w->anchorX == UI_ANCHOR_STRETCH || w->anchorY == UI_ANCHOR_STRETCH)
                tag = TextFormat("%s  %s   %.0f x %.0f", UiType_Name(w->type), w->name, rects[u->sel].width/s, rects[u->sel].height/s);
            float tw = UI_TextWidth(tag, 13) + 12;
            Rectangle tr = { sr.x, sr.y - 22 >= vpRect.y ? sr.y - 22 : sr.y + sr.height + 4, tw, 18 };
            UI_RoundRect(tr, 4, COL_UI_DOC);
            UI_TextIn(tag, tr, 13, (Color){ 10, 24, 40, 255 }, 1);
        }
    }
    // the bar above the canvas: size, scale, mode
    {
        const char *info = TextFormat("%s   %d x %d%s   scale %.2f   zoom %.0f%%", u->preview ? "PREVIEW" : "EDIT", vw, vh,
                                      (vw != u->lay.width || vh != u->lay.height) ? TextFormat(" (designed at %d x %d)", u->lay.width, u->lay.height) : "", s, u->zoom*100);
        float iw = UI_TextWidth(info, 13) + 16;
        Rectangle ir = { vpRect.x + 8, vpRect.y + 6, iw, 20 };
        UI_RoundRect(ir, 4, u->preview ? (Color){ 30, 90, 40, 230 } : Fade(COL_PANEL2, 0.9f));
        UI_TextIn(info, ir, 13, COL_TEXT, 1);
        const char *help = u->preview ? "P / Esc: back to editing" : "Drag: move   Handles: resize   Alt: no snap   Wheel: zoom   RMB/MMB: pan   F: fit   P: preview";
        float hw = UI_TextWidth(help, 13) + 16;
        if (hw + iw + 24 < vpRect.width)
        {
            Rectangle hr = { vpRect.x + vpRect.width - hw - 8, vpRect.y + 6, hw, 20 };
            UI_RoundRect(hr, 4, Fade(COL_PANEL2, 0.9f));
            UI_TextIn(help, hr, 13, COL_DIM, 1);
        }
    }
    if (u->preview && previewMsg[0] && GetTime() - previewMsgTime < 3)
    {
        const char *t = TextFormat("Action: %s", previewMsg);
        float w = UI_TextWidth(t, 15) + 20;
        Rectangle b = { vpRect.x + (vpRect.width - w)/2, vpRect.y + vpRect.height - 34, w, 26 };
        UI_RoundRect(b, 6, Fade((Color){ 30, 90, 40, 255 }, 0.9f));
        UI_TextIn(t, b, 15, WHITE, 1);
    }
    UI_PopClip();
    if (u->preview) PreviewEvents(u, ev, nev, back);
}

// ----------------------------------------------------------------------------
// Shortcuts (from editor.c's Shortcuts while a UI tab is active)
// ----------------------------------------------------------------------------
void UiDoc_Shortcuts(bool ctrl, bool shift)
{
    UiDocState *u = CurUi();
    if (!u) return;
    if (u->preview)
    {
        if (!ctrl && IsKeyPressed(KEY_P)) UiDoc_SetPreview(false);
        else if (IsKeyPressed(KEY_ESCAPE) && !u->lay.back[0]) UiDoc_SetPreview(false);     // with a back action, the layout sees Esc
        return;
    }
    if (ctrl && IsKeyPressed(KEY_Z)) { if (shift) UiDoc_Redo(); else UiDoc_Undo(); }
    if (ctrl && IsKeyPressed(KEY_Y)) UiDoc_Redo();
    if (ctrl && IsKeyPressed(KEY_D)) UiDoc_DuplicateSelected();
    if (ctrl && IsKeyPressed(KEY_C)) UiDoc_Copy();
    if (ctrl && IsKeyPressed(KEY_V)) UiDoc_Paste();
    if (ctrl && IsKeyPressed(KEY_X)) { UiDoc_Copy(); UiDoc_DeleteSelected(); }
    if (IsKeyPressed(KEY_DELETE)) UiDoc_DeleteSelected();
    if (ctrl)
    {
        if (IsKeyPressed(KEY_UP)) UiDoc_MoveSelected(-1);
        if (IsKeyPressed(KEY_DOWN)) UiDoc_MoveSelected(1);
        return;
    }
    if (IsKeyPressed(KEY_F)) UiDoc_Fit();
    if (IsKeyPressed(KEY_P)) UiDoc_SetPreview(true);
    if (IsKeyPressed(KEY_ESCAPE)) UiDoc_Select(u->sel >= 0 ? u->lay.widgets[u->sel].parent : -1);
    // arrows nudge the selection by one unit (Shift: ten)
    int dx = (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT)) - (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT));
    int dy = (IsKeyPressed(KEY_DOWN) || IsKeyPressedRepeat(KEY_DOWN)) - (IsKeyPressed(KEY_UP) || IsKeyPressedRepeat(KEY_UP));
    if ((dx || dy) && u->sel >= 0 && dragMode == DRAG_NONE)
    {
        Rectangle view = CanvasView(u);
        float s = UiLayout_Scale(&u->lay, view.width, view.height)*(shift ? 10 : 1);
        UiLayout_Rects(&u->lay, view, false, rects, shown);
        Rectangle r = rects[u->sel];
        r.x += dx*s; r.y += dy*s;
        UiLayout_SetRect(&u->lay, u->sel, view, r);
    }
}

void UiDoc_Shutdown(void)
{
    if (canvasW) UnloadRenderTexture(canvasRt);
    canvasW = canvasH = 0;
}
