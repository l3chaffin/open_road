// Editor: scene tree helpers and operations on nodes (load, create, delete, duplicate, reparent)
#include "editor.h"

// ----------------------------------------------------------------------------
// Scene tree helpers
// ----------------------------------------------------------------------------
int sortedIds[MAX_OBJECTS], childStart[MAX_OBJECTS], childCount[MAX_OBJECTS];
int rootList[64], rootCount;

static int CmpParentOrder(const void *a, const void *b)
{
    Object *x = Scene_Slot(*(const int *)a), *y = Scene_Slot(*(const int *)b);
    if (x->parent != y->parent) return x->parent - y->parent;
    return (x->order > y->order) - (x->order < y->order);
}

void BuildChildren(void)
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

void CollectSubtree(int id, int *out, int *n, int max)
{
    if (*n >= max) return;
    out[(*n)++] = id;
    for (int k = 0; k < childCount[id]; k++) CollectSubtree(CHILD(id, k), out, n, max);
}

// ----------------------------------------------------------------------------
// Operations
// ----------------------------------------------------------------------------
// Writes the active document to its file: a scene file, or a prefab file (its root and subtree;
// instances in the open scenes update from it). SaveScene first asks a new scene for its name.
void WriteDoc(void)
{
    Timeline_StopPreview();     // save the scene as it is, not as the preview shows it
    TrackCommit();
    EdDoc *d = &docs[curDoc];
    if (d->kind == DOC_UI) { UiDoc_Save(d); return; }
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
void ResetSceneView(void)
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
void EmptyScene(void)
{
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    if (root >= 0) snprintf(Scene_Get(root)->name, OBJ_NAME, "World");
    Scene_SetPath(docs[curDoc].rel);
}

// The game's own scene (the default world is generated for it when its file is missing)
bool IsMainScene(const EdDoc *d)
{
    return d->kind == DOC_SCENE && strcmp(d->rel, gm->sceneFile ? gm->sceneFile : Project_Get()->mainScene) == 0;
}

// Reads the active document's file again
void LoadScene(void)
{
    if (docs[curDoc].kind == DOC_UI) { UiDoc_Revert(&docs[curDoc]); return; }
    EdDoc *d = &docs[curDoc];
    bool exists = FileExists(SCENE_PATH);
    if (exists && Scene_Load(SCENE_PATH))
        Log(LOG_OK_C, "Loaded %s", SCENE_PATH);
    else if (!exists && IsMainScene(d))     // a main scene that exists but cannot be read (say a newer format) is not replaced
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
int ParentFor(int parent)
{
    if (!Scene_Get(parent)) parent = Scene_Root();
    if (Scene_Get(parent) && Scene_Get(parent)->prefabPart) parent = Prefab_InstanceRoot(parent);
    if (Scene_Get(parent) && !Scene_Class(Scene_Get(parent)->cls)->hasTransform && Scene_Get(parent)->parent >= 0) parent = Scene_Get(parent)->parent;
    return Scene_Get(parent) ? parent : Scene_Root();
}

// Puts a new node on the ground under viewport point `at`
void PlaceAt(int id, int parent, Vector2 at)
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
int CreateObjectAt(int cls, int parent, Vector2 at, const char *model)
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
        const ModelRes *r = Res_Model(model);
        if (r->skin && r->skin->clipCount > 0 && Obj_AddComp(o, COMP_ANIMATOR))     // an animated model: ready to play
            Log(LOG_INFO_C, "%s has %d animation%s: added an Animator.", model, r->skin->clipCount, r->skin->clipCount == 1 ? "" : "s");
    }
    PlaceAt(id, parent, at);
    Scene_UniqueName(id);
    USnapNew(id);
    sel = id;
    UCommit(TextFormat("Create %s", o->name));
    TrackReset();
    expanded[parent] = true;
    Log(LOG_INFO_C, "Created %s (%s)", o->name, Scene_Class(cls)->name);
    return id;
}

int CreateObject(int cls, int parent)
{
    return CreateObjectAt(cls, parent, (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f }, NULL);
}

// Case-insensitive compare of the first n characters (n < 0: whole strings)
bool SameNoCase(const char *a, const char *b, int n)
{
    for (int i = 0; n < 0 || i < n; i++)
    {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
        if (!a[i]) return true;
    }
    return true;
}


static bool CanDelete(int id)
{
    Object *o = Scene_Get(id);
    if (!o) return false;
    if (o->parent < 0) { Log(LOG_WARN_C, "The scene root cannot be deleted."); return false; }
    if (o->prefabPart) { PartWarning(id, "deleted"); return false; }
    static int sub[MAX_OBJECTS]; int n = 0;
    CollectSubtree(id, sub, &n, MAX_OBJECTS);
    for (int i = 0; i < n; i++)
        if (Scene_Class(Scene_Get(sub[i])->cls)->singleton)
        {
            Log(LOG_WARN_C, "'%s' (%s) is required by the game and cannot be deleted.", Scene_Get(sub[i])->name, Scene_Class(Scene_Get(sub[i])->cls)->name);
            return false;
        }
    return true;
}

void DeleteSelected(void)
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

void DuplicateSelected(void)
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
        USnapNew(id);
    }
    sel = first;
    UCommit(TextFormat("Duplicate %s", src->name));
    TrackReset();
    Log(LOG_INFO_C, "Duplicated %s", src->name);
}

void Reparent(int id, int target, int mode)   // mode: 0 into, -1 before, 1 after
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
        static int sib[MAX_OBJECTS]; int n = Scene_Children(newParent, sib, MAX_OBJECTS);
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
        static int sib[MAX_OBJECTS]; int n = Scene_Children(newParent, sib, MAX_OBJECTS);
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
