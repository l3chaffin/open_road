// Scene editor. Game-agnostic: it only uses the engine API and
// reaches the game through the GameModule interface (GameModule_Get).
//
// Viewport: RMB hold = freelook (WASD/QE move, Shift fast, wheel = speed), MMB drag = orbit,
//           Shift+MMB = pan, Ctrl+MMB / wheel = zoom, LMB = select / use gizmo, F = focus
// Tools:    Q select, W move, E rotate, R scale, T local/global, Y snap (hold Ctrl to snap)
// Edit:     Ctrl+S save, Ctrl+Z undo, Ctrl+Shift+Z / Ctrl+Y redo, Ctrl+D duplicate, Del delete, F2 rename
// Prefabs:  right-click a node > Save as Prefab; + > Prefab... or drop a .prefab file to place one;
//           Edit (inspector) or right-click > Edit Prefab opens the prefab file as a scene of its own
// Files:    scenes and prefabs open in tabs above the viewport: Open / New (ribbon or the tab bar's +),
//           drop a .scene file, Ctrl+Tab next tab, Ctrl+W close, Ctrl+Shift+S save all
// Play:     F5 play in a new window, F6 play in the viewport, F8 / Esc stop
#include "engine.h"
#include "ui.h"
#include <stdarg.h>
#include <ctype.h>

static const GameModule *gm;                       // the hosted game
static char playPath[DATA_PATH_MAX];               // set in main
#define SCENE_PATH (docs[curDoc].path)
#define PLAY_PATH  playPath
static const char *GameName(void) { return gm->name ? gm->name : Project_Get()->name; }

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
static float leftW = 300, rightW = 360, bottomH = 180;
static bool docksUserSized = false;
#define TITLE_H 26
#define RIBBON_H 84
#define TOP_H (TITLE_H + RIBBON_H)
#define TAB_H 28
#define DOCBAR_H 28        // the document tabs above the viewport
#define SPLIT 6
#define GUTTER 6           // space around the dock cards
static Rectangle vpRect, leftRect, rightRect, bottomRect;
static int splitDrag = 0;
static int leftTab = 0, rightTab = 0, bottomTab = 0;

static int sel = -1;
static bool dirty = false;
enum { TOOL_SELECT, TOOL_MOVE, TOOL_ROTATE, TOOL_SCALE };
static int tool = TOOL_SELECT;
static bool localSpace = false, snapOn = false;
static bool expanded[MAX_OBJECTS];
static bool sectionClosed[MAX_CLASSES];

typedef struct EdCam { Vector3 pivot; float yaw, pitch, dist, flySpeed; } EdCam;
static EdCam ec = { { 0, 0, 0 }, 0.6f, 0.45f, 40, 20 };
static Camera3D cam;
static bool freelook = false, orbiting = false;

static float previewHour = 16.3f;
static bool previewFollow = true;

static bool playing = false;
static bool quitRequested = false, quitNow = false;
static int classSel = CLS_NODE3D;

// ----------------------------------------------------------------------------
// Output log
// ----------------------------------------------------------------------------
#define LOG_N 300
static char logText[LOG_N][400];
static Color logCol[LOG_N];
static int logCount = 0;
static bool logScrollToEnd = true;

static void Log(Color c, const char *fmt, ...)
{
    if (logCount == LOG_N) { memmove(logText, logText + 1, sizeof(logText[0])*(LOG_N - 1)); memmove(logCol, logCol + 1, sizeof(Color)*(LOG_N - 1)); logCount--; }
    va_list ap; va_start(ap, fmt);
    vsnprintf(logText[logCount], sizeof(logText[0]), fmt, ap);
    va_end(ap);
    logCol[logCount++] = c;
    logScrollToEnd = true;
}
#define LOG_INFO_C  COL_TEXT
#define LOG_OK_C    (Color){ 130, 210, 120, 255 }
#define LOG_WARN_C  (Color){ 240, 190, 90, 255 }
#define LOG_ERR_C   (Color){ 240, 100, 100, 255 }

// Messages from Lua scripts (log(), errors, reloads) go to the Output tab
static void ScriptLog(int level, const char *text)
{
    Log(level >= LOG_ERROR ? LOG_ERR_C : level == LOG_WARNING ? LOG_WARN_C : LOG_INFO_C, "%s", text);
    if (level >= LOG_ERROR) TraceLog(LOG_WARNING, "SCRIPT: %s", text);
}

// ----------------------------------------------------------------------------
// Undo / redo (object snapshots; each snapshot owns a copy of its component data)
// ----------------------------------------------------------------------------
typedef struct UndoItem { int id; bool had0, had1; Object s0, s1; } UndoItem;

static void FreeUndoItems(UndoItem *items, int n)
{
    for (int i = 0; i < n; i++) { Obj_Release(&items[i].s0); Obj_Release(&items[i].s1); }
    free(items);
}
typedef struct UndoEntry { char label[64]; UndoItem *items; int count; int selBefore, selAfter; } UndoEntry;
#define UNDO_MAX 300
static UndoEntry undoStack[UNDO_MAX];
static int undoCount = 0, undoPos = 0;

static UndoItem *pend = NULL;
static int pendN = 0, pendCap = 0;
static int pendSelBefore = -1;

static void UBegin(void) { pendN = 0; pendSelBefore = sel; }
static void USnap(int id)          // record the state of id before the operation
{
    for (int i = 0; i < pendN; i++) if (pend[i].id == id) return;
    if (pendN == pendCap) { pendCap = pendCap ? pendCap*2 : 64; pend = (UndoItem *)realloc(pend, sizeof(UndoItem)*pendCap); }
    UndoItem *it = &pend[pendN++];
    memset(it, 0, sizeof(*it));
    it->id = id;
    Object *o = Scene_Get(id);
    it->had0 = o != NULL;
    if (o) Obj_CopyInto(&it->s0, o);
}
static void UCommit(const char *label)
{
    if (pendN == 0) return;
    UndoEntry e = { 0 };
    snprintf(e.label, sizeof(e.label), "%s", label);
    e.items = (UndoItem *)malloc(sizeof(UndoItem)*pendN);
    e.count = pendN;
    for (int i = 0; i < pendN; i++)
    {
        UndoItem *it = &pend[i];
        Object *o = Scene_Get(it->id);
        it->had1 = o != NULL;
        if (o) Obj_CopyInto(&it->s1, o);
        e.items[i] = *it;               // the entry takes over the snapshots
    }
    e.selBefore = pendSelBefore; e.selAfter = sel;
    for (int i = undoPos; i < undoCount; i++) FreeUndoItems(undoStack[i].items, undoStack[i].count);
    undoCount = undoPos;
    if (undoCount == UNDO_MAX)
    {
        FreeUndoItems(undoStack[0].items, undoStack[0].count);
        memmove(undoStack, undoStack + 1, sizeof(UndoEntry)*(UNDO_MAX - 1));
        undoCount--;
    }
    undoStack[undoCount++] = e;
    undoPos = undoCount;
    dirty = true;
    pendN = 0;
}

// The latest undo step also covers further changes made to id right after it (redo restores them)
static void URefreshLast(int id)
{
    if (undoPos == 0 || undoPos != undoCount) return;
    UndoEntry *e = &undoStack[undoPos - 1];
    Object *o = Scene_Get(id);
    for (int i = 0; i < e->count; i++)
        if (e->items[i].id == id && o) { Obj_CopyInto(&e->items[i].s1, o); e->items[i].had1 = true; }
}

static void UCancel(void)          // drop the snapshots of an operation that did not happen
{
    for (int i = 0; i < pendN; i++) Obj_Release(&pend[i].s0);
    pendN = 0;
}

// Track edits made to the selected object (inspector / gizmo) and commit them when idle
static int trackId = -1;
static Object trackSnap;
static char trackLabel[64] = "Edit Property";

static void TrackReset(void)
{
    trackId = sel;
    Object *o = Scene_Get(sel);
    if (o) Obj_CopyInto(&trackSnap, o);
    snprintf(trackLabel, sizeof(trackLabel), "Edit Property");
}

static void TrackCommit(void)
{
    if (playing) return;        // changes made while playing are undone when play stops, not recorded
    Object *o = Scene_Get(trackId);
    if (!o || Obj_Equal(o, &trackSnap)) return;
    if (strcmp(o->name, trackSnap.name) != 0) { Scene_UniqueName(trackId); snprintf(trackLabel, sizeof(trackLabel), "Rename"); }
    UBegin();
    if (pendN == pendCap) { pendCap = pendCap ? pendCap*2 : 64; pend = (UndoItem *)realloc(pend, sizeof(UndoItem)*pendCap); }
    UndoItem *it = &pend[pendN++];
    memset(it, 0, sizeof(*it));
    it->id = trackId; it->had0 = true; Obj_CopyInto(&it->s0, &trackSnap);
    char label[160]; snprintf(label, sizeof(label), "%s: %s", trackLabel, o->name);
    UCommit(label);
    Obj_CopyInto(&trackSnap, o);
    snprintf(trackLabel, sizeof(trackLabel), "Edit Property");
}

static void Select(int id)
{
    if (id == sel) return;
    TrackCommit();
    UI_ClearFocus();
    sel = Scene_Get(id) ? id : -1;
    TrackReset();
    // reveal in the scene tree
    for (int p = sel >= 0 ? Scene_Get(sel)->parent : -1, g = 0; p >= 0 && g < 256; p = Scene_Slot(p)->parent, g++) expanded[p] = true;
}

static void ApplyUndo(UndoEntry *e, bool back)
{
    for (int i = 0; i < e->count; i++)
    {
        UndoItem *it = &e->items[i];
        bool had = back ? it->had0 : it->had1;
        if (had) Scene_SetSlot(it->id, back ? &it->s0 : &it->s1);
        else { Object *o = Scene_Slot(it->id); if (o) o->alive = false; }
    }
    sel = Scene_Get(back ? e->selBefore : e->selAfter) ? (back ? e->selBefore : e->selAfter) : -1;
    TrackReset();
    dirty = true;
}

static void DoUndo(void)
{
    TrackCommit();
    if (undoPos == 0) { Log(LOG_WARN_C, "Nothing to undo."); return; }
    UndoEntry *e = &undoStack[--undoPos];
    ApplyUndo(e, true);
    Log(LOG_INFO_C, "Undo: %s", e->label);
}

static void DoRedo(void)
{
    TrackCommit();
    if (undoPos >= undoCount) { Log(LOG_WARN_C, "Nothing to redo."); return; }
    UndoEntry *e = &undoStack[undoPos++];
    ApplyUndo(e, false);
    Log(LOG_INFO_C, "Redo: %s", e->label);
}

static void ClearUndo(void)
{
    for (int i = 0; i < undoCount; i++) FreeUndoItems(undoStack[i].items, undoStack[i].count);
    undoCount = undoPos = 0;
}

// ----------------------------------------------------------------------------
// Documents: the scene and prefab files open in tabs. Only the active one is in the engine's
// scene; the others keep a copy of their nodes with their own undo history, selection and camera.
// ----------------------------------------------------------------------------
enum { DOC_SCENE, DOC_PREFAB };
typedef struct EdDoc {
    int kind;
    char path[DATA_PATH_MAX];       // full path of the file
    char rel[OBJ_NAME];             // the same, relative to the data folder
    long modTime;                   // the file's time when last loaded or saved (0: no file yet)
    // kept while the document is not the active one
    Object *objs; int objCount;
    UndoEntry *undo; int undoCount, undoPos;
    int sel; bool dirty;
    EdCam ec; float previewHour; bool previewFollow; float treeScroll;
    int prefabGen;                  // Prefab_Generation when it was put away: prefab files reread since then
    PrefabOverrides *overrides;     // its instances' overrides against the prefabs as they were then
    bool expanded[MAX_OBJECTS];
} EdDoc;
#define MAX_DOCS 12
static EdDoc docs[MAX_DOCS];
static int docCount = 1, curDoc = 0;
static bool IsPrefabDoc(void) { return docs[curDoc].kind == DOC_PREFAB; }
static bool DocDirty(int i) { return i == curDoc ? dirty : docs[i].dirty; }
static bool OpenDoc(const char *rel, int kind);
static void OpenFileMenu(int menuId, Vector2 pos);
static void ActivateDoc(int i);
static void RequestCloseDoc(int i);
static void SaveAllDocs(void);
static void NewSceneDoc(void);

// ----------------------------------------------------------------------------
// Scene tree helpers
// ----------------------------------------------------------------------------
static int sortedIds[MAX_OBJECTS], childStart[MAX_OBJECTS], childCount[MAX_OBJECTS];
static int rootList[64], rootCount;

static int CmpParentOrder(const void *a, const void *b)
{
    Object *x = Scene_Slot(*(const int *)a), *y = Scene_Slot(*(const int *)b);
    if (x->parent != y->parent) return x->parent - y->parent;
    return (x->order > y->order) - (x->order < y->order);
}

static void BuildChildren(void)
{
    int n = 0, cap = Scene_Capacity();
    for (int i = 0; i < cap; i++) { childCount[i] = 0; childStart[i] = 0; if (Scene_Get(i)) sortedIds[n++] = i; }
    qsort(sortedIds, n, sizeof(int), CmpParentOrder);
    rootCount = 0;
    for (int k = 0; k < n; k++)
    {
        int id = sortedIds[k], p = Scene_Slot(id)->parent;
        if (p < 0 || !Scene_Get(p)) { if (rootCount < 64) rootList[rootCount++] = id; continue; }
        if (childCount[p] == 0) childStart[p] = k;
        childCount[p]++;
    }
}
#define CHILD(p, k) sortedIds[childStart[p] + (k)]

static void CollectSubtree(int id, int *out, int *n, int max)
{
    if (*n >= max) return;
    out[(*n)++] = id;
    for (int k = 0; k < childCount[id]; k++) CollectSubtree(CHILD(id, k), out, n, max);
}

// ----------------------------------------------------------------------------
// Camera
// ----------------------------------------------------------------------------
static Vector3 CamForward(void) { return (Vector3){ cosf(ec.pitch)*sinf(ec.yaw), -sinf(ec.pitch), cosf(ec.pitch)*cosf(ec.yaw) }; }

static void UpdateCamera3D(void)
{
    Vector3 f = CamForward();
    cam.position = Vector3Subtract(ec.pivot, Vector3Scale(f, ec.dist));
    cam.target = ec.pivot;
    cam.up = (Vector3){ 0, 1, 0 };
    cam.fovy = 70;
    cam.projection = CAMERA_PERSPECTIVE;
}

static Ray MouseRay(void)
{
    Vector2 m = GetMousePosition();
    return GetScreenToWorldRayEx((Vector2){ m.x - vpRect.x, m.y - vpRect.y }, cam, (int)vpRect.width, (int)vpRect.height);
}

static bool W2S(Vector3 p, Vector2 *out)
{
    Vector3 f = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    if (Vector3DotProduct(Vector3Subtract(p, cam.position), f) < 0.1f) return false;
    Vector2 s = GetWorldToScreenEx(p, cam, (int)vpRect.width, (int)vpRect.height);
    *out = (Vector2){ s.x + vpRect.x, s.y + vpRect.y };
    return true;
}

static bool RayTerrain(Ray r, Vector3 *hit)
{
    Vector3 prev = r.position;
    for (float t = 0.5f; t < 2000.0f; t += 0.5f + t*0.01f)
    {
        Vector3 p = Vector3Add(r.position, Vector3Scale(r.direction, t));
        if (fabsf(p.x) > Scene_Extent() || fabsf(p.z) > Scene_Extent()) { prev = p; continue; }
        if (p.y < Scene_GroundHeight(p.x, p.z))
        {
            Vector3 a = prev, b = p;
            for (int i = 0; i < 16; i++)
            {
                Vector3 m = Vector3Lerp(a, b, 0.5f);
                if (m.y < Scene_GroundHeight(m.x, m.z)) b = m; else a = m;
            }
            *hit = b;
            return true;
        }
        prev = p;
    }
    return false;
}

static Vector3 SelectionCenter(int id, float *radius)
{
    BoundingBox b = Scene_SubtreeBounds(id);
    Matrix w = Scene_World(id);
    Vector3 c = Vector3Transform(Vector3Scale(Vector3Add(b.min, b.max), 0.5f), w);
    Vector3 e = Vector3Subtract(Vector3Transform(b.max, w), Vector3Transform(b.min, w));
    if (radius) *radius = fmaxf(Vector3Length(e)*0.5f, 0.5f);
    return c;
}

static void FocusSelection(void)
{
    if (!Scene_Get(sel)) return;
    float r;
    ec.pivot = SelectionCenter(sel, &r);
    if (!Scene_Class(Scene_Get(sel)->cls)->hasTransform) return;
    ec.dist = r*2.6f + 2.0f;
}

// ----------------------------------------------------------------------------
// Operations
// ----------------------------------------------------------------------------
// Writes the active document to its file: a scene file, or a prefab file (its root and subtree;
// instances in the open scenes update from it). SaveScene first asks a new scene for its name.
static void WriteDoc(void)
{
    TrackCommit();
    EdDoc *d = &docs[curDoc];
    bool prefab = d->kind == DOC_PREFAB;
    bool ok = prefab ? Prefab_Save(Scene_Root(), d->rel) : Scene_Save(SCENE_PATH);
    if (ok)
    {
        dirty = false;
        d->modTime = GetFileModTime(SCENE_PATH);
        if (!prefab) Scene_SetPath(d->rel);             // a generated scene now has a file
        Log(LOG_OK_C, prefab ? "Saved prefab %s (its instances update)" : "Saved scene to %s", SCENE_PATH);
    }
    else Log(LOG_ERR_C, "Could not save %s", SCENE_PATH);
}

// After the scene was replaced: nothing selected, no undo history, the root opened in the tree
static void ResetSceneView(void)
{
    sel = -1; TrackReset();
    ClearUndo();
    memset(expanded, 0, sizeof(expanded));
    int root = Scene_Root();
    if (root >= 0) expanded[root] = true;
    if (gm->defaultPreviewHour) previewHour = gm->defaultPreviewHour();
    previewFollow = true;
}

// A scene with only a root group (new scene files)
static void EmptyScene(void)
{
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    if (root >= 0) snprintf(Scene_Get(root)->name, OBJ_NAME, "World");
    Scene_SetPath(docs[curDoc].rel);
}

// The game's own scene (the default world is generated for it when its file is missing)
static bool IsMainScene(const EdDoc *d)
{
    return d->kind == DOC_SCENE && strcmp(d->rel, gm->sceneFile ? gm->sceneFile : Project_Get()->mainScene) == 0;
}

// Reads the active document's file again
static void LoadScene(void)
{
    EdDoc *d = &docs[curDoc];
    bool exists = FileExists(SCENE_PATH);
    if (exists && Scene_Load(SCENE_PATH))
        Log(LOG_OK_C, "Loaded %s", SCENE_PATH);
    else if (IsMainScene(d))
    {
        gm->generateDefaultScene();
        Log(LOG_WARN_C, "%s not found - generated the default world (Ctrl+S to save it).", SCENE_PATH);
    }
    else
    {
        if (exists || d->kind == DOC_PREFAB) Log(LOG_ERR_C, "%s could not be read - showing an empty scene (saving would replace the file).", SCENE_PATH);
        EmptyScene();
    }
    d->modTime = exists ? GetFileModTime(SCENE_PATH) : 0;
    ResetSceneView();
    dirty = !exists;
}

// The node new objects go under when `parent` is picked: groups and transforms, not
// read-only nodes or prefab parts (their instance root takes the child instead)
static int ParentFor(int parent)
{
    if (!Scene_Get(parent)) parent = Scene_Root();
    if (Scene_Get(parent) && Scene_Get(parent)->prefabPart) parent = Prefab_InstanceRoot(parent);
    if (Scene_Get(parent) && !Scene_Class(Scene_Get(parent)->cls)->hasTransform && Scene_Get(parent)->parent >= 0) parent = Scene_Get(parent)->parent;
    return Scene_Get(parent) ? parent : Scene_Root();
}

// Puts a new node on the ground under viewport point `at`
static void PlaceAt(int id, int parent, Vector2 at)
{
    Object *o = Scene_Get(id);
    if (!o || !Scene_Class(o->cls)->hasTransform) return;
    Vector3 hit;
    Ray r = GetScreenToWorldRayEx(at, cam, (int)vpRect.width, (int)vpRect.height);
    Vector3 wp = RayTerrain(r, &hit) ? hit : ec.pivot;
    Matrix pinv = MatrixInvert(Scene_World(parent));
    Vector3 lp = Vector3Transform(wp, pinv);
    bool snaps = Scene_SnapsToGround(id);
    o->pos = (Vector3){ lp.x, snaps ? 0 : lp.y, lp.z };
}

// Creates an object on the ground under viewport point `at` (viewport-local pixels).
// model: for a Model node, the file it shows; the node is named after the file.
static int CreateObjectAt(int cls, int parent, Vector2 at, const char *model)
{
    parent = ParentFor(parent);
    UBegin();
    int id = Scene_Create(cls, parent);
    if (id < 0) { Log(LOG_ERR_C, "Object limit reached."); return -1; }
    Object *o = Scene_Get(id);
    ModelData *md = MODEL_DATA(o);
    if (model && md)
    {
        snprintf(md->path, OBJ_NAME, "%s", model);
        snprintf(o->name, OBJ_NAME, "%s", GetFileNameWithoutExt(model));
    }
    PlaceAt(id, parent, at);
    Scene_UniqueName(id);
    USnap(id);
    pend[pendN - 1].had0 = false;
    sel = id;
    UCommit(TextFormat("Create %s", o->name));
    TrackReset();
    expanded[parent] = true;
    Log(LOG_INFO_C, "Created %s (%s)", o->name, Scene_Class(cls)->name);
    return id;
}

static int CreateObject(int cls, int parent)
{
    return CreateObjectAt(cls, parent, (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f }, NULL);
}

// Case-insensitive compare of the first n characters (n < 0: whole strings)
static bool SameNoCase(const char *a, const char *b, int n)
{
    for (int i = 0; n < 0 || i < n; i++)
    {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
        if (!a[i]) return true;
    }
    return true;
}

