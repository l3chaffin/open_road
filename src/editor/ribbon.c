// Editor: the ribbon, tooltips, and the Add Node and Prefab menus
#include "editor.h"

// ----------------------------------------------------------------------------
// Ribbon
// ----------------------------------------------------------------------------
// The ribbon shrinks in steps when the window is too narrow:
//   0: labelled buttons   1: Create group folded into one "Add" menu button   2: also icon-only buttons
// and, if even step 2 does not fit, scrolls sideways with the mouse wheel.
static float rbX;
int rbLevel = 0;
float rbLevelW[3];          // width each step needed when last drawn (0: not measured yet)
float rbScroll = 0;
static bool rbCompact = false;     // icon-only buttons (step 2)
static bool rbArrowHit = false;    // mouse is on a scroll arrow

// Tooltips are queued and drawn by DrawTooltip after every panel, so no dock covers them
static char tipText[256];
static Vector2 tipPos;
void Tooltip(const char *text, Vector2 pos) { snprintf(tipText, sizeof(tipText), "%s", text); tipPos = pos; }
void DrawTooltip(void)
{
    if (!tipText[0]) return;
    float tw = UI_TextWidth(tipText, 15) + 16;
    Rectangle tr = { Clamp(tipPos.x, 4, GetScreenWidth() - tw - 4), fminf(tipPos.y, GetScreenHeight() - 28.0f), tw, 24 };
    UI_RoundRect((Rectangle){ tr.x + 1, tr.y + 2, tr.width, tr.height }, UI_RADIUS, Fade(BLACK, 0.4f));
    UI_RoundRect(tr, UI_RADIUS, COL_PANEL2);
    UI_TextIn(tipText, tr, 15, COL_TEXT, 1);
    tipText[0] = 0;
}

static float RibbonButtonWidth(const char *label) { return rbCompact ? 38 : fmaxf(50, UI_TextWidth(label, 13) + 14); }
static int rbGroupStart;
static const char *rbGroupName;

static void RibbonGroupBegin(const char *name) { rbGroupStart = (int)rbX; rbGroupName = name; rbX += 6; }
static void RibbonGroupEnd(void)
{
    float w = rbX - rbGroupStart + 6;
    UI_TextIn(rbGroupName, (Rectangle){ (float)rbGroupStart, TITLE_H + RIBBON_H - 19, w, 16 }, 13, COL_DIM, 1);
    rbX += 6;
    DrawRectangle((int)rbX, TITLE_H + 8, 1, RIBBON_H - 16, COL_BORDER);
    rbX += 2;
}

static bool RibbonButton(int id, int icon, const char *label, const char *tip, bool active, bool enabled)
{
    float w = RibbonButtonWidth(label);
    Rectangle r = { rbX, TITLE_H + 5, w, RIBBON_H - 28 };
    rbX += w + 2;
    bool hover = enabled && UI_Hover(r) && !rbArrowHit;
    bool clicked = false;
    if (enabled)
    {
        Color bg = active ? Fade(COL_ACCENT, hover ? 0.26f : 0.18f) : (hover ? COL_HOVER : (Color){ 0 });
        if (bg.a) UI_RoundRect(r, UI_RADIUS, bg);
        if (active) UI_RoundRect((Rectangle){ r.x + 8, r.y + r.height - 3, r.width - 16, 3 }, 1.5f, COL_ACCENT);
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) clicked = true;
    }
    Color ic = enabled ? (active ? COL_ACCENT : COL_TEXT) : Fade(COL_DIM, 0.5f);
    if (icon >= 0) Icon(icon, (Vector2){ r.x + r.width/2, rbCompact ? r.y + r.height/2 : r.y + 20 }, 10, ic);
    if (!rbCompact) UI_TextIn(label, (Rectangle){ r.x, r.y + r.height - 20, r.width, 18 }, 13, enabled ? COL_TEXT : COL_DIM, 1);
    if (hover && tip)
    {
        static float hoverTime = 0; static int hoverId = 0;
        if (hoverId != id) { hoverId = id; hoverTime = 0; }
        hoverTime += GetFrameTime();
        if (hoverTime > 0.5f) Tooltip(tip, (Vector2){ r.x, r.y + r.height + 26 });
    }
    return clicked;
}

