// Editor: undo / redo, tracking of property edits, the selection
#include "editor.h"

// ----------------------------------------------------------------------------
// Undo / redo (object snapshots; each snapshot owns a copy of its component data)
// ----------------------------------------------------------------------------

void FreeUndoItems(UndoItem *items, int n)
{
    for (int i = 0; i < n; i++) { Obj_Release(&items[i].s0); Obj_Release(&items[i].s1); }
    free(items);
}
UndoEntry undoStack[UNDO_MAX];
int undoCount = 0, undoPos = 0;

// The operation being recorded (UBegin .. UCommit): one item per node it changes
static UndoItem *pend = NULL;
static int pendN = 0, pendCap = 0;
static int pendSelBefore = -1;

// The item recording id in the current operation, NULL if it is not recorded yet
static UndoItem *PendFind(int id)
{
    for (int i = 0; i < pendN; i++) if (pend[i].id == id) return &pend[i];
    return NULL;
}

// A new, empty item for id at the end of the current operation (NULL if out of memory)
static UndoItem *PendAdd(int id)
{
    if (pendN == pendCap)
    {
        int cap = pendCap ? pendCap*2 : 64;
        UndoItem *grown = (UndoItem *)realloc(pend, sizeof(UndoItem)*cap);
        if (!grown) return NULL;
        pend = grown;
        pendCap = cap;
    }
    UndoItem *it = &pend[pendN++];
    memset(it, 0, sizeof(*it));
    it->id = id;
    return it;
}

void UBegin(void) { pendN = 0; pendSelBefore = sel; }

void USnap(int id)          // record the state of id before the operation
{
    if (PendFind(id)) return;
    UndoItem *it = PendAdd(id);
    if (!it) return;
    Object *o = Scene_Get(id);
    it->had0 = o != NULL;
    if (o) Obj_CopyInto(&it->s0, o);
}

void USnapNew(int id)       // record id as made by the operation: undo removes it again
{
    if (PendFind(id)) return;           // recorded before it was made: had0 is already false
    PendAdd(id);                        // had0 stays false
}
void UCommit(const char *label)
{
    if (pendN == 0) return;
    UndoEntry e = { 0 };
    snprintf(e.label, sizeof(e.label), "%s", label);
    e.items = (UndoItem *)malloc(sizeof(UndoItem)*pendN);
    if (!e.items)                       // out of memory: the change stays, but cannot be undone
    {
        for (int i = 0; i < pendN; i++) Obj_Release(&pend[i].s0);
        pendN = 0;
        dirty = true;
        Log(LOG_ERR_C, "Out of memory: \"%s\" cannot be undone.", label);
        return;
    }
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
void URefreshLast(int id)
{
    if (undoPos == 0 || undoPos != undoCount) return;
    UndoEntry *e = &undoStack[undoPos - 1];
    Object *o = Scene_Get(id);
    for (int i = 0; i < e->count; i++)
        if (e->items[i].id == id && o) { Obj_CopyInto(&e->items[i].s1, o); e->items[i].had1 = true; }
}

void UCancel(void)          // drop the snapshots of an operation that did not happen
{
    for (int i = 0; i < pendN; i++) Obj_Release(&pend[i].s0);
    pendN = 0;
}

// Track edits made to the selected object (inspector / gizmo) and commit them when idle
static int trackId = -1;
static Object trackSnap;
char trackLabel[64] = "Edit Property";

void TrackReset(void)
{
    trackId = sel;
    Object *o = Scene_Get(sel);
    if (o) Obj_CopyInto(&trackSnap, o);
    snprintf(trackLabel, sizeof(trackLabel), "Edit Property");
}

void TrackCommit(void)
{
    if (playing) return;        // changes made while playing are undone when play stops, not recorded
    Object *o = Scene_Get(trackId);
    if (!o || Obj_Equal(o, &trackSnap)) return;
    if (strcmp(o->name, trackSnap.name) != 0) { Scene_UniqueName(trackId); snprintf(trackLabel, sizeof(trackLabel), "Rename"); }
    UBegin();
    UndoItem *it = PendAdd(trackId);
    if (!it) return;
    it->had0 = true;
    Obj_CopyInto(&it->s0, &trackSnap);
    char label[OBJ_NAME + 128]; snprintf(label, sizeof(label), "%s: %s", trackLabel, o->name);
    UCommit(label);
    Obj_CopyInto(&trackSnap, o);
    snprintf(trackLabel, sizeof(trackLabel), "Edit Property");
}

void Select(int id)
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

void DoUndo(void)
{
    TrackCommit();
    if (undoPos == 0) { Log(LOG_WARN_C, "Nothing to undo."); return; }
    UndoEntry *e = &undoStack[--undoPos];
    ApplyUndo(e, true);
    Log(LOG_INFO_C, "Undo: %s", e->label);
}

void DoRedo(void)
{
    TrackCommit();
    if (undoPos >= undoCount) { Log(LOG_WARN_C, "Nothing to redo."); return; }
    UndoEntry *e = &undoStack[undoPos++];
    ApplyUndo(e, false);
    Log(LOG_INFO_C, "Redo: %s", e->label);
}

void ClearUndo(void)
{
    for (int i = 0; i < undoCount; i++) FreeUndoItems(undoStack[i].items, undoStack[i].count);
    undoCount = undoPos = 0;
}

