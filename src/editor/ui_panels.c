// Editor: the panels of a UI layout document: the widget tree, the widget palette, the inspector
#include "editor.h"

// ----------------------------------------------------------------------------
// Shared: widget type badges
// ----------------------------------------------------------------------------
static Color TypeColor(int type)
{
    if (UiType_IsContainer(type)) return (Color){ 230, 170, 70, 255 };
    if (type == UI_RECT || type == UI_METER || type == UI_IMAGE) return (Color){ 120, 200, 120, 255 };
    return (Color){ 110, 170, 240, 255 };
}

static void TypeBadge(int type, Rectangle r)
{
    static const char *const abbr[UI_TYPE_COUNT] = { "Bx", "Pn", "Gr", "Lb", "Bt", "Lk", "Tg", "TG", "Ck", "Sl", "Pr", "Cb", "Dd", "Sp", "Tx", "Ln", "St", "Rc", "Mt", "Im" };
    Color c = TypeColor(type);
    UI_RoundRect(r, 3, Fade(c, 0.25f));
    UI_TextIn(type >= 0 && type < UI_TYPE_COUNT ? abbr[type] : "?", r, 13, c, 1);
}

static const char *TypeTip(int type)
{
    switch (type)
    {
        case UI_BOX: return "Invisible container: groups widgets, can stack them in a row or column";
        case UI_PANEL: return "Container with a background (a title bar when it has text)";
        case UI_GROUP: return "Container with a titled frame";
        case UI_LABEL: return "Text; {name} shows a value, {name:%.1f} formats it";
        case UI_BUTTON: return "Button that runs its action when clicked";
        case UI_LABEL_BUTTON: return "Text that works as a button (a link)";
        case UI_TOGGLE: return "On / off button bound to a value";
        case UI_TOGGLE_GROUP: return "Row of buttons, one active: items A;B;C, the value is the index";
        case UI_CHECKBOX: return "Check box with a label, bound to a value";
        case UI_SLIDER: return "Slider between min and max, bound to a value";
        case UI_PROGRESS: return "Bar showing a value between min and max";
        case UI_COMBO: return "Click to cycle through items A;B;C";
        case UI_DROPDOWN: return "List that opens: items A;B;C";
        case UI_SPINNER: return "Whole number with - and + buttons";
        case UI_TEXTBOX: return "Editable text, bound to a text value";
        case UI_LINE: return "Separator line, with optional text";
        case UI_STATUS: return "Bar with text";
        case UI_RECT: return "Colored rectangle, rounded or not: backgrounds, frames, bars";
        case UI_METER: return "HUD bar filled by a value: health, fuel, stamina";
        case UI_IMAGE: return "A .png picture from the project folder";
    }
    return "";
}

// ----------------------------------------------------------------------------
// Widget tree
// ----------------------------------------------------------------------------
static int treePress = -2, treeDrag = -2;       // -2: none (-1 is the screen row)
static Vector2 treePressPos;
static int ctxWidget = -1;
static double lastTreeClick = 0;
static int lastTreeClickRow = -2;

static int Depth(const UiLayout *l, int i)
{
    int d = 0;
    for (int p = l->widgets[i].parent; p >= 0 && d < 64; p = l->widgets[p].parent) d++;
    return d;
}

// Places widget i before / after widget t (as its sibling) or inside container t (mode 0 before, 1 inside, 2 after)
static int DropWidget(UiLayout *l, int i, int t, int mode)
{
    if (t == i || (t >= 0 && UiLayout_IsAncestor(l, i, t))) return i;
    if (mode == 1) { int r = UiLayout_SetParent(l, i, t); return r >= 0 ? r : i; }
    char tname[UI_NAME];
    snprintf(tname, sizeof(tname), "%s", l->widgets[t].name);
    int r = UiLayout_SetParent(l, i, l->widgets[t].parent);
    if (r < 0) return i;
    i = r;
    for (int guard = 0; guard < UI_MAX_WIDGETS; guard++)
    {
        int tt = UiLayout_Find(l, tname);
        if (tt < 0) break;
        int want = mode == 0 ? tt : tt + UiLayout_ChildCount(l, tt) + 1;
        if (i <= want) break;
        int n = UiLayout_Move(l, i, -1);
        if (n == i) break;
        i = n;
    }
    return i;
}