// ----------------------------------------------------------------------------
// Prefabs
// ----------------------------------------------------------------------------
static void PartWarning(int id, const char *what)
{
    int root = Prefab_InstanceRoot(id);
    Log(LOG_WARN_C, "'%s' comes from the prefab %s and cannot be %s here. Change the prefab (edit the instance '%s', then Apply), or Unpack the instance.",
        Scene_Get(id)->name, root >= 0 ? Scene_Get(root)->prefab : "?", what, root >= 0 ? Scene_Get(root)->name : "?");
}

// Undo for operations that rebuild an instance: the subtree before, and the nodes made after
static int prefabCap0 = 0;
static void USnapSubtree(int id)
{
    static int sub[MAX_OBJECTS]; int n = 0;
    BuildChildren();
    CollectSubtree(id, sub, &n, MAX_OBJECTS);
    for (int i = 0; i < n; i++) USnap(sub[i]);
    prefabCap0 = Scene_Capacity();
}
static void USnapCreated(void)
{
    for (int i = prefabCap0; i < Scene_Capacity(); i++) if (Scene_Get(i)) { USnap(i); pend[pendN - 1].had0 = false; }
}

// Places an instance of the prefab file `path` on the ground under viewport point `at`
static int InstantiateAt(const char *path, int parent, Vector2 at)
{
    if (!Prefab_Loaded(path)) { Log(LOG_ERR_C, "%s/%s could not be read (see the log for the reason).", Data_Dir(), path); return -1; }
    if (IsPrefabDoc() && strcmp(path, docs[curDoc].rel) == 0) { Log(LOG_WARN_C, "A prefab cannot contain an instance of itself."); return -1; }
    parent = ParentFor(parent);
    TrackCommit();
    UBegin();
    prefabCap0 = Scene_Capacity();
    int id = Prefab_Instantiate(path, parent);
    if (id < 0) { Log(LOG_ERR_C, "Object limit reached."); return -1; }
    PlaceAt(id, parent, at);
    Scene_UniqueName(id);
    USnapCreated();
    sel = id;
    UCommit(TextFormat("Place %s", Scene_Get(id)->name));
    TrackReset();
    expanded[parent] = true;
    Log(LOG_INFO_C, "Placed %s (an instance of %s)", Scene_Get(id)->name, path);
    return id;
}

static bool HasSingleton(int id)
{
    static int sub[MAX_OBJECTS]; int n = 0;
    BuildChildren();
    CollectSubtree(id, sub, &n, MAX_OBJECTS);
    for (int i = 0; i < n; i++) if (Scene_Class(Scene_Get(sub[i])->cls)->singleton) return true;
    return false;
}

// Writes the prefab file rel (relative to the data folder) and makes the node an instance of it
static void MakePrefab(int id, const char *rel)
{
    Object *o = Scene_Get(id);
    if (!o || playing) return;
    TrackCommit();
    UBegin();
    USnapSubtree(id);
    if (!Prefab_MakeInstance(id, rel)) { UCancel(); Log(LOG_ERR_C, "Could not write %s/%s.", Data_Dir(), rel); return; }
    USnapCreated();
    sel = id;
    UCommit(TextFormat("Save as Prefab: %s", o->name));
    TrackReset();
    Log(LOG_OK_C, "Saved %s/%s. '%s' is now an instance of it: drop the file on the viewport or use + > Prefab... to place more.", Data_Dir(), rel, o->name);
}

// ----------------------------------------------------------------------------
// Name dialog: a new scene's first save and "Save as Prefab..." ask for the file's name
// ----------------------------------------------------------------------------
enum { NAME_NONE, NAME_SCENE, NAME_PREFAB };
static int nameAsk = NAME_NONE, nameAskId = -1;     // what is being named (the node, for a prefab)
static bool nameAskClose = false;                   // close the tab once it is saved (Save and Close)
static char nameBuf[OBJ_NAME], nameErr[128];
static int FindDoc(const char *rel);
static void RequestCloseNow(int i);

static void AskName(int what, int id, const char *suggested)
{
    nameAsk = what; nameAskId = id; nameAskClose = false;
    snprintf(nameBuf, sizeof(nameBuf), "%s", suggested);
    nameErr[0] = 0;
    UI_ClosePopup();
    UI_FocusTextField(0x9300, nameBuf, true);
    UI_SetModal(true);
}

static void CloseNameDialog(void)
{
    nameAsk = NAME_NONE; nameAskId = -1; nameAskClose = false;
    UI_ClearFocus();
    UI_SetModal(false);
}

// The file path (relative to the data folder) for a typed name: folder + name + ext. False, with
// the reason in nameErr, if it cannot be a new file. Slashes in the name make subfolders.
static bool NameToRel(const char *typed, const char *folder, const char *ext, char *rel, int size)
{
    char name[OBJ_NAME]; int n = 0;
    while (*typed == ' ') typed++;
    for (const char *s = typed; *s && n < OBJ_NAME - 1; s++) name[n++] = *s == '\\' ? '/' : *s;
    while (n > 0 && name[n - 1] == ' ') n--;
    name[n] = 0;
    int el = (int)strlen(ext);
    if (n > el && SameNoCase(name + n - el, ext, -1)) name[n -= el] = 0;     // typed with the extension
    if (n == 0) { snprintf(nameErr, sizeof(nameErr), "Type a name."); return false; }
    for (int i = 0; i < n; i++)
        if (!isalnum((unsigned char)name[i]) && !strchr(" _-./", name[i]))
        { snprintf(nameErr, sizeof(nameErr), "'%c' cannot be in a file name.", name[i]); return false; }
    if (name[0] == '/' || name[n - 1] == '/' || name[n - 1] == '.' || strstr(name, "..") || strstr(name, "//"))
    { snprintf(nameErr, sizeof(nameErr), "'%s' is not a valid file name.", name); return false; }
    if (snprintf(rel, size, "%s%s%s", folder, name, ext) >= size)
    { snprintf(nameErr, sizeof(nameErr), "The name is too long."); return false; }
    if (FileExists(Data_Path(rel)) || FindDoc(rel) >= 0)
    { snprintf(nameErr, sizeof(nameErr), "%s already exists: pick another name.", rel); return false; }
    return true;
}

static void ConfirmName(void)
{
    char rel[OBJ_NAME];
    if (nameAsk == NAME_SCENE)
    {
        if (!NameToRel(nameBuf, "", ".scene", rel, sizeof(rel))) return;
        EdDoc *d = &docs[curDoc];
        char oldRel[OBJ_NAME], oldPath[DATA_PATH_MAX];
        snprintf(oldRel, sizeof(oldRel), "%s", d->rel);
        snprintf(oldPath, sizeof(oldPath), "%s", d->path);
        snprintf(d->rel, sizeof(d->rel), "%s", rel);
        snprintf(d->path, sizeof(d->path), "%s", Data_Path(rel));
        MakeDirectory(GetDirectoryPath(d->path));
        Scene_SetPath(d->rel);
        WriteDoc();
        if (dirty)      // not written: keep the old name, and the dialog, to try again
        {
            snprintf(d->rel, sizeof(d->rel), "%s", oldRel);
            snprintf(d->path, sizeof(d->path), "%s", oldPath);
            Scene_SetPath(d->rel);
            snprintf(nameErr, sizeof(nameErr), "Could not write %s (see the Output log).", rel);
            return;
        }
        bool close = nameAskClose;
        CloseNameDialog();
        if (close) RequestCloseNow(curDoc);
    }
    else if (nameAsk == NAME_PREFAB)
    {
        if (!NameToRel(nameBuf, "prefabs/", ".prefab", rel, sizeof(rel))) return;
        int id = nameAskId;
        CloseNameDialog();
        MakeDirectory(GetDirectoryPath(Data_Path(rel)));
        MakePrefab(id, rel);
    }
}

static void DrawNameDialog(void)
{
    if (nameAsk == NAME_NONE) return;
    if (nameAsk == NAME_PREFAB && (playing || !Scene_Get(nameAskId))) { CloseNameDialog(); return; }
    bool scene = nameAsk == NAME_SCENE;
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)sw, (int)sh, Fade(BLACK, 0.45f));
    Rectangle box = { floorf(sw/2 - 230), floorf(sh/2 - 95), 460, 190 };
    UI_RoundRect(box, UI_RADIUS, COL_PANEL);
    DrawRectangleRoundedLinesEx(box, UI_RADIUS*2/box.height, 6, 1, COL_BORDER);
    UI_ModalBegin();
    float x = box.x + 18, w = box.width - 36;
    UI_Text(scene ? "Save New Scene" : "Save as Prefab", x, box.y + 14, 18, COL_TEXT);
    UI_TextIn(scene ? "Name of the scene file:" : TextFormat("Name of the prefab file for '%s':", Scene_Get(nameAskId)->name),
              (Rectangle){ x, box.y + 44, w, 20 }, 15, COL_DIM, 0);
    const char *pre = scene ? "" : "prefabs/", *ext = scene ? ".scene" : ".prefab";
    float pw = pre[0] ? UI_TextWidth(pre, 15) + 4 : 0, ew = UI_TextWidth(ext, 15) + 6;
    Rectangle field = { x + pw, box.y + 70, w - pw - ew, 28 };
    if (pre[0]) UI_Text(pre, x, field.y + 5, 15, COL_DIM);
    UI_Text(ext, field.x + field.width + 6, field.y + 5, 15, COL_DIM);
    // the field keeps the keyboard: a click elsewhere (the buttons) only takes its text
    if (!UI_IsTyping()) UI_FocusTextField(0x9300, nameBuf, false);
    bool enter = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER), esc = IsKeyPressed(KEY_ESCAPE);
    int maxLen = OBJ_NAME - (int)strlen(pre) - (int)strlen(ext);
    UI_TextField(0x9300, field, nameBuf, maxLen, NULL);
    if (nameErr[0]) UI_TextIn(nameErr, (Rectangle){ x, field.y + 34, w, 18 }, 13, LOG_ERR_C, 0);
    else UI_TextIn(TextFormat("Saved in %s/%s  (Enter saves, Esc cancels)", Data_Dir(), pre), (Rectangle){ x, field.y + 34, w, 18 }, 13, COL_DIM, 0);
    Rectangle cancel = { box.x + box.width - 18 - 96, box.y + box.height - 46, 96, 30 };
    Rectangle ok = { cancel.x - 106, cancel.y, 96, 30 };
    bool doOk = UI_Button(0x9301, ok, "Save", true) || enter;
    bool doCancel = UI_Button(0x9302, cancel, "Cancel", false) || esc;
    UI_ModalEnd();
    if (doCancel) { Log(LOG_INFO_C, scene ? "Save cancelled: the scene is not saved." : "Save as Prefab cancelled."); CloseNameDialog(); }
    else if (doOk) ConfirmName();
}

// "Save as Prefab...": asks for the name, then writes prefabs/<name>.prefab (MakePrefab)
static void SaveAsPrefab(int id)
{
    Object *o = Scene_Get(id);
    if (!o || playing) return;
    if (o->parent < 0) { Log(LOG_WARN_C, "The scene root cannot become a prefab."); return; }
    if (o->prefabPart) { PartWarning(id, "saved as its own prefab"); return; }
    if (HasSingleton(id)) { Log(LOG_WARN_C, "'%s' contains a node the game allows only once, so it cannot become a prefab.", o->name); return; }
    char name[OBJ_NAME] = "prefab";     // suggested: the node's name as a file name, made unique
    int n = 0;
    for (const char *s = o->name; *s && n < 28; s++) name[n++] = (isalnum((unsigned char)*s) || *s == '-') ? (char)tolower((unsigned char)*s) : '_';
    if (n) name[n] = 0;
    char sug[OBJ_NAME];
    for (int k = 1; k < 1000; k++)
    {
        if (k == 1) snprintf(sug, sizeof(sug), "%s", name);
        else snprintf(sug, sizeof(sug), "%s_%d", name, k);
        if (!FileExists(TextFormat("%s/prefabs/%s.prefab", Data_Dir(), sug))) break;
    }
    AskName(NAME_PREFAB, id, sug);
}

// Saves the active document; a scene that has no file yet is named first
static void SaveScene(void)
{
    EdDoc *d = &docs[curDoc];
    if (d->kind == DOC_SCENE && !FileExists(d->path) && !IsMainScene(d))
    {
        char sug[OBJ_NAME];
        snprintf(sug, sizeof(sug), "%s", d->rel);
        char *dot = strrchr(sug, '.');
        if (dot && !strchr(dot, '/')) *dot = 0;
        AskName(NAME_SCENE, -1, sug);
        return;
    }
    WriteDoc();
}

static void RevertInstance(int id)
{
    if (playing || !Scene_Get(id)) return;
    TrackCommit();
    UBegin();
    USnapSubtree(id);
    Prefab_Revert(id);
    USnapCreated();
    sel = id;
    UCommit(TextFormat("Revert %s", Scene_Get(id)->name));
    TrackReset();
    Log(LOG_INFO_C, "%s: overrides removed, it matches %s again.", Scene_Get(id)->name, Scene_Get(id)->prefab);
}

static void UnpackInstance(int id)
{
    if (playing || !Scene_Get(id)) return;
    TrackCommit();
    char path[OBJ_NAME]; snprintf(path, sizeof(path), "%s", Scene_Get(id)->prefab);
    UBegin();
    USnapSubtree(id);
    Prefab_Unpack(id);
    UCommit(TextFormat("Unpack %s", Scene_Get(id)->name));
    TrackReset();
    Log(LOG_INFO_C, "%s is no longer linked to %s: its nodes are plain nodes now.", Scene_Get(id)->name, path);
}

// Apply writes the prefab file and updates every instance, so undo history is cleared
static void ApplyInstance(int id)
{
    if (playing || !Scene_Get(id)) return;
    TrackCommit();
    char path[OBJ_NAME]; snprintf(path, sizeof(path), "%s", Scene_Get(id)->prefab);
    if (!Prefab_Apply(id)) { Log(LOG_ERR_C, "Could not write %s/%s.", Data_Dir(), path); return; }
    ClearUndo();
    dirty = true;
    if (!Scene_Get(sel)) sel = id;
    TrackReset();
    Log(LOG_OK_C, "Saved %s's changes to %s/%s; every instance of it was updated (undo history cleared).", Scene_Get(id)->name, Data_Dir(), path);
}

// Prefab files changed on disk (by Apply in another editor, a text editor...): update instances
static void PollPrefabs(void)
{
    if (playing) return;
    int n = Prefab_PollChanges();
    if (n <= 0) return;
    ClearUndo();
    if (!Scene_Get(sel)) sel = -1;
    TrackReset();
    Log(LOG_OK_C, "A prefab file changed: updated %d instance%s (undo history cleared).", n, n == 1 ? "" : "s");
}
// A dropped sound file (copied into the data folder's sounds folder if it is outside the data
// folder) becomes a group node with an AudioSource on the ground under viewport point `at`
static bool ImportSound(const char *path, int parent, Vector2 at)
{
    char rel[OBJ_NAME + 64];
    if (!Data_RelativePath(path, rel, sizeof(rel)))
    {
        snprintf(rel, sizeof(rel), "sounds/%s", GetFileName(path));
        if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the file name is too long (at most %d characters).", GetFileName(path), OBJ_NAME - 8); return false; }
        char dst[DATA_PATH_MAX];
        snprintf(dst, sizeof(dst), "%s", Data_Path(rel));
        if (FileExists(dst)) Log(LOG_INFO_C, "%s already exists - using it (replace that file to change the sound).", dst);
        else
        {
            int size = 0;
            unsigned char *bytes = LoadFileData(path, &size);
            MakeDirectory(Data_Path("sounds"));
            bool ok = bytes && SaveFileData(dst, bytes, size);
            UnloadFileData(bytes);
            if (!ok) { Log(LOG_ERR_C, "Could not copy %s to %s.", GetFileName(path), dst); return false; }
            Log(LOG_OK_C, "Imported %s", dst);
        }
    }
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long (at most %d characters inside %s).", rel, OBJ_NAME - 1, Data_Dir()); return false; }
    int id = CreateObjectAt(CLS_NODE3D, parent, at, NULL);
    if (id < 0) return false;
    Object *o = Scene_Get(id);
    AudioData *ad = (AudioData *)Obj_AddComp(o, COMP_AUDIO);
    if (ad) snprintf(ad->path, OBJ_NAME, "%s", rel);
    snprintf(o->name, OBJ_NAME, "%s", GetFileNameWithoutExt(rel));
    Scene_UniqueName(id);
    URefreshLast(id);               // one undo step with the creation
    TrackReset();
    if (!Audio_SoundLoaded(rel) && Audio_Ready()) Log(LOG_ERR_C, "%s could not be read as a sound.", rel);
    return true;
}

// Files dropped on the window: model files become Model nodes on the ground under the mouse.
// Files from outside the data folder are copied into its models (or sounds) folder first.
static void ImportDroppedFiles(void)
{
    if (!IsFileDropped()) return;
    FilePathList files = LoadDroppedFiles();
    Vector2 m = GetMousePosition();
    bool overView = CheckCollisionPointRec(m, vpRect) && !playing;
    Vector2 at = overView ? (Vector2){ m.x - vpRect.x, m.y - vpRect.y } : (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f };
    int parent = sel;
    Object *s = Scene_Get(sel);
    if (s && s->cls != CLS_NODE3D) parent = s->parent;
    int made = 0;
    for (unsigned int i = 0; i < files.count; i++)
    {
        const char *path = files.paths[i];
        const char *ext = GetFileExtension(path);
        if (ext && SameNoCase(ext, ".scene", -1))
        {
            char rel[OBJ_NAME + 64];
            if (!Data_RelativePath(path, rel, sizeof(rel)) || strlen(rel) >= OBJ_NAME)
                Log(LOG_WARN_C, "%s: scenes must be inside %s.", GetFileName(path), Data_Dir());
            else OpenDoc(rel, DOC_SCENE);
            continue;
        }
        if (ext && SameNoCase(ext, Prefab_Extensions[0], -1))
        {
            char rel[OBJ_NAME + 64];
            if (playing) { Log(LOG_WARN_C, "Stop playing before placing prefabs."); break; }
            if (!Data_RelativePath(path, rel, sizeof(rel)) || strlen(rel) >= OBJ_NAME)
            {
                Log(LOG_WARN_C, "%s: prefabs must be inside %s (save them with Save as Prefab, or copy them into %s/prefabs).", GetFileName(path), Data_Dir(), Data_Dir());
                continue;
            }
            if (InstantiateAt(rel, parent, (Vector2){ at.x + made*30.0f, at.y }) >= 0) made++;
            continue;
        }
        bool sound = false;
        for (int k = 0; k < 4; k++) if (ext && SameNoCase(ext, Audio_Extensions[k], -1)) sound = true;
        if (sound)
        {
            if (playing) { Log(LOG_WARN_C, "Stop playing before importing sounds."); break; }
            if (ImportSound(path, parent, (Vector2){ at.x + made*30.0f, at.y })) made++;
            continue;
        }
        bool known = false;
        for (int k = 0; k < 3; k++) if (ext && SameNoCase(ext, Res_ModelExtensions[k], -1)) known = true;
        if (!known) { Log(LOG_WARN_C, "%s: not a model, sound, prefab or scene file (use .glb, .gltf, .obj, .wav, .ogg, .mp3, .flac, .prefab or .scene).", GetFileName(path)); continue; }
        if (playing) { Log(LOG_WARN_C, "Stop playing before importing models."); break; }
        char rel[OBJ_NAME + 64];
        if (!Data_RelativePath(path, rel, sizeof(rel)))
        {
            if (SameNoCase(ext, ".gltf", -1))
            {
                Log(LOG_WARN_C, "%s: a .gltf file uses separate .bin and texture files. Copy them all into %s/models, then drop the .gltf from there (or export a .glb).", GetFileName(path), Data_Dir());
                continue;
            }
            snprintf(rel, sizeof(rel), "models/%s", GetFileName(path));
            char dst[DATA_PATH_MAX];
            snprintf(dst, sizeof(dst), "%s/%s", Data_Dir(), rel);
            if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the file name is too long (at most %d characters).", GetFileName(path), OBJ_NAME - 8); continue; }
            if (FileExists(dst)) Log(LOG_INFO_C, "%s already exists - using it (edit or replace that file to update the model).", dst);
            else
            {
                int size = 0;
                unsigned char *bytes = LoadFileData(path, &size);
                MakeDirectory(Data_Path("models"));
                bool ok = bytes && SaveFileData(dst, bytes, size);
                UnloadFileData(bytes);
                if (!ok) { Log(LOG_ERR_C, "Could not copy %s to %s.", GetFileName(path), dst); continue; }
                Log(LOG_OK_C, "Imported %s", dst);
            }
        }
        if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long (at most %d characters inside %s).", rel, OBJ_NAME - 1, Data_Dir()); continue; }
        Vector2 p = { at.x + made*30.0f, at.y };
        if (CreateObjectAt(CLS_MODEL, parent, p, rel) >= 0) made++;
        const ModelRes *r = Res_Model(rel);
        if (!r->ok) Log(LOG_ERR_C, "%s could not be read - the node shows a placeholder box.", rel);
    }
    UnloadDroppedFiles(files);
}

static bool CanDelete(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return false;
    if (o->parent < 0) { Log(LOG_WARN_C, "The scene root cannot be deleted."); return false; }
    if (o->prefabPart) { PartWarning(id, "deleted"); return false; }
    int sub[MAX_OBJECTS]; int n = 0;
    CollectSubtree(id, sub, &n, MAX_OBJECTS);
    for (int i = 0; i < n; i++)
        if (Scene_Class(Scene_Get(sub[i])->cls)->singleton)
        {
            Log(LOG_WARN_C, "'%s' (%s) is required by the game and cannot be deleted.", Scene_Get(sub[i])->name, Scene_Class(Scene_Get(sub[i])->cls)->name);
            return false;
        }
    return true;
}

