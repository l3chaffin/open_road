// UI layouts: the widget types, the .ui text format, editing the widget tree and placing widgets
// on screen (anchors, stacks, scaling). Drawing is in ui_draw.c, the play session's layouts in
// script_api_ui.c.
#include "internal.h"
#include <ctype.h>
#include <stdarg.h>

const char *const Ui_Extensions[1] = { ".ui" };

// ----------------------------------------------------------------------------
// Widget types
// ----------------------------------------------------------------------------
typedef struct UiTypeInfo {
    const char *name;
    bool container, value, focusable;
    float w, h;
    const char *text;
} UiTypeInfo;

static const UiTypeInfo types[UI_TYPE_COUNT] = {
    [UI_BOX]          = { "Box",         true,  false, false, 320, 240, "" },
    [UI_PANEL]        = { "Panel",       true,  false, false, 420, 320, "" },
    [UI_GROUP]        = { "Group",       true,  false, false, 320, 220, "Group" },
    [UI_LABEL]        = { "Label",       false, false, false, 220, 32,  "Label" },
    [UI_BUTTON]       = { "Button",      false, false, true,  220, 44,  "Button" },
    [UI_LABEL_BUTTON] = { "LabelButton", false, false, true,  160, 30,  "Link" },
    [UI_TOGGLE]       = { "Toggle",      false, true,  true,  160, 40,  "Toggle" },
    [UI_TOGGLE_GROUP] = { "ToggleGroup", false, true,  true,  300, 40,  "One;Two;Three" },
    [UI_CHECKBOX]     = { "CheckBox",    false, true,  true,  220, 28,  "Check box" },
    [UI_SLIDER]       = { "Slider",      false, true,  true,  240, 24,  "" },
    [UI_PROGRESS]     = { "ProgressBar", false, true,  false, 240, 24,  "" },
    [UI_COMBO]        = { "ComboBox",    false, true,  true,  220, 34,  "One;Two;Three" },
    [UI_DROPDOWN]     = { "Dropdown",    false, true,  true,  220, 34,  "One;Two;Three" },
    [UI_SPINNER]      = { "Spinner",     false, true,  true,  160, 34,  "" },
    [UI_TEXTBOX]      = { "TextBox",     false, false, true,  260, 36,  "" },
    [UI_LINE]         = { "Line",        false, false, false, 300, 16,  "" },
    [UI_STATUS]       = { "StatusBar",   false, false, false, 400, 28,  "Status" },
    [UI_RECT]         = { "Rect",        false, false, false, 200, 100, "" },
    [UI_METER]        = { "Meter",       false, true,  false, 240, 20,  "" },
    [UI_IMAGE]        = { "Image",       false, false, false, 128, 128, "" },
};

const char *UiType_Name(int t) { return t >= 0 && t < UI_TYPE_COUNT ? types[t].name : "?"; }
int UiType_ByName(const char *name)
{
    for (int t = 0; t < UI_TYPE_COUNT; t++) if (strcmp(types[t].name, name) == 0) return t;
    return -1;
}
bool UiType_IsContainer(int t) { return t >= 0 && t < UI_TYPE_COUNT && types[t].container; }
bool UiType_HasValue(int t) { return t >= 0 && t < UI_TYPE_COUNT && types[t].value; }
bool UiType_Focusable(int t) { return t >= 0 && t < UI_TYPE_COUNT && types[t].focusable; }

void UiLayout_Init(UiLayout *l)
{
    memset(l, 0, sizeof(*l));
    l->width = 1280; l->height = 720;
    l->scaleMode = UI_SCALE_FIT;
    l->theme = UI_THEME_DARK;
    l->textSize = 20;
}

void UiWidget_Init(UiWidget *w, int type)
{
    memset(w, 0, sizeof(*w));
    if (type < 0 || type >= UI_TYPE_COUNT) type = UI_LABEL;
    w->type = type;
    w->parent = -1;
    w->anchorX = w->anchorY = UI_ANCHOR_CENTER;
    w->w = types[type].w; w->h = types[type].h;
    snprintf(w->text, sizeof(w->text), "%s", types[type].text);
    snprintf(w->name, sizeof(w->name), "%s", types[type].name);
    w->align = type == UI_LABEL || type == UI_TEXTBOX ? 0 : 1;
    w->max = 1;
    switch (type)
    {
        case UI_SLIDER: w->value = 0.5f; w->step = 0.05f; break;
        case UI_PROGRESS: w->value = 0.5f; break;
        case UI_METER: w->value = 0.75f; w->color = (Color){ 96, 200, 96, 255 }; w->color2 = (Color){ 20, 20, 24, 200 }; w->radius = 4; break;
        case UI_SPINNER: w->max = 10; w->step = 1; break;
        case UI_COMBO: case UI_DROPDOWN: case UI_TOGGLE_GROUP: w->max = 0; break;     // the item count limits them
        case UI_RECT: w->color = (Color){ 0, 0, 0, 140 }; w->radius = 6; break;
        case UI_BOX: case UI_PANEL: case UI_GROUP: w->padding = 12; w->spacing = 10; w->align = 0; break;
        default: break;
    }
}

