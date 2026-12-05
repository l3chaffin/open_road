// Scene files and prefabs: the text format, prefab templates loaded from
// .prefab files, and instances, which are saved as their prefab path plus what differs.
#include "engine.h"
#include <stdarg.h>

const char *const Prefab_Extensions[1] = { ".prefab" };

#define MAX_NEST 8      // prefabs inside prefabs, at most this deep

// ----------------------------------------------------------------------------
// Text output (to a growing string; files are written from it in one go)
// ----------------------------------------------------------------------------
typedef struct Out { char *s; int len, cap; } Out;

static void Outf(Out *o, const char *fmt, ...)
{
    if (!o) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (o->len + n + 1 > o->cap)
    {
        int cap = o->cap ? o->cap : 4096;
        while (cap < o->len + n + 1) cap *= 2;
        char *s = (char *)realloc(o->s, cap);
        if (!s) return;
        o->s = s; o->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(o->s + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    o->len += n;
}

static bool WriteOut(const char *path, const Out *o)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    if (o->len) fwrite(o->s, 1, o->len, f);
    fclose(f);
    return true;
}

static void FullPath(const char *rel, char *out, int size) { snprintf(out, size, "%s/%.*s", Data_Dir(), OBJ_NAME, rel); }

// ----------------------------------------------------------------------------
// Properties
// ----------------------------------------------------------------------------
static const PropDesc *FindIn(const PropDesc *props, int n, const char *key)
{
    for (int i = 0; i < n; i++) if (strcmp(props[i].key, key) == 0) return &props[i];
    return NULL;
}

static int PropSize(const PropDesc *p)
{
    switch (p->type)
    {
        case PT_BOOL: return (int)sizeof(bool);
        case PT_VEC3: return (int)sizeof(Vector3);
        case PT_COLOR: return (int)sizeof(Color);
        case PT_STRING: case PT_FILE: return OBJ_NAME;
        default: return 4;
    }
}

static bool FieldSame(const PropDesc *p, const char *x, const char *y)
{
    if (p->type == PT_STRING || p->type == PT_FILE) return strncmp(x, y, OBJ_NAME) == 0;
    return memcmp(x, y, PropSize(p)) == 0;
}

// a, b: the structs that hold the property (an Object or component data)
static bool PropSame(const PropDesc *p, const void *a, const void *b)
{
    return FieldSame(p, (const char *)a + p->offset, (const char *)b + p->offset);
}

// The same for a property of component type: per-data properties (PROP_PARAM) are matched by key,
// since b may hold its parameters elsewhere, or not have this one at all
static bool CompPropSame(int type, const PropDesc *p, const void *a, const void *b)
{
    if (!(p->flags & PROP_PARAM)) return PropSame(p, a, b);
    PropDesc bp[MAX_PROPS];
    int n = Comp_Props(type, (void *)b, bp, MAX_PROPS);
    for (int i = 0; i < n; i++)
        if ((bp[i].flags & PROP_PARAM) && bp[i].type == p->type && strcmp(bp[i].key, p->key) == 0)
            return FieldSame(p, (const char *)a + p->offset, (const char *)b + bp[i].offset);
    return false;
}

static void WriteProp(Out *o, const PropDesc *p, const void *data)
{
    const char *f = (const char *)data + p->offset;
    Outf(o, "%s = ", p->key);
    switch (p->type)
    {
        case PT_FLOAT: Outf(o, "%.6g\n", *(const float *)f); break;
        case PT_INT: case PT_ENUM: Outf(o, "%d\n", *(const int *)f); break;
        case PT_BOOL: Outf(o, "%s\n", *(const bool *)f ? "true" : "false"); break;
        case PT_VEC3: { const Vector3 *v = (const Vector3 *)f; Outf(o, "%.6g %.6g %.6g\n", v->x, v->y, v->z); } break;
        case PT_COLOR: { const Color *c = (const Color *)f; Outf(o, "%d %d %d %d\n", c->r, c->g, c->b, c->a); } break;
        case PT_STRING: case PT_FILE: Outf(o, "\"%.*s\"\n", OBJ_NAME, f); break;
    }
}

// Writes the saved properties of data (all, or those that differ from base, except skip).
// type: the component type, -1 for class properties. Returns how many; with o NULL it only counts.
static int WriteProps(Out *o, const PropDesc *props, int n, const void *data, const void *base, const char *skip, int type)
{
    int w = 0;
    for (int i = 0; i < n; i++)
    {
        const PropDesc *p = &props[i];
        if (p->flags & PROP_RUNTIME) continue;
        if (skip && strcmp(p->key, skip) == 0) continue;
        if (base && (type >= 0 ? CompPropSame(type, p, data, base) : PropSame(p, data, base))) continue;
        if (o) WriteProp(o, p, data);
        w++;
    }
    return w;
}

// Class properties, base classes first
static int WriteClassProps(Out *o, const Object *obj, int cls, const Object *base, const char *skip)
{
    if (cls < 0) return 0;
    const ClassInfo *ci = Scene_Class(cls);
    int w = WriteClassProps(o, obj, ci->parent, base, skip);
    return w + WriteProps(o, ci->props, ci->propCount, obj, base, skip, -1);
}

// Component sections. base NULL: all of them in full. Otherwise only the properties that
// differ from base's component of the same type; components base lacks are written in full.
static int WriteComps(Out *o, const Object *obj, const Object *base)
{
    int w = 0;
    for (int k = 0; k < obj->compCount; k++)
    {
        int type = obj->comps[k].type;
        const ComponentInfo *ci = Comp_Info(type);
        if (!ci) continue;
        const void *bd = base ? Obj_Comp(base, type) : NULL;
        PropDesc props[MAX_PROPS];
        int np = Comp_Props(type, obj->comps[k].data, props, MAX_PROPS);
        int n = WriteProps(NULL, props, np, obj->comps[k].data, bd, NULL, type);
        if (bd && n == 0) continue;
        Outf(o, "[component type=\"%s\"]\n", ci->name);
        WriteProps(o, props, np, obj->comps[k].data, bd, NULL, type);
        w += bd ? n : (n > 0 ? n : 1);
    }
    return w;
}

// ----------------------------------------------------------------------------
// Parsed documents: nodes read from text, before they are put into the scene
// ----------------------------------------------------------------------------
typedef struct Doc {
    Object *n;
    int *fileId;        // the node's id in the file (-1: a prefab part)
    int *par;           // parent: a file id until DocResolve, then an index into n (-1: none)
    int *owner;         // parts: index of their instance root; -1 otherwise
    bool *parIsFile;
    int count, cap, depth;
} Doc;

static int DocAdd(Doc *d)
{
    if (d->count >= d->cap)
    {
        int cap = d->cap ? d->cap*2 : 64;
        Object *n = (Object *)realloc(d->n, sizeof(Object)*cap);
        int *f = (int *)realloc(d->fileId, sizeof(int)*cap);
        int *p = (int *)realloc(d->par, sizeof(int)*cap);
        int *w = (int *)realloc(d->owner, sizeof(int)*cap);
        bool *b = (bool *)realloc(d->parIsFile, sizeof(bool)*cap);
        if (n) d->n = n;
        if (f) d->fileId = f;
        if (p) d->par = p;
        if (w) d->owner = w;
        if (b) d->parIsFile = b;
        if (!n || !f || !p || !w || !b) return -1;
        d->cap = cap;
    }
    int i = d->count++;
    memset(&d->n[i], 0, sizeof(Object));
    d->fileId[i] = -1; d->par[i] = -1; d->owner[i] = -1; d->parIsFile[i] = false;
    return i;
}

static void DocFree(Doc *d)
{
    for (int i = 0; i < d->count; i++) Obj_Release(&d->n[i]);
    free(d->n); free(d->fileId); free(d->par); free(d->owner); free(d->parIsFile);
    memset(d, 0, sizeof(Doc));
}

// ----------------------------------------------------------------------------
// Prefab templates (the nodes of a .prefab file, cached by path)
// ----------------------------------------------------------------------------
typedef struct Template {
    char path[OBJ_NAME];
    bool ok;
    Object *nodes;      // nodes[0] is the root; parent fields are indices into nodes
    int count;
    long modTime;
} Template;

static Template tpl[MAX_PREFABS];
static int tplCount = 0;

static void ParseText(Doc *d, char *text);
static void DocResolve(Doc *d);

static void ClearTemplates(void)
{
    for (int t = 0; t < tplCount; t++)
    {
        for (int i = 0; i < tpl[t].count; i++) Obj_Release(&tpl[t].nodes[i]);
        free(tpl[t].nodes);
    }
    memset(tpl, 0, sizeof(tpl));
    tplCount = 0;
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

static Template *GetTemplate(const char *path, int depth)
{
    if (!path || !path[0]) return NULL;
    for (int t = 0; t < tplCount; t++) if (strcmp(tpl[t].path, path) == 0) return &tpl[t];   // also breaks cycles: still loading = !ok
    if (depth > MAX_NEST) { TraceLog(LOG_WARNING, "PREFAB: '%s' is nested more than %d deep", path, MAX_NEST); return NULL; }
    Template *t = NULL;
    for (int k = 0; k < tplCount && !t; k++) if (!tpl[k].path[0]) t = &tpl[k];     // a dropped entry
    if (!t && tplCount >= MAX_PREFABS) { TraceLog(LOG_WARNING, "PREFAB: more than %d prefab files", MAX_PREFABS); return NULL; }
    if (!t) t = &tpl[tplCount++];
    memset(t, 0, sizeof(*t));
    snprintf(t->path, OBJ_NAME, "%s", path);
    char full[DATA_PATH_MAX];
    FullPath(path, full, sizeof(full));
    if (!FileExists(full)) { TraceLog(LOG_WARNING, "PREFAB: %s not found", full); return t; }
    t->modTime = GetFileModTime(full);
    char *text = LoadFileText(full);
    if (!text) return t;
    Doc d = { 0 };
    d.depth = depth;
    ParseText(&d, text);
    UnloadFileText(text);
    DocResolve(&d);
    int root = -1;
    for (int i = 0; i < d.count && root < 0; i++) if (d.n[i].alive && d.par[i] < 0) root = i;
    if (root < 0) { TraceLog(LOG_WARNING, "PREFAB: %s has no root node", full); DocFree(&d); return t; }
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
    DocFree(&d);
    return t;
}

// Forgets one cached file (it is read again when next needed)
static void DropTemplate(const char *path)
{
    for (int t = 0; t < tplCount; t++)
    {
        if (strcmp(tpl[t].path, path) != 0) continue;
        for (int i = 0; i < tpl[t].count; i++) Obj_Release(&tpl[t].nodes[i]);
        free(tpl[t].nodes);
        memset(&tpl[t], 0, sizeof(tpl[t]));
    }
}

static const Object *TemplateNode(const char *path, int src)
{
    Template *t = GetTemplate(path, 0);
    return (t && t->ok && src >= 0 && src < t->count) ? &t->nodes[src] : NULL;
}

// ----------------------------------------------------------------------------
// Reading
// ----------------------------------------------------------------------------
// field: the property's own address
static void ReadProp(void *field, const PropDesc *p, const char *val)
{
    char *base = (char *)field;
    switch (p->type)
    {
        case PT_FLOAT: *(float *)base = (float)atof(val); break;
        case PT_INT: case PT_ENUM: *(int *)base = atoi(val); break;
        case PT_BOOL: *(bool *)base = (strncmp(val, "true", 4) == 0); break;
        case PT_VEC3: { Vector3 *v = (Vector3 *)base; sscanf(val, "%f %f %f", &v->x, &v->y, &v->z); } break;
        case PT_COLOR:
        {
            int r = 255, g = 255, b = 255, a = 255;
            sscanf(val, "%d %d %d %d", &r, &g, &b, &a);
            *(Color *)base = (Color){ (unsigned char)r, (unsigned char)g, (unsigned char)b, (unsigned char)a };
        } break;
        case PT_STRING: case PT_FILE:
        {
            const char *s = val; if (*s == '"') s++;
            int n = 0; while (s[n] && s[n] != '"' && n < OBJ_NAME - 1) n++;
            memset(base, 0, OBJ_NAME); memcpy(base, s, n);
        } break;
    }
}

static void ReadQuoted(const char *line, const char *key, char *out, int size)
{
    out[0] = 0;
    const char *p = strstr(line, key);
    if (!p) return;
    p += strlen(key);
    int k = 0;
    while (*p && *p != '"' && k < size - 1) out[k++] = *p++;
    out[k] = 0;
}

static void KillDocNode(Doc *d, int i)
{
    d->n[i].alive = false;
    for (int j = 0; j < d->count; j++) if (d->owner[j] == i) d->n[j].alive = false;
}

// "[node id=.. class=".." parent=.. order=.. prefab=".."]" -> index of the new node, or -1.
// An instance's parts are added right after it, copied from the prefab.
static int ParseNode(Doc *d, const char *line)
{
    int id = -1, parent = -1; float order = 0;
    char cname[64], prefab[OBJ_NAME];
    const char *p;
    if ((p = strstr(line, " id="))) id = atoi(p + 4);
    if ((p = strstr(line, "parent="))) parent = atoi(p + 7);
    if ((p = strstr(line, "order="))) order = (float)atof(p + 6);
    ReadQuoted(line, "class=\"", cname, sizeof(cname));
    ReadQuoted(line, "prefab=\"", prefab, sizeof(prefab));
    if (id < 0) return -1;
    int cls = Scene_ClassByName(cname);
    Template *t = prefab[0] ? GetTemplate(prefab, d->depth + 1) : NULL;
    bool fromPrefab = t && t->ok;
    if (cls < 0 && !fromPrefab)
    {
        if (cname[0]) TraceLog(LOG_WARNING, "SCENE: unknown class '%s' skipped", cname);
        return -1;
    }
    if (prefab[0] && !fromPrefab) TraceLog(LOG_WARNING, "SCENE: prefab %s could not be loaded; node %d keeps only its own values", prefab, id);
    for (int i = 0; i < d->count; i++) if (d->n[i].alive && d->fileId[i] == id) KillDocNode(d, i);    // a repeated id replaces the earlier node
    int r = DocAdd(d);
    if (r < 0) return -1;
    if (fromPrefab) Obj_CopyInto(&d->n[r], &t->nodes[0]);
    else Obj_Init(&d->n[r], cls);
    Object *o = &d->n[r];
    o->id = id; o->parent = -1; o->order = order; o->alive = true;
    o->prefabPart = false; o->prefabSrc = 0;
    snprintf(o->prefab, OBJ_NAME, "%s", prefab);
    d->fileId[r] = id; d->par[r] = parent; d->parIsFile[r] = true;
    if (fromPrefab)
    {
        for (int k = 1; k < t->count; k++)
        {
            int j = DocAdd(d);
            if (j < 0) break;
            Obj_CopyInto(&d->n[j], &t->nodes[k]);
            d->n[j].prefabPart = true;
            d->n[j].prefabSrc = k;
            d->owner[j] = r;
            d->par[j] = r + t->nodes[k].parent;     // parts follow the root in template order
        }
    }
    return r;
}

// The part of instance root at "A/B" (names from the root down), or -1
static int FindPart(Doc *d, int root, const char *path)
{
    int cur = root;
    const char *s = path;
    while (*s)
    {
        char seg[OBJ_NAME]; int k = 0;
        while (*s && *s != '/' && k < OBJ_NAME - 1) seg[k++] = *s++;
        seg[k] = 0;
        if (*s == '/') s++;
        int found = -1;
        for (int j = root + 1; j < d->count && found < 0; j++)
            if (d->owner[j] == root && d->n[j].alive && d->par[j] == cur && strcmp(d->n[j].name, seg) == 0) found = j;
        if (found < 0) return -1;
        cur = found;
    }
    return cur == root ? -1 : cur;
}

// "[component type=".."]" -> type id (added to cur if missing), or -1
static int ReadComponentHeader(Object *cur, const char *line)
{
    char tname[64];
    ReadQuoted(line, "type=\"", tname, sizeof(tname));
    int type = Comp_ByName(tname);
    if (type < 0) { TraceLog(LOG_WARNING, "SCENE: unknown component '%s' on '%s' skipped", tname, cur->name); return -1; }
    return Obj_AddComp(cur, type) ? type : -1;
}

// comp >= 0: the line belongs to that component. comp < 0: a node property
// (format 1 files have no component sections, so their keys are searched on every component).
static void ReadPropLine(Object *cur, int comp, char *line)
{
    char *eq = strchr(line, '=');
    if (!eq) return;
    char key[64] = { 0 };
    int k = 0;
    for (char *s = line; s < eq && k < 63; s++) if (*s != ' ' && *s != '\t') key[k++] = *s;
    char *val = eq + 1;
    while (*val == ' ') val++;
    const PropDesc *p = NULL;
    void *field = NULL;
    PropDesc props[MAX_PROPS];
    if (comp >= 0)
    {
        char *data = (char *)Obj_Comp(cur, comp);
        int n = data ? Comp_Props(comp, data, props, MAX_PROPS) : 0;     // a script's parameters exist once its path was read
        p = FindIn(props, n, key);
        if (p && data) field = data + p->offset;
    }
    else field = Obj_FindProp(cur, key, &p);
    if (p && field) ReadProp(field, p, val);
}

static void ParseText(Doc *d, char *text)
{
    int cur = -1;           // node the lines go to
    int inst = -1;          // the last instance root (for [override] sections)
    int comp = -1;
    bool skip = false;      // inside a component section of an unknown type
    char *line = text;
    while (line && *line)
    {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        size_t L = strlen(line);
        if (L && line[L - 1] == '\r') line[L - 1] = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (strncmp(line, "[node", 5) == 0)
        {
            cur = ParseNode(d, line);
            inst = (cur >= 0 && d->n[cur].prefab[0]) ? cur : -1;
            comp = -1; skip = false;
        }
        else if (strncmp(line, "[override", 9) == 0)
        {
            char path[256];
            ReadQuoted(line, "path=\"", path, sizeof(path));
            cur = inst >= 0 ? FindPart(d, inst, path) : -1;
            if (inst >= 0 && cur < 0) TraceLog(LOG_WARNING, "SCENE: '%s' has no part '%s'; its overrides are dropped", d->n[inst].prefab, path);
            comp = -1; skip = false;
        }
        else if (strncmp(line, "[component", 10) == 0) { if (cur >= 0) { comp = ReadComponentHeader(&d->n[cur], line); skip = comp < 0; } }
        else if (cur >= 0 && !skip && *line && *line != ';' && *line != '[') ReadPropLine(&d->n[cur], comp, line);
        line = next;
    }
}

// File ids in par -> indices into n
static void DocResolve(Doc *d)
{
    for (int i = 0; i < d->count; i++)
    {
        if (!d->parIsFile[i]) continue;
        int p = d->par[i];
        d->par[i] = -1;
        d->parIsFile[i] = false;
        if (p < 0) continue;
        for (int j = d->count - 1; j >= 0; j--)
            if (j != i && d->n[j].alive && d->fileId[j] == p) { d->par[i] = j; break; }
    }
}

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
    char tmp[256] = { 0 };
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
    const Object *base = TemplateNode(r->prefab, 0);
    int w = WriteComps(o, r, base);
    if (!base) return w;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        if (!IsPartOf(i, root)) continue;
        Object *p = Scene_Get(i);
        const Object *tb = TemplateNode(r->prefab, p->prefabSrc);
        if (!tb) continue;
        int n = WriteClassProps(NULL, p, p->cls, tb, "name") + WriteComps(NULL, p, tb);
        if (n == 0) continue;
        if (o)
        {
            char path[256];
            PartPath(i, root, path, sizeof(path));
            Outf(o, "[override path=\"%s\"]\n", path);
            WriteClassProps(o, p, p->cls, tb, "name");
            WriteComps(o, p, tb);
        }
        w += n;
    }
    return w;
}