static void DeleteSelected(void)
{
    if (!CanDelete(sel)) return;
    TrackCommit();
    static int sub[MAX_OBJECTS]; int n = 0;
    CollectSubtree(sel, sub, &n, MAX_OBJECTS);
    char name[OBJ_NAME]; snprintf(name, sizeof(name), "%s", Scene_Get(sel)->name);
    UBegin();
    for (int i = 0; i < n; i++) USnap(sub[i]);
    for (int i = 0; i < n; i++) Scene_Get(sub[i])->alive = false;
    sel = -1;
    UCommit(TextFormat("Delete %s", name));
    TrackReset();
    Log(LOG_INFO_C, "Deleted %s (%d node%s)", name, n, n == 1 ? "" : "s");
}

static void DuplicateSelected(void)
{
    Object *src = Scene_Get(sel);
    if (!src || src->parent < 0) return;
    if (src->prefabPart) { PartWarning(sel, "duplicated"); return; }
    static int sub[MAX_OBJECTS]; int n = 0;
    CollectSubtree(sel, sub, &n, MAX_OBJECTS);
    for (int i = 0; i < n; i++) if (Scene_Class(Scene_Get(sub[i])->cls)->singleton) { Log(LOG_WARN_C, "Singletons cannot be duplicated."); return; }
    TrackCommit();
    static int map[MAX_OBJECTS];
    UBegin();
    int first = -1;
    for (int i = 0; i < n; i++)
    {
        Object copy; memcpy(&copy, Scene_Get(sub[i]), sizeof(Object));
        int id = Scene_Create(copy.cls, copy.parent);
        if (id < 0) break;
        float order = Scene_Get(id)->order;
        copy.id = id;
        copy.parent = (i == 0) ? copy.parent : map[0];
        for (int k = 0; k < i; k++) if (sub[k] == Scene_Get(sub[i])->parent) copy.parent = map[k];
        copy.order = (i == 0) ? copy.order + 0.5f : order;
        Scene_SetSlot(id, &copy);
        map[i] = id;
        if (i == 0) { first = id; Scene_UniqueName(id); }
        USnap(id); pend[pendN - 1].had0 = false;
    }
    sel = first;
    UCommit(TextFormat("Duplicate %s", src->name));
    TrackReset();
    Log(LOG_INFO_C, "Duplicated %s", src->name);
}

static void Reparent(int id, int target, int mode)   // mode: 0 into, -1 before, 1 after
{
    Object *o = Scene_Get(id), *t = Scene_Get(target);
    if (!o || !t || id == target || o->parent < 0) return;
    if (Scene_IsAncestor(id, target)) { Log(LOG_WARN_C, "Cannot move a node inside itself."); return; }
    if (mode != 0 && t->parent < 0) mode = 0;
    int newParent = mode == 0 ? target : t->parent;
    if (o->prefabPart) { PartWarning(id, "moved to another parent"); return; }
    if (Scene_Get(newParent) && Scene_Get(newParent)->prefabPart) { PartWarning(newParent, "given children"); return; }
    float order;
    if (mode == 0) order = 1e9f;
    else
    {
        int sib[MAX_OBJECTS]; int n = Scene_Children(newParent, sib, MAX_OBJECTS);
        int idx = 0; for (int k = 0; k < n; k++) if (sib[k] == target) idx = k;
        if (mode < 0) order = (idx > 0) ? (Scene_Get(sib[idx - 1])->order + t->order)*0.5f : t->order - 1.0f;
        else order = (idx < n - 1) ? (Scene_Get(sib[idx + 1])->order + t->order)*0.5f : t->order + 1.0f;
    }
    TrackCommit();
    UBegin();
    USnap(id);
    o->parent = newParent;
    if (mode == 0)
    {
        int sib[MAX_OBJECTS]; int n = Scene_Children(newParent, sib, MAX_OBJECTS);
        float mx = 0; for (int k = 0; k < n; k++) if (sib[k] != id) mx = fmaxf(mx, Scene_Get(sib[k])->order);
        order = mx + 1.0f;
    }
    o->order = order;
    Scene_UniqueName(id);
    sel = id;
    UCommit(TextFormat("Move %s", o->name));
    TrackReset();
    expanded[newParent] = true;
}

static void PlayInWindow(void)
{
    TrackCommit();
    if (!FileExists(gm->exeName)) { Log(LOG_ERR_C, "%s not found - build it with 'make'.", gm->exeName); return; }
    if (!Scene_Save(PLAY_PATH)) { Log(LOG_ERR_C, "Could not write %s", PLAY_PATH); return; }
    system(TextFormat("start \"%s\" %s --project \"%s\" --scene editor_play.scene", GameName(), gm->exeName, Data_Dir()));
    Log(LOG_OK_C, "Launched %s in a new window (current scene, including unsaved changes).", gm->exeName);
}

// Play Here runs scripts that change the scene; a copy taken before play puts everything back
static Object *playSnap = NULL;
static int playSnapCount = 0;
static int playSnapGeneration = 0;      // Scene_Generation when play started: changes if the game loads a scene
static char playSnapPath[OBJ_NAME];
static bool playLoadWarned = false;

static void TakePlaySnapshot(void)
{
    playSnapGeneration = Scene_Generation();
    snprintf(playSnapPath, sizeof(playSnapPath), "%s", Scene_Path());
    playLoadWarned = false;
    playSnapCount = Scene_Capacity();
    playSnap = (Object *)calloc(playSnapCount ? playSnapCount : 1, sizeof(Object));
    for (int i = 0; i < playSnapCount; i++) Obj_CopyInto(&playSnap[i], Scene_Slot(i));
}

static void RestorePlaySnapshot(void)
{
    if (!playSnap) return;
    int changed = 0;
    if (Scene_Generation() != playSnapGeneration)
    {
        // The game loaded another scene (game.load_scene): put the whole editor scene back
        Scene_Clear();
        for (int i = 0; i < playSnapCount; i++) Scene_SetSlot(i, &playSnap[i]);
        Scene_SetPath(playSnapPath);
        changed = playSnapCount;
    }
    else
    {
        for (int i = 0; i < playSnapCount; i++)
            if (!Obj_Equal(Scene_Slot(i), &playSnap[i])) { Scene_SetSlot(i, &playSnap[i]); changed++; }
        for (int i = playSnapCount; i < Scene_Capacity(); i++)       // created while playing
            if (Scene_Get(i)) { Scene_Get(i)->alive = false; changed++; }
    }
    for (int i = 0; i < playSnapCount; i++) Obj_Release(&playSnap[i]);
    free(playSnap);
    playSnap = NULL;
    if (!Scene_Get(sel)) sel = -1;
    TrackReset();
    if (changed) Log(LOG_INFO_C, "Restored %d node%s changed while playing.", changed, changed == 1 ? "" : "s");
}

static void PlayInViewport(void)
{
    if (playing) return;
    TrackCommit();
    UI_ClearFocus();
    TakePlaySnapshot();
    gm->playBegin();
    playing = true;
    DisableCursor();
    gm->playSetCursorLocked(true);
    Log(LOG_OK_C, "Playing in the viewport. Esc or F8 stops, Tab frees the mouse.");
}

static void StopPlaying(void)
{
    if (!playing) return;
    playing = false;
    if (gm->playEnd) gm->playEnd();
    RestorePlaySnapshot();
    EnableCursor();
    Log(LOG_INFO_C, "Stopped playing.");
}

// ----------------------------------------------------------------------------
// Icons (drawn with shapes)
// ----------------------------------------------------------------------------
enum { IC_SAVE, IC_RELOAD, IC_NEW, IC_UNDO, IC_REDO, IC_DUP, IC_DELETE, IC_SELECT, IC_MOVE, IC_ROTATE, IC_SCALE,
       IC_LOCAL, IC_SNAP, IC_FOCUS, IC_TOP, IC_PLAY, IC_PLAYVP, IC_STOP, IC_ADD, IC_PREFAB, IC_FILE_NEW, IC_OPEN };

static void Arrow(Vector2 a, Vector2 b, float w, Color c)
{
    DrawLineEx(a, b, w, c);
    Vector2 d = Vector2Normalize(Vector2Subtract(b, a)), n = { -d.y, d.x };
    float s = w*2.4f;
    DrawTriangle(Vector2Add(b, Vector2Scale(d, s)), Vector2Add(b, Vector2Scale(n, -s*0.8f)), Vector2Add(b, Vector2Scale(n, s*0.8f)), c);
    DrawTriangle(Vector2Add(b, Vector2Scale(d, s)), Vector2Add(b, Vector2Scale(n, s*0.8f)), Vector2Add(b, Vector2Scale(n, -s*0.8f)), c);
}

static void Icon(int k, Vector2 c, float s, Color col)
{
    switch (k)
    {
        case IC_SAVE:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s, 2*s, 2*s }, 0.15f, 4, col);
            DrawRectangle((int)(c.x - s*0.55f), (int)(c.y - s), (int)(s*1.1f), (int)(s*0.7f), COL_PANEL);
            DrawRectangle((int)(c.x + s*0.15f), (int)(c.y - s*0.9f), (int)(s*0.25f), (int)(s*0.5f), col);
            DrawRectangle((int)(c.x - s*0.6f), (int)(c.y + s*0.1f), (int)(s*1.2f), (int)(s*0.75f), COL_PANEL);
            break;
        case IC_RELOAD: case IC_ROTATE:
            DrawRing(c, s*0.62f, s*0.9f, 40, 320, 24, col);
            DrawTriangle((Vector2){ c.x + s*0.35f, c.y - s*1.15f }, (Vector2){ c.x + s*0.35f, c.y - s*0.35f }, (Vector2){ c.x + s*1.05f, c.y - s*0.75f }, col);
            break;
        case IC_NEW:
            DrawCircleLinesV(c, s, col); DrawCircleLinesV(c, s - 1, col);
            DrawEllipseLines((int)c.x, (int)c.y, s*0.45f, s, col);
            DrawLineEx((Vector2){ c.x - s, c.y }, (Vector2){ c.x + s, c.y }, 1.5f, col);
            break;
        case IC_UNDO: case IC_REDO:
        {
            float dir = k == IC_UNDO ? -1 : 1;
            DrawRing((Vector2){ c.x, c.y + s*0.3f }, s*0.6f, s*0.85f, k == IC_UNDO ? 180 : 0, k == IC_UNDO ? 360 : 180, 20, col);
            Vector2 tip = { c.x + dir*s*0.72f, c.y + s*0.3f };
            DrawTriangle((Vector2){ tip.x - s*0.45f, tip.y - 1 }, (Vector2){ tip.x + s*0.45f, tip.y - 1 }, (Vector2){ tip.x, tip.y + s*0.6f }, col);
            DrawTriangle((Vector2){ tip.x + s*0.45f, tip.y - 1 }, (Vector2){ tip.x - s*0.45f, tip.y - 1 }, (Vector2){ tip.x, tip.y + s*0.6f }, col);
        } break;
        case IC_DUP:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s, s*1.3f, s*1.3f }, 2, col);
            DrawRectangleRec((Rectangle){ c.x - s*0.3f, c.y - s*0.3f, s*1.3f, s*1.3f }, col);
            break;
        case IC_DELETE:
            DrawRectangle((int)(c.x - s*0.7f), (int)(c.y - s*0.5f), (int)(s*1.4f), (int)(s*1.5f), col);
            DrawRectangle((int)(c.x - s), (int)(c.y - s*0.85f), (int)(s*2), (int)(s*0.25f), col);
            DrawRectangle((int)(c.x - s*0.3f), (int)(c.y - s*1.1f), (int)(s*0.6f), (int)(s*0.3f), col);
            for (int i = -1; i <= 1; i++) DrawRectangle((int)(c.x + i*s*0.38f - 1), (int)(c.y - s*0.3f), 2, (int)(s*1.1f), COL_PANEL);
            break;
        case IC_SELECT:
        {
            Vector2 p[7] = { { c.x - s*0.6f, c.y - s }, { c.x - s*0.6f, c.y + s*0.6f }, { c.x - s*0.15f, c.y + s*0.2f },
                             { c.x + s*0.2f, c.y + s }, { c.x + s*0.45f, c.y + s*0.85f }, { c.x + s*0.1f, c.y + s*0.05f }, { c.x + s*0.7f, c.y + s*0.05f } };
            DrawTriangle(p[0], p[1], p[2], col); DrawTriangle(p[0], p[2], p[5], col); DrawTriangle(p[0], p[5], p[6], col);
            DrawTriangle(p[2], p[3], p[4], col); DrawTriangle(p[2], p[4], p[5], col);
        } break;
        case IC_MOVE:
            Arrow(c, (Vector2){ c.x + s*0.7f, c.y }, 2, col); Arrow(c, (Vector2){ c.x - s*0.7f, c.y }, 2, col);
            Arrow(c, (Vector2){ c.x, c.y + s*0.7f }, 2, col); Arrow(c, (Vector2){ c.x, c.y - s*0.7f }, 2, col);
            break;
        case IC_SCALE:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s*0.2f, s*1.2f, s*1.2f }, 2, col);
            Arrow((Vector2){ c.x - s*0.2f, c.y + s*0.2f }, (Vector2){ c.x + s*0.6f, c.y - s*0.6f }, 2, col);
            break;
        case IC_LOCAL:
            DrawLineEx(c, (Vector2){ c.x + s, c.y + s*0.4f }, 2.5f, COL_AXIS_X);
            DrawLineEx(c, (Vector2){ c.x, c.y - s }, 2.5f, COL_AXIS_Y);
            DrawLineEx(c, (Vector2){ c.x - s*0.8f, c.y + s*0.6f }, 2.5f, COL_AXIS_Z);
            break;
        case IC_SNAP:
            DrawRing((Vector2){ c.x, c.y - s*0.1f }, s*0.45f, s*0.9f, 0, 180, 20, col);
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*0.9f), (int)(s*0.45f), (int)(s*0.8f), col);
            DrawRectangle((int)(c.x + s*0.45f), (int)(c.y - s*0.9f), (int)(s*0.45f), (int)(s*0.8f), col);
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*1.05f), (int)(s*0.45f), (int)(s*0.25f), WHITE);
            DrawRectangle((int)(c.x + s*0.45f), (int)(c.y - s*1.05f), (int)(s*0.45f), (int)(s*0.25f), WHITE);
            break;
        case IC_FOCUS:
            DrawRing(c, s*0.55f, s*0.75f, 0, 360, 24, col);
            DrawCircleV(c, s*0.2f, col);
            DrawLineEx((Vector2){ c.x - s, c.y }, (Vector2){ c.x - s*0.6f, c.y }, 2, col); DrawLineEx((Vector2){ c.x + s*0.6f, c.y }, (Vector2){ c.x + s, c.y }, 2, col);
            DrawLineEx((Vector2){ c.x, c.y - s }, (Vector2){ c.x, c.y - s*0.6f }, 2, col); DrawLineEx((Vector2){ c.x, c.y + s*0.6f }, (Vector2){ c.x, c.y + s }, 2, col);
            break;
        case IC_TOP:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s*0.6f, 2*s, s*1.2f }, 2, col);
            Arrow((Vector2){ c.x, c.y - s*1.3f }, (Vector2){ c.x, c.y - s*0.1f }, 2, col);
            break;
        case IC_PLAY:
            DrawTriangle((Vector2){ c.x - s*0.6f, c.y - s }, (Vector2){ c.x - s*0.6f, c.y + s }, (Vector2){ c.x + s, c.y }, col);
            break;
        case IC_PLAYVP:
            DrawRectangleLinesEx((Rectangle){ c.x - s*1.1f, c.y - s*0.85f, s*2.2f, s*1.7f }, 2, col);
            DrawTriangle((Vector2){ c.x - s*0.35f, c.y - s*0.5f }, (Vector2){ c.x - s*0.35f, c.y + s*0.5f }, (Vector2){ c.x + s*0.55f, c.y }, col);
            break;
        case IC_STOP:
            DrawRectangleRounded((Rectangle){ c.x - s*0.8f, c.y - s*0.8f, s*1.6f, s*1.6f }, 0.15f, 4, col);
            break;
        case IC_ADD:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.2f, 2*s, s*0.4f }, 0.5f, 4, col);
            DrawRectangleRounded((Rectangle){ c.x - s*0.2f, c.y - s, s*0.4f, 2*s }, 0.5f, 4, col);
            break;
        case IC_PREFAB:    // a box stamped twice, in the prefab color
        {
            Color pc = col.a < 255 ? col : COL_PREFAB;     // disabled buttons stay faded
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s, s*1.25f, s*1.25f }, 2, pc);
            DrawRectangleRec((Rectangle){ c.x - s*0.25f, c.y - s*0.25f, s*1.25f, s*1.25f }, pc);
        } break;
        case IC_FILE_NEW:  // a page with a plus
            DrawRectangleLinesEx((Rectangle){ c.x - s*0.75f, c.y - s, s*1.5f, s*2 }, 2, col);
            DrawRectangle((int)(c.x - s*0.45f), (int)(c.y - 1), (int)(s*0.9f), 2, col);
            DrawRectangle((int)(c.x - 1), (int)(c.y - s*0.45f), 2, (int)(s*0.9f), col);
            break;
        case IC_OPEN:      // a folder
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.75f, s*0.9f, s*0.5f }, 0.3f, 3, col);
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.45f, s*2, s*1.35f }, 0.15f, 3, col);
            DrawRectangle((int)(c.x - s*0.8f), (int)(c.y - s*0.15f), (int)(s*1.6f), 2, COL_PANEL);
            break;
    }
}

// Class icons: classes name an icon (ClassInfo.icon); these are the shapes the editor knows
enum { CI_NODE, CI_NODE3D, CI_MODEL, CI_SHAPE, CI_LIGHT, CI_PROCEDURAL, CI_SUN, CI_TERRAIN, CI_ROAD, CI_TREE, CI_ROCK, CI_HOUSE, CI_LAMP, CI_FLOWERS, CI_BUSH, CI_PERSON, CI_CAR, CI_SPEAKER, CI_COUNT };
static const char *const iconNames[CI_COUNT] = { "node", "node3d", "model", "shape", "light", "procedural", "sun", "terrain", "road", "tree", "rock", "house", "lamp", "flowers", "bush", "person", "car", "speaker" };

static int IconIndex(const char *name)
{
    for (int i = 0; i < CI_COUNT; i++) if (strcmp(iconNames[i], name) == 0) return i;
    return CI_NODE;
}

static void NamedIcon(const char *name, Vector2 c, float s);
static void ClassIcon(int cls, Vector2 c, float s) { NamedIcon(Scene_ClassIcon(cls), c, s); }
static void NodeIcon(int id, Vector2 c, float s) { NamedIcon(Scene_NodeIcon(id), c, s); }