void DrawUiTree(Rectangle r)
{
    UiDocState *u = CurUi();
    if (!u) return;
    UiLayout *l = &u->lay;
    bool edit = !u->preview;
    // toolbar
    float bx = r.x + 8, by = r.y + 6;
    Rectangle addB = { bx, by, 64, 24 };
    if (UI_Button(UID(0xE100, 1), addB, "+ Add", false) && edit) UiDoc_OpenAddMenu(0x9500, (Vector2){ addB.x, addB.y + 26 });
    bx += 68;
    struct { const char *t; const char *tip; } tb[4] = { { "Up", "Move up among its siblings (Ctrl+Up)" }, { "Down", "Move down among its siblings (Ctrl+Down)" },
                                                       { "Dup", "Duplicate with its children (Ctrl+D)" }, { "Del", "Delete with its children (Del)" } };
    float tbw = fminf(44, (r.x + r.width - 8 - bx)/4 - 2);
    for (int k = 0; k < 4; k++)
    {
        Rectangle b = { bx, by, tbw, 24 };
        bool ok = edit && u->sel >= 0;
        if (UI_Button(UID(0xE100, 2 + k), b, tb[k].t, false) && ok)
        {
            if (k == 0) UiDoc_MoveSelected(-1);
            else if (k == 1) UiDoc_MoveSelected(1);
            else if (k == 2) UiDoc_DuplicateSelected();
            else UiDoc_DeleteSelected();
        }
        if (UI_Hover(b) && !UI_PopupOpen()) Tooltip(tb[k].tip, (Vector2){ b.x, b.y + 30 });
        bx += tbw + 2;
    }
    float top = r.y + 36;
    Rectangle area = { r.x, top, r.width, r.y + r.height - top };
    float rowH = 22;
    int rows = l->widgetCount + 1;
    if (UI_Hover(area)) u->treeScroll -= GetMouseWheelMove()*rowH*3;
    u->treeScroll = Clamp(u->treeScroll, 0, fmaxf(0, rows*rowH + 40 - area.height));
    Vector2 m = GetMousePosition();
    int hoverRow = -2, dropMode = 0;
    UI_PushClip(area);
    for (int k = 0; k < rows; k++)
    {
        int i = k - 1;          // row 0: the screen (the layout itself)
        Rectangle row = { area.x + 4, area.y + 2 + k*rowH - u->treeScroll, area.width - 8, rowH };
        if (row.y + rowH < area.y || row.y > area.y + area.height) continue;
        bool h = UI_Hover(row);
        bool selRow = u->sel == i;
        if (h) hoverRow = i;
        if (selRow) UI_RoundRect(row, 4, COL_ACCENT_D);
        else if (h && treeDrag == -2) UI_RoundRect(row, 4, COL_HOVER);
        if (i < 0)
        {
            DrawRectangleLinesEx((Rectangle){ row.x + 6, row.y + 5, 18, 12 }, 1.5f, COL_UI_DOC);
            UI_TextIn(TextFormat("Screen  (%d x %d)", l->width, l->height), (Rectangle){ row.x + 30, row.y, row.width - 34, rowH }, 15, COL_TEXT, 0);
        }
        else
        {
            const UiWidget *w = &l->widgets[i];
            float x = row.x + 6 + Depth(l, i)*14;
            TypeBadge(w->type, (Rectangle){ x, row.y + 3, 22, 16 });
            Rectangle eye = { row.x + row.width - 22, row.y + 3, 18, 16 };
            float rightW = 26;
            if (w->visibleIf[0]) rightW += 22;
            Color tc = w->hidden ? COL_DIM : COL_TEXT;
            UI_TextIn(w->name, (Rectangle){ x + 28, row.y, row.x + row.width - rightW - x - 28, rowH }, 15, tc, 0);
            if (w->visibleIf[0])
            {
                Rectangle ch = { eye.x - 22, row.y + 4, 20, 14 };
                UI_Chip(ch, "if", COL_PANEL2, COL_DIM);
                if (UI_Hover(ch) && !UI_PopupOpen()) Tooltip(TextFormat("Shown while %s is true", w->visibleIf), (Vector2){ ch.x, ch.y + 20 });
            }
            // the eye: starts hidden or shown
            bool eh = UI_Hover(eye);
            Vector2 ec2 = { eye.x + 9, eye.y + 8 };
            Color ecol = w->hidden ? Fade(COL_DIM, 0.6f) : (eh ? COL_TEXT : COL_DIM);
            DrawEllipseLines((int)ec2.x, (int)ec2.y, 7, 4, ecol);
            if (!w->hidden) DrawCircleV(ec2, 2, ecol);
            else DrawLineEx((Vector2){ ec2.x - 6, ec2.y + 5 }, (Vector2){ ec2.x + 6, ec2.y - 5 }, 1.5f, ecol);
            if (eh && !UI_PopupOpen()) Tooltip(w->hidden ? "Starts hidden (ui.show shows it): click to show" : "Click to make it start hidden", (Vector2){ eye.x - 120, eye.y + 22 });
            if (eh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && edit) { l->widgets[i].hidden = !w->hidden; continue; }
        }
        // where a dragged widget would go
        if (treeDrag >= 0 && h)
        {
            float f = (m.y - row.y)/rowH;
            bool container = i < 0 || UiType_IsContainer(l->widgets[i].type);
            dropMode = i < 0 ? 1 : (container && f > 0.25f && f < 0.75f) ? 1 : (f < 0.5f ? 0 : 2);
            Color c = COL_UI_DOC;
            if (dropMode == 1) DrawRectangleLinesEx(row, 2, c);
            else DrawRectangle((int)row.x + 20, (int)(dropMode == 0 ? row.y : row.y + rowH - 2), (int)row.width - 20, 2, c);
        }
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        {
            UiDoc_Select(i);
            treePress = i; treePressPos = m;
            if (lastTreeClickRow == i && GetTime() - lastTreeClick < 0.35 && i >= 0) UI_FocusTextField(UID(0xE200, 1), l->widgets[i].name, true);  // double click: rename
            lastTreeClick = GetTime(); lastTreeClickRow = i;
        }
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && i >= 0 && edit)
        {
            UiDoc_Select(i);
            ctxWidget = i;
            static const char *const items[] = { "Duplicate", "Delete", "Copy", "Paste Inside / After", "-", "Move Up", "Move Down", "Move Out of Parent", "-", "Add Widget Here..." };
            UI_OpenMenu(0x9510, m, items, 10);
        }
    }
    // the empty space below the rows: drop onto the screen
    if (treeDrag >= 0 && hoverRow == -2 && UI_Hover(area)) { hoverRow = -1; dropMode = 1; }
    UI_PopClip();
    if (treePress != -2 && treeDrag == -2 && treePress >= 0 && edit && IsMouseButtonDown(MOUSE_BUTTON_LEFT) && Vector2Distance(m, treePressPos) > 5) treeDrag = treePress;
    if (treeDrag >= 0)
    {
        const char *nm = l->widgets[treeDrag].name;
        Rectangle chip = { m.x + 12, m.y + 6, UI_TextWidth(nm, 13) + 14, 18 };
        UI_RoundRect(chip, 4, COL_UI_DOC);
        UI_TextIn(nm, chip, 13, (Color){ 10, 24, 40, 255 }, 1);
    }
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
    {
        if (treeDrag >= 0 && hoverRow != -2 && treeDrag < l->widgetCount)
            UiDoc_Select(DropWidget(l, treeDrag, hoverRow, dropMode));
        treePress = treeDrag = -2;
    }

    int c = UI_MenuResult(0x9510);
    if (c >= 0 && ctxWidget >= 0 && ctxWidget < l->widgetCount)
    {
        UiDoc_Select(ctxWidget);
        switch (c)
        {
            case 0: UiDoc_DuplicateSelected(); break;
            case 1: UiDoc_DeleteSelected(); break;
            case 2: UiDoc_Copy(); break;
            case 3: UiDoc_Paste(); break;
            case 5: UiDoc_MoveSelected(-1); break;
            case 6: UiDoc_MoveSelected(1); break;
            case 7:
            {
                int p = l->widgets[ctxWidget].parent;
                if (p >= 0) UiDoc_Select(DropWidget(l, ctxWidget, p, 2));
                break;
            }
            case 9: UiDoc_OpenAddMenu(0x9500, GetMousePosition()); break;
        }
        ctxWidget = -1;
    }
}

