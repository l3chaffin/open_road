// Editor: dock tabs, the scene tree and the class list
#include "editor.h"

// ----------------------------------------------------------------------------
// Docks
// ----------------------------------------------------------------------------
Rectangle DockTabs(int id, Rectangle r, const char *const *names, int n, int *active)
{
    UI_RoundRect(r, UI_RADIUS, COL_PANEL);
    DrawRectangle((int)r.x + 8, (int)r.y + TAB_H - 1, (int)r.width - 16, 1, COL_PANEL2);
    float x = r.x + 8;
    for (int i = 0; i < n; i++)
    {
        float w = UI_TextWidth(names[i], 15) + 20;
        Rectangle t = { x, r.y + 2, w, TAB_H - 3 };
        bool h = UI_Hover(t);
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) *active = i;
        if (i == *active) UI_RoundRect((Rectangle){ t.x + 6, r.y + TAB_H - 3, t.width - 12, 3 }, 1.5f, COL_ACCENT);
        UI_TextIn(names[i], t, 15, i == *active ? COL_TEXT : (h ? COL_TEXT : COL_DIM), 1);
        x += w + 4;
    }
    (void)id;
    return (Rectangle){ r.x, r.y + TAB_H, r.width, r.height - TAB_H };
}

// --- Scene tree ---
typedef struct Row { int id, depth; } Row;
static Row rows[MAX_OBJECTS];
static int rowCount;
static char treeFilter[64] = "";
float treeScroll = 0;
int treeDragId = -1, treePressId = -1;
static Vector2 treePressPos;
int renameId = -1;
int contextId = -1;
static double lastClickTime = 0;
int lastClickId = -1;
bool scrollToSel = false;