static void NamedIcon(const char *name, Vector2 c, float s)
{
    switch (IconIndex(name))
    {
        case CI_SHAPE:     // a sphere in front of a box
            DrawRectangleRec((Rectangle){ c.x - s*0.95f, c.y - s*0.95f, s*1.2f, s*1.2f }, (Color){ 120, 170, 230, 255 });
            DrawCircleV((Vector2){ c.x + s*0.3f, c.y + s*0.3f }, s*0.62f, (Color){ 190, 215, 250, 255 });
            break;
        case CI_LIGHT:     // a bulb with rays
            for (int i = 0; i < 6; i++) { float a = -PI/2 + (i - 2.5f)*0.45f; DrawLineEx((Vector2){ c.x + cosf(a)*s*0.7f, c.y - s*0.15f + sinf(a)*s*0.7f }, (Vector2){ c.x + cosf(a)*s, c.y - s*0.15f + sinf(a)*s }, 1.5f, (Color){ 255, 220, 120, 255 }); }
            DrawCircleV((Vector2){ c.x, c.y - s*0.15f }, s*0.5f, (Color){ 255, 220, 120, 255 });
            DrawRectangle((int)(c.x - s*0.25f), (int)(c.y + s*0.35f), (int)(s*0.5f), (int)(s*0.45f), (Color){ 170, 175, 190, 255 });
            break;
        case CI_PROCEDURAL:     // a faceted gem: light and dark facets
        {
            Vector2 t = { c.x, c.y - s }, l = { c.x - s*0.9f, c.y - s*0.15f }, r = { c.x + s*0.9f, c.y - s*0.15f }, b = { c.x, c.y + s }, m = { c.x + s*0.15f, c.y - s*0.05f };
            DrawTriangle(t, l, m, (Color){ 150, 225, 160, 255 });
            DrawTriangle(t, m, r, (Color){ 110, 200, 130, 255 });
            DrawTriangle(l, b, m, (Color){ 80, 170, 105, 255 });
            DrawTriangle(m, b, r, (Color){ 60, 140, 90, 255 });
        } break;
        case CI_NODE:      // a hollow diamond: a plain node, no transform
        {
            Vector2 p[4] = { { c.x, c.y - s*0.9f }, { c.x + s*0.9f, c.y }, { c.x, c.y + s*0.9f }, { c.x - s*0.9f, c.y } };
            for (int i = 0; i < 4; i++) DrawLineEx(p[i], p[(i + 1) % 4], 1.8f, (Color){ 196, 190, 182, 255 });
        } break;
        case CI_NODE3D:    // an axis tripod: a node with a 3D transform (a group)
            DrawLineEx(c, (Vector2){ c.x + s*0.95f, c.y + s*0.5f }, 2.2f, COL_AXIS_X);
            DrawLineEx(c, (Vector2){ c.x - s*0.95f, c.y + s*0.5f }, 2.2f, COL_AXIS_Z);
            DrawLineEx(c, (Vector2){ c.x, c.y - s*1.0f }, 2.2f, COL_AXIS_Y);
            DrawCircleV(c, s*0.28f, (Color){ 236, 232, 224, 255 });
            break;
        case CI_MODEL:     // shaded cube seen from above
        {
            Vector2 top = { c.x, c.y - s }, l = { c.x - s*0.87f, c.y - s*0.5f }, r = { c.x + s*0.87f, c.y - s*0.5f }, mid = c;
            Vector2 lb = { l.x, l.y + s }, rb = { r.x, r.y + s }, bot = { c.x, c.y + s };
            DrawTriangle(top, l, mid, (Color){ 250, 170, 110, 255 }); DrawTriangle(top, mid, r, (Color){ 250, 170, 110, 255 });
            DrawTriangle(l, lb, bot, (Color){ 220, 120, 70, 255 }); DrawTriangle(l, bot, mid, (Color){ 220, 120, 70, 255 });
            DrawTriangle(mid, bot, rb, (Color){ 180, 90, 55, 255 }); DrawTriangle(mid, rb, r, (Color){ 180, 90, 55, 255 });
        } break;
        case CI_SUN:
            for (int i = 0; i < 8; i++) { float a = i*PI/4; DrawLineEx((Vector2){ c.x + cosf(a)*s*0.55f, c.y + sinf(a)*s*0.55f }, (Vector2){ c.x + cosf(a)*s, c.y + sinf(a)*s }, 1.5f, (Color){ 250, 200, 80, 255 }); }
            DrawCircleV(c, s*0.42f, (Color){ 250, 200, 80, 255 });
            break;
        case CI_TERRAIN:
            DrawTriangle((Vector2){ c.x - s, c.y + s*0.7f }, (Vector2){ c.x + s*0.3f, c.y + s*0.7f }, (Vector2){ c.x - s*0.35f, c.y - s*0.5f }, (Color){ 120, 190, 90, 255 });
            DrawTriangle((Vector2){ c.x - s*0.2f, c.y + s*0.7f }, (Vector2){ c.x + s, c.y + s*0.7f }, (Vector2){ c.x + s*0.4f, c.y - s*0.9f }, (Color){ 150, 210, 110, 255 });
            break;
        case CI_ROAD:
            DrawTriangle((Vector2){ c.x - s*0.3f, c.y - s }, (Vector2){ c.x - s, c.y + s }, (Vector2){ c.x + s, c.y + s }, (Color){ 140, 145, 160, 255 });
            DrawTriangle((Vector2){ c.x - s*0.3f, c.y - s }, (Vector2){ c.x + s, c.y + s }, (Vector2){ c.x + s*0.3f, c.y - s }, (Color){ 140, 145, 160, 255 });
            DrawLineEx((Vector2){ c.x, c.y - s*0.8f }, (Vector2){ c.x, c.y - s*0.3f }, 2, (Color){ 250, 210, 60, 255 });
            DrawLineEx((Vector2){ c.x, c.y + s*0.1f }, (Vector2){ c.x, c.y + s*0.7f }, 2, (Color){ 250, 210, 60, 255 });
            break;
        case CI_TREE:
            DrawRectangle((int)(c.x - s*0.15f), (int)(c.y + s*0.3f), (int)(s*0.3f), (int)(s*0.7f), (Color){ 150, 105, 70, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.2f }, s*0.7f, (Color){ 110, 200, 90, 255 });
            break;
        case CI_ROCK:
        {
            Vector2 p[6] = { { c.x - s, c.y + s*0.6f }, { c.x - s*0.7f, c.y - s*0.2f }, { c.x - s*0.1f, c.y - s*0.7f }, { c.x + s*0.7f, c.y - s*0.3f }, { c.x + s, c.y + s*0.6f } };
            for (int i = 1; i < 4; i++) DrawTriangle(p[0], p[i + 1], p[i], (Color){ 170, 160, 150, 255 });
        } break;
        case CI_HOUSE:
            DrawRectangle((int)(c.x - s*0.7f), (int)(c.y - s*0.1f), (int)(s*1.4f), (int)(s*0.95f), (Color){ 250, 210, 100, 255 });
            DrawTriangle((Vector2){ c.x - s, c.y }, (Vector2){ c.x + s, c.y }, (Vector2){ c.x, c.y - s }, (Color){ 230, 90, 70, 255 });
            break;
        case CI_LAMP:
            DrawRectangle((int)(c.x - s*0.5f), (int)(c.y - s*0.8f), 2, (int)(s*1.8f), (Color){ 170, 175, 190, 255 });
            DrawRectangle((int)(c.x - s*0.5f), (int)(c.y - s*0.8f), (int)(s*1.2f), 2, (Color){ 170, 175, 190, 255 });
            DrawCircleV((Vector2){ c.x + s*0.6f, c.y - s*0.5f }, s*0.3f, (Color){ 255, 220, 120, 255 });
            break;
        case CI_FLOWERS:
            DrawCircleV((Vector2){ c.x - s*0.45f, c.y + s*0.2f }, s*0.35f, (Color){ 250, 110, 170, 255 });
            DrawCircleV((Vector2){ c.x + s*0.45f, c.y + s*0.3f }, s*0.35f, (Color){ 250, 210, 70, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.4f }, s*0.35f, (Color){ 170, 120, 240, 255 });
            break;
        case CI_BUSH:
            DrawCircleV((Vector2){ c.x - s*0.4f, c.y + s*0.2f }, s*0.5f, (Color){ 80, 170, 80, 255 });
            DrawCircleV((Vector2){ c.x + s*0.4f, c.y + s*0.2f }, s*0.5f, (Color){ 100, 190, 90, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.25f }, s*0.5f, (Color){ 120, 205, 100, 255 });
            break;
        case CI_PERSON:
            DrawCircleV((Vector2){ c.x, c.y - s*0.55f }, s*0.38f, (Color){ 120, 180, 250, 255 });
            DrawRectangleRounded((Rectangle){ c.x - s*0.6f, c.y - s*0.05f, s*1.2f, s*1.0f }, 0.5f, 4, (Color){ 120, 180, 250, 255 });
            break;
        case CI_SPEAKER:   // a speaker cone with sound waves
        {
            Color sc = { 150, 200, 240, 255 };
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*0.3f), (int)(s*0.45f), (int)(s*0.6f), sc);
            DrawTriangle((Vector2){ c.x - s*0.45f, c.y - s*0.3f }, (Vector2){ c.x - s*0.45f, c.y + s*0.3f }, (Vector2){ c.x + s*0.1f, c.y + s*0.75f }, sc);
            DrawTriangle((Vector2){ c.x - s*0.45f, c.y - s*0.3f }, (Vector2){ c.x + s*0.1f, c.y + s*0.75f }, (Vector2){ c.x + s*0.1f, c.y - s*0.75f }, sc);
            DrawRing((Vector2){ c.x + s*0.1f, c.y }, s*0.4f, s*0.4f + 1.6f, -50, 50, 8, sc);
            DrawRing((Vector2){ c.x + s*0.1f, c.y }, s*0.8f, s*0.8f + 1.6f, -50, 50, 8, sc);
        } break;
        case CI_CAR:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.2f, s*2, s*0.7f }, 0.4f, 4, (Color){ 240, 90, 90, 255 });
            DrawRectangleRounded((Rectangle){ c.x - s*0.5f, c.y - s*0.65f, s*1.0f, s*0.6f }, 0.4f, 4, (Color){ 240, 90, 90, 255 });
            DrawCircleV((Vector2){ c.x - s*0.55f, c.y + s*0.55f }, s*0.25f, (Color){ 40, 40, 40, 255 });
            DrawCircleV((Vector2){ c.x + s*0.55f, c.y + s*0.55f }, s*0.25f, (Color){ 40, 40, 40, 255 });
            break;
    }
}

// ----------------------------------------------------------------------------
// Gizmo
// ----------------------------------------------------------------------------
enum { GZ_NONE, GZ_MOVE_AXIS, GZ_MOVE_PLANE, GZ_ROTATE, GZ_SCALE_AXIS, GZ_SCALE_UNIFORM };
typedef struct GizmoDrag {
    int mode, axis;
    Vector3 origin, axes[3];
    Vector3 startPos, startRot, startScale;
    Vector3 startUnsnapped;
    Matrix parentWorld;
    float t0;
    Vector3 h0, v0;
    float d0, a0;
} GizmoDrag;
static GizmoDrag gd;
static int hoverMode = GZ_NONE, hoverAxis = -1;
static const Color axisCol[3] = { COL_AXIS_X, COL_AXIS_Y, COL_AXIS_Z };

static bool GizmoFrame(Vector3 *origin, Vector3 axes[3], float *size)
{
    Object *o = Scene_Get(sel);
    if (!o || !Scene_Class(o->cls)->hasTransform || playing) return false;
    Matrix w = Scene_World(sel);
    *origin = (Vector3){ w.m12, w.m13, w.m14 };
    if (localSpace)
    {
        axes[0] = Vector3Normalize((Vector3){ w.m0, w.m1, w.m2 });
        axes[1] = Vector3Normalize((Vector3){ w.m4, w.m5, w.m6 });
        axes[2] = Vector3Normalize((Vector3){ w.m8, w.m9, w.m10 });
    }
    else { axes[0] = (Vector3){ 1, 0, 0 }; axes[1] = (Vector3){ 0, 1, 0 }; axes[2] = (Vector3){ 0, 0, 1 }; }
    float dist = Vector3Distance(cam.position, *origin);
    *size = dist*0.17f*(700.0f/fmaxf(vpRect.height, 200));
    return dist > 0.3f;
}

static float SegDist(Vector2 p, Vector2 a, Vector2 b)
{
    Vector2 ab = Vector2Subtract(b, a);
    float t = Clamp(Vector2DotProduct(Vector2Subtract(p, a), ab)/fmaxf(Vector2DotProduct(ab, ab), 1e-6f), 0, 1);
    return Vector2Distance(p, Vector2Add(a, Vector2Scale(ab, t)));
}

static bool ShowMove(void) { return tool == TOOL_MOVE || tool == TOOL_SELECT; }
static bool ShowRotate(void) { return tool == TOOL_ROTATE || tool == TOOL_SELECT; }
static bool ShowScale(void) { return tool == TOOL_SCALE; }

static void RingPoint(Vector3 o, Vector3 axes[3], int i, float r, float a, Vector3 *out)
{
    Vector3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
    *out = Vector3Add(o, Vector3Add(Vector3Scale(u, cosf(a)*r), Vector3Scale(v, sinf(a)*r)));
}

static void GizmoHitTest(Vector2 m, int *mode, int *axis)
{
    *mode = GZ_NONE; *axis = -1;
    Vector3 o, ax[3]; float s;
    if (!GizmoFrame(&o, ax, &s)) return;
    Vector2 so; if (!W2S(o, &so)) return;
    float best = 9.0f;
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(o, Vector3Scale(ax[i], s)), &tip)) continue;
            float d = SegDist(m, Vector2Add(so, Vector2Scale(Vector2Subtract(tip, so), 0.15f)), tip);
            if (d < best) { best = d; *mode = ShowMove() ? GZ_MOVE_AXIS : GZ_SCALE_AXIS; *axis = i; }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector3 u = ax[(i + 1) % 3], v = ax[(i + 2) % 3];
            Vector3 q[4] = { Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.22f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.22f))),
                             Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.42f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.42f))) };
            Vector2 p[4]; bool ok = true;
            for (int k = 0; k < 4; k++) ok &= W2S(q[k], &p[k]);
            if (ok && (CheckCollisionPointTriangle(m, p[0], p[1], p[2]) || CheckCollisionPointTriangle(m, p[0], p[2], p[3]) ||
                       CheckCollisionPointTriangle(m, p[0], p[2], p[1]) || CheckCollisionPointTriangle(m, p[0], p[3], p[2]))) { *mode = GZ_MOVE_PLANE; *axis = i; return; }
        }
    }
    if (ShowRotate())
    {
        float r = s*(tool == TOOL_SELECT ? 0.78f : 0.9f);
        best = 7.0f;
        for (int i = 0; i < 3; i++)
        {
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 48; k++)
            {
                Vector3 p3; RingPoint(o, ax, i, r, k*2*PI/48, &p3);
                Vector2 p; bool vis = W2S(p3, &p);
                if (vis && havePrev) { float d = SegDist(m, prev, p); if (d < best) { best = d; *mode = GZ_ROTATE; *axis = i; } }
                prev = p; havePrev = vis;
            }
        }
        if (*mode != GZ_NONE) return;
    }
    if (ShowScale() && Vector2Distance(m, so) < 10) { *mode = GZ_SCALE_UNIFORM; *axis = -1; }
}

static float AxisParam(Ray r, Vector3 o, Vector3 a, bool *ok)
{
    Vector3 w0 = Vector3Subtract(r.position, o);
    float b = Vector3DotProduct(r.direction, a), d = Vector3DotProduct(r.direction, w0), e = Vector3DotProduct(a, w0);
    float denom = 1.0f - b*b;
    *ok = fabsf(denom) > 1e-4f;
    if (!*ok) return 0;
    return (e - b*d)/denom;
}

static bool RayPlane(Ray r, Vector3 o, Vector3 n, Vector3 *hit)
{
    float dn = Vector3DotProduct(r.direction, n);
    if (fabsf(dn) < 1e-4f) return false;
    float t = Vector3DotProduct(Vector3Subtract(o, r.position), n)/dn;
    if (t < 0) return false;
    *hit = Vector3Add(r.position, Vector3Scale(r.direction, t));
    return true;
}

static float SnapF(float v, float step) { return roundf(v/step)*step; }

static void GizmoBegin(int mode, int axis)
{
    Object *o = Scene_Get(sel);
    float s;
    memset(&gd, 0, sizeof(gd));
    GizmoFrame(&gd.origin, gd.axes, &s);
    gd.mode = mode; gd.axis = axis;
    gd.startPos = o->pos; gd.startRot = o->rot; gd.startScale = o->scale;
    gd.parentWorld = Scene_Get(o->parent) ? Scene_World(o->parent) : MatrixIdentity();
    gd.startUnsnapped = Vector3Transform(o->pos, gd.parentWorld);
    Ray r = MouseRay();
    bool ok;
    switch (mode)
    {
        case GZ_MOVE_AXIS: case GZ_SCALE_AXIS: gd.t0 = AxisParam(r, gd.origin, gd.axes[axis], &ok); break;
        case GZ_MOVE_PLANE: RayPlane(r, gd.origin, gd.axes[axis], &gd.h0); break;
        case GZ_ROTATE:
        {
            Vector3 h;
            if (RayPlane(r, gd.origin, gd.axes[axis], &h)) gd.v0 = Vector3Normalize(Vector3Subtract(h, gd.origin));
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            gd.a0 = atan2f(m.y - so.y, m.x - so.x);
        } break;
        case GZ_SCALE_UNIFORM: { Vector2 so; W2S(gd.origin, &so); gd.d0 = fmaxf(Vector2Distance(GetMousePosition(), so), 4); } break;
    }
    if (mode == GZ_MOVE_AXIS || mode == GZ_MOVE_PLANE) snprintf(trackLabel, sizeof(trackLabel), "Move");
    if (mode == GZ_ROTATE) snprintf(trackLabel, sizeof(trackLabel), "Rotate");
    if (mode == GZ_SCALE_AXIS || mode == GZ_SCALE_UNIFORM) snprintf(trackLabel, sizeof(trackLabel), "Scale");
}

static void GizmoUpdate(void)
{
    Object *o = Scene_Get(sel);
    if (!o) { gd.mode = GZ_NONE; return; }
    bool snap = snapOn ^ (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL));
    Ray r = MouseRay();
    Matrix pinv = MatrixInvert(gd.parentWorld);
    bool ok;
    if (gd.mode == GZ_MOVE_AXIS || gd.mode == GZ_MOVE_PLANE)
    {
        Vector3 delta = { 0 };
        if (gd.mode == GZ_MOVE_AXIS)
        {
            float t = AxisParam(r, gd.origin, gd.axes[gd.axis], &ok);
            if (!ok) return;
            float d = t - gd.t0;
            if (snap) d = SnapF(d, 1.0f);
            delta = Vector3Scale(gd.axes[gd.axis], d);
        }
        else
        {
            Vector3 h; if (!RayPlane(r, gd.origin, gd.axes[gd.axis], &h)) return;
            delta = Vector3Subtract(h, gd.h0);
            if (snap) { for (int k = 0; k < 3; k++) if (k != gd.axis) { float d = Vector3DotProduct(delta, gd.axes[k]); delta = Vector3Add(delta, Vector3Scale(gd.axes[k], SnapF(d, 1.0f) - d)); } }
            if (Vector3Length(delta) > 3000) return;
        }
        o->pos = Vector3Transform(Vector3Add(gd.startUnsnapped, delta), pinv);
    }
    else if (gd.mode == GZ_ROTATE)
    {
        float ang;
        Vector3 h;
        Vector3 n = gd.axes[gd.axis];
        if (fabsf(Vector3DotProduct(r.direction, n)) > 0.08f && Vector3Length(gd.v0) > 0.5f && RayPlane(r, gd.origin, n, &h))
        {
            Vector3 v = Vector3Normalize(Vector3Subtract(h, gd.origin));
            ang = atan2f(Vector3DotProduct(Vector3CrossProduct(gd.v0, v), n), Vector3DotProduct(gd.v0, v));
        }
        else
        {
            Vector2 so; W2S(gd.origin, &so);
            Vector2 m = GetMousePosition();
            ang = -(atan2f(m.y - so.y, m.x - so.x) - gd.a0);
            if (Vector3DotProduct(n, Vector3Subtract(cam.position, gd.origin)) < 0) ang = -ang;
        }
        if (snap) ang = SnapF(ang*RAD2DEG, 15.0f)*DEG2RAD;
        Matrix R0 = RotYXZ(gd.startRot), R1;
        if (localSpace) R1 = MatrixMultiply(MatrixRotate((Vector3){ gd.axis == 0, gd.axis == 1, gd.axis == 2 }, ang), R0);
        else
        {
            Vector3 ap = { n.x*pinv.m0 + n.y*pinv.m4 + n.z*pinv.m8, n.x*pinv.m1 + n.y*pinv.m5 + n.z*pinv.m9, n.x*pinv.m2 + n.y*pinv.m6 + n.z*pinv.m10 };
            R1 = MatrixMultiply(R0, MatrixRotate(Vector3Normalize(ap), ang));
        }
        Vector3 e = EulerYXZFromMatrix(R1);
        if (gd.axis == 1 && !localSpace && fabsf(gd.startRot.x) < 0.01f && fabsf(gd.startRot.z) < 0.01f)
            e = (Vector3){ gd.startRot.x, gd.startRot.y + ang*RAD2DEG, gd.startRot.z };   // keep yaw-only rotations clean
        o->rot = e;
    }
    else if (gd.mode == GZ_SCALE_AXIS)
    {
        float t = AxisParam(r, gd.origin, gd.axes[gd.axis], &ok);
        if (!ok || fabsf(gd.t0) < 1e-4f) return;
        float f = t/gd.t0;
        if (snap) f = SnapF(f, 0.1f);
        float *sc = &o->scale.x;
        const float *ss = &gd.startScale.x;
        sc[gd.axis] = ss[gd.axis]*f;
        if (fabsf(sc[gd.axis]) < 0.01f) sc[gd.axis] = 0.01f;
    }
    else if (gd.mode == GZ_SCALE_UNIFORM)
    {
        Vector2 so; W2S(gd.origin, &so);
        float f = Vector2Distance(GetMousePosition(), so)/gd.d0;
        if (snap) f = SnapF(f, 0.1f);
        f = fmaxf(f, 0.01f);
        o->scale = Vector3Scale(gd.startScale, f);
    }
}

static void GizmoCancel(void)
{
    Object *o = Scene_Get(sel);
    if (o) { o->pos = gd.startPos; o->rot = gd.startRot; o->scale = gd.startScale; }
    gd.mode = GZ_NONE;
}

static void DrawGizmo(void)
{
    Vector3 o, ax[3]; float s;
    if (!GizmoFrame(&o, ax, &s)) return;
    Vector2 so; if (!W2S(o, &so)) return;
    Color hi = { 255, 225, 110, 255 };
    int am = gd.mode != GZ_NONE ? gd.mode : hoverMode, aa = gd.mode != GZ_NONE ? gd.axis : hoverAxis;
    if (ShowRotate())
    {
        float r = s*(tool == TOOL_SELECT ? 0.78f : 0.9f);
        for (int i = 0; i < 3; i++)
        {
            Color c = (am == GZ_ROTATE && aa == i) ? hi : axisCol[i];
            Vector2 prev = { 0 }; bool havePrev = false;
            for (int k = 0; k <= 64; k++)
            {
                Vector3 p3; RingPoint(o, ax, i, r, k*2*PI/64, &p3);
                // dim the back half of the ring
                bool front = Vector3DotProduct(Vector3Subtract(p3, o), Vector3Subtract(cam.position, o)) > -0.05f*r;
                Vector2 p; bool vis = W2S(p3, &p);
                if (vis && havePrev) DrawLineEx(prev, p, front ? 2.6f : 1.2f, front ? c : Fade(c, 0.35f));
                prev = p; havePrev = vis;
            }
        }
    }
    if (ShowMove())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector3 u = ax[(i + 1) % 3], v = ax[(i + 2) % 3];
            Vector3 q[4] = { Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.22f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.22f))),
                             Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.42f), Vector3Scale(v, s*0.42f))), Vector3Add(o, Vector3Add(Vector3Scale(u, s*0.22f), Vector3Scale(v, s*0.42f))) };
            Vector2 p[4]; bool ok = true;
            for (int k = 0; k < 4; k++) ok &= W2S(q[k], &p[k]);
            if (!ok) continue;
            Color c = (am == GZ_MOVE_PLANE && aa == i) ? hi : axisCol[i];
            Color f = Fade(c, (am == GZ_MOVE_PLANE && aa == i) ? 0.6f : 0.3f);
            DrawTriangle(p[0], p[1], p[2], f); DrawTriangle(p[0], p[2], p[1], f);
            DrawTriangle(p[0], p[2], p[3], f); DrawTriangle(p[0], p[3], p[2], f);
            for (int k = 0; k < 4; k++) DrawLineEx(p[k], p[(k + 1) % 4], 1.5f, c);
        }
    }
    if (ShowMove() || ShowScale())
    {
        for (int i = 0; i < 3; i++)
        {
            Vector2 tip; if (!W2S(Vector3Add(o, Vector3Scale(ax[i], s)), &tip)) continue;
            bool h = (am == GZ_MOVE_AXIS || am == GZ_SCALE_AXIS) && aa == i;
            Color c = h ? hi : axisCol[i];
            Vector2 st = Vector2Add(so, Vector2Scale(Vector2Subtract(tip, so), 0.12f));
            if (ShowMove()) Arrow(st, Vector2Subtract(tip, Vector2Scale(Vector2Normalize(Vector2Subtract(tip, so)), 8)), 3.0f, c);
            else { DrawLineEx(st, tip, 3.0f, c); DrawRectangle((int)tip.x - 5, (int)tip.y - 5, 10, 10, c); }
        }
    }
    if (ShowScale()) DrawRectangle((int)so.x - 6, (int)so.y - 6, 12, 12, am == GZ_SCALE_UNIFORM ? hi : (Color){ 220, 220, 220, 255 });
}