static const char *ClassLabel(int cls) { const ClassInfo *ci = Scene_Class(cls); return ci->label ? ci->label : ci->name; }

// Classes the user can create: the engine's basic nodes (Group, Shape, Light, Model, ... Water, Environment), then any
// creatable game classes in registration order, then Node (if withNode). Game objects are prefabs.
static int CreatableClasses(int *out, int max, bool withNode)
{
    static const int basic[] = { CLS_NODE3D, CLS_SHAPE, CLS_LIGHT, CLS_MODEL, CLS_PARTICLES, CLS_PROC_MESH, CLS_TERRAIN, CLS_PATH, CLS_WATER, CLS_ENVIRONMENT, CLS_PROBE_VOLUME, CLS_REFLECTION_PROBE, CLS_NAV_VOLUME, CLS_CAMERA };
    int n = 0;
    bool prefab = IsPrefabDoc();        // a prefab cannot hold a node the game allows only once
    for (int i = 0; i < (int)(sizeof(basic) / sizeof(basic[0])) && n < max; i++) if (!prefab || !Scene_Class(basic[i])->singleton) out[n++] = basic[i];
    for (int c = CLS_ENGINE_COUNT; c < Scene_ClassCount() && n < max; c++) if (Scene_Class(c)->creatable && (!prefab || !Scene_Class(c)->singleton)) out[n++] = c;
    if (withNode && n < max) out[n++] = CLS_NODE;
    return n;
}

// "Add node" menu, built from the registered classes (scene tree "+" and the ribbon's collapsed Create group)
int addMenuCls[MAX_CLASSES];
static const char *addMenuItems[MAX_CLASSES + 2];
int addMenuCount = 0;
char prefabMenuPaths[MAX_PREFAB_MENU][OBJ_NAME];
static const char *prefabMenuNames[MAX_PREFAB_MENU];
int prefabMenuCount = 0;

void OpenAddNodeMenu(int menuId, Vector2 pos, bool withNode)
{
    int n = CreatableClasses(addMenuCls, MAX_CLASSES, withNode);
    for (int i = 0; i < n; i++) addMenuItems[i] = addMenuCls[i] == CLS_NODE3D ? "Node3D (group)" : Scene_Class(addMenuCls[i])->name;
    addMenuItems[n] = "Prefab...";              // last: opens the list of .prefab files
    addMenuCount = n + 1;
    UI_OpenMenu(menuId, pos, addMenuItems, addMenuCount);
}

void OpenPrefabMenu(int menuId, Vector2 pos)
{
    prefabMenuCount = Res_ListFiles(Prefab_Extensions, 1, prefabMenuPaths, MAX_PREFAB_MENU);
    if (prefabMenuCount == 0) { Log(LOG_WARN_C, "No prefabs in %s yet: right-click a node > Save as Prefab to make one.", Data_Dir()); return; }
    for (int i = 0; i < prefabMenuCount; i++) prefabMenuNames[i] = prefabMenuPaths[i];
    UI_OpenMenu(menuId, pos, prefabMenuNames, prefabMenuCount);
}

// Parent for something added from the ribbon: next to the selection, or inside it when a group is selected
static int RibbonAddParent(bool isGroup)
{
    Object *s = Scene_Get(sel);
    if (s && !isGroup && s->cls != CLS_NODE3D) return s->parent;
    return sel >= 0 ? sel : Scene_Root();
}