// ----------------------------------------------------------------------------
// The widget tree. Widgets are kept in tree order: each one's children follow it.
// ----------------------------------------------------------------------------
bool UiLayout_IsAncestor(const UiLayout *l, int a, int i)
{
    if (a < 0 || i < 0 || i >= l->widgetCount) return false;
    for (int p = l->widgets[i].parent, guard = 0; p >= 0 && guard < UI_MAX_WIDGETS; p = l->widgets[p].parent, guard++)
        if (p == a) return true;
    return false;
}

int UiLayout_ChildCount(const UiLayout *l, int i)
{
    int n = 0;
    while (i + 1 + n < l->widgetCount && UiLayout_IsAncestor(l, i, i + 1 + n)) n++;
    return n;
}

int UiLayout_Find(const UiLayout *l, const char *name)
{
    for (int i = 0; i < l->widgetCount; i++) if (strcmp(l->widgets[i].name, name) == 0) return i;
    return -1;
}

void UiLayout_UniqueName(UiLayout *l, int i)
{
    UiWidget *w = &l->widgets[i];
    if (!w->name[0]) snprintf(w->name, UI_NAME, "%s", UiType_Name(w->type));
    bool taken = false;
    for (int j = 0; j < l->widgetCount; j++) if (j != i && strcmp(l->widgets[j].name, w->name) == 0) taken = true;
    if (!taken) return;
    char base[UI_NAME];
    snprintf(base, sizeof(base), "%s", w->name);
    int n = (int)strlen(base);
    while (n > 0 && isdigit((unsigned char)base[n - 1])) n--;     // Button3 -> Button4, not Button31
    base[n] = 0;
    if (n > UI_NAME - 5) base[UI_NAME - 5] = 0;
    for (int k = 2; k < 10000; k++)
    {
        char c[UI_NAME];
        snprintf(c, sizeof(c), "%s%d", base, k);
        if (UiLayout_Find(l, c) < 0) { snprintf(w->name, UI_NAME, "%s", c); return; }
    }
}

// Rebuilds the array in the order of old indices given (a permutation) and fixes the parents
static void Reorder(UiLayout *l, const int *order)
{
    static UiWidget tmp[UI_MAX_WIDGETS];
    int map[UI_MAX_WIDGETS];
    for (int k = 0; k < l->widgetCount; k++) { tmp[k] = l->widgets[order[k]]; map[order[k]] = k; }
    for (int k = 0; k < l->widgetCount; k++)
    {
        if (tmp[k].parent >= 0) tmp[k].parent = map[tmp[k].parent];
        l->widgets[k] = tmp[k];
    }
}

// Puts the widgets in tree order (parents before children, siblings as they were), dropping parent
// links that point at nothing or form a loop
static void SortTree(UiLayout *l)
{
    int n = l->widgetCount;
    for (int i = 0; i < n; i++)
    {
        int p = l->widgets[i].parent;
        if (p < 0 || p >= n || p == i || !UiType_IsContainer(l->widgets[p].type)) l->widgets[i].parent = -1;
    }
    for (int i = 0; i < n; i++)         // loops: cut the link that closes one
    {
        int p = l->widgets[i].parent, guard = 0;
        while (p >= 0 && guard++ <= n) p = l->widgets[p].parent;
        if (guard > n) l->widgets[i].parent = -1;
    }
    int order[UI_MAX_WIDGETS] = { 0 }, count = 0, stack[UI_MAX_WIDGETS], sp = 0;
    for (int r = n - 1; r >= 0; r--) if (l->widgets[r].parent < 0) stack[sp++] = r;
    while (sp > 0)
    {
        int i = stack[--sp];
        order[count++] = i;
        for (int c = n - 1; c >= 0; c--) if (l->widgets[c].parent == i && sp < UI_MAX_WIDGETS) stack[sp++] = c;
    }
    if (count == n) Reorder(l, order);
}