// ----------------------------------------------------------------------------
// Palette
// ----------------------------------------------------------------------------
void DrawUiPalette(Rectangle r)
{
    UiDocState *u = CurUi();
    if (!u) return;
    static float scroll = 0;
    if (UI_Hover(r)) scroll -= GetMouseWheelMove()*60;
    scroll = Clamp(scroll, 0, 600);
    float y = r.y + 8 - scroll;
    const char *into = "the screen";
    if (u->sel >= 0)
    {
        const UiWidget *s = &u->lay.widgets[u->sel];
        int p = UiType_IsContainer(s->type) ? u->sel : s->parent;
        if (p >= 0) into = u->lay.widgets[p].name;
    }
    UI_TextIn(TextFormat("Adds into: %s", into), (Rectangle){ r.x + 10, y, r.width - 20, 18 }, 13, COL_DIM, 0);
    y += 24;
    static const int groups[3][14] = {
        { UI_BOX, UI_PANEL, UI_GROUP, -1 },
        { UI_LABEL, UI_BUTTON, UI_LABEL_BUTTON, UI_CHECKBOX, UI_TOGGLE, UI_TOGGLE_GROUP, UI_SLIDER, UI_SPINNER, UI_COMBO, UI_DROPDOWN, UI_TEXTBOX, UI_PROGRESS, UI_LINE, UI_STATUS },
        { UI_RECT, UI_METER, UI_IMAGE, -1 } };
    static const char *const groupNames[3] = { "CONTAINERS", "CONTROLS", "HUD" };
    float colW = (r.width - 26)/2;
    for (int g = 0; g < 3; g++)
    {
        UI_Text(groupNames[g], r.x + 10, y, 13, COL_DIM);
        y += 20;
        int n = 0;
        for (int k = 0; k < 14 && groups[g][k] >= 0; k++, n++)
        {
            int t = groups[g][k];
            Rectangle b = { r.x + 10 + (n % 2)*(colW + 6), y + (n/2)*30, colW, 26 };
            bool h = UI_Hover(b);
            UI_RoundRect(b, 4, h ? COL_HOVER : COL_PANEL2);
            TypeBadge(t, (Rectangle){ b.x + 4, b.y + 5, 22, 16 });
            UI_TextIn(UiType_Name(t), (Rectangle){ b.x + 30, b.y, b.width - 32, b.height }, 15, COL_TEXT, 0);
            if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !u->preview) UiDoc_AddWidget(t);
            if (h && !UI_PopupOpen()) Tooltip(TypeTip(t), (Vector2){ b.x, b.y + 30 });
        }
        y += ((n + 1)/2)*30 + 10;
    }
    UI_Text("TEMPLATES", r.x + 10, y, 13, COL_DIM);
    y += 20;
    for (int t = 0; t < UiDoc_TemplateCount(); t++)
    {
        Rectangle b = { r.x + 10, y, r.width - 20, 26 };
        if (UI_Button(UID(0xE300, t), b, UiDoc_TemplateName(t), false) && !u->preview) UiDoc_AddTemplate(t);
        y += 30;
    }
    y += 6;
    UI_TextIn("Drag widgets in the Widgets tab to move them into", (Rectangle){ r.x + 10, y, r.width - 20, 18 }, 13, COL_DIM, 0);
    UI_TextIn("containers; a container's Stack lines them up.", (Rectangle){ r.x + 10, y + 16, r.width - 20, 18 }, 13, COL_DIM, 0);
}

