// Scene and prefab files: the text format (writing nodes and properties, parsing files)
#include "prefab_internal.h"

// ----------------------------------------------------------------------------
// Text output (to a growing string; files are written from it in one go)
// ----------------------------------------------------------------------------

void Text_Outf(Out *o, const char *fmt, ...)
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

bool Text_WriteOut(const char *path, const Out *o)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    if (o->len) fwrite(o->s, 1, o->len, f);
    fclose(f);
    return true;
}

void Text_FullPath(const char *rel, char *out, int size) { snprintf(out, size, "%s/%.*s", Data_Dir(), OBJ_NAME, rel); }

// ----------------------------------------------------------------------------
// Properties
// ----------------------------------------------------------------------------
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
bool Text_PropSame(const PropDesc *p, const void *a, const void *b)
{
    return FieldSame(p, (const char *)a + p->offset, (const char *)b + p->offset);
}

// The same for a property of component type: per-data properties (PROP_PARAM) are matched by key,
// since b may hold its parameters elsewhere, or not have this one at all
bool Text_CompPropSame(int type, const PropDesc *p, const void *a, const void *b)
{
    if (!(p->flags & PROP_PARAM)) return Text_PropSame(p, a, b);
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
    Text_Outf(o, "%s = ", p->key);
    switch (p->type)
    {
        case PT_FLOAT: Text_Outf(o, "%.6g\n", *(const float *)f); break;
        case PT_INT: case PT_ENUM: Text_Outf(o, "%d\n", *(const int *)f); break;
        case PT_BOOL: Text_Outf(o, "%s\n", *(const bool *)f ? "true" : "false"); break;
        case PT_VEC3: { const Vector3 *v = (const Vector3 *)f; Text_Outf(o, "%.6g %.6g %.6g\n", v->x, v->y, v->z); } break;
        case PT_COLOR: { const Color *c = (const Color *)f; Text_Outf(o, "%d %d %d %d\n", c->r, c->g, c->b, c->a); } break;
        case PT_STRING: case PT_FILE: Text_Outf(o, "\"%.*s\"\n", OBJ_NAME, f); break;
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
        if (base && (type >= 0 ? Text_CompPropSame(type, p, data, base) : Text_PropSame(p, data, base))) continue;
        if (o) WriteProp(o, p, data);
        w++;
    }
    return w;
}

// Class properties, base classes first
int Text_WriteClassProps(Out *o, const Object *obj, int cls, const Object *base, const char *skip)
{
    if (cls < 0) return 0;
    const ClassInfo *ci = Scene_Class(cls);
    int w = Text_WriteClassProps(o, obj, ci->parent, base, skip);
    return w + WriteProps(o, ci->props, ci->propCount, obj, base, skip, -1);
}

// Component sections. base NULL: all of them in full. Otherwise only the properties that
// differ from base's component of the same type; components base lacks are written in full.
int Text_WriteComps(Out *o, const Object *obj, const Object *base)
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
        Text_Outf(o, "[component type=\"%s\"]\n", ci->name);
        WriteProps(o, props, np, obj->comps[k].data, bd, NULL, type);
        w += bd ? n : (n > 0 ? n : 1);
    }
    return w;
}

// ----------------------------------------------------------------------------
// Parsed documents: nodes read from text, before they are put into the scene
// ----------------------------------------------------------------------------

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

void Text_DocFree(Doc *d)
{
    for (int i = 0; i < d->count; i++) Obj_Release(&d->n[i]);
    free(d->n); free(d->fileId); free(d->par); free(d->owner); free(d->parIsFile);
    memset(d, 0, sizeof(Doc));
}

// ----------------------------------------------------------------------------
// Reading
// ----------------------------------------------------------------------------
// field: the property's own address
void Text_ReadProp(void *field, const PropDesc *p, const char *val)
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
    Template *t = prefab[0] ? Prefab_GetTemplate(prefab, d->depth + 1) : NULL;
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

// Keys a component had before they were renamed (they clashed with another component's on the same
// node, so node.<key> in Lua and prefab overrides reached only one of them): read into the new key
static const struct { int comp; const char *old, *now; } renamedKeys[] = {
    { COMP_FOOT_IK, "step_height", "foot_step_height" },      // CharacterController has step_height
    { COMP_FOOT_IK, "max_slope", "foot_max_slope" },          // and max_slope
};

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
        p = Props_Find(props, n, key);
        for (size_t r = 0; !p && r < sizeof(renamedKeys)/sizeof(renamedKeys[0]); r++)
            if (renamedKeys[r].comp == comp && strcmp(renamedKeys[r].old, key) == 0) p = Props_Find(props, n, renamedKeys[r].now);
        if (p && data) field = data + p->offset;
    }
    else field = Obj_FindProp(cur, key, &p);
    if (p && field) Text_ReadProp(field, p, val);
}

void Text_Parse(Doc *d, char *text)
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
            char path[PART_PATH_MAX];
            ReadQuoted(line, "path=\"", path, sizeof(path));
            cur = inst >= 0 ? FindPart(d, inst, path) : -1;
            if (inst >= 0 && cur < 0) TraceLog(LOG_WARNING, "SCENE: '%s' has no part '%s'; its overrides are dropped", d->n[inst].prefab, path);
            comp = -1; skip = false;
        }
        else if (strncmp(line, "[scene", 6) == 0)
        {
            const char *f = strstr(line, "format=");
            d->format = f ? atoi(f + 7) : 1;
            if (!Format_Readable(FORMAT_SCENE, d->format, NULL, NULL, 0)) return;     // the caller reports it
        }
        else if (strncmp(line, "[component", 10) == 0) { if (cur >= 0) { comp = ReadComponentHeader(&d->n[cur], line); skip = comp < 0; } }
        else if (cur >= 0 && !skip && *line && *line != ';' && *line != '[') ReadPropLine(&d->n[cur], comp, line);
        line = next;
    }
}

// File ids in par -> indices into n
void Text_DocResolve(Doc *d)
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