int UiLayout_Add(UiLayout *l, int type, int parent)
{
    if (l->widgetCount >= UI_MAX_WIDGETS) return -1;
    if (parent >= l->widgetCount || (parent >= 0 && !UiType_IsContainer(l->widgets[parent].type))) parent = -1;
    int at = parent < 0 ? l->widgetCount : parent + 1 + UiLayout_ChildCount(l, parent);
    memmove(&l->widgets[at + 1], &l->widgets[at], sizeof(UiWidget)*(l->widgetCount - at));
    l->widgetCount++;
    for (int k = 0; k < l->widgetCount; k++) if (k != at && l->widgets[k].parent >= at) l->widgets[k].parent++;
    UiWidget_Init(&l->widgets[at], type);
    l->widgets[at].parent = parent;
    UiLayout_UniqueName(l, at);
    return at;
}

void UiLayout_Remove(UiLayout *l, int i)
{
    if (i < 0 || i >= l->widgetCount) return;
    int n = 1 + UiLayout_ChildCount(l, i);
    memmove(&l->widgets[i], &l->widgets[i + n], sizeof(UiWidget)*(l->widgetCount - i - n));
    l->widgetCount -= n;
    for (int k = 0; k < l->widgetCount; k++) if (l->widgets[k].parent >= i + n) l->widgets[k].parent -= n;
}

int UiLayout_Duplicate(UiLayout *l, int i)
{
    if (i < 0 || i >= l->widgetCount) return -1;
    int n = 1 + UiLayout_ChildCount(l, i);
    if (l->widgetCount + n > UI_MAX_WIDGETS) return -1;
    int at = i + n;
    memmove(&l->widgets[at + n], &l->widgets[at], sizeof(UiWidget)*(l->widgetCount - at));
    l->widgetCount += n;
    for (int k = 0; k < l->widgetCount; k++)
        if ((k < at || k >= at + n) && l->widgets[k].parent >= at) l->widgets[k].parent += n;
    for (int k = 0; k < n; k++)
    {
        l->widgets[at + k] = l->widgets[i + k];
        if (k > 0) l->widgets[at + k].parent += n;      // inside the copy
    }
    for (int k = 0; k < n; k++) UiLayout_UniqueName(l, at + k);
    return at;
}

int UiLayout_Move(UiLayout *l, int i, int dir)
{
    if (i < 0 || i >= l->widgetCount) return i;
    int p = l->widgets[i].parent, n = 1 + UiLayout_ChildCount(l, i);
    int a, na, b, nb;       // the two sibling blocks, a before b
    if (dir < 0)
    {
        int j = i - 1;
        while (j >= 0 && l->widgets[j].parent != p) j--;        // the previous sibling (skipping its children)
        if (j < 0 || (p >= 0 && j <= p)) return i;
        a = j; na = i - j; b = i; nb = n;
    }
    else
    {
        int j = i + n;
        if (j >= l->widgetCount || l->widgets[j].parent != p) return i;
        a = i; na = n; b = j; nb = 1 + UiLayout_ChildCount(l, j);
    }
    int order[UI_MAX_WIDGETS], c = 0;
    for (int k = 0; k < a; k++) order[c++] = k;
    for (int k = 0; k < nb; k++) order[c++] = b + k;
    for (int k = 0; k < na; k++) order[c++] = a + k;
    for (int k = b + nb; k < l->widgetCount; k++) order[c++] = k;
    Reorder(l, order);
    return dir < 0 ? a : a + nb;
}

int UiLayout_SetParent(UiLayout *l, int i, int parent)
{
    if (i < 0 || i >= l->widgetCount || parent == i || parent >= l->widgetCount) return -1;
    if (parent >= 0 && (!UiType_IsContainer(l->widgets[parent].type) || UiLayout_IsAncestor(l, i, parent))) return -1;
    Rectangle view = { 0, 0, (float)l->width, (float)l->height }, rects[UI_MAX_WIDGETS];
    UiLayout_Rects(l, view, false, rects, NULL);
    Rectangle keep = rects[i];
    char name[UI_NAME];
    snprintf(name, sizeof(name), "%s", l->widgets[i].name);
    l->widgets[i].parent = parent;
    // move the block to the end of the new parent's children (or of the list)
    int n = 1 + UiLayout_ChildCount(l, i);
    int order[UI_MAX_WIDGETS], c = 0;
    int dest = parent < 0 ? l->widgetCount : parent + 1 + UiLayout_ChildCount(l, parent);   // computed with the block still in place
    if (dest > i && dest < i + n) dest = i + n;
    for (int k = 0; k < l->widgetCount; k++)
    {
        if (k == dest) for (int m = 0; m < n; m++) order[c++] = i + m;
        if (k >= i && k < i + n) continue;
        order[c++] = k;
    }
    if (dest >= l->widgetCount) for (int m = 0; m < n; m++) order[c++] = i + m;
    Reorder(l, order);
    int ni = UiLayout_Find(l, name);
    UiLayout_SetRect(l, ni, view, keep);
    return ni;
}