// An instance block. The root's class properties are always written in full.
static void WriteInstance(Out *o, int id, int fileId, int fileParent, float order, bool rootOnly)
{
    Object *r = Scene_Get(id);
    Outf(o, "[node id=%d class=\"%s\" parent=%d order=%.6g prefab=\"%s\"]\n", fileId, Scene_Class(r->cls)->name, fileParent, order, r->prefab);
    WriteClassProps(o, r, r->cls, NULL, NULL);
    if (!rootOnly) InstanceDiff(o, id);
}

static void WritePlain(Out *o, const Object *obj, int fileId, int fileParent, float order)
{
    Outf(o, "[node id=%d class=\"%s\" parent=%d order=%.6g]\n", fileId, Scene_Class(obj->cls)->name, fileParent, order);
    WriteClassProps(o, obj, obj->cls, NULL, NULL);
    WriteComps(o, obj, NULL);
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
    ParseText(&d, text);
    DocResolve(&d);
    CommitOnto(&d, rootId);
    DocFree(&d);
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
    for (int k = 0; k < po->n; k++) WriteInstance(&po->texts[k], roots[k], 0, -1, Scene_Get(roots[k])->order, roots[k] == fresh);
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
    ClearTemplates();                   // the files as they are now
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

static int Reload(int fresh)
{
    PrefabOverrides *po = Capture(fresh);       // against the old prefab
    if (!po) return 0;
    return Prefab_RebuildFrom(po);
}

int Prefab_ReloadAll(void) { return Reload(-1); }

int Prefab_PollChanges(void)
{
    static double last = 0;
    double now = GetTime();
    if (now - last < 1.0) return 0;
    last = now;
    bool changed = false;
    for (int t = 0; t < tplCount && !changed; t++)
    {
        char full[DATA_PATH_MAX];
        FullPath(tpl[t].path, full, sizeof(full));
        long mod = FileExists(full) ? GetFileModTime(full) : 0;
        if (mod != tpl[t].modTime) changed = true;
    }
    if (!changed) return 0;
    TraceLog(LOG_INFO, "PREFAB: a prefab file changed; updating instances");
    return Reload(-1);
}

bool Prefab_Loaded(const char *path) { Template *t = GetTemplate(path, 0); return t && t->ok; }

int Prefab_Instantiate(const char *path, int parent)
{
    Template *t = GetTemplate(path, 0);
    if (!t || !t->ok) return -1;
    char text[256];
    snprintf(text, sizeof(text), "[node id=0 class=\"%s\" parent=-1 order=0 prefab=\"%s\"]\n", Scene_Class(t->nodes[0].cls)->name, path);
    Doc d = { 0 };
    ParseText(&d, text);
    DocResolve(&d);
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
    DocFree(&d);
    return root;
}

void Prefab_Revert(int root)
{
    Object *r = Scene_Get(root);
    if (!r || !r->prefab[0] || r->prefabPart) return;
    Out o = { 0 };
    WriteInstance(&o, root, 0, -1, r->order, true);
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
    const Object *tb = TemplateNode(Scene_Get(root)->prefab, o->prefabSrc);
    if (!tb) return false;
    if (p && (p->flags & PROP_RUNTIME)) return false;
    if (compType < 0)
    {
        if (id == root || !p || strcmp(p->key, "name") == 0) return false;     // the root's name and transform are its own
        return !PropSame(p, o, tb);
    }
    const void *od = Obj_Comp(o, compType), *bd = Obj_Comp(tb, compType);
    if (!od) return false;
    if (!bd) return true;               // a component the prefab does not have
    return p ? !CompPropSame(compType, p, od, bd) : false;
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
    Outf(&out, "; prefab file\n[scene format=2]\n\n");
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
            WritePlain(&out, &tmp, fileOf[i], -1, 1);
        }
        else if (o->prefab[0] && !o->prefabPart) WriteInstance(&out, i, fileOf[i], fp, (float)(fileOf[i] + 1), false);
        else WritePlain(&out, o, fileOf[i], fp, (float)(fileOf[i] + 1));
        Outf(&out, "\n");
    }
    char full[DATA_PATH_MAX];
    FullPath(path, full, sizeof(full));
    const char *dir = GetDirectoryPath(full);
    if (dir && dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    bool ok = WriteOut(full, &out);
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
    const Object *tr = TemplateNode(path, 0);
    char name[OBJ_NAME];
    snprintf(name, OBJ_NAME, "%s", tr ? tr->name : r->name);     // the prefab keeps its own root name
    if (!SavePrefab(root, path, name)) return false;
    KillDescendants(root);      // they are in the file now, and come back as parts
    Reload(root);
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
    if (shared) { Reload(id); return true; }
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
    Outf(&out, "; scene file\n[scene format=2]\n\n");
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (!o || o->prefabPart) continue;          // parts come from their prefab
        int p = o->parent, guard = 0;
        while (Scene_Get(p) && Scene_Get(p)->prefabPart && guard++ < 256) p = Scene_Get(p)->parent;
        if (!Scene_Get(p)) p = -1;
        if (o->prefab[0]) WriteInstance(&out, i, i, p, o->order, false);
        else WritePlain(&out, o, i, p, o->order);
        Outf(&out, "\n");
    }
    bool ok = WriteOut(path, &out);
    free(out.s);
    return ok;
}

bool Scene_Load(const char *path)
{
    char *text = LoadFileText(path);
    if (!text) return false;
    Doc d = { 0 };
    ParseText(&d, text);
    UnloadFileText(text);
    DocResolve(&d);
    bool hasRoot = false;
    for (int i = 0; i < d.count && !hasRoot; i++) hasRoot = d.n[i].alive && d.par[i] < 0 && d.fileId[i] >= 0;
    if (!hasRoot) { DocFree(&d); return false; }
    Scene_Clear();
    // Ids: the file's nodes 0..n-1 in file order, then the prefab parts
    int *map = (int *)malloc(sizeof(int)*(d.count > 0 ? d.count : 1));
    if (!map) { DocFree(&d); return false; }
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
    DocFree(&d);
    char rel[OBJ_NAME];
    Scene_SetPath(Data_RelativePath(path, rel, sizeof(rel)) ? rel : GetFileName(path));
    return Scene_Root() >= 0;
}
