// Prefabs: instances in the scene (overrides, reloading, instantiate, revert, unpack)
#include "prefab_internal.h"

// ----------------------------------------------------------------------------
// Instances in the scene
// ----------------------------------------------------------------------------
int Prefab_InstanceRoot(int id)
{
    int guard = 0;
    Object *o = Scene_Get(id);
    while (o && o->prefabPart && guard++ < 256) { id = o->parent; o = Scene_Get(id); }
    return (o && o->prefab[0]) ? id : -1;
}

static bool IsPartOf(int id, int root)
{
    Object *o = Scene_Get(id);
    return o && o->prefabPart && Prefab_InstanceRoot(id) == root;
}

// "A/B": the names from below the root down to id
static void PartPath(int id, int root, char *out, int size)
{
    char tmp[PART_PATH_MAX] = { 0 };
    out[0] = 0;
    int guard = 0;
    for (int c = id; c >= 0 && c != root && guard++ < 64; c = Scene_Get(c) ? Scene_Get(c)->parent : -1)
    {
        snprintf(tmp, sizeof(tmp), "%s%s%s", Scene_Get(c)->name, out[0] ? "/" : "", out);
        snprintf(out, size, "%s", tmp);
    }
}

// What an instance changes on top of its prefab: the root's components, then an [override]
// section per part. Returns how many values; with o NULL it only counts.
static int InstanceDiff(Out *o, int root)
{
    Object *r = Scene_Get(root);
    const Object *base = Prefab_TemplateNode(r->prefab, 0);
    int w = Text_WriteComps(o, r, base);
    if (!base) return w;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        if (!IsPartOf(i, root)) continue;
        Object *p = Scene_Get(i);
        const Object *tb = Prefab_TemplateNode(r->prefab, p->prefabSrc);
        if (!tb) continue;
        int n = Text_WriteClassProps(NULL, p, p->cls, tb, "name") + Text_WriteComps(NULL, p, tb);
        if (n == 0) continue;
        if (o)
        {
            char path[PART_PATH_MAX];
            PartPath(i, root, path, sizeof(path));
            Text_Outf(o, "[override path=\"%s\"]\n", path);
            Text_WriteClassProps(o, p, p->cls, tb, "name");
            Text_WriteComps(o, p, tb);
        }
        w += n;
    }
    return w;
}

// An instance block. The root's class properties are always written in full.
void Prefab_WriteInstance(Out *o, int id, int fileId, int fileParent, float order, bool rootOnly)
{
    Object *r = Scene_Get(id);
    Text_Outf(o, "[node id=%d class=\"%s\" parent=%d order=%.6g prefab=\"%s\"]\n", fileId, Scene_Class(r->cls)->name, fileParent, order, r->prefab);
    Text_WriteClassProps(o, r, r->cls, NULL, NULL);
    if (!rootOnly) InstanceDiff(o, id);
}

void Prefab_WritePlain(Out *o, const Object *obj, int fileId, int fileParent, float order)
{
    Text_Outf(o, "[node id=%d class=\"%s\" parent=%d order=%.6g]\n", fileId, Scene_Class(obj->cls)->name, fileParent, order);
    Text_WriteClassProps(o, obj, obj->cls, NULL, NULL);
    Text_WriteComps(o, obj, NULL);
}