// ----------------------------------------------------------------------------
// Placement
// ----------------------------------------------------------------------------
float UiLayout_Scale(const UiLayout *l, float vw, float vh)
{
    float W = (float)(l->width > 0 ? l->width : 1), H = (float)(l->height > 0 ? l->height : 1);
    switch (l->scaleMode)
    {
        case UI_SCALE_NONE: return 1;
        case UI_SCALE_WIDTH: return vw/W;
        case UI_SCALE_HEIGHT: return vh/H;
        default: return fminf(vw/W, vh/H);
    }
}

// The area children are placed in: the widget minus its padding (and a Panel's title bar)
static Rectangle ContentRect(const UiLayout *l, int i, Rectangle r, float s)
{
    const UiWidget *w = &l->widgets[i];
    float pad = w->padding*s, top = 0;
    if (w->type == UI_PANEL && w->text[0]) top = (UiWidget_TextSize(l, w) + 12)*s;
    if (w->type == UI_GROUP) top = UiWidget_TextSize(l, w)*0.5f*s;
    Rectangle c = { r.x + pad, r.y + pad + top, r.width - 2*pad, r.height - 2*pad - top };
    if (c.width < 0) c.width = 0;
    if (c.height < 0) c.height = 0;
    return c;
}

// One axis of a widget in its parent's area [p0, p0 + plen]
static void Axis(int anchor, float p0, float plen, float off, float size, float s, float *start, float *len)
{
    switch (anchor)
    {
        case UI_ANCHOR_START: *len = size*s; *start = p0 + off*s; break;
        case UI_ANCHOR_END: *len = size*s; *start = p0 + plen - off*s - *len; break;
        case UI_ANCHOR_STRETCH: *start = p0 + off*s; *len = fmaxf(0, plen - off*s - size*s); break;
        default: *len = size*s; *start = p0 + plen*0.5f + off*s - *len*0.5f; break;
    }
}
static void AxisInverse(int anchor, float p0, float plen, float start, float len, float s, float *off, float *size)
{
    if (s <= 0) s = 1;
    switch (anchor)
    {
        case UI_ANCHOR_START: *off = (start - p0)/s; *size = len/s; break;
        case UI_ANCHOR_END: *size = len/s; *off = (p0 + plen - start - len)/s; break;
        case UI_ANCHOR_STRETCH: *off = (start - p0)/s; *size = (p0 + plen - start - len)/s; break;
        default: *size = len/s; *off = (start + len*0.5f - p0 - plen*0.5f)/s; break;
    }
}

static bool ShownSelf(const UiWidget *w, bool values)
{
    if (w->hidden) return false;
    if (values && w->visibleIf[0] && !UiVar_True(w->visibleIf)) return false;
    return true;
}

// Rectangles of every widget and the content rectangles of containers
static void Place(const UiLayout *l, Rectangle view, bool values, Rectangle *out, bool *shownOut, Rectangle *content)
{
    float s = UiLayout_Scale(l, view.width, view.height);
    bool shown[UI_MAX_WIDGETS];
    float total[UI_MAX_WIDGETS], cursor[UI_MAX_WIDGETS];
    int n = l->widgetCount;
    for (int i = 0; i < n; i++)
    {
        int p = l->widgets[i].parent;
        shown[i] = ShownSelf(&l->widgets[i], values) && (p < 0 || p >= i || shown[p]);
        total[i] = 0;
    }
    // stacked containers: the room their shown children take along the stack
    for (int i = 0; i < n; i++)
    {
        int p = l->widgets[i].parent;
        if (p < 0 || p >= i || !shown[i] || l->widgets[p].stack == UI_STACK_NONE) continue;
        const UiWidget *pw = &l->widgets[p];
        float sz = pw->stack == UI_STACK_VERTICAL ? l->widgets[i].h : l->widgets[i].w;
        total[p] += (total[p] > 0 ? pw->spacing*s : 0) + sz*s;
    }
    for (int i = 0; i < n; i++)
    {
        const UiWidget *w = &l->widgets[i];
        int p = w->parent;
        Rectangle area = (p >= 0 && p < i) ? content[p] : view;
        Rectangle r;
        const UiWidget *pw = (p >= 0 && p < i) ? &l->widgets[p] : NULL;
        if (pw && pw->stack != UI_STACK_NONE)
        {
            bool vert = pw->stack == UI_STACK_VERTICAL;
            float mainLen = vert ? w->h*s : w->w*s;
            float a0 = vert ? area.y : area.x, alen = vert ? area.height : area.width;
            if (cursor[p] < -1e8f) cursor[p] = a0 + (pw->align == 1 ? (alen - total[p])*0.5f : (pw->align == 2 ? alen - total[p] : 0));
            float start = cursor[p];
            if (shown[i]) cursor[p] += mainLen + pw->spacing*s;
            if (vert) { r.y = start; r.height = mainLen; Axis(w->anchorX, area.x, area.width, w->x, w->w, s, &r.x, &r.width); }
            else { r.x = start; r.width = mainLen; Axis(w->anchorY, area.y, area.height, w->y, w->h, s, &r.y, &r.height); }
        }
        else
        {
            Axis(w->anchorX, area.x, area.width, w->x, w->w, s, &r.x, &r.width);
            Axis(w->anchorY, area.y, area.height, w->y, w->h, s, &r.y, &r.height);
        }
        out[i] = r;
        content[i] = UiType_IsContainer(w->type) ? ContentRect(l, i, r, s) : r;
        cursor[i] = -1e9f;
    }
    if (shownOut) memcpy(shownOut, shown, sizeof(bool)*n);
}