// ----------------------------------------------------------------------------
// Inspector
// ----------------------------------------------------------------------------
static float iy, ix, iw, labelW;
static int rowId;
static bool secClosed[8];

static Rectangle Row(const char *label, const char *tip)
{
    float h = 26;
    Rectangle lr = { ix + 12, iy, labelW - 12, h };
    UI_TextIn(label, lr, 15, COL_DIM, 0);
    if (tip && UI_Hover(lr) && !UI_PopupOpen()) Tooltip(tip, (Vector2){ lr.x, lr.y + 28 });
    Rectangle f = { ix + labelW, iy + 2, iw - labelW - 8, h - 4 };
    iy += h + 2;
    rowId++;
    return f;
}

static bool Section(const char *name, int k)
{
    Rectangle hdr = { ix + 6, iy + 4, iw - 12, 24 };
    bool hh = UI_Hover(hdr);
    UI_RoundRect(hdr, 4, hh ? COL_HOVER : COL_PANEL2);
    bool open = !secClosed[k];
    Vector2 ac = { hdr.x + hdr.width - 14, hdr.y + 12 };
    if (open) DrawTriangle((Vector2){ ac.x - 4, ac.y - 2 }, (Vector2){ ac.x, ac.y + 3 }, (Vector2){ ac.x + 4, ac.y - 2 }, COL_DIM);
    else DrawTriangle((Vector2){ ac.x - 2, ac.y - 4 }, (Vector2){ ac.x - 2, ac.y + 4 }, (Vector2){ ac.x + 3, ac.y }, COL_DIM);
    UI_Text(name, hdr.x + 10, hdr.y + 5, 13, COL_TEXT);
    if (hh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) secClosed[k] = !secClosed[k];
    iy += 32;
    return open;
}

static void Note(const char *text)
{
    UI_TextIn(text, (Rectangle){ ix + 12, iy, iw - 20, 18 }, 13, COL_DIM, 0);
    iy += 20;
}

static void FloatRow(const char *label, const char *tip, float *v, float step, float mn, float mx)
{
    Rectangle f = Row(label, tip);
    UI_FloatField(UID(0xE400, rowId), f, v, step, mn, mx, (Color){ 0 }, NULL);
}
static void IntRow(const char *label, const char *tip, int *v, int mn, int mx)
{
    Rectangle f = Row(label, tip);
    UI_IntField(UID(0xE400, rowId), f, v, mn, mx);
}
static void BoolRow(const char *label, const char *tip, bool *v)
{
    Rectangle f = Row(label, tip);
    UI_Checkbox(UID(0xE400, rowId), (Rectangle){ f.x, f.y, f.height, f.height }, v);
}
static void EnumRow(const char *label, const char *tip, int *v, const char *const *names, int n)
{
    Rectangle f = Row(label, tip);
    UI_EnumField(UID(0xE400, rowId), f, v, names, n);
}
static bool TextRow(const char *label, const char *tip, char *buf, int size, const char *placeholder)
{
    Rectangle f = Row(label, tip);
    return UI_TextField(UID(0xE400, rowId), f, buf, size, placeholder);
}