// Puts a parsed instance (d->n[0] and its parts) onto the existing root: the root keeps its
// id, parent and order; its old parts are removed and new ones created.
static void CommitOnto(Doc *d, int rootId)
{
    Object *r = Scene_Get(rootId);
    if (!r || d->count == 0 || !d->n[0].alive) return;
    int keepParent = r->parent; float keepOrder = r->order;
    int cap = Scene_Capacity();
    bool *old = (bool *)calloc(cap > 0 ? cap : 1, sizeof(bool));
    int *map = (int *)malloc(sizeof(int)*d->count);
    int *reuse = (int *)malloc(sizeof(int)*(cap > 0 ? cap : 1));
    if (!old || !map || !reuse) { free(old); free(map); free(reuse); return; }
    int nReuse = 0, nextReuse = 0;
    for (int i = 0; i < cap; i++) { old[i] = IsPartOf(i, rootId); if (old[i]) reuse[nReuse++] = i; }
    for (int i = 0; i < cap; i++)
    {
        Object *o = Scene_Get(i);
        if (o && !old[i] && o->parent >= 0 && o->parent < cap && old[o->parent]) o->parent = rootId;   // children someone added to a part
    }
    for (int i = 0; i < cap; i++) if (old[i]) Scene_Get(i)->alive = false;
    Object tmp = d->n[0];
    tmp.id = rootId; tmp.parent = keepParent; tmp.order = keepOrder; tmp.alive = true;
    Scene_SetSlot(rootId, &tmp);
    map[0] = rootId;
    // New parts go into the old parts' slots first (in order, so they keep their sibling order),
    // so reloading every instance does not use up the scene's slots
    for (int j = 1; j < d->count; j++)
        map[j] = !d->n[j].alive ? -1 : (nextReuse < nReuse ? reuse[nextReuse++] : Scene_Create(d->n[j].cls, -1));
    for (int j = 1; j < d->count; j++)
    {
        if (map[j] < 0) continue;
        tmp = d->n[j];
        tmp.id = map[j];
        tmp.parent = (d->par[j] >= 0 && map[d->par[j]] >= 0) ? map[d->par[j]] : rootId;
        tmp.order = Scene_Slot(map[j])->order;
        tmp.alive = true;
        Scene_SetSlot(map[j], &tmp);
    }
    free(old); free(map); free(reuse);
}

static void CommitText(int rootId, char *text)
{
    Doc d = { 0 };
    Text_Parse(&d, text);
    Text_DocResolve(&d);
    CommitOnto(&d, rootId);
    Text_DocFree(&d);
}

static int CollectInstances(int *out)
{
    int n = 0;
    for (int i = 0; i < Scene_Capacity(); i++) { Object *o = Scene_Get(i); if (o && o->prefab[0] && !o->prefabPart) out[n++] = i; }
    return n;
}

// Rereads every prefab file and rebuilds all instances, keeping their overrides.
// fresh: an instance rebuilt with only its root's class properties (-1: none).
static int prefabGeneration = 0;
int Prefab_Generation(void) { return prefabGeneration; }

// Every instance's overrides as text, against the prefab files as loaded now
struct PrefabOverrides { int n; int *roots; Out *texts; };

static PrefabOverrides *Capture(int fresh)
{
    PrefabOverrides *po = (PrefabOverrides *)calloc(1, sizeof(PrefabOverrides));
    int *roots = (int *)malloc(sizeof(int)*MAX_OBJECTS);
    if (!po || !roots) { free(po); free(roots); return NULL; }
    po->n = CollectInstances(roots);
    po->roots = roots;
    po->texts = (Out *)calloc(po->n > 0 ? po->n : 1, sizeof(Out));
    if (!po->texts) { free(roots); free(po); return NULL; }
    for (int k = 0; k < po->n; k++) Prefab_WriteInstance(&po->texts[k], roots[k], 0, -1, Scene_Get(roots[k])->order, roots[k] == fresh);
    return po;
}

void Prefab_FreeOverrides(PrefabOverrides *po)
{
    if (!po) return;
    for (int k = 0; k < po->n; k++) free(po->texts[k].s);
    free(po->texts); free(po->roots); free(po);
}

PrefabOverrides *Prefab_CaptureOverrides(void) { return Capture(-1); }

int Prefab_RebuildFrom(PrefabOverrides *po)
{
    if (!po) return 0;
    prefabGeneration++;
    Prefab_ClearTemplates();                   // the files as they are now
    int n = 0;
    for (int k = 0; k < po->n; k++)
    {
        const Object *r = Scene_Get(po->roots[k]);
        if (!r || !r->prefab[0] || r->prefabPart || !po->texts[k].s) continue;
        CommitText(po->roots[k], po->texts[k].s);
        n++;
    }
    Prefab_FreeOverrides(po);
    return n;
}

int Prefab_Reload(int fresh)
{
    PrefabOverrides *po = Capture(fresh);       // against the old prefab
    if (!po) return 0;
    return Prefab_RebuildFrom(po);
}