static bool NameMatch(const char *name, const char *f)
{
    char a[OBJ_NAME], b[64];
    int i;
    for (i = 0; name[i] && i < OBJ_NAME - 1; i++) a[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    a[i] = 0;
    for (i = 0; f[i] && i < 63; i++) b[i] = (char)((f[i] >= 'A' && f[i] <= 'Z') ? f[i] + 32 : f[i]);
    b[i] = 0;
    return strstr(a, b) != NULL;
}

static bool SubtreeMatches(int id)
{
    if (NameMatch(Scene_Get(id)->name, treeFilter) || NameMatch(Scene_Class(Scene_Get(id)->cls)->name, treeFilter)) return true;
    for (int k = 0; k < childCount[id]; k++) if (SubtreeMatches(CHILD(id, k))) return true;
    return false;
}

static void Flatten(int id, int depth)
{
    bool filtering = treeFilter[0] != 0;
    if (filtering && !SubtreeMatches(id)) return;
    rows[rowCount++] = (Row){ id, depth };
    if (expanded[id] || filtering)
        for (int k = 0; k < childCount[id]; k++) Flatten(CHILD(id, k), depth + 1);
}

void DrawSceneTree(Rectangle r)
{
    // toolbar
    Rectangle addB = { r.x + 6, r.y + 6, 28, 26 };
    if (UI_Button(0x3001, addB, "+", false) && !playing)
    {
        OpenAddNodeMenu(0x3002, (Vector2){ addB.x, addB.y + 28 }, true);
    }
    int addRes = UI_MenuResult(0x3002);
    if (addRes >= 0 && addRes == addMenuCount - 1) OpenPrefabMenu(0x3010, GetMousePosition());
    else if (addRes >= 0) CreateObject(addMenuCls[addRes], sel >= 0 ? sel : Scene_Root());
    int prefabRes = UI_MenuResult(0x3010);
    if (prefabRes >= 0 && prefabRes < prefabMenuCount && !playing)
        InstantiateAt(prefabMenuPaths[prefabRes], sel >= 0 ? sel : Scene_Root(), (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f });
    UI_TextField(0x3003, (Rectangle){ r.x + 40, r.y + 6, r.width - 46, 26 }, treeFilter, sizeof(treeFilter), "Filter nodes");

    Rectangle area = { r.x, r.y + 38, r.width, r.height - 38 };
    BuildChildren();        // nodes may have been created or deleted earlier this frame (Del key, ribbon)
    rowCount = 0;
    for (int i = 0; i < rootCount; i++) Flatten(rootList[i], 0);
    const float rh = 22;
    float content = rowCount*rh + 8;
    if (UI_Hover(area)) treeScroll -= GetMouseWheelMove()*rh*3;
    if (scrollToSel)
    {
        for (int i = 0; i < rowCount; i++)
            if (rows[i].id == sel)
            {
                float y = i*rh;
                if (y < treeScroll) treeScroll = y - rh*2;
                if (y + rh > treeScroll + area.height) treeScroll = y - area.height + rh*3;
            }
        scrollToSel = false;
    }
    treeScroll = Clamp(treeScroll, 0, fmaxf(0, content - area.height));

    UI_PushClip(area);
    Vector2 m = GetMousePosition();
    int dropTarget = -1, dropMode = 0;
    for (int i = 0; i < rowCount; i++)
    {
        float y = area.y + 4 + i*rh - treeScroll;
        if (y + rh < area.y || y > area.y + area.height) continue;
        int id = rows[i].id;
        Object *o = Scene_Get(id);
        if (!o) continue;       // safety: never draw a deleted node
        Rectangle row = { area.x, y, area.width, rh };
        bool hover = UI_Hover(row);
        if (id == sel) { DrawRectangleRec(row, Fade(COL_ACCENT, 0.17f)); DrawRectangle((int)row.x, (int)row.y + 2, 3, (int)row.height - 4, COL_ACCENT); }
        else if (hover) DrawRectangleRec(row, COL_PANEL2);
        float x = area.x + 6 + rows[i].depth*16;
        // expand arrow
        if (childCount[id] > 0)
        {
            Rectangle ar = { x, y, 16, rh };
            bool open = expanded[id] || treeFilter[0];
            Vector2 c = { x + 8, y + rh/2 };
            if (open) DrawTriangle((Vector2){ c.x - 4, c.y - 2 }, (Vector2){ c.x, c.y + 3 }, (Vector2){ c.x + 4, c.y - 2 }, COL_DIM);
            else DrawTriangle((Vector2){ c.x - 2, c.y - 4 }, (Vector2){ c.x - 2, c.y + 4 }, (Vector2){ c.x + 3, c.y }, COL_DIM);
            if (UI_Hover(ar) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { expanded[id] = !expanded[id]; treePressId = -2; }
        }
        x += 18;
        NodeIcon(id, (Vector2){ x + 7, y + rh/2 }, 7);
        x += 20;
        bool vis = Scene_EffectiveVisible(id);
        Rectangle nameR = { x, y, area.x + area.width - x - 28, rh };
        if (renameId == id)
        {
            char buf[OBJ_NAME]; snprintf(buf, sizeof(buf), "%s", o->name);
            if (UI_TextField(0x3100, (Rectangle){ nameR.x, y + 1, nameR.width, rh - 2 }, buf, OBJ_NAME, NULL))
            {
                if (buf[0]) { snprintf(o->name, OBJ_NAME, "%s", buf); Scene_UniqueName(id); }
                renameId = -1;
            }
            if (!UI_IsTyping()) renameId = -1;
        }
        else
        {
            // Prefab instances in the prefab color, their parts (from the prefab file) in a paler one
            Color nc = o->prefab[0] && !o->prefabPart ? COL_PREFAB : (o->prefabPart ? COL_PREFAB_PART : COL_TEXT);
            UI_TextIn(o->name, nameR, 15, vis ? nc : COL_DIM, 0);
        }
        // visibility toggle (Node3D)
        if (Scene_Class(o->cls)->hasTransform)
        {
            Rectangle eye = { area.x + area.width - 26, y + 3, 20, rh - 6 };
            bool eh = UI_Hover(eye);
            Color ec2 = o->visible ? (eh ? WHITE : COL_DIM) : Fade(COL_DIM, 0.4f);
            DrawEllipseLines((int)(eye.x + 10), (int)(eye.y + 8), 8, 4.5f, ec2);
            if (o->visible) DrawCircle((int)(eye.x + 10), (int)(eye.y + 8), 2.5f, ec2);
            else DrawLineEx((Vector2){ eye.x + 2, eye.y + 14 }, (Vector2){ eye.x + 18, eye.y + 2 }, 1.5f, ec2);
            if (eh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !playing)
            {
                TrackCommit();
                UBegin(); USnap(id); o->visible = !o->visible; UCommit(TextFormat("Toggle visibility: %s", o->name));
                TrackReset();
                treePressId = -2;
            }
        }
        // interactions
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && treePressId != -2 && renameId != id)
        {
            double now = GetTime();
            if (lastClickId == id && now - lastClickTime < 0.35 && !playing && !o->prefabPart) renameId = id;
            lastClickId = id; lastClickTime = now;
            Select(id);
            treePressId = id; treePressPos = m;
        }
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))
        {
            Select(id);
            contextId = id;
            static const char *items[] = { "Add Child Node...", "Rename (F2)", "Duplicate (Ctrl+D)", "Delete (Del)", "Save as Prefab...", "-", "Focus in Viewport (F)", "Expand All", "Collapse All", "Edit Prefab" };
            UI_OpenMenu(0x3200, m, items, Prefab_InstanceRoot(id) >= 0 ? 10 : 9);   // Edit Prefab: in an instance
        }
        if (treeDragId >= 0 && hover)
        {
            float fy = (m.y - y)/rh;
            dropTarget = id;
            dropMode = fy < 0.25f ? -1 : (fy > 0.75f ? 1 : 0);
            Color dc = COL_ACCENT;
            if (dropMode == 0) DrawRectangleLinesEx(row, 1.5f, dc);
            else DrawRectangle((int)(x - 20), (int)(dropMode < 0 ? y : y + rh - 2), (int)(area.width - (x - 20 - area.x)), 2, dc);
        }
    }
    UI_PopClip();
    if (treePressId == -2 && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) treePressId = -1;

    // drag & drop reparenting
    if (treePressId >= 0 && treeDragId < 0 && IsMouseButtonDown(MOUSE_BUTTON_LEFT) && Vector2Distance(m, treePressPos) > 6 && !playing)
        treeDragId = treePressId;
    if (treeDragId >= 0)
    {
        Object *d = Scene_Get(treeDragId);
        if (d) { DrawRectangle((int)m.x + 12, (int)m.y + 4, (int)UI_TextWidth(d->name, 15) + 12, 22, Fade(COL_PANEL2, 0.9f)); UI_Text(d->name, m.x + 18, m.y + 7, 15, COL_TEXT); }
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
        {
            if (dropTarget >= 0 && dropTarget != treeDragId) Reparent(treeDragId, dropTarget, dropMode);
            treeDragId = -1;
        }
    }
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) treePressId = -1;

    int cm = UI_MenuResult(0x3200);
    if (cm >= 0 && Scene_Get(contextId))
    {
        switch (cm)
        {
            case 0:
                OpenAddNodeMenu(0x3002, GetMousePosition(), true);
                break;
            case 1: if (playing) break; if (Scene_Get(contextId)->prefabPart) PartWarning(contextId, "renamed"); else renameId = contextId; break;
            case 2: if (!playing) DuplicateSelected(); break;
            case 3: if (!playing) DeleteSelected(); break;
            case 4: SaveAsPrefab(contextId); break;
            case 6: FocusSelection(); break;
            case 7: { static int sub[MAX_OBJECTS]; int n = 0; CollectSubtree(contextId, sub, &n, MAX_OBJECTS); for (int i = 0; i < n; i++) expanded[sub[i]] = true; } break;
            case 8: { static int sub[MAX_OBJECTS]; int n = 0; CollectSubtree(contextId, sub, &n, MAX_OBJECTS); for (int i = 0; i < n; i++) expanded[sub[i]] = false; } break;
            case 9: { int r = Prefab_InstanceRoot(contextId); if (r >= 0) OpenDoc(Scene_Get(r)->prefab, DOC_PREFAB); } break;
        }
    }
    if (!UI_IsTyping() && !playing && IsKeyPressed(KEY_F2) && Scene_Get(sel))
    {
        if (Scene_Get(sel)->prefabPart) PartWarning(sel, "renamed"); else renameId = sel;
    }
}

