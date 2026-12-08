// Scene files and prefabs: prefab templates loaded from .prefab files, saving prefab files,
// and scene files. The text format is in scene_text.c; instances are in prefab_instance.c.
#include "prefab_internal.h"

const char *const Prefab_Extensions[1] = { ".prefab" };

#define MAX_NEST 8      // prefabs inside prefabs, at most this deep

// ----------------------------------------------------------------------------
// Prefab templates (the nodes of a .prefab file, cached by path)
// ----------------------------------------------------------------------------

Template prefabTpl[MAX_PREFABS];
int prefabTplCount = 0;


void Prefab_ClearTemplates(void)
{
    for (int t = 0; t < prefabTplCount; t++)
    {
        for (int i = 0; i < prefabTpl[t].count; i++) Obj_Release(&prefabTpl[t].nodes[i]);
        free(prefabTpl[t].nodes);
    }
    memset(prefabTpl, 0, sizeof(prefabTpl));
    prefabTplCount = 0;
}

static int SortByOrder(Doc *d, int *ids, int n)
{
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && d->n[ids[j]].order < d->n[ids[j - 1]].order; j--) { int t = ids[j]; ids[j] = ids[j - 1]; ids[j - 1] = t; }
    return n;
}

// Depth-first list of the subtree at i (children by order)
static void DocCollect(Doc *d, int i, int *out, int *n, int depth)
{
    out[(*n)++] = i;
    if (depth > 128) return;
    int *kids = (int *)malloc(sizeof(int)*d->count);
    if (!kids) return;
    int k = 0;
    for (int j = 0; j < d->count; j++) if (j != i && d->n[j].alive && d->par[j] == i) kids[k++] = j;
    SortByOrder(d, kids, k);
    for (int j = 0; j < k; j++) DocCollect(d, kids[j], out, n, depth + 1);
    free(kids);
}

Template *Prefab_GetTemplate(const char *path, int depth)
{
    if (!path || !path[0]) return NULL;
    for (int t = 0; t < prefabTplCount; t++) if (strcmp(prefabTpl[t].path, path) == 0) return &prefabTpl[t];   // also breaks cycles: still loading = !ok
    if (depth > MAX_NEST) { TraceLog(LOG_WARNING, "PREFAB: '%s' is nested more than %d deep", path, MAX_NEST); return NULL; }
    Template *t = NULL;
    for (int k = 0; k < prefabTplCount && !t; k++) if (!prefabTpl[k].path[0]) t = &prefabTpl[k];     // a dropped entry
    if (!t && prefabTplCount >= MAX_PREFABS) { TraceLog(LOG_WARNING, "PREFAB: more than %d prefab files", MAX_PREFABS); return NULL; }
    if (!t) t = &prefabTpl[prefabTplCount++];
    memset(t, 0, sizeof(*t));
    snprintf(t->path, OBJ_NAME, "%s", path);
    char full[DATA_PATH_MAX];
    Text_FullPath(path, full, sizeof(full));
    if (!Data_FileExists(full)) { TraceLog(LOG_WARNING, "PREFAB: %s not found", full); return t; }
    t->modTime = GetFileModTime(full);
    char *text = LoadFileText(full);
    if (!text) return t;
    Doc d = { 0 };
    d.depth = depth;
    Text_Parse(&d, text);
    UnloadFileText(text);
    char err[DATA_PATH_MAX + 128];
    if (!Format_Readable(FORMAT_SCENE, d.format, path, err, sizeof(err)))
    {
        TraceLog(LOG_WARNING, "PREFAB: %s", err);
        Text_DocFree(&d);
        return t;
    }
    Text_DocResolve(&d);
    int root = -1;
    for (int i = 0; i < d.count && root < 0; i++) if (d.n[i].alive && d.par[i] < 0) root = i;
    if (root < 0) { TraceLog(LOG_WARNING, "PREFAB: %s has no root node", full); Text_DocFree(&d); return t; }
    int *order = (int *)malloc(sizeof(int)*d.count), *map = (int *)malloc(sizeof(int)*d.count);
    t->nodes = (Object *)calloc(d.count, sizeof(Object));
    if (order && map && t->nodes)
    {
        int n = 0;
        DocCollect(&d, root, order, &n, 0);
        for (int i = 0; i < d.count; i++) map[i] = -1;
        for (int k = 0; k < n; k++) map[order[k]] = k;
        for (int k = 0; k < n; k++)
        {
            Object *o = &t->nodes[k];
            Obj_CopyInto(o, &d.n[order[k]]);
            o->id = k;
            o->parent = k == 0 ? -1 : map[d.par[order[k]]];
            o->prefab[0] = 0;               // prefabs inside the prefab are flattened into it
            o->prefabPart = false;
            o->prefabSrc = k;
            o->alive = true;
        }
        t->count = n;
        t->ok = true;
    }
    free(order); free(map);
    Text_DocFree(&d);
    return t;
}