static bool RibbonClassButton(int id, int cls, const char *label)
{
    float w = RibbonButtonWidth(label);
    Rectangle r = { rbX, TITLE_H + 5, w, RIBBON_H - 28 };
    bool clicked = RibbonButton(id, -1, label, TextFormat("Add a %s (child of the selected group)", Scene_Class(cls)->name), false, !playing);
    ClassIcon(cls, (Vector2){ r.x + r.width/2, rbCompact ? r.y + r.height/2 : r.y + 20 }, 10);
    return clicked;
}

// The groups between File and Play for a scene or prefab tab
static void SceneRibbonGroups(void)
{
    RibbonGroupBegin("Edit");
    if (RibbonButton(4, IC_UNDO, "Undo", undoPos > 0 ? TextFormat("Undo %s (Ctrl+Z)", undoStack[undoPos - 1].label) : "Undo (Ctrl+Z)", false, undoPos > 0 && !playing)) DoUndo();
    if (RibbonButton(5, IC_REDO, "Redo", undoPos < undoCount ? TextFormat("Redo %s (Ctrl+Shift+Z)", undoStack[undoPos].label) : "Redo (Ctrl+Shift+Z)", false, undoPos < undoCount && !playing)) DoRedo();
    if (RibbonButton(6, IC_DUP, "Duplicate", "Duplicate selected (Ctrl+D)", false, sel >= 0 && !playing)) DuplicateSelected();
    if (RibbonButton(7, IC_DELETE, "Delete", "Delete selected (Del)", false, sel >= 0 && !playing)) DeleteSelected();
    RibbonGroupEnd();

    RibbonGroupBegin("Transform");
    if (RibbonButton(8, IC_SELECT, "Select", "Select mode (Q)", tool == TOOL_SELECT, true)) tool = TOOL_SELECT;
    if (RibbonButton(9, IC_MOVE, "Move", "Move mode (W)", tool == TOOL_MOVE, true)) tool = TOOL_MOVE;
    if (RibbonButton(10, IC_ROTATE, "Rotate", "Rotate mode (E)", tool == TOOL_ROTATE, true)) tool = TOOL_ROTATE;
    if (RibbonButton(11, IC_SCALE, "Scale", "Scale mode (R)", tool == TOOL_SCALE, true)) tool = TOOL_SCALE;
    if (RibbonButton(12, IC_LOCAL, localSpace ? "Local" : "Global", "Toggle local/global space (T)", localSpace, true)) localSpace = !localSpace;
    if (RibbonButton(13, IC_SNAP, "Snap", "Toggle snapping: 1 m, 15 deg, 10% (Y, or hold Ctrl)", snapOn, true)) snapOn = !snapOn;
    RibbonGroupEnd();

    RibbonGroupBegin("Create");
    if (rbLevel == 0)
    {
        int createCls[MAX_CLASSES], nCreate = CreatableClasses(createCls, MAX_CLASSES, false);
        for (int i = 0; i < nCreate; i++)
            if (RibbonClassButton(100 + createCls[i], createCls[i], ClassLabel(createCls[i])))
                CreateObject(createCls[i], RibbonAddParent(createCls[i] == CLS_NODE3D));
        float bx = rbX;
        if (RibbonButton(21, IC_PREFAB, "Prefab", "Place a prefab: trees, houses, the car... (next to the selection, or inside a selected group)", false, !playing))
            OpenPrefabMenu(0x9004, (Vector2){ fmaxf(bx, 0), TOP_H });
    }
    else
    {
        float bx = rbX;
        if (RibbonButton(20, IC_ADD, "Add", "Add a node or a prefab (next to the selection, or inside a selected group)", false, !playing))
            OpenAddNodeMenu(0x9003, (Vector2){ fmaxf(bx, 0), TOP_H }, false);
    }
    RibbonGroupEnd();

    RibbonGroupBegin("View");
    if (RibbonButton(30, IC_FOCUS, "Focus", "Frame the selection (F)", false, sel >= 0 && !playing)) FocusSelection();
    if (RibbonButton(31, IC_TOP, "Top", "Top view (Numpad 7)", false, !playing)) { ec.pitch = 1.55f; }
    if (RibbonButton(36, IC_ANIM, "Animate", "Preview animations: Animators with Play On Start play in the viewport", animPreview, !playing))
    {
        animPreview = !animPreview;
        if (animPreview) Anim_Begin(); else Anim_End();
    }
    if (RibbonButton(37, IC_BONES, "Bones", "Show the skeletons of animated models in the selection", showBones, !playing)) showBones = !showBones;
    if (gm->defaultPreviewHour)
    {
        float pw = rbCompact ? 86 : 120;
        Rectangle r = { rbX + 2, TITLE_H + 4, pw, 22 };
        UI_Text(rbCompact ? "Hour" : "Preview hour", r.x, r.y, 13, COL_DIM);
        r.y += 15;
        float h = previewHour;
        if (UI_FloatField(32, r, &h, 0.02f, 0, 24, (Color){ 0 }, NULL)) { previewHour = h; previewFollow = false; }
        Rectangle b = { r.x, r.y + 25, pw, 18 };
        // a toggle like the others: lit while the preview follows the game's start hour
        if (UI_Button(33, b, "Start hour", previewFollow)) previewFollow = true;
        if (UI_Hover(b)) Tooltip(previewFollow ? "Showing the hour the game starts at (type an hour to preview another)" : "Go back to the hour the game starts at", (Vector2){ b.x, b.y + b.height + 4 });
        rbX += pw + 8;
    }
    RibbonGroupEnd();
}