// A color whose alpha 0 means "the theme's": a Theme button until a color is picked, then the color, its alpha and a reset
static void ColorRow(const char *label, const char *tip, Color *c, Color start)
{
    Rectangle f = Row(label, tip);
    if (c->a == 0)
    {
        if (UI_Button(UID(0xE400, rowId), f, "Theme (click to pick)", false)) *c = start;
        return;
    }
    Rectangle cf = { f.x, f.y, f.width - 86, f.height }, af = { f.x + f.width - 82, f.y, 50, f.height }, xb = { f.x + f.width - 28, f.y, 28, f.height };
    UI_ColorField(UID(0xE400, rowId), cf, c);
    int a = c->a;
    if (UI_IntField(UID(0xE410, rowId), af, &a, 1, 255)) c->a = (unsigned char)a;
    if (UI_Hover(af) && !UI_PopupOpen()) Tooltip("Opacity (1 - 255)", (Vector2){ af.x, af.y + 28 });
    if (UI_Button(UID(0xE420, rowId), xb, "x", false)) *c = (Color){ 0 };
    if (UI_Hover(xb) && !UI_PopupOpen()) Tooltip("Back to the theme's color", (Vector2){ xb.x - 60, xb.y + 28 });
}

// Menus of choices for a text row (actions, values, files): a field plus a "v" button
#define MAX_CHOICES 72
static char choiceVals[MAX_CHOICES][UI_ACTION];
static const char *choiceNames[MAX_CHOICES];
static int choiceCount;
static char *choiceTarget;
static int choiceTargetSize;
static bool choiceAppend;

static void AddChoice(const char *v)
{
    if (choiceCount >= MAX_CHOICES) return;
    snprintf(choiceVals[choiceCount], UI_ACTION, "%.*s", UI_ACTION - 1, v);
    choiceNames[choiceCount] = choiceVals[choiceCount];
    choiceCount++;
}

static bool ChoiceRow(const char *label, const char *tip, char *buf, int size, const char *placeholder, int kind)
{
    Rectangle f = Row(label, tip);
    Rectangle tf = { f.x, f.y, f.width - 30, f.height }, bt = { f.x + f.width - 27, f.y, 27, f.height };
    bool changed = UI_TextField(UID(0xE400, rowId), tf, buf, size, placeholder);
    if (UI_Button(UID(0xE430, rowId), bt, "v", false))
    {
        choiceCount = 0; choiceTarget = buf; choiceTargetSize = size; choiceAppend = false;
        char files[48][OBJ_NAME];
        AddChoice("(none)");
        if (kind == 0)          // actions
        {
            AddChoice("close"); AddChoice("reload"); AddChoice("quit");
            AddChoice("call:my_function"); AddChoice("event:my_event");
            int n = Res_ListFiles(Ui_Extensions, 1, files, 48);
            for (int k = 0; k < n; k++) AddChoice(TextFormat("open:%s", files[k]));
            for (int k = 0; k < n; k++) AddChoice(TextFormat("swap:%s", files[k]));
            for (int k = 0; k < n && k < 10; k++) AddChoice(TextFormat("toggle:%s", files[k]));
            static const char *const sceneExt[1] = { ".scene" };
            int ns = Res_ListFiles(sceneExt, 1, files, 48);
            for (int k = 0; k < ns; k++) if (strcmp(GetFileName(files[k]), "editor_play.scene") != 0) AddChoice(TextFormat("scene:%s", files[k]));
            choiceAppend = buf[0] && (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT));
        }
        else if (kind == 1)     // values: the engine's, then the ones this layout already uses
        {
            static const char *const eng[] = { "$fps", "$time", "$volume", "$fullscreen", "$scene", "$hour", "$clock" };
            for (int k = 0; k < 7; k++) AddChoice(eng[k]);
            UiDocState *u = CurUi();
            for (int i = 0; u && i < u->lay.widgetCount; i++)
            {
                const char *names[3] = { u->lay.widgets[i].bind, u->lay.widgets[i].visibleIf, u->lay.widgets[i].enabledIf };
                for (int j = 0; j < 3; j++)
                {
                    const char *nm = names[j][0] == '!' ? names[j] + 1 : names[j];
                    if (!nm[0]) continue;
                    bool have = false;
                    for (int c = 0; c < choiceCount; c++) if (strcmp(choiceVals[c], nm) == 0) have = true;
                    if (!have) AddChoice(nm);
                }
            }
        }
        else                    // files: kind 2 scripts, 3 fonts, 4 images
        {
            static const char *const lua[1] = { ".lua" }, *const fonts[2] = { ".ttf", ".otf" }, *const png[1] = { ".png" };
            int n = kind == 2 ? Res_ListFiles(lua, 1, files, 48) : kind == 3 ? Res_ListFiles(fonts, 2, files, 48) : Res_ListFiles(png, 1, files, 48);
            for (int k = 0; k < n; k++) AddChoice(files[k]);
            if (n == 0) Log(LOG_INFO_C, "No %s files in %s yet.", kind == 2 ? ".lua" : kind == 3 ? ".ttf/.otf" : ".png", Data_Dir());
        }
        UI_OpenMenu(0x9520, (Vector2){ f.x, f.y + f.height + 2 }, choiceNames, choiceCount);
    }
    if (UI_Hover(bt) && !UI_PopupOpen()) Tooltip(kind == 0 ? "Pick an action (Shift: add it after the current one)" : "Pick from a list", (Vector2){ bt.x - 120, bt.y + 28 });
    return changed;
}