void UiLayout_Rects(const UiLayout *l, Rectangle view, bool values, Rectangle *out, bool *shown)
{
    static Rectangle content[UI_MAX_WIDGETS];
    Place(l, view, values, out, shown, content);
}

void UiLayout_SetRect(UiLayout *l, int i, Rectangle view, Rectangle r)
{
    if (i < 0 || i >= l->widgetCount) return;
    static Rectangle rects[UI_MAX_WIDGETS], content[UI_MAX_WIDGETS];
    Place(l, view, false, rects, NULL, content);
    float s = UiLayout_Scale(l, view.width, view.height);
    if (s <= 0) return;
    UiWidget *w = &l->widgets[i];
    int p = w->parent;
    Rectangle area = p >= 0 ? content[p] : view;
    int stack = p >= 0 ? l->widgets[p].stack : UI_STACK_NONE;
    // a stacked child's place along the stack comes from its siblings: only its size is kept there
    if (stack == UI_STACK_HORIZONTAL) { w->x = 0; w->w = r.width/s; }
    else AxisInverse(w->anchorX, area.x, area.width, r.x, r.width, s, &w->x, &w->w);
    if (stack == UI_STACK_VERTICAL) { w->y = 0; w->h = r.height/s; }
    else AxisInverse(w->anchorY, area.y, area.height, r.y, r.height, s, &w->y, &w->h);
    // whole units keep files tidy
    w->x = roundf(w->x); w->y = roundf(w->y); w->w = roundf(w->w); w->h = roundf(w->h);
}

// ----------------------------------------------------------------------------
// The text format: "layout" then "widget <Type>" sections of key = value lines
// ----------------------------------------------------------------------------
static const char *anchorX[] = { "left", "center", "right", "stretch" };
static const char *anchorY[] = { "top", "middle", "bottom", "stretch" };
static const char *stackNames[] = { "none", "vertical", "horizontal" };
static const char *scaleNames[] = { "fit", "none", "width", "height" };
static const char *themeNames[UI_THEME_COUNT] = { "dark", "light", "amber", "ocean" };