int Prefab_ReloadAll(void) { return Prefab_Reload(-1); }

int Prefab_PollChanges(void)
{
    static double last = 0;
    double now = GetTime();
    if (now - last < 1.0) return 0;
    last = now;
    bool changed = false;
    for (int t = 0; t < prefabTplCount && !changed; t++)
    {
        char full[DATA_PATH_MAX];
        Text_FullPath(prefabTpl[t].path, full, sizeof(full));
        long mod = Data_FileExists(full) ? GetFileModTime(full) : 0;
        if (mod != prefabTpl[t].modTime) changed = true;
    }
    if (!changed) return 0;
    TraceLog(LOG_INFO, "PREFAB: a prefab file changed; updating instances");
    return Prefab_Reload(-1);
}

bool Prefab_Loaded(const char *path) { Template *t = Prefab_GetTemplate(path, 0); return t && t->ok; }

int Prefab_Instantiate(const char *path, int parent)
{
    Template *t = Prefab_GetTemplate(path, 0);
    if (!t || !t->ok) return -1;
    char text[OBJ_NAME*2 + 96];
    snprintf(text, sizeof(text), "[node id=0 class=\"%s\" parent=-1 order=0 prefab=\"%s\"]\n", Scene_Class(t->nodes[0].cls)->name, path);
    Doc d = { 0 };
    Text_Parse(&d, text);
    Text_DocResolve(&d);
    int root = -1;
    if (d.count > 0 && d.n[0].alive)
    {
        int *map = (int *)malloc(sizeof(int)*d.count);
        if (map)
        {
            for (int j = 0; j < d.count; j++) map[j] = d.n[j].alive ? Scene_Create(d.n[j].cls, -1) : -1;
            for (int j = 0; j < d.count; j++)
            {
                if (map[j] < 0) continue;
                Object tmp = d.n[j];
                tmp.id = map[j];
                tmp.parent = j == 0 ? parent : ((d.par[j] >= 0 && map[d.par[j]] >= 0) ? map[d.par[j]] : map[0]);
                tmp.order = Scene_Slot(map[j])->order;
                tmp.alive = true;
                Scene_SetSlot(map[j], &tmp);
            }
            root = map[0];
            free(map);
        }
    }
    Text_DocFree(&d);
    return root;
}

void Prefab_Revert(int root)
{
    Object *r = Scene_Get(root);
    if (!r || !r->prefab[0] || r->prefabPart) return;
    Out o = { 0 };
    Prefab_WriteInstance(&o, root, 0, -1, r->order, true);
    if (o.s) CommitText(root, o.s);
    free(o.s);
}

void Prefab_Unpack(int root)
{
    Object *r = Scene_Get(root);
    if (!r || !r->prefab[0] || r->prefabPart) return;
    for (int i = 0; i < Scene_Capacity(); i++) if (IsPartOf(i, root)) Scene_Get(i)->prefabPart = false;
    r->prefab[0] = 0;
    r->prefabSrc = 0;
}

int Prefab_OverrideCount(int root)
{
    Object *r = Scene_Get(root);
    if (!r || !r->prefab[0] || r->prefabPart) return 0;
    return InstanceDiff(NULL, root);
}

bool Prefab_IsOverridden(int id, int compType, const PropDesc *p)
{
    int root = Prefab_InstanceRoot(id);
    Object *o = Scene_Get(id);
    if (root < 0 || !o) return false;
    const Object *tb = Prefab_TemplateNode(Scene_Get(root)->prefab, o->prefabSrc);
    if (!tb) return false;
    if (p && (p->flags & PROP_RUNTIME)) return false;
    if (compType < 0)
    {
        if (id == root || !p || strcmp(p->key, "name") == 0) return false;     // the root's name and transform are its own
        return !Text_PropSame(p, o, tb);
    }
    const void *od = Obj_Comp(o, compType), *bd = Obj_Comp(tb, compType);
    if (!od) return false;
    if (!bd) return true;               // a component the prefab does not have
    return p ? !Text_CompPropSame(compType, p, od, bd) : false;
}