static void ChoiceResult(void)
{
    int c = UI_MenuResult(0x9520);
    if (c < 0 || c >= choiceCount || !choiceTarget) return;
    if (c == 0) choiceTarget[0] = 0;
    else if (choiceAppend) { char t[UI_ACTION * 2]; snprintf(t, sizeof(t), "%s; %s", choiceTarget, choiceVals[c]); snprintf(choiceTarget, choiceTargetSize, "%s", t); }
    else snprintf(choiceTarget, choiceTargetSize, "%s", choiceVals[c]);
    choiceTarget = NULL;
}

// The 4 x 4 anchor grid: columns left / center / right / stretch, rows top / middle / bottom / stretch.
// A click keeps the widget where it is on screen.
static void AnchorGrid(UiLayout *l, int i)
{
    UiWidget *w = &l->widgets[i];
    float cell = 24, gx = ix + labelW, gy = iy + 2;
    UI_TextIn("Anchor", (Rectangle){ ix + 12, iy, labelW - 12, 26 }, 15, COL_DIM, 0);
    for (int ay = 0; ay < 4; ay++)
        for (int ax = 0; ax < 4; ax++)
        {
            Rectangle c = { gx + ax*(cell + 3), gy + ay*(cell + 3), cell, cell };
            bool on = w->anchorX == ax && w->anchorY == ay, h = UI_Hover(c);
            UI_RoundRect(c, 3, on ? COL_ACCENT_D : (h ? COL_HOVER : COL_FIELD));
            Rectangle in = { c.x + 4, c.y + 4, cell - 8, cell - 8 };
            DrawRectangleLinesEx(in, 1, Fade(COL_DIM, 0.6f));
            Color mc = on ? COL_ACCENT : COL_TEXT;
            float px[3] = { in.x + 3, in.x + in.width/2, in.x + in.width - 3 }, py[3] = { in.y + 3, in.y + in.height/2, in.y + in.height - 3 };
            if (ax < 3 && ay < 3) DrawRectangle((int)px[ax] - 2, (int)py[ay] - 2, 4, 4, mc);
            else if (ax == 3 && ay < 3) DrawRectangle((int)in.x + 2, (int)py[ay] - 1, (int)in.width - 4, 3, mc);
            else if (ay == 3 && ax < 3) DrawRectangle((int)px[ax] - 1, (int)in.y + 2, 3, (int)in.height - 4, mc);
            else DrawRectangle((int)in.x + 2, (int)in.y + 2, (int)in.width - 4, (int)in.height - 4, mc);
            if (h && !UI_PopupOpen())
            {
                static const char *const xn[4] = { "left", "center", "right", "stretch" }, *const yn[4] = { "top", "middle", "bottom", "stretch" };
                Tooltip(TextFormat("Anchor %s / %s", xn[ax], yn[ay]), (Vector2){ c.x, c.y + cell + 6 });
            }
            if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !on)
            {
                Rectangle view = { 0, 0, (float)l->width, (float)l->height };
                static Rectangle rs[UI_MAX_WIDGETS];
                UiLayout_Rects(l, view, false, rs, NULL);
                w->anchorX = ax; w->anchorY = ay;
                UiLayout_SetRect(l, i, view, rs[i]);
            }
        }
    iy += 4*(cell + 3) + 6;
}

static void LayoutInspector(UiDocState *u)
{
    UiLayout *l = &u->lay;
    static const char *const scaleNames[] = { "Fit (keep aspect)", "None (pixels)", "Match width", "Match height" };
    static const char *const themeNames[] = { "Dark", "Light", "Amber", "Ocean" };
    if (Section("SCREEN", 0))
    {
        IntRow("Width", "Reference width: positions and sizes are in these units", &l->width, 64, 4096);
        IntRow("Height", "Reference height", &l->height, 64, 4096);
        EnumRow("Scale", "How the layout scales to other screen sizes", &l->scaleMode, scaleNames, 4);
        EnumRow("Theme", "raygui colors of the controls", &l->theme, themeNames, UI_THEME_COUNT);
        IntRow("Text size", "Default text size (reference units)", &l->textSize, 6, 200);
        ColorRow("Accent", "Focus / pressed color of the controls", &l->accent, (Color){ 245, 176, 65, 255 });
        ColorRow("Backdrop", "Drawn over the whole screen under the layout (menus dim the game)", &l->backdrop, (Color){ 0, 0, 0, 150 });
        ChoiceRow("Font", ".ttf / .otf file (empty: raylib's font)", l->font, OBJ_NAME, "(default)", 3);
    }
    if (Section("BEHAVIOR", 1))
    {
        IntRow("Layer", "Higher layers draw on top and take input first", &l->layer, -999, 999);
        BoolRow("Pause game", "While open: scripts, physics and time stop", &l->pause);
        BoolRow("Modal", "While open: layouts under it and node scripts get no input; keys / gamepad move the focus", &l->modal);
        BoolRow("Show mouse", "While open: the mouse cursor is shown and free", &l->cursor);
        ChoiceRow("Back action", "Runs on Esc / gamepad B (e.g. close)", l->back, UI_ACTION, "(none)", 0);
        ChoiceRow("Script", "Lua file with on_open / on_close / on_update and functions for call: actions", l->script, OBJ_NAME, "(none)", 2);
    }
    if (Section("PROJECT", 2))
    {
        const Project *pj = Project_Get();
        const char *rel = docs[curDoc].rel;
        bool any = false;
        if (SameNoCase(pj->hud, rel, -1)) { Note("project.ini hud: opens with every scene."); any = true; }
        if (SameNoCase(pj->startMenu, rel, -1)) { Note("project.ini start_menu: opens when the game starts."); any = true; }
        if (SameNoCase(pj->pauseMenu, rel, -1)) { Note("project.ini pause_menu: the pause action opens it."); any = true; }
        if (!any)
        {
            Note("Not opened by project.ini. Open it with a UICanvas");
            Note("node, a hud / start_menu / pause_menu line in");
            Note(TextFormat("project.ini, or ui.open(\"%s\") in Lua.", rel));
        }
    }
    Note(TextFormat("%d / %d widgets", l->widgetCount, UI_MAX_WIDGETS));
}