static void DrawSelectionBox(int id, Color c)
{
    BoundingBox b = Scene_SubtreeBounds(id);
    Matrix w = Scene_World(id);
    Vector3 corner[8];
    for (int i = 0; i < 8; i++)
        corner[i] = Vector3Transform((Vector3){ (i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z }, w);
    static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    // the whole box as a thin outline, with a small square on each corner
    for (int e = 0; e < 12; e++)
    {
        Vector2 pa, pb;
        if (W2S(corner[edges[e][0]], &pa) && W2S(corner[edges[e][1]], &pb)) DrawLineEx(pa, pb, 1.5f, Fade(c, 0.8f));
    }
    for (int i = 0; i < 8; i++)
    {
        Vector2 p;
        if (W2S(corner[i], &p)) { DrawRectangle((int)p.x - 3, (int)p.y - 3, 6, 6, c); DrawRectangleLines((int)p.x - 3, (int)p.y - 3, 6, 6, COL_BORDER); }
    }
}

// The colliders of a node and everything below it, as wireframes: solid ones cyan, triggers
// yellow, disabled ones grey
static void DrawColliders(int id)
{
    static Vector3 pts[256];
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const ColliderData *cd = o ? COLLIDER_DATA(o) : NULL;
        if (!cd || (i != id && !Scene_IsAncestor(id, i)) || !Scene_EffectiveVisible(i)) continue;
        Color c = !cd->enabled ? (Color){ 150, 150, 150, 160 } : cd->trigger ? (Color){ 255, 215, 70, 255 } : (Color){ 80, 220, 255, 255 };
        int n = Collision_Wireframe(i, pts, 256);
        for (int k = 0; k + 1 < n; k += 2)
        {
            Vector2 a, b;
            if (W2S(pts[k], &a) && W2S(pts[k + 1], &b)) DrawLineEx(a, b, 1.5f, c);
        }
    }
}

// ----------------------------------------------------------------------------
// Viewport input
// ----------------------------------------------------------------------------
static Vector2 clickPos;
static bool clickPending = false;

static void ViewportInput(float dt)
{
    Vector2 m = GetMousePosition();
    bool overVp = CheckCollisionPointRec(m, vpRect) && !UI_InputBlocked() && !UI_MouseCaptured() && splitDrag == 0 && !quitRequested;
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    Vector2 md = MouseLookDelta();     // camera moves use physical mouse movement

    // Freelook (RMB)
    if (overVp && gd.mode == GZ_NONE && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) { freelook = true; DisableCursor(); }
    if (freelook)
    {
        Vector3 pos = Vector3Subtract(ec.pivot, Vector3Scale(CamForward(), ec.dist));
        ec.yaw -= md.x*0.0032f;
        ec.pitch = Clamp(ec.pitch + md.y*0.0032f, -1.55f, 1.55f);
        Vector3 f = CamForward();
        Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
        Vector3 mv = { 0 };
        if (IsKeyDown(KEY_W)) mv = Vector3Add(mv, f);
        if (IsKeyDown(KEY_S)) mv = Vector3Subtract(mv, f);
        if (IsKeyDown(KEY_D)) mv = Vector3Add(mv, right);
        if (IsKeyDown(KEY_A)) mv = Vector3Subtract(mv, right);
        if (IsKeyDown(KEY_E)) mv.y += 1;
        if (IsKeyDown(KEY_Q)) mv.y -= 1;
        float wheel = GetMouseWheelMove();
        if (wheel != 0) ec.flySpeed = Clamp(ec.flySpeed*powf(1.2f, wheel), 1, 500);
        float sp = ec.flySpeed*(shift ? 3.0f : 1.0f)*(IsKeyDown(KEY_LEFT_ALT) ? 0.25f : 1.0f);
        if (Vector3Length(mv) > 0) pos = Vector3Add(pos, Vector3Scale(Vector3Normalize(mv), sp*dt));
        ec.pivot = Vector3Add(pos, Vector3Scale(f, ec.dist));
        if (!IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) { freelook = false; EnableCursor(); }
        return;
    }

    // Orbit / pan / zoom (MMB)
    if (overVp && IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) orbiting = true;
    if (orbiting)
    {
        if (!IsMouseButtonDown(MOUSE_BUTTON_MIDDLE)) orbiting = false;
        else if (shift)
        {
            Vector3 f = CamForward();
            Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
            Vector3 up = Vector3CrossProduct(right, f);
            float k = ec.dist*0.0016f;
            ec.pivot = Vector3Add(ec.pivot, Vector3Add(Vector3Scale(right, -md.x*k), Vector3Scale(up, md.y*k)));
        }
        else if (ctrl) ec.dist = Clamp(ec.dist*powf(1.006f, md.y), 0.5f, 3000);
        else
        {
            ec.yaw -= md.x*0.006f;
            ec.pitch = Clamp(ec.pitch + md.y*0.006f, -1.55f, 1.55f);
        }
    }
    if (overVp)
    {
        float wheel = GetMouseWheelMove();
        if (wheel != 0) ec.dist = Clamp(ec.dist*powf(0.88f, wheel), 0.5f, 3000);
    }

    // Gizmo + selection (LMB)
    if (gd.mode != GZ_NONE)
    {
        GizmoUpdate();
        if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) || IsKeyPressed(KEY_ESCAPE)) { GizmoCancel(); Log(LOG_INFO_C, "Transform cancelled."); }
        else if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) gd.mode = GZ_NONE;
        return;
    }
    hoverMode = GZ_NONE; hoverAxis = -1;
    if (overVp) GizmoHitTest(m, &hoverMode, &hoverAxis);
    if (overVp && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        if (hoverMode != GZ_NONE) GizmoBegin(hoverMode, hoverAxis);
        else { clickPending = true; clickPos = m; }
    }
    if (clickPending && IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
    {
        clickPending = false;
        if (Vector2Distance(clickPos, m) < 5 && CheckCollisionPointRec(m, vpRect))
        {
            int id; float d;
            if (Scene_RayPick(MouseRay(), &id, &d))
            {
                // A click on a prefab part selects the whole instance; click again to select the part
                int root = Prefab_InstanceRoot(id);
                if (root >= 0 && root != id && Prefab_InstanceRoot(sel) != root) id = root;
                Select(id);
            }
            else Select(-1);
        }
    }
}

// ----------------------------------------------------------------------------
// Shortcuts
// ----------------------------------------------------------------------------
static void Shortcuts(void)
{
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (playing)
    {
        if (IsKeyPressed(KEY_F8) || IsKeyPressed(KEY_ESCAPE)) StopPlaying();
        if (IsKeyPressed(KEY_F5)) PlayInWindow();
        return;
    }
    if (UI_IsTyping() || freelook || gd.mode != GZ_NONE || quitRequested) return;
    if (ctrl && IsKeyPressed(KEY_S)) { if (shift) SaveAllDocs(); else SaveScene(); }
    if (ctrl && IsKeyPressed(KEY_TAB) && docCount > 1) ActivateDoc((curDoc + (shift ? docCount - 1 : 1)) % docCount);
    if (ctrl && IsKeyPressed(KEY_W)) RequestCloseDoc(curDoc);
    if (ctrl && IsKeyPressed(KEY_O)) OpenFileMenu(0x9200, (Vector2){ vpRect.x, vpRect.y });
    if (ctrl && IsKeyPressed(KEY_N)) NewSceneDoc();
    if (ctrl && IsKeyPressed(KEY_Z)) { if (shift) DoRedo(); else DoUndo(); }
    if (ctrl && IsKeyPressed(KEY_Y)) DoRedo();
    if (ctrl && IsKeyPressed(KEY_D)) DuplicateSelected();
    if (IsKeyPressed(KEY_DELETE)) DeleteSelected();
    if (IsKeyPressed(KEY_F5)) PlayInWindow();
    if (IsKeyPressed(KEY_F6)) PlayInViewport();
    if (ctrl) return;
    if (IsKeyPressed(KEY_F)) FocusSelection();
    if (IsKeyPressed(KEY_Q)) tool = TOOL_SELECT;
    if (IsKeyPressed(KEY_W)) tool = TOOL_MOVE;
    if (IsKeyPressed(KEY_E)) tool = TOOL_ROTATE;
    if (IsKeyPressed(KEY_R)) tool = TOOL_SCALE;
    if (IsKeyPressed(KEY_T)) localSpace = !localSpace;
    if (IsKeyPressed(KEY_Y)) snapOn = !snapOn;
    if (IsKeyPressed(KEY_KP_7)) { ec.pitch = 1.55f; ec.yaw = 0; }
    if (IsKeyPressed(KEY_KP_1)) { ec.pitch = 0; ec.yaw = PI; }
    if (IsKeyPressed(KEY_KP_3)) { ec.pitch = 0; ec.yaw = -PI/2; }
    if (IsKeyPressed(KEY_ESCAPE)) Select(-1);
}

// ----------------------------------------------------------------------------
// Ribbon
// ----------------------------------------------------------------------------
// The ribbon shrinks in steps when the window is too narrow:
//   0: labelled buttons   1: Create group folded into one "Add" menu button   2: also icon-only buttons
// and, if even step 2 does not fit, scrolls sideways with the mouse wheel.
static float rbX;
static int rbLevel = 0;
static float rbLevelW[3];          // width each step needed when last drawn (0: not measured yet)
static float rbScroll = 0;
static bool rbCompact = false;     // icon-only buttons (step 2)
static bool rbArrowHit = false;    // mouse is on a scroll arrow

// Tooltips are queued and drawn by DrawTooltip after every panel, so no dock covers them
static char tipText[256];
static Vector2 tipPos;
static void Tooltip(const char *text, Vector2 pos) { snprintf(tipText, sizeof(tipText), "%s", text); tipPos = pos; }
static void DrawTooltip(void)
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
    static const int basic[] = { CLS_NODE3D, CLS_SHAPE, CLS_LIGHT, CLS_MODEL, CLS_PROC_MESH, CLS_TERRAIN, CLS_PATH, CLS_WATER, CLS_ENVIRONMENT };
    int n = 0;
    bool prefab = IsPrefabDoc();        // a prefab cannot hold a node the game allows only once
    for (int i = 0; i < (int)(sizeof(basic) / sizeof(basic[0])) && n < max; i++) if (!prefab || !Scene_Class(basic[i])->singleton) out[n++] = basic[i];
    for (int c = CLS_ENGINE_COUNT; c < Scene_ClassCount() && n < max; c++) if (Scene_Class(c)->creatable && (!prefab || !Scene_Class(c)->singleton)) out[n++] = c;
    if (withNode && n < max) out[n++] = CLS_NODE;
    return n;
}

// "Add node" menu, built from the registered classes (scene tree "+" and the ribbon's collapsed Create group)
static int addMenuCls[MAX_CLASSES];
static const char *addMenuItems[MAX_CLASSES + 2];
static int addMenuCount = 0;
#define MAX_PREFAB_MENU 40
static char prefabMenuPaths[MAX_PREFAB_MENU][OBJ_NAME];
static const char *prefabMenuNames[MAX_PREFAB_MENU];
static int prefabMenuCount = 0;

static void OpenAddNodeMenu(int menuId, Vector2 pos, bool withNode)
{
    int n = CreatableClasses(addMenuCls, MAX_CLASSES, withNode);
    for (int i = 0; i < n; i++) addMenuItems[i] = addMenuCls[i] == CLS_NODE3D ? "Node3D (group)" : Scene_Class(addMenuCls[i])->name;
    addMenuItems[n] = "Prefab...";              // last: opens the list of .prefab files
    addMenuCount = n + 1;
    UI_OpenMenu(menuId, pos, addMenuItems, addMenuCount);
}

static void OpenPrefabMenu(int menuId, Vector2 pos)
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

static void DrawRibbon(void)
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
    UI_Text(TextFormat("%s%s%s", IsPrefabDoc() ? "Prefab: " : "", SCENE_PATH, dirty ? "  (unsaved)" : ""), 32 + titleW + 24, 5, 15, dirty ? COL_ACCENT : COL_DIM);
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
    if (RibbonButton(34, IC_FILE_NEW, "New", "New scene in a new tab (Ctrl+N)", false, !playing)) NewSceneDoc();
    float ox = rbX;
    if (RibbonButton(35, IC_OPEN, "Open", "Open a scene or a prefab in a new tab (Ctrl+O)", false, !playing)) OpenFileMenu(0x9200, (Vector2){ fmaxf(ox, 0), TOP_H });
    if (RibbonButton(1, IC_SAVE, "Save", IsPrefabDoc() ? "Save the prefab file: its instances update (Ctrl+S; Ctrl+Shift+S saves all tabs)"
                                                     : "Save scene (Ctrl+S; Ctrl+Shift+S saves all tabs)", false, true)) SaveScene();
    if (RibbonButton(2, IC_RELOAD, "Revert", "Reload this tab's file from disk (discards unsaved changes)", false, !playing))
    {
        static const char *items[] = { "Revert to saved file", "Cancel" };
        UI_OpenMenu(0x9001, (Vector2){ 60, TOP_H }, items, 2);
    }
    if (!IsPrefabDoc() && RibbonButton(3, IC_NEW, "Default", "Replace the scene with the generated default world", false, !playing))
    {
        static const char *items[] = { "Regenerate default world", "Cancel" };
        UI_OpenMenu(0x9002, (Vector2){ 120, TOP_H }, items, 2);
    }
    RibbonGroupEnd();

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
    if (gm->defaultPreviewHour)
    {
        float pw = rbCompact ? 86 : 120;
        Rectangle r = { rbX + 2, TITLE_H + 4, pw, 22 };
        UI_Text(rbCompact ? "Hour" : "Preview hour", r.x, r.y, 13, COL_DIM);
        r.y += 15;
        float h = previewHour;
        if (UI_FloatField(32, r, &h, 0.02f, 0, 24, (Color){ 0 }, NULL)) { previewHour = h; previewFollow = false; }
        Rectangle b = { r.x, r.y + 25, pw, 18 };
        const char *bl = rbCompact ? (previewFollow ? "= start" : "Start hour") : (previewFollow ? "= start hour" : "Use start hour");
        if (UI_Button(33, b, bl, previewFollow)) previewFollow = true;
        rbX += pw + 8;
    }
    RibbonGroupEnd();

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

// ----------------------------------------------------------------------------
// Docks
// ----------------------------------------------------------------------------
static Rectangle DockTabs(int id, Rectangle r, const char *const *names, int n, int *active)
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
static float treeScroll = 0;
static int treeDragId = -1, treePressId = -1;
static Vector2 treePressPos;
static int renameId = -1;
static int contextId = -1;
static double lastClickTime = 0; static int lastClickId = -1;
static bool scrollToSel = false;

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

static void DrawSceneTree(Rectangle r)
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

static void DrawClasses(Rectangle r)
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

// --- Inspector ---
static float inspScroll = 0;
static bool compClosed[MAX_COMPONENT_TYPES];
static int addMenuComp[MAX_COMPONENT_TYPES], addMenuCompCount = 0, addMenuObj = -1;    // the open Add Component menu
static const char *addMenuCompNames[MAX_COMPONENT_TYPES];
static bool openAddMenu = false;        // open the Add Component menu on the next inspector draw
#define MAX_FILE_MENU 40
static char fileMenuPaths[MAX_FILE_MENU][OBJ_NAME];     // the open file-picker menu of a PT_FILE row
static const char *fileMenuNames[MAX_FILE_MENU + 3];
static int fileMenuCount = 0, fileMenuPid = -1, fileMenuObj = -1;
static int fileMenuActions = 0, fileMenuNew = -1, fileMenuOpen = -1;   // entries before the file list
static char fileMenuOpenLabel[OBJ_NAME + 8];
static bool fileMenuNewBuild;           // "New script..." writes a build script (ProceduralMesh)

// Opens a file in the data folder with the program Windows associates with it (e.g. a text editor for .lua)
static void OpenDataFile(const char *path)
{
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", Data_Dir(), path);
    if (!FileExists(full)) { Log(LOG_ERR_C, "%s not found.", full); return; }
    if (strpbrk(full, "\"%^")) { Log(LOG_ERR_C, "Cannot open %s: unusual characters in the name.", full); return; }
    for (char *s = full; *s; s++) if (*s == '/') *s = '\\';
    system(TextFormat("start \"\" \"%s\"", full));
    Log(LOG_INFO_C, "Opened %s", full);
}