// The groups between File and Play for a UI layout tab
static void UiRibbonGroups(void)
{
    UiDocState *u = CurUi();
    bool edit = !u->preview && !playing, has = u->sel >= 0 && edit;
    RibbonGroupBegin("Edit");
    if (RibbonButton(50, IC_UNDO, "Undo", "Undo (Ctrl+Z)", false, edit && UiDoc_CanUndo())) UiDoc_Undo();
    if (RibbonButton(51, IC_REDO, "Redo", "Redo (Ctrl+Shift+Z)", false, edit && UiDoc_CanRedo())) UiDoc_Redo();
    if (RibbonButton(52, IC_DUP, "Duplicate", "Duplicate the widget and its children (Ctrl+D; Ctrl+C / Ctrl+V copy and paste)", false, has)) UiDoc_DuplicateSelected();
    if (RibbonButton(53, IC_DELETE, "Delete", "Delete the widget and its children (Del)", false, has)) UiDoc_DeleteSelected();
    RibbonGroupEnd();

    RibbonGroupBegin("Widgets");
    float ax = rbX;
    if (RibbonButton(54, IC_ADD, "Add", "Add a widget or a template into the selected container", false, edit)) UiDoc_OpenAddMenu(0x9500, (Vector2){ fmaxf(ax, 0), TOP_H });
    if (RibbonButton(55, -1, "Up", "Move up among its siblings: draws under them, comes first in a stack (Ctrl+Up)", false, has)) UiDoc_MoveSelected(-1);
    if (RibbonButton(56, -1, "Down", "Move down among its siblings (Ctrl+Down)", false, has)) UiDoc_MoveSelected(1);
    RibbonGroupEnd();

    RibbonGroupBegin("View");
    if (RibbonButton(57, IC_FOCUS, "Fit", "Fit the canvas in the view (F); the wheel zooms, the right or middle button pans", u->fit, true)) UiDoc_Fit();
    float rx = rbX;
    const char *res = u->viewW ? TextFormat("%dx%d", u->viewW, u->viewH) : "Reference";
    if (RibbonButton(58, IC_TOP, res, "Preview resolution: see how the layout scales on other screens", u->viewW != 0, true)) UiDoc_OpenResolutionMenu(0x9501, (Vector2){ fmaxf(rx, 0), TOP_H });
    if (RibbonButton(59, IC_SNAP, "Snap", "Snap to a 10-unit grid while dragging (hold Alt to place freely)", uiSnap, true)) uiSnap = !uiSnap;
    if (RibbonButton(60, IC_PLAYVP, "Preview", "Run the layout on the canvas: click, type, use keys / gamepad; actions are shown, not run (P)", u->preview, !playing)) UiDoc_SetPreview(!u->preview);
    RibbonGroupEnd();
}