static void WidgetInspector(UiDocState *u)
{
    UiLayout *l = &u->lay;
    int i = u->sel;
    UiWidget *w = &l->widgets[i];
    int t = w->type;
    // header: the name and the type
    TypeBadge(t, (Rectangle){ ix + 10, iy + 5, 24, 18 });
    if (UI_TextField(UID(0xE200, 1), (Rectangle){ ix + 40, iy, iw - 46, 26 }, w->name, UI_NAME, "Name"))
    {
        if (!w->name[0]) snprintf(w->name, UI_NAME, "%s", UiType_Name(t));
        UiLayout_UniqueName(l, i);
    }
    iy += 30;
    UI_TextIn(TextFormat("%s   in %s", UiType_Name(t), w->parent >= 0 ? l->widgets[w->parent].name : "the screen"), (Rectangle){ ix + 12, iy, iw - 20, 18 }, 13, COL_DIM, 0);
    iy += 22;
    UI_TextIn(TypeTip(t), (Rectangle){ ix + 12, iy, iw - 20, 18 }, 13, COL_DIM, 0);
    iy += 22;

    bool stacked = w->parent >= 0 && l->widgets[w->parent].stack != UI_STACK_NONE;
    if (Section("PLACEMENT", 3))
    {
        {
            if (stacked) Note(l->widgets[w->parent].stack == UI_STACK_VERTICAL ? "In a column: the stack sets its top; the anchor sets X / width."
                                                                              : "In a row: the stack sets its left; the anchor sets Y / height.");
            AnchorGrid(l, i);
            static const char *const xl[4] = { "Left", "Center X", "Right margin", "Left margin" }, *const yl[4] = { "Top", "Center Y", "Bottom margin", "Top margin" };
            int ax = w->anchorX & 3, ay = w->anchorY & 3;
            FloatRow(xl[ax], "Reference units from the anchor", &w->x, 1, -8192, 8192);
            FloatRow(yl[ay], "Reference units from the anchor", &w->y, 1, -8192, 8192);
            FloatRow(ax == UI_ANCHOR_STRETCH ? "Right margin" : "Width", NULL, &w->w, 1, ax == UI_ANCHOR_STRETCH ? -8192 : 0, 8192);
            FloatRow(ay == UI_ANCHOR_STRETCH ? "Bottom margin" : "Height", NULL, &w->h, 1, ay == UI_ANCHOR_STRETCH ? -8192 : 0, 8192);
        }
    }
    if (UiType_IsContainer(t) && Section("CHILDREN", 4))
    {
        static const char *const stackNames[] = { "None (free)", "Vertical (column)", "Horizontal (row)" };
        static const char *const alignNames[] = { "Start", "Center", "End" };
        EnumRow("Stack", "Line the children up in a column or a row", &w->stack, stackNames, 3);
        if (w->stack != UI_STACK_NONE)
        {
            EnumRow("Align", "Where the stacked children sit along the stack", &w->align, alignNames, 3);
            FloatRow("Spacing", "Gap between stacked children", &w->spacing, 1, 0, 1000);
        }
        FloatRow("Padding", "Inner margin", &w->padding, 1, 0, 1000);
        if (t == UI_PANEL || t == UI_GROUP) TextRow("Title", "Panel: a title bar; Group: the frame's title", w->text, UI_TEXT, "(none)");
        Note(TextFormat("%d widget%s inside", UiLayout_ChildCount(l, i), UiLayout_ChildCount(l, i) == 1 ? "" : "s"));
    }
    bool hasText = !UiType_IsContainer(t) && t != UI_RECT && t != UI_METER && t != UI_IMAGE;
    bool list = t == UI_TOGGLE_GROUP || t == UI_COMBO || t == UI_DROPDOWN;
    if ((hasText || t == UI_RECT || t == UI_METER || t == UI_IMAGE) && Section("CONTENT", 5))
    {
        if (hasText && t != UI_TEXTBOX)
            TextRow(list ? "Items" : "Text", list ? "Items separated by ; (A;B;C)" : "{name} shows a value, {name:%.1f} formats it, \\n starts a new line", w->text, UI_TEXT, "(none)");
        if (hasText)
        {
            IntRow("Text size", "0: the layout's", &w->textSize, 0, 200);
            if (t == UI_LABEL || t == UI_BUTTON || t == UI_LABEL_BUTTON)
            {
                static const char *const al[] = { "Left", "Center", "Right" };
                EnumRow("Align", NULL, &w->align, al, 3);
            }
        }
        if (t == UI_LABEL || t == UI_LABEL_BUTTON) ColorRow("Text color", NULL, &w->color, WHITE);
        if (t == UI_RECT) { ColorRow("Fill", NULL, &w->color, (Color){ 0, 0, 0, 140 }); ColorRow("Border", NULL, &w->color2, WHITE); }
        if (t == UI_METER) { ColorRow("Fill", NULL, &w->color, (Color){ 90, 200, 90, 255 }); ColorRow("Back", NULL, &w->color2, (Color){ 30, 30, 30, 200 }); }
        if (t == UI_RECT || t == UI_METER) FloatRow("Corner radius", NULL, &w->radius, 0.5f, 0, 500);
        if (t == UI_IMAGE)
        {
            ChoiceRow("Image", ".png file in the project folder", w->image, OBJ_NAME, "(none)", 4);
            ColorRow("Tint", NULL, &w->color, WHITE);
        }
    }
    if ((UiType_HasValue(t) || t == UI_TEXTBOX) && Section("VALUE", 6))
    {
        ChoiceRow("Bind", "The named value it shows and changes (empty: the widget's name). $volume, $fullscreen... are the engine's",
                  w->bind, UI_NAME, w->name, 1);
        if (t == UI_CHECKBOX || t == UI_TOGGLE)
        {
            bool on = w->value != 0;
            BoolRow("Starts on", "Used until the value is set (and in the editor)", &on);
            w->value = on ? 1.0f : 0.0f;
        }
        else if (list) { int v = (int)w->value; IntRow("Starts at item", "0: the first", &v, 0, 64); w->value = (float)v; }
        else if (t != UI_TEXTBOX)
        {
            FloatRow("Start value", "Used until the value is set (and in the editor)", &w->value, w->step > 0 ? w->step : 0.01f, -1e6f, 1e6f);
            FloatRow("Min", NULL, &w->min, 0.1f, -1e6f, 1e6f);
            FloatRow("Max", NULL, &w->max, 0.1f, -1e6f, 1e6f);
            if (t == UI_SLIDER || t == UI_SPINNER) FloatRow("Step", "Change per key / gamepad press", &w->step, 0.01f, 0, 1e6f);
        }
        if (t == UI_TEXTBOX) Note("Lua: ui.get(name) reads the text.");
    }
    if (Section("BEHAVIOR", 7))
    {
        bool acts = UiType_Focusable(t) || t == UI_LABEL_BUTTON;
        if (acts) ChoiceRow("Action", "Runs on click (or change). Chain with ;  close, open:file, swap:file, toggle:file, scene:file, reload, quit, call:fn, event:name",
                            w->action, UI_ACTION, "(none)", 0);
        ChoiceRow("Visible if", "Shown only while this value is true (!name: while false)", w->visibleIf, UI_NAME, "(always)", 1);
        if (acts || UiType_IsContainer(t)) ChoiceRow("Enabled if", "Enabled only while this value is true (!name: while false)", w->enabledIf, UI_NAME, "(always)", 1);
        BoolRow("Starts hidden", "ui.show(layout, name) shows it", &w->hidden);
        if (acts || UiType_IsContainer(t)) BoolRow("Starts disabled", "ui.enable(layout, name) enables it", &w->disabled);
    }
}

void DrawUiInspector(Rectangle r)
{
    UiDocState *u = CurUi();
    if (!u) return;
    if (u->sel >= u->lay.widgetCount) u->sel = -1;
    Rectangle area = { r.x, r.y + 4, r.width, r.height - 4 };
    if (UI_Hover(area)) u->inspScroll -= GetMouseWheelMove()*60;
    if (u->inspScroll < 0) u->inspScroll = 0;
    UI_PushClip(area);
    ix = area.x; iw = area.width; iy = area.y + 2 - u->inspScroll; labelW = fminf(iw*0.42f, 140); rowId = 0;
    float start = iy;
    if (u->preview) Note("Previewing: P or Esc goes back to editing.");
    if (u->sel < 0) LayoutInspector(u); else WidgetInspector(u);
    float used = iy - start;
    if (u->inspScroll > fmaxf(0, used - area.height + 40)) u->inspScroll = fmaxf(0, used - area.height + 40);
    UI_PopClip();
    ChoiceResult();
}