// "New script...": writes scripts/<node name>.lua from a template and points the property at it.
// build: the build-script template (a ProceduralMesh), else the play-script one.
static void NewScriptFor(char *path, bool build)
{
    const Object *o = Scene_Get(sel);
    char name[OBJ_NAME] = "script";
    if (o && o->name[0])
    {
        int n = 0;
        for (const char *s = o->name; *s && n < 30; s++)
            name[n++] = (isalnum((unsigned char)*s) || *s == '-') ? (char)tolower((unsigned char)*s) : '_';
        name[n] = 0;
    }
    char rel[OBJ_NAME];
    for (int k = 1; k < 100; k++)
    {
        if (k == 1) snprintf(rel, sizeof(rel), "scripts/%s.lua", name);
        else snprintf(rel, sizeof(rel), "scripts/%s_%d.lua", name, k);
        if (build ? Script_NewBuildFile(rel) : Script_NewFile(rel))
        {
            snprintf(path, OBJ_NAME, "%s", rel);
            if (build) Log(LOG_OK_C, "Created %s/%s. Click ... > Open to edit it; the mesh is rebuilt each time you save.", Data_Dir(), rel);
            else Log(LOG_OK_C, "Created %s/%s. Click ... > Open to edit it; it reloads while playing when you save.", Data_Dir(), rel);
            return;
        }
        char full[DATA_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", Data_Dir(), rel);
        if (!FileExists(full)) break;           // could not write it
    }
    Log(LOG_ERR_C, "Could not create a script file in %s/scripts.", Data_Dir());
}

// Add or remove a component on the selected object (one undo step each)
static void AddComponent(int type)
{
    Object *o = Scene_Get(sel);
    if (!o || Obj_Comp(o, type)) return;
    if (playing) { Log(LOG_WARN_C, "Stop playing before adding components."); return; }
    TrackCommit();      // earlier edits become their own undo step
    if (!Obj_AddComp(o, type)) { Log(LOG_WARN_C, "%s already has %d components.", o->name, MAX_COMPONENTS); return; }
    compClosed[type] = false;
    snprintf(trackLabel, sizeof(trackLabel), "Add %s", Comp_Info(type)->name);
    TrackCommit();
    Log(LOG_INFO_C, "Added component %s to %s", Comp_Info(type)->name, o->name);
}

static void RemoveComponent(int type)
{
    Object *o = Scene_Get(sel);
    if (!o) return;
    if (playing) { Log(LOG_WARN_C, "Stop playing before removing components."); return; }
    if (Obj_CompRequired(o, type)) { Log(LOG_WARN_C, "%s is part of the %s class and cannot be removed.", Comp_Info(type)->name, Scene_Class(o->cls)->name); return; }
    TrackCommit();
    if (!Obj_RemoveComp(o, type)) return;
    snprintf(trackLabel, sizeof(trackLabel), "Remove %s", Comp_Info(type)->name);
    TrackCommit();
    Log(LOG_INFO_C, "Removed component %s from %s", Comp_Info(type)->name, o->name);
}

// Read-only lines from a class's describe hook; the first line is the headline
static float DrawDescription(const ClassInfo *sc, const Object *o, Rectangle area, float cy)
{
    char buf[512] = "";
    sc->describe(o, buf, sizeof(buf));
    char *line = buf;
    for (int k = 0; line && *line; k++)
    {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        UI_TextIn(line, (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, k == 0 ? 15 : 13, k == 0 ? COL_TEXT : COL_DIM, 0);
        cy += 22;
        line = nl ? nl + 1 : NULL;
    }
    return cy + 2;
}

// data: the Object for class props, the component data for component props
// overridden: the value differs from the prefab the node comes from (shown in the prefab color)
static float PropRow(const PropDesc *p, void *data, float x, float y, float w, int pid, bool overridden)
{
    float labelW = fminf(w*0.42f, 150);
    float h = 26;
    if (overridden) DrawRectangle((int)x + 5, (int)y + 4, 3, (int)h - 8, COL_PREFAB);
    UI_TextIn(p->label, (Rectangle){ x + 12, y, labelW - 12, h }, 15, overridden ? COL_PREFAB : COL_DIM, 0);
    Rectangle f = { x + labelW, y + 2, w - labelW - 8, h - 4 };
    char *base = (char *)data + p->offset;
    switch (p->type)
    {
        case PT_FLOAT: UI_FloatField(UID(pid, 0), f, (float *)base, p->step, p->min, p->max, (Color){ 0 }, NULL); break;
        case PT_INT: UI_IntField(UID(pid, 0), f, (int *)base, (int)p->min, (int)p->max); break;
        case PT_BOOL: UI_Checkbox(UID(pid, 0), f, (bool *)base); break;
        case PT_COLOR: UI_ColorField(UID(pid, 0), f, (Color *)base); break;
        case PT_ENUM: UI_EnumField(UID(pid, 0), f, (int *)base, p->enumNames, p->enumCount); break;
        case PT_STRING: UI_TextField(UID(pid, 0), f, base, OBJ_NAME, NULL); break;
        case PT_FILE:
        {
            // Path field plus a "..." button listing the matching files in the data folder
            Rectangle tf = { f.x, f.y, f.width - 30, f.height }, bt = { f.x + f.width - 27, f.y, 27, f.height };
            UI_TextField(UID(pid, 0), tf, base, OBJ_NAME, "(none)");
            bool isBuild = p->enumNames == ProcMesh_Extensions;
            bool isScript = p->enumNames == Script_Extensions || isBuild;
            if (UI_Button(UID(pid, 1), bt, "...", false))
            {
                // Menu: (none), [New script...], [Open <file>], then the matching files
                fileMenuActions = 0;
                fileMenuNames[fileMenuActions++] = "(none)";
                fileMenuNew = isScript ? fileMenuActions : -1;
                fileMenuNewBuild = isBuild;
                if (isScript) fileMenuNames[fileMenuActions++] = isBuild ? "New build script..." : "New script...";
                fileMenuOpen = base[0] ? fileMenuActions : -1;
                if (base[0]) { snprintf(fileMenuOpenLabel, sizeof(fileMenuOpenLabel), "Open %s", GetFileName(base)); fileMenuNames[fileMenuActions++] = fileMenuOpenLabel; }
                fileMenuCount = Res_ListFiles(p->enumNames, p->enumCount, fileMenuPaths, MAX_FILE_MENU);
                for (int i = 0; i < fileMenuCount; i++) fileMenuNames[fileMenuActions + i] = fileMenuPaths[i];
                fileMenuPid = pid; fileMenuObj = sel;
                UI_OpenMenu(0x6300, (Vector2){ f.x, f.y + f.height }, fileMenuNames, fileMenuActions + fileMenuCount);
                if (fileMenuCount == 0 && !isScript) Log(LOG_WARN_C, "No matching files in %s (drop a model file on the viewport to import one).", Data_Dir());
            }
            if (fileMenuPid == pid && fileMenuObj == sel)
            {
                int r = UI_MenuResult(0x6300);
                if (r == 0) base[0] = 0;
                else if (r >= 0 && r == fileMenuNew) NewScriptFor(base, fileMenuNewBuild);
                else if (r >= 0 && r == fileMenuOpen) OpenDataFile(base);
                else if (r >= fileMenuActions && r < fileMenuActions + fileMenuCount) snprintf(base, OBJ_NAME, "%s", fileMenuPaths[r - fileMenuActions]);
                if (r >= 0) fileMenuPid = -1;
            }
        } break;
        case PT_VEC3:
        {
            float *v = (float *)base;
            Rectangle row = f;
            if (f.width < 190)          // narrow: the three fields span the whole width below the label
            {
                row = (Rectangle){ x + 12, y + h, w - 20, h - 4 };
                h *= 2;
            }
            float fw = (row.width - 8)/3;
            for (int k = 0; k < 3; k++) UI_FloatField(UID(pid, k + 1), (Rectangle){ row.x + k*(fw + 4), row.y, fw, row.height }, &v[k], p->step, p->min, p->max, axisCol[k], NULL);
        } break;
    }
    return h;
}

// Instance roots: the prefab file, how many values differ from it, and Apply / Revert / Unpack.
// Parts: where they come from.
static float DrawPrefabSection(const Object *o, int inst, Rectangle area, float cy)
{
    const Object *root = Scene_Get(inst);
    Rectangle box = { area.x + 4, cy, area.width - 8, o->prefabPart ? 74 : 88 };
    UI_RoundRect(box, UI_RADIUS, Fade(COL_PREFAB, 0.11f));
    UI_RoundRect((Rectangle){ box.x, box.y + 4, 3, box.height - 8 }, 1.5f, COL_PREFAB);
    if (!o->prefabPart)
    {
        int n = Prefab_OverrideCount(inst);
        UI_TextIn(TextFormat("Prefab: %s", root->prefab), (Rectangle){ box.x + 10, cy + 4, box.width - 16, 20 }, 15, COL_PREFAB, 0);
        UI_TextIn(!Prefab_Loaded(root->prefab) ? "The file is missing or unreadable: values saved in the scene are kept."
                  : n ? TextFormat("%d override%s (marked in violet)", n, n == 1 ? "" : "s") : "Matches the prefab",
                  (Rectangle){ box.x + 10, cy + 24, box.width - 16, 18 }, 13, COL_DIM, 0);
        float bw = (box.width - 32)/4;
        Rectangle b0 = { box.x + 10, cy + 50, bw, 28 }, b1 = { b0.x + bw + 4, b0.y, bw, 28 }, b2 = { b1.x + bw + 4, b0.y, bw, 28 }, b3 = { b2.x + bw + 4, b0.y, bw, 28 };
        bool edit = UI_Button(0x6404, b3, "Edit", false) && !playing;
        if (UI_Button(0x6400, b0, "Apply", false) && !playing) ApplyInstance(inst);
        if (UI_Button(0x6401, b1, "Revert", false) && !playing) RevertInstance(inst);
        if (UI_Button(0x6402, b2, "Unpack", false) && !playing) UnpackInstance(inst);
        if (UI_Hover(b0)) UI_TextIn("Save this instance into the prefab file: every instance updates", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b1)) UI_TextIn("Drop the overrides (keeps name and transform)", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b2)) UI_TextIn("Turn the instance into plain nodes, no longer linked", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b3)) UI_TextIn("Open the prefab file in its own tab", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (edit) { char p[OBJ_NAME]; snprintf(p, sizeof(p), "%s", root->prefab); OpenDoc(p, DOC_PREFAB); return cy + box.height + 22; }
        return cy + box.height + 22;
    }
    UI_TextIn(TextFormat("Part of '%s' (%s)", root->name, root->prefab), (Rectangle){ box.x + 10, cy + 4, box.width - 16, 20 }, 15, COL_PREFAB_PART, 0);
    UI_TextIn("Values you change here are saved as overrides.", (Rectangle){ box.x + 10, cy + 24, box.width - 16, 18 }, 13, COL_DIM, 0);
    if (UI_Button(0x6403, (Rectangle){ box.x + 10, cy + 44, box.width - 20, 24 }, "Select Instance", false)) { Select(inst); scrollToSel = true; }
    return cy + box.height + 8;
}