void DrawRibbon(void)
{
    int sw = GetScreenWidth();
    // Title bar
    DrawRectangle(0, 0, sw, TITLE_H, COL_BG);
    const char *title = TextFormat("%s Editor", GameName());
    float titleW = UI_TextWidth(title, 15);
    Vector2 logo = { 17, TITLE_H*0.5f };              // a diamond road sign
    DrawPoly(logo, 4, 8, 0, COL_ACCENT);
    DrawPolyLinesEx(logo, 4, 5.5f, 0, 1.2f, COL_ON_ACCENT);
    UI_Text(title, 32, 5, 15, COL_TEXT);
    UI_Text(TextFormat("%s%s%s", IsPrefabDoc() ? "Prefab: " : (IsUiDoc() ? "UI layout: " : ""), SCENE_PATH, dirty ? "  (unsaved)" : ""), 32 + titleW + 24, 5, 15, dirty ? COL_ACCENT : COL_DIM);
    const char *st = playing ? "PLAYING" : TextFormat("%d FPS", GetFPS());
    UI_Text(st, sw - UI_TextWidth(st, 15) - 12, 5, 15, playing ? (Color){ 120, 220, 120, 255 } : COL_DIM);

    DrawRectangle(0, TITLE_H, sw, RIBBON_H, COL_PANEL);
    DrawRectangle(0, TOP_H - 1, sw, 1, COL_BORDER);

    // pick the widest step that fits (an unmeasured step is tried and measured this frame)
    rbLevel = 2;
    for (int l = 0; l < 3; l++) if (rbLevelW[l] == 0 || rbLevelW[l] <= sw) { rbLevel = l; break; }
    rbCompact = rbLevel == 2;
    float overflow = rbLevelW[2] - sw;
    Rectangle ribbonR = { 0, TITLE_H, (float)sw, RIBBON_H };
    if (rbLevel == 2 && overflow > 0)
    {
        if (UI_Hover(ribbonR)) rbScroll -= GetMouseWheelMove()*40;   // either wheel axis
        rbScroll = Clamp(rbScroll, 0, overflow);
    }
    else rbScroll = 0;
    rbX = 6 - rbScroll;
    // the scroll arrows (drawn last) own the ribbon's edges: buttons under them ignore the mouse
    Vector2 mp = GetMousePosition();
    rbArrowHit = mp.y >= TITLE_H && mp.y < TOP_H &&
                 ((rbScroll > 0 && mp.x < 22) || (rbLevel == 2 && rbScroll < overflow && mp.x >= sw - 22));

    RibbonGroupBegin("File");
    if (RibbonButton(43, IC_OPEN, "Projects", "Open a recent project or a project folder, or make a new project", false, !playing)) OpenProjectsDialog(false);
    if (RibbonButton(34, IC_FILE_NEW, "New", "New scene in a new tab (Ctrl+N)", false, !playing)) NewSceneDoc();
    float nx = rbX;
    if (RibbonButton(38, IC_ADD, "New UI", "New HUD or menu layout (.ui) in a new tab", false, !playing)) UiDoc_OpenNewMenu(0x9502, (Vector2){ fmaxf(nx, 0), TOP_H });
    float ox = rbX;
    if (RibbonButton(35, IC_OPEN, "Open", "Open a scene, a prefab or a UI layout in a new tab (Ctrl+O)", false, !playing)) OpenFileMenu(0x9200, (Vector2){ fmaxf(ox, 0), TOP_H });
    if (RibbonButton(1, IC_SAVE, "Save", IsUiDoc() ? "Save the UI layout (Ctrl+S; Ctrl+Shift+S saves all tabs)" : IsPrefabDoc() ? "Save the prefab file: its instances update (Ctrl+S; Ctrl+Shift+S saves all tabs)"
                                                     : "Save scene (Ctrl+S; Ctrl+Shift+S saves all tabs)", false, true)) SaveScene();
    if (RibbonButton(2, IC_RELOAD, "Revert", "Reload this tab's file from disk (discards unsaved changes)", false, !playing))
    {
        static const char *items[] = { "Revert to saved file", "Cancel" };
        UI_OpenMenu(0x9001, (Vector2){ 60, TOP_H }, items, 2);
    }
    if (!IsPrefabDoc() && !IsUiDoc() && RibbonButton(3, IC_NEW, "Default", "Replace the scene with the generated default world", false, !playing))
    {
        static const char *items[] = { "Regenerate default world", "Cancel" };
        UI_OpenMenu(0x9002, (Vector2){ 120, TOP_H }, items, 2);
    }
    if (RibbonButton(39, IC_EXPORT, "Export", "Export the game: the player with this project's files packed, ready to publish", false, !playing)) OpenExportDialog();
    RibbonGroupEnd();

    if (IsUiDoc()) UiRibbonGroups(); else SceneRibbonGroups();

    RibbonGroupBegin("Play");
    if (RibbonButton(40, IC_PLAY, "Play", "Play in a new window (F5)", false, true)) PlayInWindow();
    if (RibbonButton(41, IC_PLAYVP, "Play Here", "Play inside the viewport (F6)", playing, !playing)) PlayInViewport();
    if (RibbonButton(42, IC_STOP, "Stop", "Stop playing (F8 / Esc)", false, playing)) StopPlaying();
    RibbonGroupEnd();
    rbLevelW[rbLevel] = rbX + rbScroll + 4;

    // scrolled ribbon: arrow buttons on the clipped edges (click, or use the mouse wheel over the ribbon)
    for (int side = 0; side < 2; side++)
    {
        bool more = side == 0 ? rbScroll > 0 : (rbLevel == 2 && rbScroll < overflow);
        if (!more) continue;
        Rectangle a = { side == 0 ? 0 : sw - 22.0f, TITLE_H, 22, RIBBON_H - 1 };
        bool h = UI_Hover(a);
        DrawRectangleRec(a, h ? COL_HOVER : COL_PANEL2);
        DrawRectangle(side == 0 ? (int)a.width : (int)a.x - 1, TITLE_H, 1, RIBBON_H - 1, COL_BORDER);
        float cx = a.x + 11, cy = a.y + a.height/2, d = side == 0 ? -1 : 1;
        DrawTriangle((Vector2){ cx + d*5, cy }, (Vector2){ cx - d*3, cy - (d > 0 ? 7 : -7) }, (Vector2){ cx - d*3, cy + (d > 0 ? 7 : -7) }, COL_TEXT);
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) rbScroll = Clamp(rbScroll + d*200, 0, overflow);
    }

    // the folded Create group's menus
    int ar = UI_MenuResult(0x9003);
    if (ar >= 0 && ar == addMenuCount - 1) OpenPrefabMenu(0x9004, GetMousePosition());
    else if (ar >= 0 && !playing) CreateObject(addMenuCls[ar], RibbonAddParent(addMenuCls[ar] == CLS_NODE3D));
    int pr = UI_MenuResult(0x9004);
    if (pr >= 0 && pr < prefabMenuCount && !playing)
        InstantiateAt(prefabMenuPaths[pr], RibbonAddParent(false), (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f });

    int r1 = UI_MenuResult(0x9001), r2 = UI_MenuResult(0x9002);
    if (r1 == 0) { LoadScene(); }
    if (r2 == 0)
    {
        TrackCommit();
        gm->generateDefaultScene();
        sel = -1; TrackReset(); ClearUndo(); dirty = true;
        memset(expanded, 0, sizeof(expanded));
        expanded[Scene_Root()] = true;
        Log(LOG_WARN_C, "Generated the default world (not saved yet).");
    }
}