// --- Classes (inheritance browser) ---
static int ClassDepth(int c) { int d = 0; while (Scene_Class(c)->parent >= 0) { c = Scene_Class(c)->parent; d++; } return d; }

static void ClassRows(int parent, int *order, int *n)
{
    for (int c = 0; c < Scene_ClassCount(); c++)
        if (Scene_Class(c)->parent == parent) { order[(*n)++] = c; ClassRows(c, order, n); }
}

void DrawClasses(Rectangle r)
{
    int order[MAX_CLASSES]; int n = 0;
    ClassRows(-1, order, &n);
    float y = r.y + 6;
    UI_Text("Class hierarchy (inheritance)", r.x + 8, y, 13, COL_DIM);
    y += 20;
    for (int i = 0; i < n; i++)
    {
        int c = order[i];
        const ClassInfo *ci = Scene_Class(c);
        Rectangle row = { r.x, y, r.width, 22 };
        bool h = UI_Hover(row);
        if (c == classSel) { DrawRectangleRec(row, Fade(COL_ACCENT, 0.17f)); DrawRectangle((int)row.x, (int)row.y + 2, 3, (int)row.height - 4, COL_ACCENT); } else if (h) DrawRectangleRec(row, COL_PANEL2);
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) classSel = c;
        float x = r.x + 10 + ClassDepth(c)*18;
        if (ClassDepth(c) > 0) { DrawRectangle((int)x - 12, (int)y + 11, 8, 1, COL_DIM); DrawRectangle((int)x - 12, (int)y, 1, 11, COL_DIM); }
        ClassIcon(c, (Vector2){ x + 7, y + 11 }, 7);
        UI_Text(ci->name, x + 20, y + 3, 15, ci->creatable ? COL_TEXT : COL_DIM);
        const char *tag = ci->singleton ? "singleton" : (!ci->creatable ? "abstract" : "");
        if (tag[0]) UI_Text(tag, r.x + r.width - UI_TextWidth(tag, 13) - 10, y + 4, 13, COL_DIM);
        y += 22;
    }
    // details
    y += 10;
    DrawRectangle((int)r.x + 6, (int)y, (int)r.width - 12, 1, COL_BORDER);
    y += 8;
    const ClassInfo *ci = Scene_Class(classSel);
    ClassIcon(classSel, (Vector2){ r.x + 16, y + 10 }, 8);
    UI_Text(ci->name, r.x + 30, y + 1, 18, COL_TEXT);
    y += 26;
    char chain[256] = "Inherits: ";
    for (int c = ci->parent; c >= 0; c = Scene_Class(c)->parent) { strcat(chain, Scene_Class(c)->name); if (Scene_Class(c)->parent >= 0) strcat(chain, " < "); }
    if (ci->parent < 0) strcat(chain, "(root class)");
    UI_Text(chain, r.x + 10, y, 13, COL_DIM);
    y += 20;
    // word-wrapped description
    {
        const char *s = ci->desc; char line[160]; int ln = 0;
        while (*s)
        {
            const char *wEnd = s; while (*wEnd && *wEnd != ' ') wEnd++;
            char test[200]; snprintf(test, sizeof(test), "%.*s%s%.*s", ln, line, ln ? " " : "", (int)(wEnd - s), s);
            if (UI_TextWidth(test, 15) > r.width - 20 && ln) { UI_Text(line, r.x + 10, y, 15, COL_TEXT); y += 18; ln = snprintf(line, sizeof(line), "%.*s", (int)(wEnd - s), s); }
            else ln = snprintf(line, sizeof(line), "%s", test);
            s = *wEnd ? wEnd + 1 : wEnd;
        }
        if (ln) { UI_Text(line, r.x + 10, y, 15, COL_TEXT); y += 18; }
    }
    y += 6;
    // Components a new object of this class starts with (its own and its base classes')
    char comps[256] = "";
    int ncomp = 0;
    for (int t = 0; t < Comp_TypeCount(); t++)
        if (Scene_ClassHasComp(classSel, t)) { if (ncomp++) strcat(comps, ", "); strncat(comps, Comp_Info(t)->name, 200 - strlen(comps)); }
    UI_TextIn(ncomp ? TextFormat("Components: %s", comps) : "Components: none", (Rectangle){ r.x + 10, y, r.width - 20, 18 }, 13, COL_ACCENT, 0);
    y += 24;
    if (ci->creatable && !playing)
    {
        if (UI_Button(0x4001, (Rectangle){ r.x + 10, y, r.width - 20, 28 }, TextFormat("Create %s", ci->name), false))
            CreateObject(classSel, sel >= 0 ? sel : Scene_Root());
    }
}