// Forgets one cached file (it is read again when next needed)
static void DropTemplate(const char *path)
{
    for (int t = 0; t < prefabTplCount; t++)
    {
        if (strcmp(prefabTpl[t].path, path) != 0) continue;
        for (int i = 0; i < prefabTpl[t].count; i++) Obj_Release(&prefabTpl[t].nodes[i]);
        free(prefabTpl[t].nodes);
        memset(&prefabTpl[t], 0, sizeof(prefabTpl[t]));
    }
}

const Object *Prefab_TemplateNode(const char *path, int src)
{
    Template *t = Prefab_GetTemplate(path, 0);
    return (t && t->ok && src >= 0 && src < t->count) ? &t->nodes[src] : NULL;
}

// ----------------------------------------------------------------------------
// Saving prefab files
// ----------------------------------------------------------------------------
static void CollectScene(int id, int *out, int *n, int depth)
{
    out[(*n)++] = id;
    if (depth > 128) return;
    int *kids = (int *)malloc(sizeof(int)*MAX_OBJECTS);
    if (!kids) return;
    int k = Scene_Children(id, kids, MAX_OBJECTS);
    for (int i = 0; i < k; i++) CollectScene(kids[i], out, n, depth + 1);
    free(kids);
}

// rootName: the name the root gets in the file (NULL: its own)
static bool SavePrefab(int id, const char *path, const char *rootName)
{
    Object *r = Scene_Get(id);
    if (!r || !path || !path[0]) return false;
    static int sub[MAX_OBJECTS], fileOf[MAX_OBJECTS];
    int n = 0;
    CollectScene(id, sub, &n, 0);
    for (int i = 0; i < Scene_Capacity(); i++) fileOf[i] = -1;
    // The root and its own parts are written as plain nodes; nested instances stay instances
    int next = 0;
    for (int k = 0; k < n; k++)
    {
        Object *o = Scene_Get(sub[k]);
        bool write = sub[k] == id || !o->prefabPart || Prefab_InstanceRoot(sub[k]) == id;
        if (write) fileOf[sub[k]] = next++;
    }
    Out out = { 0 };
    Text_Outf(&out, "; prefab file\n[scene format=%d]\n\n", Format_Version(FORMAT_SCENE));
    for (int k = 0; k < n; k++)
    {
        int i = sub[k];
        if (fileOf[i] < 0) continue;
        Object *o = Scene_Get(i);
        int fp = -1;
        if (i != id)
        {
            int guard = 0, p = o->parent;
            while (p >= 0 && fileOf[p] < 0 && guard++ < 256) p = Scene_Get(p) ? Scene_Get(p)->parent : -1;
            fp = p >= 0 ? fileOf[p] : 0;
        }
        if (i == id)
        {
            Object tmp = *o;            // shallow: only read
            tmp.pos = (Vector3){ 0 }; tmp.rot = (Vector3){ 0 };
            if (rootName) snprintf(tmp.name, OBJ_NAME, "%s", rootName);
            Prefab_WritePlain(&out, &tmp, fileOf[i], -1, 1);
        }
        else if (o->prefab[0] && !o->prefabPart) Prefab_WriteInstance(&out, i, fileOf[i], fp, (float)(fileOf[i] + 1), false);
        else Prefab_WritePlain(&out, o, fileOf[i], fp, (float)(fileOf[i] + 1));
        Text_Outf(&out, "\n");
    }
    char full[DATA_PATH_MAX];
    Text_FullPath(path, full, sizeof(full));
    const char *dir = GetDirectoryPath(full);
    if (dir && dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    bool ok = Text_WriteOut(full, &out);
    free(out.s);
    if (!ok) TraceLog(LOG_WARNING, "PREFAB: could not write %s", full);
    return ok;
}

bool Prefab_Save(int id, const char *path) { return SavePrefab(id, path, NULL); }

static void KillDescendants(int id)
{
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_IsAncestor(id, i)) Scene_Get(i)->alive = false;
}