static void DrawInspector(Rectangle r)
{
    Object *o = Scene_Get(sel);
    if (!o)
    {
        UI_TextIn("Select a node in the Scene dock or the viewport.", (Rectangle){ r.x, r.y + 10, r.width, 24 }, 15, COL_DIM, 1);
        return;
    }
    const ClassInfo *ci = Scene_Class(o->cls);
    // header
    float y = r.y + 6;
    NodeIcon(o->id, (Vector2){ r.x + 16, y + 13 }, 8);
    if (o->prefabPart) UI_TextIn(o->name, (Rectangle){ r.x + 34, y, r.width - 40, 26 }, 15, COL_PREFAB_PART, 0);     // names of parts come from the prefab
    else UI_TextField(0x6001, (Rectangle){ r.x + 30, y, r.width - 36, 26 }, o->name, OBJ_NAME, "Name");
    y += 32;
    int inst = Prefab_InstanceRoot(sel);
    // the class and the classes it extends, as chips: [Model] extends [Node3D] [Node]
    float chx = r.x + 10;
    for (int c = o->cls; c >= 0 && chx < r.x + r.width - 40; c = Scene_Class(c)->parent)
    {
        const char *nm = Scene_Class(c)->name;
        float cw = UI_TextWidth(nm, 13) + 16;
        UI_Chip((Rectangle){ chx, y, cw, 18 }, nm, c == o->cls ? COL_ACCENT_D : COL_PANEL2, c == o->cls ? COL_TEXT : COL_DIM);
        chx += cw + 5;
        if (c == o->cls && Scene_Class(c)->parent >= 0) { UI_Text("extends", chx, y + 1, 13, COL_DIM); chx += UI_TextWidth("extends", 13) + 6; }
    }
    y += 26;

    Rectangle area = { r.x, y, r.width, r.y + r.height - y };
    if (UI_Hover(area)) inspScroll -= GetMouseWheelMove()*60;
    UI_PushClip(area);
    float cy = area.y - inspScroll;
    if (inst >= 0) cy = DrawPrefabSection(o, inst, area, cy);
    // sections: the node's own class first, then the classes it extends
    for (int c = o->cls; c >= 0; c = Scene_Class(c)->parent)
    {
        const ClassInfo *sc = Scene_Class(c);
        int nprops = 0;
        for (int i = 0; i < sc->propCount; i++) if (sc->props[i].type != PT_STRING) nprops++;
        bool info = (c == CLS_NODE) || sc->describe;
        if (nprops == 0 && !info) continue;
        Rectangle hdr = { area.x + 6, cy, area.width - 12, 24 };
        bool hh = UI_Hover(hdr);
        UI_RoundRect(hdr, 4, hh ? COL_HOVER : COL_PANEL2);
        bool open = !sectionClosed[c];
        Vector2 ac = { hdr.x + hdr.width - 14, hdr.y + 12 };      // the fold arrow sits on the right
        if (open) DrawTriangle((Vector2){ ac.x - 4, ac.y - 2 }, (Vector2){ ac.x, ac.y + 3 }, (Vector2){ ac.x + 4, ac.y - 2 }, COL_DIM);
        else DrawTriangle((Vector2){ ac.x - 2, ac.y - 4 }, (Vector2){ ac.x - 2, ac.y + 4 }, (Vector2){ ac.x + 3, ac.y }, COL_DIM);
        ClassIcon(c, (Vector2){ hdr.x + 14, hdr.y + 12 }, 6);
        UI_Text(TextToUpper(sc->name), hdr.x + 28, hdr.y + 5, 13, COL_TEXT);
        if (hh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) sectionClosed[c] = !sectionClosed[c];
        cy += 28;
        if (!open) continue;
        for (int i = 0; i < sc->propCount; i++)
        {
            if (sc->props[i].type == PT_STRING) continue;
            cy += PropRow(&sc->props[i], o, area.x, cy, area.width, c*64 + i + 1, Prefab_IsOverridden(sel, -1, &sc->props[i])) + 2;
        }
        if (c == CLS_NODE)
        {
            UI_TextIn(TextFormat("Node ID: %d     Children: %d", sel, childCount[sel]), (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, 13, COL_DIM, 0);
            cy += 24;
            if (Scene_Class(o->cls)->singleton) { UI_TextIn("Required by the game (cannot be deleted)", (Rectangle){ area.x + 12, cy, area.width - 20, 20 }, 13, (Color){ 240, 190, 90, 255 }, 0); cy += 22; }
        }
        if (sc->describe) cy = DrawDescription(sc, o, area, cy);
        cy += 4;
    }
    // One section per component, in the order they were added
    int removeType = -1;
    for (int k = 0; k < o->compCount; k++)
    {
        int type = o->comps[k].type;
        const ComponentInfo *ki = Comp_Info(type);
        if (!ki) continue;
        bool fromPrefab = inst >= 0 && !Prefab_IsOverridden(sel, type, NULL);     // the prefab has it
        bool required = Obj_CompRequired(o, type) || fromPrefab;
        Rectangle hdr = { area.x + 6, cy, area.width - 12, 24 };
        Rectangle xBtn = { hdr.x + hdr.width - 46, hdr.y + 2, 20, 20 };
        bool overX = !required && UI_Hover(xBtn);
        bool hh = UI_Hover(hdr) && !overX;
        UI_RoundRect(hdr, 4, hh ? COL_HOVER : COL_PANEL2);
        UI_RoundRect((Rectangle){ hdr.x, hdr.y + 4, 3, hdr.height - 8 }, 1.5f, COL_ACCENT);
        bool open = !compClosed[type];
        Vector2 ac = { hdr.x + hdr.width - 14, hdr.y + 12 };
        if (open) DrawTriangle((Vector2){ ac.x - 4, ac.y - 2 }, (Vector2){ ac.x, ac.y + 3 }, (Vector2){ ac.x + 4, ac.y - 2 }, COL_DIM);
        else DrawTriangle((Vector2){ ac.x - 2, ac.y - 4 }, (Vector2){ ac.x - 2, ac.y + 4 }, (Vector2){ ac.x + 3, ac.y }, COL_DIM);
        for (int q = 0; q < 4; q++)        // a 2 x 2 block: a component
            DrawRectangle((int)hdr.x + 10 + (q % 2)*5, (int)hdr.y + 7 + (q/2)*5, 4, 4, q == 0 ? COL_ACCENT : COL_DIM);
        UI_Text(ki->name, hdr.x + 28, hdr.y + 4, 15, inst >= 0 && !fromPrefab ? COL_PREFAB : COL_TEXT);
        const char *tag = Obj_CompRequired(o, type) ? "from class" : (fromPrefab ? "from prefab" : "added");
        UI_Text(tag, hdr.x + hdr.width - UI_TextWidth(tag, 13) - (required ? 28 : 50), hdr.y + 5, 13, COL_DIM);
        if (!required)
        {
            Color xc = overX ? (Color){ 240, 100, 100, 255 } : COL_DIM;
            Vector2 xc0 = { xBtn.x + 10, xBtn.y + 10 };
            DrawLineEx((Vector2){ xc0.x - 4, xc0.y - 4 }, (Vector2){ xc0.x + 4, xc0.y + 4 }, 2, xc);
            DrawLineEx((Vector2){ xc0.x - 4, xc0.y + 4 }, (Vector2){ xc0.x + 4, xc0.y - 4 }, 2, xc);
            if (overX && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !playing) removeType = type;
        }
        if (hh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) compClosed[type] = !compClosed[type];
        cy += 28;
        if (!open) continue;
        PropDesc props[MAX_PROPS];          // fixed properties, then per-data ones (a build script's parameters)
        int np = Comp_Props(type, o->comps[k].data, props, MAX_PROPS);
        for (int i = 0; i < np; i++)
        {
            if (props[i].flags & PROP_RUNTIME) continue;        // set by scripts while playing
            cy += PropRow(&props[i], o->comps[k].data, area.x, cy, area.width, (MAX_CLASSES + type)*64 + i + 1,
                          Prefab_IsOverridden(sel, type, &props[i])) + 2;
        }
        if (ki->describe)
        {
            char buf[512] = "";
            ki->describe(o, o->comps[k].data, buf, sizeof(buf));
            for (char *line = buf; line && *line; )
            {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                UI_TextIn(line, (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, 13, COL_DIM, 0);
                cy += 22;
                line = nl ? nl + 1 : NULL;
            }
        }
        cy += 4;
    }
    if (removeType >= 0) RemoveComponent(removeType);
    // Add Component: addable types the object does not have yet
    int avail[MAX_COMPONENT_TYPES], addable = 0;
    for (int t = 0; t < Comp_TypeCount(); t++) if (Comp_Info(t)->addable && !Obj_Comp(o, t)) avail[addable++] = t;
    if (addable > 0 && o->compCount < MAX_COMPONENTS && !playing)
    {
        Rectangle b = { area.x + 12, cy + 4, area.width - 24, 26 };
        if (UI_Button(0x6200, b, "Add Component...", false) || openAddMenu)
        {
            for (int i = 0; i < addable; i++) { addMenuComp[i] = avail[i]; addMenuCompNames[i] = Comp_Info(avail[i])->name; }
            addMenuCompCount = addable;
            addMenuObj = sel;
            UI_OpenMenu(0x6201, (Vector2){ b.x, b.y + b.height }, addMenuCompNames, addable);
        }
        cy += 36;
    }
    openAddMenu = false;
    int added = UI_MenuResult(0x6201);
    if (added >= 0 && added < addMenuCompCount && addMenuObj == sel) AddComponent(addMenuComp[added]);
    // Objects with a variation seed get a shuffle button
    const PropDesc *seedProp = NULL;
    int *seed = (int *)Obj_FindProp(o, "seed", &seedProp);
    if (seed && seedProp->type == PT_INT)
    {
        if (UI_Button(0x6100, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Randomize Variation Seed", false))
            *seed = GetRandomValue((int)seedProp->min, (int)seedProp->max);
        cy += 36;
    }
    // A collider can be fitted around the node's geometry (one undo step, like any property edit)
    if (COLLIDER_DATA(o))
    {
        if (UI_Button(0x6101, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Fit Collider to Geometry", false))
        {
            if (Collision_FitToGeometry(sel)) snprintf(trackLabel, sizeof(trackLabel), "Fit Collider");
            else Log(LOG_WARN_C, "%s has no geometry to fit the collider to", o->name);
        }
        cy += 36;
    }
    (void)ci;
    UI_PopClip();
    float content = cy + inspScroll - area.y;
    inspScroll = Clamp(inspScroll, 0, fmaxf(0, content - area.height + 20));
}

// --- Bottom dock ---
static float logScroll = 0;

static void DrawOutput(Rectangle r)
{
    const float lh = 18;
    float content = logCount*lh + 10;
    if (UI_Hover(r)) { float w = GetMouseWheelMove(); if (w != 0) { logScroll -= w*lh*3; logScrollToEnd = false; } }
    if (logScrollToEnd) logScroll = content - r.height;
    logScroll = Clamp(logScroll, 0, fmaxf(0, content - r.height));
    if (logScroll >= content - r.height - 1) logScrollToEnd = true;
    UI_PushClip(r);
    for (int i = 0; i < logCount; i++)
    {
        float y = r.y + 5 + i*lh - logScroll;
        if (y < r.y - lh || y > r.y + r.height) continue;
        UI_Text(logText[i], r.x + 10, y, 15, logCol[i]);
    }
    UI_PopClip();
}

static void DrawInfo(Rectangle r)
{
    int counts[MAX_CLASSES] = { 0 }, total = 0;
    for (int i = 0; i < Scene_Capacity(); i++) { Object *o = Scene_Get(i); if (o) { counts[o->cls]++; total++; } }
    float x = r.x + 12, y = r.y + 8;
    UI_Text(TextFormat("Nodes: %d    Batched vertices: %d    Chunk rebuilds: %d    FPS: %d", total, Scene_VertexCount(), Scene_ChunkRebuilds(), GetFPS()), x, y, 15, COL_TEXT);
    y += 22;
    char line[256] = "";
    for (int c = 0; c < Scene_ClassCount(); c++) if (counts[c]) strcat(line, TextFormat("%s: %d   ", Scene_Class(c)->name, counts[c]));
    UI_Text(line, x, y, 13, COL_DIM);
    y += 22;
    int models = Res_ModelCount(), failed = 0, tris = 0;
    for (int i = 0; i < models; i++) { const ModelRes *m = Res_ModelAt(i); if (!m->ok) failed++; else tris += m->triangleCount; }
    UI_Text(TextFormat("Model cache: %d file%s (%d triangles)%s    Colliders: %d", models, models == 1 ? "" : "s", tris,
                       failed ? TextFormat(", %d could not be loaded", failed) : "", Collision_ColliderCount()),
            x, y, 13, failed ? (Color){ 240, 190, 90, 255 } : COL_DIM);
    y += 22;
    UI_Text(TextFormat("Camera pivot (%.1f, %.1f, %.1f)  distance %.1f  fly speed %.0f m/s", ec.pivot.x, ec.pivot.y, ec.pivot.z, ec.dist, ec.flySpeed), x, y, 13, COL_DIM);
}

static void DrawShortcuts(Rectangle r)
{
    static const char *lines[] = {
        "Viewport:  RMB hold = freelook (WASD move, Q/E down/up, Shift faster, wheel = speed)   MMB drag = orbit   Shift+MMB = pan   Ctrl+MMB / wheel = zoom",
        "Selection: LMB click = select   F = focus selection   Esc = deselect   Numpad 1 / 3 / 7 = front / right / top view",
        "Gizmo:     Q select   W move   E rotate   R scale   T local/global   Y toggle snap (or hold Ctrl while dragging)   RMB/Esc while dragging = cancel",
        "Editing:   Ctrl+S save   Ctrl+Z undo   Ctrl+Shift+Z / Ctrl+Y redo   Ctrl+D duplicate   Del delete   F2 rename   drag nodes in the Scene dock to re-parent   drop a .glb/.obj file on the viewport to import it",
        "Playing:   F5 play in a new window   F6 play in the viewport   F8 / Esc stop   Tab frees the mouse while playing",
    };
    for (int i = 0; i < 5; i++) UI_Text(lines[i], r.x + 12, r.y + 8 + i*22, 15, i % 2 ? COL_TEXT : COL_TEXT);
}

// ----------------------------------------------------------------------------
// Layout & splitters
// ----------------------------------------------------------------------------
static void Layout(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    if (!docksUserSized)     // proportional defaults until a splitter is dragged
    {
        leftW = Clamp(sw*0.19f, 200, 300);
        rightW = Clamp(sw*0.23f, 250, 360);
        bottomH = Clamp((sh - TOP_H)*0.2f, 110, 180);
    }
    leftW = Clamp(leftW, 160, sw*0.4f);
    rightW = Clamp(rightW, 200, sw*0.45f);
    float maxDocks = fmaxf(sw - 320, 360);      // always leave room for the viewport
    if (leftW + rightW > maxDocks) { float k = maxDocks/(leftW + rightW); leftW *= k; rightW *= k; }
    bottomH = Clamp(bottomH, 60, (sh - TOP_H)*0.6f);
    // the docks are cards with a gutter around them; the splitters are the gutters between them
    leftRect = (Rectangle){ GUTTER, TOP_H + GUTTER, leftW - GUTTER, sh - TOP_H - 2*GUTTER };
    rightRect = (Rectangle){ sw - rightW, TOP_H + GUTTER, rightW - GUTTER, sh - TOP_H - 2*GUTTER };
    float cx = leftW + SPLIT, cw = sw - leftW - rightW - 2*SPLIT;
    bottomRect = (Rectangle){ cx, sh - bottomH, cw, bottomH - GUTTER };
    vpRect = (Rectangle){ cx, TOP_H + GUTTER + DOCBAR_H, cw, sh - TOP_H - GUTTER - DOCBAR_H - bottomH - SPLIT };   // the tab bar above it
    if (vpRect.width < 50) vpRect.width = 50;
    if (vpRect.height < 50) vpRect.height = 50;
}

static void Splitters(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    Rectangle sL = { leftW, TOP_H, SPLIT, sh - TOP_H };
    Rectangle sR = { sw - rightW - SPLIT, TOP_H, SPLIT, sh - TOP_H };
    Rectangle sB = { leftW + SPLIT, sh - bottomH - SPLIT, sw - leftW - rightW - 2*SPLIT, SPLIT };
    Vector2 m = GetMousePosition();
    bool free = !UI_MouseCaptured() && !freelook && !orbiting && gd.mode == GZ_NONE && !UI_InputBlocked();
    int hover = 0;
    if (free && CheckCollisionPointRec(m, sL)) hover = 1;
    else if (free && CheckCollisionPointRec(m, sR)) hover = 2;
    else if (free && CheckCollisionPointRec(m, sB)) hover = 3;
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { splitDrag = hover; docksUserSized = true; }
    if (splitDrag)
    {
        if (splitDrag == 1) leftW = m.x;
        if (splitDrag == 2) rightW = sw - m.x - SPLIT/2;
        if (splitDrag == 3) bottomH = sh - m.y - SPLIT/2;
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) splitDrag = 0;
    }
    int s = splitDrag ? splitDrag : hover;
    SetMouseCursor(s == 1 || s == 2 ? MOUSE_CURSOR_RESIZE_EW : (s == 3 ? MOUSE_CURSOR_RESIZE_NS : MOUSE_CURSOR_DEFAULT));
    // a thin amber line in the middle of the gutter being hovered or dragged
    if (s == 1) DrawRectangle((int)(sL.x + SPLIT/2 - 1), (int)sL.y + 4, 2, (int)sL.height - 8, COL_ACCENT);
    if (s == 2) DrawRectangle((int)(sR.x + SPLIT/2 - 1), (int)sR.y + 4, 2, (int)sR.height - 8, COL_ACCENT);
    if (s == 3) DrawRectangle((int)sB.x + 4, (int)(sB.y + SPLIT/2 - 1), (int)sB.width - 8, 2, COL_ACCENT);
}

// ----------------------------------------------------------------------------
// Viewport drawing
// ----------------------------------------------------------------------------
static void DrawAxisIndicator(void)
{
    Vector2 c = { vpRect.x + vpRect.width - 50, vpRect.y + 50 };
    UI_RoundRect((Rectangle){ c.x - 40, c.y - 40, 80, 80 }, 10, Fade(COL_BG, 0.55f));
    Vector3 f = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
    Vector3 up = Vector3CrossProduct(right, f);
    const char *names[3] = { "X", "Y", "Z" };
    Vector3 axes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    // draw back-to-front
    int order[3] = { 0, 1, 2 };
    for (int i = 0; i < 3; i++) for (int j = i + 1; j < 3; j++)
        if (Vector3DotProduct(axes[order[i]], f) < Vector3DotProduct(axes[order[j]], f)) { int t = order[i]; order[i] = order[j]; order[j] = t; }
    for (int k = 0; k < 3; k++)
    {
        int i = order[k];
        Vector2 d = { Vector3DotProduct(axes[i], right)*24, -Vector3DotProduct(axes[i], up)*24 };
        Vector2 p = Vector2Add(c, d);
        DrawLineEx(c, Vector2Subtract(c, Vector2Scale(d, 0.6f)), 1.5f, Fade(axisCol[i], 0.35f));      // the negative half
        DrawLineEx(c, p, 3, axisCol[i]);
        Vector2 l = Vector2Add(c, Vector2Scale(d, 1.38f));                                             // the letter past the tip
        UI_Text(names[i], l.x - 4, l.y - 8, 15, axisCol[i]);
    }
}

// Paints the four corners of r outside a rounded outline (radius rad) in color c, so a view drawn
// edge to edge looks like the rounded dock cards around it
static void RoundCorners(Rectangle r, float rad, Color c)
{
    Vector2 corner[4] = { { r.x, r.y }, { r.x + r.width, r.y }, { r.x + r.width, r.y + r.height }, { r.x, r.y + r.height } };
    Vector2 center[4] = { { r.x + rad, r.y + rad }, { r.x + r.width - rad, r.y + rad }, { r.x + r.width - rad, r.y + r.height - rad }, { r.x + rad, r.y + r.height - rad } };
    for (int k = 0; k < 4; k++)
    {
        float a0 = PI + k*PI/2;
        for (int i = 0; i < 6; i++)
        {
            float a = a0 + i*(PI/2)/6, b = a0 + (i + 1)*(PI/2)/6;
            Vector2 p = { center[k].x + cosf(a)*rad, center[k].y + sinf(a)*rad }, q = { center[k].x + cosf(b)*rad, center[k].y + sinf(b)*rad };
            DrawTriangle(corner[k], p, q, c);
            DrawTriangle(corner[k], q, p, c);
        }
    }
}

static void DrawViewport(float dt)
{
    if (playing)
    {
        bool inputOk = !UI_InputBlocked() && !quitRequested;
        if (!gm->playCursorLocked() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), vpRect) && inputOk)
        { gm->playSetCursorLocked(true); DisableCursor(); }
        gm->playUpdate(dt, gm->playCursorLocked() && inputOk);
        if (!playLoadWarned && Scene_Generation() != playSnapGeneration)
        {
            playLoadWarned = true;
            Log(LOG_INFO_C, dirty ? "The game loaded a scene file; unsaved edits are not in it. Stopping puts your scene back."
                                  : "The game loaded a scene file. Stopping puts your scene back.");
        }
        gm->playRender(vpRect);
        const char *msg = gm->playCursorLocked() ? "PLAYING  -  Esc / F8 stop  -  Tab frees the mouse" : "PLAYING (paused input)  -  click the viewport to control the game";
        float w = UI_TextWidth(msg, 15) + 20;
        Rectangle b = { vpRect.x + (vpRect.width - w)/2, vpRect.y + vpRect.height - 34, w, 26 };
        DrawRectangleRounded(b, 0.3f, 4, Fade((Color){ 30, 90, 40, 255 }, 0.85f));
        UI_TextIn(msg, b, 15, WHITE, 1);
        DrawRectangleLinesEx(vpRect, 2, (Color){ 90, 200, 110, 255 });
        RoundCorners(vpRect, UI_RADIUS, COL_BG);
        return;
    }

    if (previewFollow && gm->defaultPreviewHour) previewHour = gm->defaultPreviewHour();
    gm->renderEditorView(cam, vpRect, previewHour);
    RoundCorners(vpRect, UI_RADIUS, COL_BG);

    UI_PushClip(vpRect);
    if (sel >= 0 && Scene_Get(sel)) DrawColliders(sel);
    if (sel >= 0 && Scene_Get(sel) && Scene_Class(Scene_Get(sel)->cls)->hasTransform) DrawSelectionBox(sel, COL_ACCENT);
    DrawGizmo();
    DrawAxisIndicator();
    // status chips: the tool (amber), the gizmo space and snapping
    const char *toolName[] = { "Select", "Move", "Rotate", "Scale" };
    const char *chips[3] = { toolName[tool], localSpace ? "Local" : "Global", snapOn ? "Snap on" : "Snap off" };
    float chx = vpRect.x + 10;
    for (int k = 0; k < 3; k++)
    {
        float cw = UI_TextWidth(chips[k], 13) + 20;
        bool lit = k == 0 || (k == 2 && snapOn);
        UI_Chip((Rectangle){ chx, vpRect.y + 10, cw, 22 }, chips[k], lit ? COL_ACCENT : Fade(COL_BG, 0.7f), lit ? COL_ON_ACCENT : COL_TEXT);
        chx += cw + 6;
    }
    if (IsPrefabDoc())      // editing a prefab file: the root's position and rotation are not saved
    {
        const char *pt = TextFormat("Prefab %s  -  Ctrl+S updates every instance", docs[curDoc].rel);
        float cw = UI_TextWidth(pt, 13) + 20;
        UI_Chip((Rectangle){ chx + 6, vpRect.y + 10, cw, 22 }, pt, Fade(COL_PREFAB, 0.85f), COL_ON_ACCENT);
    }
    if (freelook)
        UI_Text(TextFormat("Freelook  -  speed %.0f m/s (wheel to change)", ec.flySpeed), vpRect.x + 16, vpRect.y + vpRect.height - 28, 15, WHITE);
    else
        UI_Text("RMB look/fly  -  MMB orbit  -  Shift+MMB pan  -  Wheel zoom  -  F focus", vpRect.x + 16, vpRect.y + vpRect.height - 28, 13, Fade(WHITE, 0.75f));
    if (gd.mode != GZ_NONE && Scene_Get(sel))
    {
        Object *o = Scene_Get(sel);
        const char *t = gd.mode == GZ_ROTATE ? TextFormat("Rotation: %.1f, %.1f, %.1f", o->rot.x, o->rot.y, o->rot.z)
                      : (gd.mode == GZ_SCALE_AXIS || gd.mode == GZ_SCALE_UNIFORM) ? TextFormat("Scale: %.2f, %.2f, %.2f", o->scale.x, o->scale.y, o->scale.z)
                      : TextFormat("Position: %.2f, %.2f, %.2f", o->pos.x, o->pos.y, o->pos.z);
        Vector2 mp = GetMousePosition();
        DrawRectangle((int)mp.x + 16, (int)mp.y + 16, (int)UI_TextWidth(t, 15) + 12, 22, Fade(BLACK, 0.6f));
        UI_Text(t, mp.x + 22, mp.y + 19, 15, WHITE);
    }
    UI_PopClip();
}

// ----------------------------------------------------------------------------
// Document tabs
// ----------------------------------------------------------------------------
// Requests from the UI run at the end of the frame (DocRequests), once nothing still draws the
// scene that is being swapped out
enum { REQ_NONE, REQ_OPEN, REQ_NEW, REQ_ACTIVATE, REQ_CLOSE, REQ_SAVE_CLOSE, REQ_SAVE_ALL, REQ_SAVE_ALL_QUIT };
static int docReq = REQ_NONE, docReqIndex = -1, docReqKind = DOC_SCENE;
static char docReqRel[OBJ_NAME];
static int closeAsk = -1;                   // the tab whose "unsaved changes" menu is open

static bool OpenDoc(const char *rel, int kind)
{
    if (playing) { Log(LOG_WARN_C, "Stop playing before opening another file."); return false; }
    docReq = REQ_OPEN; docReqKind = kind;
    snprintf(docReqRel, sizeof(docReqRel), "%s", rel);
    return true;
}
static void ActivateDoc(int i) { if (!playing && i != curDoc && i >= 0 && i < docCount) { docReq = REQ_ACTIVATE; docReqIndex = i; } }
static void NewSceneDoc(void) { if (!playing) docReq = REQ_NEW; }
static void SaveAllDocs(void) { docReq = REQ_SAVE_ALL; }
static void RequestCloseNow(int i) { docReq = REQ_CLOSE; docReqIndex = i; }

static void RequestCloseDoc(int i)
{
    if (playing || i < 0 || i >= docCount) return;
    if (docCount == 1) { Log(LOG_INFO_C, "The last tab stays open: open another file first."); return; }
    if (!DocDirty(i)) { docReq = REQ_CLOSE; docReqIndex = i; return; }
    closeAsk = i;
    static const char *items[] = { "Save and Close", "Close Without Saving", "Cancel" };
    UI_OpenMenu(0x9201, GetMousePosition(), items, 3);
}

// Puts the active document away: a copy of its nodes and its editor state
static void StashDoc(EdDoc *d)
{
    TrackCommit();
    d->objCount = Scene_Capacity();
    d->objs = (Object *)calloc(d->objCount ? d->objCount : 1, sizeof(Object));
    for (int i = 0; i < d->objCount; i++) Obj_CopyInto(&d->objs[i], Scene_Slot(i));
    d->undo = (UndoEntry *)malloc(sizeof(UndoEntry)*(undoCount ? undoCount : 1));
    memcpy(d->undo, undoStack, sizeof(UndoEntry)*undoCount);    // the entries move over with their snapshots
    d->undoCount = undoCount; d->undoPos = undoPos;
    undoCount = undoPos = 0;
    d->sel = sel; d->dirty = dirty; d->ec = ec;
    d->previewHour = previewHour; d->previewFollow = previewFollow; d->treeScroll = treeScroll;
    d->prefabGen = Prefab_Generation();
    d->overrides = Prefab_CaptureOverrides();
    memcpy(d->expanded, expanded, sizeof(expanded));
}

static void FreeStash(EdDoc *d)
{
    for (int i = 0; i < d->objCount; i++) Obj_Release(&d->objs[i]);
    free(d->objs); d->objs = NULL; d->objCount = 0;
    if (d->undo) for (int i = 0; i < d->undoCount; i++) FreeUndoItems(d->undo[i].items, d->undo[i].count);
    free(d->undo); d->undo = NULL; d->undoCount = d->undoPos = 0;
    Prefab_FreeOverrides(d->overrides); d->overrides = NULL;
}

// Per-frame UI state that points at nodes of the scene being replaced
static void ResetTreeState(void)
{
    renameId = contextId = treeDragId = treePressId = lastClickId = -1;
    inspScroll = 0;
    UI_ClearFocus();
    UI_ClosePopup();
}

// Makes a put-away document the engine's scene again
static void RestoreDoc(EdDoc *d)
{
    Scene_Clear();
    for (int i = 0; i < d->objCount; i++) { Scene_SetSlot(i, &d->objs[i]); Obj_Release(&d->objs[i]); }
    free(d->objs); d->objs = NULL; d->objCount = 0;
    Scene_SetPath(d->rel);
    ClearUndo();
    memcpy(undoStack, d->undo, sizeof(UndoEntry)*d->undoCount);
    undoCount = d->undoCount; undoPos = d->undoPos;
    free(d->undo); d->undo = NULL; d->undoCount = d->undoPos = 0;
    sel = Scene_Get(d->sel) ? d->sel : -1; dirty = d->dirty; ec = d->ec;
    previewHour = d->previewHour; previewFollow = d->previewFollow; treeScroll = d->treeScroll;
    memcpy(expanded, d->expanded, sizeof(expanded));
    ResetTreeState();
    TrackReset();
    // Prefab files reread while it was away (saved from a prefab tab, Apply...): each instance
    // takes the new prefab, keeping only the values it had changed (captured when put away)
    PrefabOverrides *po = d->overrides;
    d->overrides = NULL;
    if (d->prefabGen == Prefab_Generation()) Prefab_FreeOverrides(po);
    else
    {
        int n = po ? Prefab_RebuildFrom(po) : Prefab_ReloadAll();
        if (n > 0)
        {
            ClearUndo();
            if (!Scene_Get(sel)) sel = -1;
            TrackReset();
            Log(LOG_OK_C, "%s: prefab files changed - updated %d instance%s (undo history cleared).", d->rel, n, n == 1 ? "" : "s");
        }
    }
    // The file itself changed on disk (Apply wrote this prefab, another program...)
    long mod = FileExists(d->path) ? GetFileModTime(d->path) : 0;
    if (d->modTime && mod && mod != d->modTime)
    {
        if (!dirty) { Log(LOG_INFO_C, "%s changed on disk: reloading it.", d->rel); LoadScene(); }
        else Log(LOG_WARN_C, "%s changed on disk, and this tab has unsaved changes: Revert loads the file, Save replaces it.", d->rel);
        d->modTime = mod;
    }
}

// Frames the whole scene (a prefab's nodes) in the viewport
static void FrameScene(void)
{
    int root = Scene_Root();
    if (root < 0) return;
    Scene_Sync();
    BoundingBox b = Scene_SubtreeBounds(root);
    Matrix w = Scene_World(root);
    Vector3 c = Vector3Transform(Vector3Scale(Vector3Add(b.min, b.max), 0.5f), w);
    float r = Vector3Length(Vector3Subtract(b.max, b.min))*0.5f;
    ec.pivot = c;
    ec.dist = Clamp(r*2.6f + 2.0f, 4, 400);
    ec.yaw = 0.6f; ec.pitch = 0.45f;
}

static int FindDoc(const char *rel)
{
    for (int i = 0; i < docCount; i++) if (SameNoCase(docs[i].rel, rel, -1)) return i;
    return -1;
}

static void DoOpen(const char *relIn, int kind)
{
    char rel[OBJ_NAME];
    snprintf(rel, sizeof(rel), "%s", relIn);
    int have = FindDoc(rel);
    if (have >= 0)
    {
        if (have != curDoc) { StashDoc(&docs[curDoc]); curDoc = have; RestoreDoc(&docs[curDoc]); }
        return;
    }
    if (docCount == MAX_DOCS) { Log(LOG_WARN_C, "At most %d tabs can be open: close one first.", MAX_DOCS); return; }
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s", Data_Path(rel));
    bool exists = FileExists(full);
    if (!exists && kind == DOC_PREFAB) { Log(LOG_ERR_C, "%s not found.", full); return; }
    StashDoc(&docs[curDoc]);
    int prev = curDoc;
    EdDoc *d = &docs[docCount];
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    snprintf(d->path, sizeof(d->path), "%s", full);
    snprintf(d->rel, sizeof(d->rel), "%s", rel);
    if (exists && !Scene_Load(full))
    {
        Log(LOG_ERR_C, "%s could not be read (see the log for the reason).", full);
        RestoreDoc(&docs[prev]);
        return;
    }
    curDoc = docCount++;
    if (!exists) EmptyScene();
    d->modTime = exists ? GetFileModTime(full) : 0;
    ResetSceneView();
    ResetTreeState();
    dirty = !exists;
    FrameScene();
    if (kind == DOC_PREFAB)
        Log(LOG_OK_C, "Editing the prefab %s: Ctrl+S saves the file, and every instance in the open scenes updates.", rel);
    else Log(LOG_OK_C, exists ? "Opened %s" : "New scene %s (Ctrl+S saves it).", rel);
}

static void DoNew(void)
{
    char rel[OBJ_NAME] = "";
    for (int k = 1; k < 1000; k++)
    {
        if (k == 1) snprintf(rel, sizeof(rel), "new_scene.scene");
        else snprintf(rel, sizeof(rel), "new_scene_%d.scene", k);
        if (!FileExists(Data_Path(rel)) && FindDoc(rel) < 0) break;
    }
    DoOpen(rel, DOC_SCENE);
}

// Closes tab i (its changes are lost: save first if wanted)
static void DoClose(int i)
{
    if (docCount <= 1 || i < 0 || i >= docCount) return;
    if (i == curDoc)
    {
        TrackCommit();
        ClearUndo();
        int next = i > 0 ? i - 1 : 1;
        curDoc = next;
        RestoreDoc(&docs[next]);
    }
    else FreeStash(&docs[i]);
    Log(LOG_INFO_C, "Closed %s", docs[i].rel);
    memmove(&docs[i], &docs[i + 1], sizeof(EdDoc)*(docCount - i - 1));
    docCount--;
    if (curDoc > i) curDoc--;
}

// Saves every tab with unsaved changes; false if one could not be saved
static bool DoSaveAll(void)
{
    int keep = curDoc;
    bool ok = true;
    for (int i = 0; i < docCount; i++)
    {
        if (!DocDirty(i)) continue;
        if (i != curDoc) { StashDoc(&docs[curDoc]); curDoc = i; RestoreDoc(&docs[i]); }
        WriteDoc();     // new scenes keep their suggested names (one dialog per tab would not fit here)
        if (dirty) ok = false;
    }
    if (curDoc != keep) { StashDoc(&docs[curDoc]); curDoc = keep; RestoreDoc(&docs[keep]); }
    return ok;
}

static void DocRequests(void)
{
    int req = docReq;
    docReq = REQ_NONE;
    if (playing && req != REQ_SAVE_ALL_QUIT) return;
    if (nameAsk != NAME_NONE && req != REQ_NONE)  // a name dialog is up: the tabs stay as they are
    {
        if (req != REQ_SAVE_ALL_QUIT) return;
        CloseNameDialog();
    }
    switch (req)
    {
        case REQ_OPEN: DoOpen(docReqRel, docReqKind); break;
        case REQ_NEW: DoNew(); break;
        case REQ_ACTIVATE:
            if (docReqIndex >= 0 && docReqIndex < docCount && docReqIndex != curDoc)
            { StashDoc(&docs[curDoc]); curDoc = docReqIndex; RestoreDoc(&docs[curDoc]); }
            break;
        case REQ_SAVE_CLOSE:
            if (docReqIndex < 0 || docReqIndex >= docCount) break;
            if (docReqIndex != curDoc) { StashDoc(&docs[curDoc]); curDoc = docReqIndex; RestoreDoc(&docs[curDoc]); }
            SaveScene();    // a new scene asks for its name first: the tab closes once it is saved
            if (nameAsk == NAME_SCENE) nameAskClose = true;
            else if (!dirty) DoClose(curDoc);
            break;
        case REQ_CLOSE: DoClose(docReqIndex); break;
        case REQ_SAVE_ALL: DoSaveAll(); break;
        case REQ_SAVE_ALL_QUIT: if (playing) StopPlaying(); if (DoSaveAll()) quitNow = true; else quitRequested = false; break;
    }
}

static bool AnyDocDirty(void)
{
    for (int i = 0; i < docCount; i++) if (DocDirty(i)) return true;
    return false;
}

// The Open menu: a new scene, then the project's scene and prefab files
#define MAX_OPEN_MENU 64
static char openMenuPaths[MAX_OPEN_MENU][OBJ_NAME];
static const char *openMenuNames[MAX_OPEN_MENU + 2];
static char openMenuLabels[MAX_OPEN_MENU][OBJ_NAME + 16];
static int openMenuKind[MAX_OPEN_MENU], openMenuCount = 0;

static void OpenFileMenu(int menuId, Vector2 pos)
{
    if (playing) return;
    static const char *const sceneExt[1] = { ".scene" };
    int n = 0;
    char files[MAX_OPEN_MENU][OBJ_NAME];
    int ns = Res_ListFiles(sceneExt, 1, files, MAX_OPEN_MENU);
    for (int i = 0; i < ns && n < MAX_OPEN_MENU; i++)
    {
        if (strcmp(GetFileName(files[i]), GetFileName(PLAY_PATH)) == 0) continue;     // written by Play
        memcpy(openMenuPaths[n], files[i], OBJ_NAME); openMenuKind[n++] = DOC_SCENE;
    }
    int np = Res_ListFiles(Prefab_Extensions, 1, files, MAX_OPEN_MENU);
    for (int i = 0; i < np && n < MAX_OPEN_MENU; i++) { memcpy(openMenuPaths[n], files[i], OBJ_NAME); openMenuKind[n++] = DOC_PREFAB; }
    openMenuCount = n;
    openMenuNames[0] = "New Scene (Ctrl+N)";
    openMenuNames[1] = "-";
    for (int i = 0; i < n; i++)
    {
        snprintf(openMenuLabels[i], sizeof(openMenuLabels[i]), "%.*s%s", OBJ_NAME, openMenuPaths[i], FindDoc(openMenuPaths[i]) >= 0 ? "   (open)" : "");
        openMenuNames[i + 2] = openMenuLabels[i];
    }
    UI_OpenMenu(menuId, pos, openMenuNames, n + 2);
}

// The tab bar above the viewport
static void DrawDocTabs(void)
{
    Rectangle bar = { vpRect.x, vpRect.y - DOCBAR_H, vpRect.width, DOCBAR_H };
    Vector2 m = GetMousePosition();
    float plusW = 28;
    float avail = bar.width - plusW - 6;
    float w[MAX_DOCS], total = 0;
    char label[MAX_DOCS][OBJ_NAME + 4];
    for (int i = 0; i < docCount; i++)
    {
        snprintf(label[i], sizeof(label[i]), "%s%s", GetFileName(docs[i].rel), DocDirty(i) ? " *" : "");
        w[i] = UI_TextWidth(label[i], 14) + 44 + (docCount > 1 ? 22 : 0);
        total += w[i] + 3;
    }
    float k = total > avail ? avail/total : 1;      // too many: every tab gets narrower
    float x = bar.x;
    int hoverTab = -1;
    UI_PushClip(bar);           // the tabs' rounded bottoms are cut off at the viewport's top edge
    for (int i = 0; i < docCount; i++)
    {
        float tw = fmaxf(w[i]*k, 60);
        Rectangle t = { x, bar.y + 2, tw, DOCBAR_H - 2 };
        bool act = i == curDoc, h = UI_Hover(t);
        if (h) hoverTab = i;
        Color bg = act ? COL_PANEL : (h ? COL_HOVER : COL_PANEL2);
        UI_RoundRect((Rectangle){ t.x, t.y, t.width, t.height + 6 }, UI_RADIUS, bg);
        if (act) UI_RoundRect((Rectangle){ t.x + 6, t.y, t.width - 12, 3 }, 1.5f, docs[i].kind == DOC_PREFAB ? COL_PREFAB : COL_ACCENT);
        // a small mark: a violet box for prefabs, an amber diamond for scenes
        Vector2 ic = { t.x + 13, t.y + t.height/2 + 1 };
        if (docs[i].kind == DOC_PREFAB) DrawRectangleRec((Rectangle){ ic.x - 4, ic.y - 4, 8, 8 }, act ? COL_PREFAB : Fade(COL_PREFAB, 0.6f));
        else DrawPoly(ic, 4, 5, 0, act ? COL_ACCENT : Fade(COL_ACCENT, 0.6f));
        bool closable = docCount > 1;
        Rectangle xr = { t.x + t.width - 20, t.y + (t.height - 16)/2, 16, 16 };
        Rectangle lr = { t.x + 24, t.y, t.width - 24 - (closable ? 22 : 6), t.height };
        UI_TextIn(label[i], lr, 14, act ? COL_TEXT : COL_DIM, 0);
        if (closable && (act || h))
        {
            bool xh = UI_Hover(xr);
            if (xh) UI_RoundRect(xr, 3, COL_PRESS);
            Color xc = xh ? COL_TEXT : COL_DIM;
            DrawLineEx((Vector2){ xr.x + 4.5f, xr.y + 4.5f }, (Vector2){ xr.x + 11.5f, xr.y + 11.5f }, 1.5f, xc);
            DrawLineEx((Vector2){ xr.x + 11.5f, xr.y + 4.5f }, (Vector2){ xr.x + 4.5f, xr.y + 11.5f }, 1.5f, xc);
            if (xh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) RequestCloseDoc(i);
            else if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) ActivateDoc(i);
        }
        else if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) ActivateDoc(i);
        if (h && closable && IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) RequestCloseDoc(i);
        x += tw + 3;
    }
    Rectangle pr = { x + 2, bar.y + 4, plusW - 4, DOCBAR_H - 8 };
    bool ph = UI_Hover(pr);
    if (ph) UI_RoundRect(pr, 4, COL_HOVER);
    Vector2 pc = { pr.x + pr.width/2, pr.y + pr.height/2 };
    DrawRectangle((int)pc.x - 5, (int)pc.y - 1, 10, 2, ph ? COL_TEXT : COL_DIM);
    DrawRectangle((int)pc.x - 1, (int)pc.y - 5, 2, 10, ph ? COL_TEXT : COL_DIM);
    UI_PopClip();
    if (ph && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) OpenFileMenu(0x9200, (Vector2){ pr.x, bar.y + DOCBAR_H });
    if (hoverTab >= 0 && !UI_PopupOpen())     // the full path as a tooltip
        Tooltip(TextFormat("%s%s", docs[hoverTab].kind == DOC_PREFAB ? "Prefab: " : "", docs[hoverTab].rel), (Vector2){ m.x + 12, m.y + 18 });

    int r = UI_MenuResult(0x9200);
    if (r == 0) NewSceneDoc();
    else if (r >= 2 && r - 2 < openMenuCount) OpenDoc(openMenuPaths[r - 2], openMenuKind[r - 2]);
    int c = UI_MenuResult(0x9201);
    if (c >= 0 && closeAsk >= 0 && closeAsk < docCount)
    {
        if (c == 0) { docReq = REQ_SAVE_CLOSE; docReqIndex = closeAsk; }
        else if (c == 1) { docReq = REQ_CLOSE; docReqIndex = closeAsk; }
        closeAsk = -1;
    }
}

// ----------------------------------------------------------------------------
// --shot mode: the first node with this name
static int ShotFind(const char *name)
{
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i;
    return -1;
}

int main(int argc, char **argv)
{
    bool projectOk = Project_LoadFromArgs(argc, argv);   // also makes the executable's folder current
    gm = GameModule_Get();
    {   // the first tab: the game's scene
        const char *rel = gm->sceneFile ? gm->sceneFile : Project_Get()->mainScene;
        docs[0].kind = DOC_SCENE;
        snprintf(docs[0].rel, sizeof(docs[0].rel), "%s", rel);
        snprintf(docs[0].path, sizeof(docs[0].path), "%s", Data_Path(rel));
    }
    snprintf(playPath, sizeof(playPath), "%s", Data_Path("editor_play.scene"));
    // HIGHDPI: all layout is in DPI-independent units, so the UI keeps its size at 150%/200% scaling
    SetConfigFlags(Window_MsaaFlag() | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
    InitWindow(1600, 940, TextFormat("%s Editor", GameName()));
    Window_FitToMonitor();
    SetExitKey(KEY_NULL);
    SetTargetFPS(144);
    Audio_Init();

    BeginDrawing();
    ClearBackground(COL_BG);
    DrawText("Loading editor...", 40, 40, 30, RAYWHITE);
    EndDrawing();

    UI_Init();
    Render_Init();
    gm->init();
    LoadScene();
    Scene_Sync();
    BuildChildren();
    Script_SetLogFunc(ScriptLog);
    Log(LOG_INFO_C, "Welcome to the %s Editor. See the Shortcuts tab for the controls.", GameName());
    if (!projectOk) Log(LOG_WARN_C, "Project folder %s not found: start the editor with --project <folder>.", Data_Dir());
    else Log(LOG_INFO_C, "Project: %s (%s)", Project_Get()->name, Data_Dir());

    // Start the camera looking at the game's focus object (the car), else the scene root
    int cid = -1;
    if (gm->focusClass)     // a class name, else a component name
    {
        int fc = Scene_ClassByName(gm->focusClass);
        cid = fc >= 0 ? Scene_FindClass(fc) : Scene_FindComp(Comp_ByName(gm->focusClass));
    }
    if (cid < 0) cid = Scene_Root();
    if (cid >= 0) { ec.pivot = Scene_WorldPos(cid); ec.yaw = Scene_Get(cid)->rot.y*DEG2RAD + 2.4f; ec.pitch = 0.35f; ec.dist = 18; }

    bool shotMode = false;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--shot") == 0) shotMode = true;
    if (shotMode) MakeDirectory(Data_Path("screenshots"));
    int frame = 0;
    MaximizeWindow();

    while (!quitNow)
    {
        if (WindowShouldClose())
        {
            bool anyDirty = AnyDocDirty();
            if (anyDirty && !quitRequested)
            {
                quitRequested = true;
                static const char *items[] = { "Save All and Quit", "Quit Without Saving", "Cancel" };
                UI_OpenMenu(0x9100, (Vector2){ GetScreenWidth()/2.0f - 90, GetScreenHeight()/2.0f - 20 }, items, 3);
            }
            else if (!anyDirty) quitNow = true;
        }
        float dt = fminf(GetFrameTime(), 1.0f/20.0f);

        UI_BeginFrame();
        Layout();
        BuildChildren();
        Shortcuts();
        UpdateCamera3D();
        if (!playing) ViewportInput(dt);
        UpdateCamera3D();
        ImportDroppedFiles();
        { int n = Res_PollChanges(); if (n) Log(LOG_OK_C, "Reloaded %d changed model file%s.", n, n == 1 ? "" : "s"); }
        PollPrefabs();
        // While playing, the play session syncs after its scripts run. A second sync here would see
        // nothing move, and the engine treats a node as moving only when it moves in two syncs in a
        // row: moving nodes would then stay in their static chunks, rebuilt every frame.
        if (!playing) Scene_Sync();

        BeginDrawing();
        ClearBackground(COL_BG);
        DrawViewport(dt);
        DrawDocTabs();
        DrawRibbon();

        static const char *leftTabs[] = { "Scene", "Classes" };
        Rectangle lc = DockTabs(1, leftRect, leftTabs, 2, &leftTab);
        UI_PushClip(lc);
        if (leftTab == 0) DrawSceneTree(lc); else DrawClasses(lc);
        UI_PopClip();

        static const char *rightTabs[] = { "Inspector" };
        Rectangle rc = DockTabs(2, rightRect, rightTabs, 1, &rightTab);
        UI_PushClip(rc);
        DrawInspector(rc);
        UI_PopClip();

        static const char *bottomTabs[] = { "Output", "Scene Info", "Shortcuts" };
        Rectangle bc = DockTabs(3, bottomRect, bottomTabs, 3, &bottomTab);
        UI_PushClip(bc);
        if (bottomTab == 0) DrawOutput(bc); else if (bottomTab == 1) DrawInfo(bc); else DrawShortcuts(bc);
        UI_PopClip();

        Splitters();
        DrawTooltip();

        if (quitRequested)
        {
            DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Fade(BLACK, 0.45f));
            int unsaved = 0;
            for (int i = 0; i < docCount; i++) if (DocDirty(i)) unsaved++;
            UI_Text(unsaved > 1 ? TextFormat("%d tabs have unsaved changes.", unsaved) : "You have unsaved changes.", GetScreenWidth()/2.0f - 90, GetScreenHeight()/2.0f - 50, 18, WHITE);
            int r = UI_MenuResult(0x9100);
            if (r == 0) docReq = REQ_SAVE_ALL_QUIT;
            else if (r == 1) quitNow = true;
            else if (r == 2 || !UI_PopupOpen()) quitRequested = false;
        }
        DrawNameDialog();
        UI_EndFrame();
        EndDrawing();
        DocRequests();

        if (sel >= 0 && !Scene_Get(sel)) { sel = -1; TrackReset(); }
        if (!playing && !UI_MouseCaptured() && !UI_IsTyping() && gd.mode == GZ_NONE && !UI_PopupOpen()) TrackCommit();
        { static int prevSel = -1; if (sel != prevSel) { scrollToSel = true; prevSel = sel; } }

        if (shotMode)
        {
            frame++;
            if (frame == 30) { int t = ShotFind("House1"); Select(t >= 0 ? t : cid); FocusSelection(); tool = TOOL_MOVE; }
            if (frame == 90) TakeScreenshot(Data_Path("screenshots/editor_shot1.png"));
            if (frame == 91) { int c = ShotFind("Car"); Select(c >= 0 ? c : cid); FocusSelection(); tool = TOOL_ROTATE; leftTab = 1; bottomTab = 2; previewHour = 20.5f; previewFollow = false; }
            if (frame == 150) TakeScreenshot(Data_Path("screenshots/editor_shot2.png"));
            if (frame == 151) { PlayInViewport(); }
            if (frame == 220) TakeScreenshot(Data_Path("screenshots/editor_shot3.png"));
            if (frame == 221)       // components: a House with an added Lamp, and the Add Component menu open
            {
                StopPlaying();
                int h = ShotFind("House1");
                Select(h >= 0 ? h : cid); FocusSelection(); tool = TOOL_SELECT;
                leftTab = 0; bottomTab = 0; previewHour = 21.0f;
                sectionClosed[CLS_NODE3D] = true;
                int lamp = Comp_ByName("Light");
                if (lamp >= 0) AddComponent(lamp);
                inspScroll = 1e6f;
            }
            if (frame == 230) openAddMenu = true;
            if (frame == 290) TakeScreenshot(Data_Path("screenshots/editor_shot4.png"));
            if (frame == 291)       // models: the imported windmill selected, the model cache in Scene Info
            {
                UI_ClosePopup();
                DoUndo();
                int w = ShotFind("Windmill");
                if (w >= 0) { Select(w); FocusSelection(); ec.yaw = Scene_Get(w)->rot.y*DEG2RAD + 0.5f; ec.dist *= 1.2f; ec.pitch = 0.18f; }
                tool = TOOL_MOVE; bottomTab = 1; previewHour = 16.5f; inspScroll = 0;
                sectionClosed[CLS_NODE3D] = false;
            }
            if (frame == 350) TakeScreenshot(Data_Path("screenshots/editor_shot5.png"));
            if (frame == 351)       // scripting: the windmill's Sails with their Script component, then play and stop
            {
                int s = ShotFind("Sails");
                if (s >= 0) { Select(s); inspScroll = 1e6f; }
                bottomTab = 0;
            }
            if (frame == 352) PlayInViewport();
            if (frame == 420) TakeScreenshot(Data_Path("screenshots/editor_shot6.png"));
            if (frame == 421) StopPlaying();
            if (frame == 425)
            {
                const Object *s = Scene_Get(sel);
                TraceLog(LOG_WARNING, "SHOT: after play, %s rotation z = %.2f, undo steps %d", s ? s->name : "?", s ? s->rot.z : 0, undoCount);
            }
            if (frame == 426)       // prefabs: an instance with overrides (the top crate), its Prefab section
            {
                int c = ShotFind("Crate3");
                if (c >= 0) { Select(c); FocusSelection(); ec.dist = 7; ec.pitch = 0.3f; }
                tool = TOOL_SELECT; inspScroll = 0; previewHour = 15.0f;
                sectionClosed[CLS_NODE3D] = sectionClosed[CLS_NODE] = compClosed[COMP_MODEL] = true;   // the Collider override in view
                { int pc = Comp_ByName("Prop"); if (pc >= 0) compClosed[pc] = true; }
            }
            if (frame == 486) TakeScreenshot(Data_Path("screenshots/editor_shot7.png"));
            if (frame == 487)       // the Add Node menu's prefab list
            {
                sectionClosed[CLS_NODE3D] = sectionClosed[CLS_NODE] = compClosed[COMP_MODEL] = false;
                { int pc = Comp_ByName("Prop"); if (pc >= 0) compClosed[pc] = false; }
                OpenPrefabMenu(0x3010, (Vector2){ leftRect.x + 30, leftRect.y + 60 });
            }
            if (frame == 520) TakeScreenshot(Data_Path("screenshots/editor_shot8.png"));
            if (frame == 521)
            {
                UI_ClosePopup();
                TraceLog(LOG_WARNING, "SHOT: Crate3 overrides %d", Prefab_OverrideCount(ShotFind("Crate3")));
                TraceLog(LOG_WARNING, "SHOT: ribbon widths %.0f %.0f %.0f, screen %d", rbLevelW[0], rbLevelW[1], rbLevelW[2], GetScreenWidth());
            }
            // narrow windows: the ribbon folds the Create group, then goes icon-only, then scrolls
            static int shotW0 = 0, shotH0 = 0;
            if (frame == 522) { shotW0 = GetScreenWidth(); shotH0 = GetScreenHeight(); }
            if (frame == 522 || frame == 562 || frame == 602)
            {
                Vector2 dpi = GetWindowScaleDPI();
                int w = frame == 522 ? 1250 : (frame == 562 ? 1000 : 860);
                SetWindowSize((int)(w*dpi.x), (int)(GetScreenHeight()*dpi.y));
            }
            if (frame == 620) rbScroll = 50;    // part-way, so both scroll arrows show
            if (frame == 530) OpenAddNodeMenu(0x9003, (Vector2){ 300, TOP_H }, false);
            if (frame == 560 || frame == 600 || frame == 640)
            {
                TraceLog(LOG_WARNING, "SHOT: width %d ribbon step %d scroll max %.0f", GetScreenWidth(), rbLevel, rbLevelW[2] - GetScreenWidth());
                TakeScreenshot(frame == 560 ? Data_Path("screenshots/editor_shot9.png") : (frame == 600 ? Data_Path("screenshots/editor_shot10.png") : Data_Path("screenshots/editor_shot11.png")));
                UI_ClosePopup();
            }
            if (frame == 641)       // full width again: a Shape part of a house selected (the Shape inspector)
            {
                Vector2 dpi = GetWindowScaleDPI();
                SetWindowSize((int)(shotW0*dpi.x), (int)(shotH0*dpi.y));
                rbScroll = 0;
            }
            if (frame == 650)
            {
                int h = ShotFind("House1"), w = ShotFind("Window1");
                if (h >= 0) { Select(h); FocusSelection(); }
                if (w >= 0) Select(w);
                tool = TOOL_SELECT; inspScroll = 0; previewHour = 19.5f; leftTab = 0; bottomTab = 0;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 710) TakeScreenshot(Data_Path("screenshots/editor_shot12.png"));
            if (frame == 711)       // a street lamp's Light part at night (the Light inspector)
            {
                int l = ShotFind("Light");
                if (l >= 0) { Select(Scene_Get(l)->parent); FocusSelection(); Select(l); ec.pitch = 0.25f; }
                previewHour = 22.0f;
            }
            if (frame == 770) TakeScreenshot(Data_Path("screenshots/editor_shot13.png"));
            if (frame == 771)       // a flower patch: a ProceduralMesh node and its script parameters
            {
                int f = -1;             // the lowest patch: near the road, not in the snow
                for (int k = 1; k <= 80; k++)
                {
                    int c = ShotFind(TextFormat("Flowers%d", k));
                    if (c >= 0 && (f < 0 || Scene_WorldPos(c).y < Scene_WorldPos(f).y)) f = c;
                }
                if (f >= 0) { Select(f); FocusSelection(); ec.dist = 7; ec.pitch = 0.5f; }
                previewHour = 14.0f; inspScroll = 0;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 830) TakeScreenshot(Data_Path("screenshots/editor_shot14.png"));
            if (frame == 831)       // collision: a house with its collider's wireframe and the Collider section
            {
                int h = ShotFind("House1");
                if (h >= 0) { Select(h); FocusSelection(); ec.dist = 17; ec.pitch = 0.3f; ec.yaw += 0.6f; }
                tool = TOOL_SELECT; previewHour = 11.0f; inspScroll = 1e6f;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 890) TakeScreenshot(Data_Path("screenshots/editor_shot15.png"));
            if (frame == 891)       // tabs: the crate prefab open as a scene of its own
            {
                int c = ShotFind("Crate1");
                if (c >= 0) Select(c);
                inspScroll = 0; sectionClosed[CLS_NODE3D] = false;
                OpenDoc("prefabs/crate.prefab", DOC_PREFAB);
            }
            if (frame == 893) { TraceLog(LOG_WARNING, "SHOT: tabs %d, active %s, root %s", docCount, docs[curDoc].rel, Scene_Get(Scene_Root()) ? Scene_Get(Scene_Root())->name : "?"); Select(Scene_Root()); }
            if (frame == 950) TakeScreenshot(Data_Path("screenshots/editor_shot16.png"));
            // a change saved in the prefab tab reaches the scene's instances (the file is put back after)
            static char *shotCrate = NULL;
            if (frame == 951)
            {
                shotCrate = LoadFileText(Data_Path("prefabs/crate.prefab"));
                ModelData *md = MODEL_DATA(Scene_Get(Scene_Root()));
                if (md) md->tint = (Color){ 255, 40, 40, 255 };
                SaveScene();
            }
            if (frame == 1150) ActivateDoc(0);  // after the prefab tab's change poll (once a second) has run
            if (frame == 1152)
            {
                const Object *c1 = Scene_Get(ShotFind("Crate1"));
                Color t = c1 && MODEL_DATA(c1) ? MODEL_DATA(c1)->tint : (Color){ 0 };
                TraceLog(LOG_WARNING, "SHOT: back in %s, selected %s, Crate1 tint %d %d %d", docs[curDoc].rel, Scene_Get(sel) ? Scene_Get(sel)->name : "-", t.r, t.g, t.b);
                RequestCloseDoc(1);
                if (shotCrate) { SaveFileText(Data_Path("prefabs/crate.prefab"), shotCrate); UnloadFileText(shotCrate); shotCrate = NULL; }
                Prefab_ReloadAll();
            }
            if (frame == 1154) TraceLog(LOG_WARNING, "SHOT: tabs after close %d", docCount);
            if (frame == 1155) break;
        }
    }

    if (playing) StopPlaying();
    gm->shutdown();
    Audio_Shutdown();
    Render_Shutdown();
    UI_Shutdown();
    CloseWindow();
    return 0;
}