typedef struct Buf { char *s; int len, cap; } Buf;
static void Put(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(tmp, sizeof(tmp), fmt, ap); va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    if (b->len + n + 1 > b->cap)
    {
        int cap = b->cap ? b->cap*2 : 4096;
        while (cap < b->len + n + 1) cap *= 2;
        char *ns = (char *)realloc(b->s, cap);
        if (!ns) return;
        b->s = ns; b->cap = cap;
    }
    memcpy(b->s + b->len, tmp, n + 1);
    b->len += n;
}
// Strings keep \ and line breaks as \\ and \n
static const char *Escape(const char *s)
{
    static char out[2][512];
    static int k = 0;
    k ^= 1;
    int n = 0;
    for (; *s && n < 508; s++)
    {
        if (*s == '\\') { out[k][n++] = '\\'; out[k][n++] = '\\'; }
        else if (*s == '\n') { out[k][n++] = '\\'; out[k][n++] = 'n'; }
        else out[k][n++] = *s;
    }
    out[k][n] = 0;
    return out[k];
}
static void Unescape(const char *s, char *out, int size)
{
    int n = 0;
    for (; *s && n < size - 1; s++)
    {
        if (*s == '\\' && s[1] == 'n') { out[n++] = '\n'; s++; }
        else if (*s == '\\' && s[1] == '\\') { out[n++] = '\\'; s++; }
        else out[n++] = *s;
    }
    out[n] = 0;
}
static const char *Num(float v)     // shortest text that reads back the same (to 4 decimals)
{
    static char b[4][32];
    static int k = 0;
    k = (k + 1) & 3;
    snprintf(b[k], 32, "%.4f", v);
    char *e = b[k] + strlen(b[k]) - 1;
    while (e > b[k] && *e == '0') *e-- = 0;
    if (*e == '.') *e = 0;
    if (strcmp(b[k], "-0") == 0) snprintf(b[k], 32, "0");
    return b[k];
}
static bool SameColor(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

char *UiLayout_ToText(const UiLayout *l)
{
    Buf b = { 0 };
    Put(&b, "# UI layout (made with the open-road editor)\n");
    Put(&b, "layout\nformat = %d\n", Format_Version(FORMAT_UI));
    Put(&b, "size = %d %d\n", l->width, l->height);
    Put(&b, "scale = %s\n", scaleNames[l->scaleMode >= 0 && l->scaleMode < 4 ? l->scaleMode : 0]);
    Put(&b, "theme = %s\n", themeNames[l->theme >= 0 && l->theme < UI_THEME_COUNT ? l->theme : 0]);
    Put(&b, "text_size = %d\n", l->textSize);
    if (l->accent.a) Put(&b, "accent = %d %d %d %d\n", l->accent.r, l->accent.g, l->accent.b, l->accent.a);
    if (l->backdrop.a) Put(&b, "backdrop = %d %d %d %d\n", l->backdrop.r, l->backdrop.g, l->backdrop.b, l->backdrop.a);
    if (l->layer) Put(&b, "layer = %d\n", l->layer);
    if (l->pause) Put(&b, "pause = true\n");
    if (l->modal) Put(&b, "modal = true\n");
    if (l->cursor) Put(&b, "cursor = true\n");
    if (l->back[0]) Put(&b, "back = %s\n", Escape(l->back));
    if (l->script[0]) Put(&b, "script = %s\n", l->script);
    if (l->font[0]) Put(&b, "font = %s\n", l->font);
    for (int i = 0; i < l->widgetCount; i++)
    {
        const UiWidget *w = &l->widgets[i];
        UiWidget d;
        UiWidget_Init(&d, w->type);
        Put(&b, "\nwidget %s\n", UiType_Name(w->type));
        Put(&b, "name = %s\n", w->name);
        if (w->parent >= 0 && w->parent < l->widgetCount) Put(&b, "parent = %s\n", l->widgets[w->parent].name);
        Put(&b, "anchor = %s %s\n", anchorX[w->anchorX & 3], anchorY[w->anchorY & 3]);
        Put(&b, "rect = %s %s %s %s\n", Num(w->x), Num(w->y), Num(w->w), Num(w->h));
        if (strcmp(w->text, d.text) != 0) Put(&b, "text = %s\n", Escape(w->text));
        if (w->bind[0]) Put(&b, "bind = %s\n", w->bind);
        if (w->action[0]) Put(&b, "action = %s\n", Escape(w->action));
        if (w->visibleIf[0]) Put(&b, "visible_if = %s\n", w->visibleIf);
        if (w->enabledIf[0]) Put(&b, "enabled_if = %s\n", w->enabledIf);
        if (w->value != d.value) Put(&b, "value = %s\n", Num(w->value));
        if (w->min != d.min || w->max != d.max) Put(&b, "range = %s %s\n", Num(w->min), Num(w->max));
        if (w->step != d.step) Put(&b, "step = %s\n", Num(w->step));
        if (w->textSize) Put(&b, "text_size = %d\n", w->textSize);
        if (w->align != d.align) Put(&b, "align = %s\n", w->align == 0 ? "left" : (w->align == 1 ? "center" : "right"));
        if (!SameColor(w->color, d.color)) Put(&b, "color = %d %d %d %d\n", w->color.r, w->color.g, w->color.b, w->color.a);
        if (!SameColor(w->color2, d.color2)) Put(&b, "color2 = %d %d %d %d\n", w->color2.r, w->color2.g, w->color2.b, w->color2.a);
        if (w->radius != d.radius) Put(&b, "radius = %s\n", Num(w->radius));
        if (w->hidden) Put(&b, "hidden = true\n");
        if (w->disabled) Put(&b, "disabled = true\n");
        if (w->stack) Put(&b, "stack = %s\n", stackNames[w->stack % 3]);
        if (w->spacing != d.spacing) Put(&b, "spacing = %s\n", Num(w->spacing));
        if (w->padding != d.padding) Put(&b, "padding = %s\n", Num(w->padding));
        if (w->image[0]) Put(&b, "image = %s\n", w->image);
    }
    return b.s;
}

bool UiLayout_Save(const UiLayout *l, const char *path)
{
    char *t = UiLayout_ToText(l);
    if (!t) return false;
    bool ok = SaveFileText(Data_Path(path), t);
    free(t);
    return ok;
}

static int Pick(const char *v, const char *const *names, int n, int def)
{
    for (int i = 0; i < n; i++) if (strcmp(v, names[i]) == 0) return i;
    return def;
}
static int PickAnchor(const char *v, bool vertical)
{
    if (!strcmp(v, "left") || !strcmp(v, "top") || !strcmp(v, "start")) return UI_ANCHOR_START;
    if (!strcmp(v, "right") || !strcmp(v, "bottom") || !strcmp(v, "end")) return UI_ANCHOR_END;
    if (!strcmp(v, "stretch")) return UI_ANCHOR_STRETCH;
    (void)vertical;
    return UI_ANCHOR_CENTER;
}
static bool Bool(const char *v) { return !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "yes"); }
static Color ColorOf(const char *v)
{
    int r = 0, g = 0, b = 0, a = 255;
    int n = sscanf(v, "%d %d %d %d", &r, &g, &b, &a);
    if (n < 3) return (Color){ 0 };
    return (Color){ (unsigned char)Clamp((float)r, 0, 255), (unsigned char)Clamp((float)g, 0, 255), (unsigned char)Clamp((float)b, 0, 255), (unsigned char)Clamp((float)a, 0, 255) };
}