bool Prefab_Apply(int root)
{
    Object *r = Scene_Get(root);
    if (!r || !r->prefab[0] || r->prefabPart) return false;
    char path[OBJ_NAME];
    snprintf(path, OBJ_NAME, "%s", r->prefab);
    const Object *tr = Prefab_TemplateNode(path, 0);
    char name[OBJ_NAME];
    snprintf(name, OBJ_NAME, "%s", tr ? tr->name : r->name);     // the prefab keeps its own root name
    if (!SavePrefab(root, path, name)) return false;
    KillDescendants(root);      // they are in the file now, and come back as parts
    Prefab_Reload(root);
    return true;
}

bool Prefab_MakeInstance(int id, const char *path)
{
    Object *o = Scene_Get(id);
    if (!o || !Prefab_Save(id, path)) return false;
    bool shared = false;            // other instances use this file: they all update
    for (int i = 0; i < Scene_Capacity() && !shared; i++)
    {
        const Object *x = Scene_Get(i);
        shared = i != id && x && !x->prefabPart && strcmp(x->prefab, path) == 0;
    }
    KillDescendants(id);
    snprintf(o->prefab, OBJ_NAME, "%s", path);
    o->prefabPart = false;
    o->prefabSrc = 0;
    if (shared) { Prefab_Reload(id); return true; }
    DropTemplate(path);
    Prefab_Revert(id);              // only this node: its children come back as parts
    return true;
}

// ----------------------------------------------------------------------------
// Scene files
// ----------------------------------------------------------------------------
bool Scene_Save(const char *path)
{
    Out out = { 0 };
    Text_Outf(&out, "; scene file\n[scene format=%d]\n\n", Format_Version(FORMAT_SCENE));
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (!o || o->prefabPart) continue;          // parts come from their prefab
        int p = o->parent, guard = 0;
        while (Scene_Get(p) && Scene_Get(p)->prefabPart && guard++ < 256) p = Scene_Get(p)->parent;
        if (!Scene_Get(p)) p = -1;
        if (o->prefab[0]) Prefab_WriteInstance(&out, i, i, p, o->order, false);
        else Prefab_WritePlain(&out, o, i, p, o->order);
        Text_Outf(&out, "\n");
    }
    bool ok = Text_WriteOut(path, &out);
    free(out.s);
    return ok;
}

bool Scene_Load(const char *path)
{
    char *text = LoadFileText(path);
    if (!text) return false;
    Doc d = { 0 };
    Text_Parse(&d, text);
    UnloadFileText(text);
    char err[DATA_PATH_MAX + 128];
    if (!Format_Readable(FORMAT_SCENE, d.format, path, err, sizeof(err)))
    {
        TraceLog(LOG_WARNING, "SCENE: %s", err);
        Text_DocFree(&d);
        return false;
    }
    Text_DocResolve(&d);
    bool hasRoot = false;
    for (int i = 0; i < d.count && !hasRoot; i++) hasRoot = d.n[i].alive && d.par[i] < 0 && d.fileId[i] >= 0;
    if (!hasRoot) { Text_DocFree(&d); return false; }
    Scene_Clear();
    // Ids: the file's nodes 0..n-1 in file order, then the prefab parts
    int *map = (int *)malloc(sizeof(int)*(d.count > 0 ? d.count : 1));
    if (!map) { Text_DocFree(&d); return false; }
    int next = 0;
    for (int i = 0; i < d.count; i++) map[i] = (d.n[i].alive && !d.n[i].prefabPart) ? next++ : -1;
    for (int i = 0; i < d.count; i++) if (d.n[i].alive && d.n[i].prefabPart) map[i] = next++;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < d.count; i++)
        {
            if (map[i] < 0 || d.n[i].prefabPart != (pass == 1)) continue;
            int id = Scene_Create(d.n[i].cls, -1);
            if (id < 0) break;
            Object tmp = d.n[i];
            tmp.id = id;
            tmp.parent = (d.par[i] >= 0 && map[d.par[i]] >= 0) ? map[d.par[i]] : -1;
            if (pass == 1) tmp.order = Scene_Slot(id)->order;       // after every file node's order
            tmp.alive = true;
            Scene_SetSlot(id, &tmp);
        }
    free(map);
    Text_DocFree(&d);
    char rel[OBJ_NAME];
    Scene_SetPath(Data_RelativePath(path, rel, sizeof(rel)) ? rel : GetFileName(path));
    return Scene_Root() >= 0;
}
