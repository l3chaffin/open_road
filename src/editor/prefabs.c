// Editor: prefab instances (make, apply, revert, unpack; reload changed prefab files)
#include "editor.h"

// ----------------------------------------------------------------------------
// Prefabs
// ----------------------------------------------------------------------------
void PartWarning(int id, const char *what)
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
int InstantiateAt(const char *path, int parent, Vector2 at)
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
void MakePrefab(int id, const char *rel)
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


// "Save as Prefab...": asks for the name, then writes prefabs/<name>.prefab (MakePrefab)
void SaveAsPrefab(int id)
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

void RevertInstance(int id)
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

void UnpackInstance(int id)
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
void ApplyInstance(int id)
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
void PollPrefabs(void)
{
    if (playing) return;
    int n = Prefab_PollChanges();
    if (n <= 0) return;
    ClearUndo();
    if (!Scene_Get(sel)) sel = -1;
    TrackReset();
    Log(LOG_OK_C, "A prefab file changed: updated %d instance%s (undo history cleared).", n, n == 1 ? "" : "s");
}