static void Warn(char *err, int size, int line, const char *fmt, const char *arg)
{
    if (!err || err[0]) return;      // the first problem is enough
    char a[64], m[128];
    snprintf(a, sizeof(a), "%.63s", arg);
    snprintf(m, sizeof(m), fmt, a);
    snprintf(err, size, "line %d: %.100s", line, m);
}

bool UiLayout_FromText(UiLayout *l, const char *text, char *err, int errSize)
{
    UiLayout_Init(l);
    if (err && errSize > 0) err[0] = 0;
    static char parents[UI_MAX_WIDGETS][UI_NAME];
    int cur = -2;           // -2: before any section, -1: layout, >= 0: widget
    bool tooMany = false;
    int lineNo = 0;
    const char *s = text;
    while (s && *s)
    {
        lineNo++;
        const char *e = strchr(s, '\n');
        int len = e ? (int)(e - s) : (int)strlen(s);
        char line[600];
        if (len > (int)sizeof(line) - 1) len = sizeof(line) - 1;
        memcpy(line, s, len); line[len] = 0;
        s = e ? e + 1 : NULL;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        int n = (int)strlen(p);
        while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r')) p[--n] = 0;
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq)
        {
            if (strcmp(p, "layout") == 0) { cur = -1; continue; }
            if (strncmp(p, "widget ", 7) == 0)
            {
                int t = UiType_ByName(p + 7);
                if (t < 0) { Warn(err, errSize, lineNo, "unknown widget type '%s'", p + 7); cur = -3; continue; }
                if (l->widgetCount >= UI_MAX_WIDGETS) { tooMany = true; cur = -3; continue; }
                cur = l->widgetCount++;
                UiWidget_Init(&l->widgets[cur], t);
                parents[cur][0] = 0;
                continue;
            }
            Warn(err, errSize, lineNo, "not understood: %s", p);
            continue;
        }
        *eq = 0;
        char *key = p, *val = eq + 1;
        int kn = (int)strlen(key);
        while (kn > 0 && (key[kn - 1] == ' ' || key[kn - 1] == '\t')) key[--kn] = 0;
        while (*val == ' ' || *val == '\t') val++;
        if (cur == -3) continue;        // inside a widget that was skipped
        if (cur == -1 || cur == -2)
        {
            if (!strcmp(key, "format"))
            {
                if (!Format_Readable(FORMAT_UI, atoi(val), NULL, err, errSize)) { UiLayout_Init(l); return false; }
            }
            else if (!strcmp(key, "size")) { sscanf(val, "%d %d", &l->width, &l->height); if (l->width < 16) l->width = 16; if (l->height < 16) l->height = 16; }
            else if (!strcmp(key, "scale")) l->scaleMode = Pick(val, scaleNames, 4, UI_SCALE_FIT);
            else if (!strcmp(key, "theme")) l->theme = Pick(val, themeNames, UI_THEME_COUNT, UI_THEME_DARK);
            else if (!strcmp(key, "text_size")) l->textSize = atoi(val);
            else if (!strcmp(key, "accent")) l->accent = ColorOf(val);
            else if (!strcmp(key, "backdrop")) l->backdrop = ColorOf(val);
            else if (!strcmp(key, "layer")) l->layer = atoi(val);
            else if (!strcmp(key, "pause")) l->pause = Bool(val);
            else if (!strcmp(key, "modal")) l->modal = Bool(val);
            else if (!strcmp(key, "cursor")) l->cursor = Bool(val);
            else if (!strcmp(key, "back")) Unescape(val, l->back, sizeof(l->back));
            else if (!strcmp(key, "script")) snprintf(l->script, OBJ_NAME, "%s", val);
            else if (!strcmp(key, "font")) snprintf(l->font, OBJ_NAME, "%s", val);
            else Warn(err, errSize, lineNo, "unknown layout key '%s'", key);
            continue;
        }
        UiWidget *w = &l->widgets[cur];
        if (!strcmp(key, "name")) snprintf(w->name, UI_NAME, "%s", val);
        else if (!strcmp(key, "parent")) snprintf(parents[cur], UI_NAME, "%s", val);
        else if (!strcmp(key, "anchor"))
        {
            char a[32] = "", b[32] = "";
            sscanf(val, "%31s %31s", a, b);
            w->anchorX = PickAnchor(a, false);
            w->anchorY = PickAnchor(b[0] ? b : a, true);
        }
        else if (!strcmp(key, "rect")) sscanf(val, "%f %f %f %f", &w->x, &w->y, &w->w, &w->h);
        else if (!strcmp(key, "text")) Unescape(val, w->text, sizeof(w->text));
        else if (!strcmp(key, "bind")) snprintf(w->bind, UI_NAME, "%s", val);
        else if (!strcmp(key, "action")) Unescape(val, w->action, sizeof(w->action));
        else if (!strcmp(key, "visible_if")) snprintf(w->visibleIf, UI_NAME, "%s", val);
        else if (!strcmp(key, "enabled_if")) snprintf(w->enabledIf, UI_NAME, "%s", val);
        else if (!strcmp(key, "value")) w->value = (float)atof(val);
        else if (!strcmp(key, "range")) sscanf(val, "%f %f", &w->min, &w->max);
        else if (!strcmp(key, "step")) w->step = (float)atof(val);
        else if (!strcmp(key, "text_size")) w->textSize = atoi(val);
        else if (!strcmp(key, "align")) w->align = !strcmp(val, "left") ? 0 : (!strcmp(val, "right") ? 2 : 1);
        else if (!strcmp(key, "color")) w->color = ColorOf(val);
        else if (!strcmp(key, "color2")) w->color2 = ColorOf(val);
        else if (!strcmp(key, "radius")) w->radius = (float)atof(val);
        else if (!strcmp(key, "hidden")) w->hidden = Bool(val);
        else if (!strcmp(key, "disabled")) w->disabled = Bool(val);
        else if (!strcmp(key, "stack")) w->stack = Pick(val, stackNames, 3, UI_STACK_NONE);
        else if (!strcmp(key, "spacing")) w->spacing = (float)atof(val);
        else if (!strcmp(key, "padding")) w->padding = (float)atof(val);
        else if (!strcmp(key, "image")) snprintf(w->image, OBJ_NAME, "%s", val);
        else Warn(err, errSize, lineNo, "unknown widget key '%s'", key);
    }
    for (int i = 0; i < l->widgetCount; i++)
    {
        l->widgets[i].parent = -1;
        if (!parents[i][0]) continue;
        int p = UiLayout_Find(l, parents[i]);
        if (p < 0 || !UiType_IsContainer(l->widgets[p].type)) Warn(err, errSize, 0, "parent '%s' is not a container in this layout", parents[i]);
        else l->widgets[i].parent = p;
    }
    for (int i = 0; i < l->widgetCount; i++) UiLayout_UniqueName(l, i);
    SortTree(l);
    if (tooMany && err && !err[0]) snprintf(err, errSize, "more than %d widgets: the rest were left out", UI_MAX_WIDGETS);
    return true;
}

bool UiLayout_Load(UiLayout *l, const char *path, char *err, int errSize)
{
    if (err && errSize > 0) err[0] = 0;
    char *t = Data_FileExists(Data_Path(path)) ? LoadFileText(Data_Path(path)) : NULL;
    if (!t)
    {
        UiLayout_Init(l);
        if (err) snprintf(err, errSize, "cannot read %s", path);
        return false;
    }
    bool ok = UiLayout_FromText(l, t, err, errSize);
    UnloadFileText(t);
    return ok;
}
