// sequence.c: timelines (.seq files) for cutscenes and scripted moments: the data and its text
// format, sampling, plays in a session, and the "seq" Lua table (timelines, plus Lua coroutine
// sequences that can be skipped). See engine.h.
#include "internal.h"
#include "script_internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

const char *const Seq_Extensions[1] = { ".seq" };
const char *const Seq_TrackNames[SEQ_TRACK_TYPES] = { "transform", "animation", "camera", "sound", "event", "visible", "property" };
const char *const Seq_TrackLabels[SEQ_TRACK_TYPES] = { "Transform", "Animation", "Camera", "Sound", "Event", "Visible", "Property" };
const char *const Seq_EaseNames[SEQ_EASES] = { "linear", "in", "out", "in_out", "step" };

#define SEQ_HEADER "open-road sequence"   // then the format version

// ----------------------------------------------------------------------------
// Data
// ----------------------------------------------------------------------------
Sequence *Seq_New(void)
{
    Sequence *s = (Sequence *)MemAlloc(sizeof(Sequence));
    if (s) s->length = 5;
    return s;
}

void Seq_Free(Sequence *s)
{
    if (!s) return;
    for (int i = 0; i < s->trackCount; i++) MemFree(s->tracks[i].keys);
    MemFree(s);
}

Sequence *Seq_Clone(const Sequence *s)
{
    if (!s) return NULL;
    Sequence *c = (Sequence *)MemAlloc(sizeof(Sequence));
    if (!c) return NULL;
    *c = *s;
    for (int i = 0; i < c->trackCount; i++)
    {
        SeqTrack *t = &c->tracks[i];
        t->keys = NULL;
        t->keyCap = 0;
        if (t->keyCount > 0)
        {
            t->keys = (SeqKey *)MemAlloc(sizeof(SeqKey)*(unsigned)t->keyCount);
            if (!t->keys) { t->keyCount = 0; continue; }
            memcpy(t->keys, s->tracks[i].keys, sizeof(SeqKey)*(size_t)t->keyCount);
            t->keyCap = t->keyCount;
        }
    }
    return c;
}

int Seq_AddTrack(Sequence *s, int type, const char *role)
{
    if (!s || s->trackCount >= SEQ_MAX_TRACKS || type < 0 || type >= SEQ_TRACK_TYPES) return -1;
    SeqTrack *t = &s->tracks[s->trackCount];
    memset(t, 0, sizeof(*t));
    t->type = type;
    snprintf(t->role, sizeof(t->role), "%s", role ? role : "");
    return s->trackCount++;
}

void Seq_RemoveTrack(Sequence *s, int t)
{
    if (!s || t < 0 || t >= s->trackCount) return;
    MemFree(s->tracks[t].keys);
    memmove(&s->tracks[t], &s->tracks[t + 1], sizeof(SeqTrack)*(size_t)(s->trackCount - t - 1));
    s->trackCount--;
}

void Seq_MoveTrack(Sequence *s, int t, int to)
{
    if (!s || t < 0 || t >= s->trackCount) return;
    to = to < 0 ? 0 : to >= s->trackCount ? s->trackCount - 1 : to;
    if (to == t) return;
    SeqTrack keep = s->tracks[t];
    if (to < t) memmove(&s->tracks[to + 1], &s->tracks[to], sizeof(SeqTrack)*(size_t)(t - to));
    else memmove(&s->tracks[t], &s->tracks[t + 1], sizeof(SeqTrack)*(size_t)(to - t));
    s->tracks[to] = keep;
}

SeqKey Seq_DefaultKey(int type, float time)
{
    SeqKey k = { 0 };
    k.time = time;
    k.ease = type == SEQ_CAMERA ? SEQ_EASE_IN_OUT : SEQ_EASE_LINEAR;
    k.scale = (Vector3){ 1, 1, 1 };
    k.volume = 1;
    k.flag = type != SEQ_ANIMATION;     // visible: shown; animation: play once
    if (type == SEQ_ANIMATION) k.duration = 0.2f;
    if (type == SEQ_EVENT) snprintf(k.text, sizeof(k.text), "event");
    return k;
}

static bool Grow(SeqTrack *t, int n)
{
    if (n <= t->keyCap) return true;
    int cap = t->keyCap ? t->keyCap*2 : 8;
    while (cap < n) cap *= 2;
    SeqKey *k = (SeqKey *)MemRealloc(t->keys, sizeof(SeqKey)*(unsigned)cap);
    if (!k) return false;
    t->keys = k;
    t->keyCap = cap;
    return true;
}

#define SAME_TIME(a, b) (fabsf((a) - (b)) < 1e-4f)

int Seq_AddKey(SeqTrack *t, const SeqKey *k)
{
    int i = 0;
    while (i < t->keyCount && t->keys[i].time < k->time && !SAME_TIME(t->keys[i].time, k->time)) i++;
    if (i < t->keyCount && SAME_TIME(t->keys[i].time, k->time)) { t->keys[i] = *k; return i; }
    if (!Grow(t, t->keyCount + 1)) return -1;
    memmove(&t->keys[i + 1], &t->keys[i], sizeof(SeqKey)*(size_t)(t->keyCount - i));
    t->keys[i] = *k;
    t->keyCount++;
    return i;
}

void Seq_RemoveKey(SeqTrack *t, int k)
{
    if (k < 0 || k >= t->keyCount) return;
    memmove(&t->keys[k], &t->keys[k + 1], sizeof(SeqKey)*(size_t)(t->keyCount - k - 1));
    t->keyCount--;
}

int Seq_ResortKey(SeqTrack *t, int k)
{
    if (k < 0 || k >= t->keyCount) return -1;
    SeqKey key = t->keys[k];
    while (k > 0 && t->keys[k - 1].time > key.time) { t->keys[k] = t->keys[k - 1]; k--; }
    while (k < t->keyCount - 1 && t->keys[k + 1].time < key.time) { t->keys[k] = t->keys[k + 1]; k++; }
    t->keys[k] = key;
    return k;
}

int Seq_KeyBefore(const SeqTrack *t, float time)
{
    int lo = 0, hi = t->keyCount - 1, found = -1;     // binary search: keys are sorted
    while (lo <= hi)
    {
        int mid = (lo + hi)/2;
        if (t->keys[mid].time <= time + 1e-5f) { found = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return found;
}

float Seq_LastKeyTime(const Sequence *s)
{
    float last = 0;
    for (int i = 0; i < s->trackCount; i++)
        if (s->tracks[i].keyCount) last = fmaxf(last, s->tracks[i].keys[s->tracks[i].keyCount - 1].time);
    return last;
}

// ----------------------------------------------------------------------------
// Sampling
// ----------------------------------------------------------------------------
float Seq_Ease(int ease, float x)
{
    x = Clamp(x, 0, 1);
    switch (ease)
    {
        case SEQ_EASE_IN: return x*x*x;
        case SEQ_EASE_OUT: { float u = 1 - x; return 1 - u*u*u; }
        case SEQ_EASE_IN_OUT: return x < 0.5f ? 4*x*x*x : 1 - powf(-2*x + 2, 3)/2;
        case SEQ_EASE_STEP: return x >= 1 ? 1.0f : 0.0f;
        default: return x;
    }
}

// The key before time and how far (eased) toward the next; false before the first key
static bool Segment(const SeqTrack *t, float time, int *i, float *u)
{
    int k = Seq_KeyBefore(t, time);
    if (k < 0) return false;
    *i = k;
    *u = 0;
    if (k + 1 < t->keyCount)
    {
        float a = t->keys[k].time, b = t->keys[k + 1].time;
        *u = Seq_Ease(t->keys[k].ease, b - a > 1e-6f ? (time - a)/(b - a) : 1);
    }
    return true;
}

static Vector3 CatmullRom(Vector3 p0, Vector3 p1, Vector3 p2, Vector3 p3, float u)
{
    float u2 = u*u, u3 = u2*u;
    Vector3 r;
    r.x = 0.5f*(2*p1.x + (-p0.x + p2.x)*u + (2*p0.x - 5*p1.x + 4*p2.x - p3.x)*u2 + (-p0.x + 3*p1.x - 3*p2.x + p3.x)*u3);
    r.y = 0.5f*(2*p1.y + (-p0.y + p2.y)*u + (2*p0.y - 5*p1.y + 4*p2.y - p3.y)*u2 + (-p0.y + 3*p1.y - 3*p2.y + p3.y)*u3);
    r.z = 0.5f*(2*p1.z + (-p0.z + p2.z)*u + (2*p0.z - 5*p1.z + 4*p2.z - p3.z)*u2 + (-p0.z + 3*p1.z - 3*p2.z + p3.z)*u3);
    return r;
}

bool Seq_SampleTransform(const SeqTrack *t, float time, Vector3 *pos, Vector3 *rot, Vector3 *scale)
{
    int i; float u;
    if (!t || t->type != SEQ_TRANSFORM || !Segment(t, time, &i, &u)) return false;
    const SeqKey *a = &t->keys[i], *b = i + 1 < t->keyCount ? &t->keys[i + 1] : a;
    if (t->smooth && b != a)
    {
        const SeqKey *p0 = i > 0 ? &t->keys[i - 1] : a, *p3 = i + 2 < t->keyCount ? &t->keys[i + 2] : b;
        *pos = CatmullRom(p0->pos, a->pos, b->pos, p3->pos, u);
    }
    else *pos = Vector3Lerp(a->pos, b->pos, u);
    *rot = Vector3Lerp(a->rot, b->rot, u);      // degrees, so keys can turn more than half a turn
    *scale = Vector3Lerp(a->scale, b->scale, u);
    return true;
}

bool Seq_SampleValue(const SeqTrack *t, float time, float v[4])
{
    int i; float u;
    if (!t || t->type != SEQ_PROPERTY || !Segment(t, time, &i, &u)) return false;
    const SeqKey *a = &t->keys[i], *b = i + 1 < t->keyCount ? &t->keys[i + 1] : a;
    for (int c = 0; c < 4; c++) v[c] = a->value[c] + (b->value[c] - a->value[c])*u;
    return true;
}

int Seq_FindNode(const char *name)
{
    if (!name || !name[0]) return -1;
    int cap = Scene_Capacity();
    for (int i = 0; i < cap; i++) { const Object *o = Scene_Get(i); if (o && strcmp(o->name, name) == 0) return i; }
    return -1;
}

SeqBase Seq_BaseOf(int id)
{
    const Object *o = Scene_Get(id);
    if (!o) return (SeqBase){ { 0, 0, 0 }, { 0, 0, 0 }, { 1, 1, 1 } };
    return (SeqBase){ o->pos, o->rot, o->scale };
}

static void SetProp(Object *o, const char *key, const float v[4])
{
    const PropDesc *p = NULL;
    void *at = Obj_FindProp(o, key, &p);
    if (!at || !p) return;
    switch (p->type)
    {
        case PT_FLOAT: *(float *)at = v[0]; break;
        case PT_INT: case PT_ENUM: *(int *)at = (int)floorf(v[0] + 0.5f); break;
        case PT_BOOL: *(bool *)at = v[0] >= 0.5f; break;
        case PT_VEC3: *(Vector3 *)at = (Vector3){ v[0], v[1], v[2] }; break;
        case PT_COLOR:
        {
            Color *c = (Color *)at;
            c->r = (unsigned char)Clamp(v[0] + 0.5f, 0, 255); c->g = (unsigned char)Clamp(v[1] + 0.5f, 0, 255);
            c->b = (unsigned char)Clamp(v[2] + 0.5f, 0, 255); c->a = (unsigned char)Clamp(v[3] + 0.5f, 0, 255);
            break;
        }
        default: break;
    }
}

void Seq_ApplyTrack(const SeqTrack *t, int actor, const SeqBase *base, float time)
{
    Object *o = Scene_Get(actor);
    if (!o || !t) return;
    if (t->type == SEQ_TRANSFORM)
    {
        Vector3 p, r, s;
        if (!Seq_SampleTransform(t, time, &p, &r, &s)) return;
        if (t->relative && base)
        {
            Matrix br = RotYXZ(base->rot);
            p = Vector3Add(base->pos, Vector3Transform(p, br));
            r = EulerYXZFromMatrix(MatrixMultiply(RotYXZ(r), br));     // degrees
            s = Vector3Multiply(base->scale, s);
        }
        o->pos = p; o->rot = r; o->scale = s;
    }
    else if (t->type == SEQ_PROPERTY)
    {
        float v[4];
        if (t->prop[0] && Seq_SampleValue(t, time, v)) SetProp(o, t->prop, v);
    }
    else if (t->type == SEQ_VISIBLE)
    {
        int k = Seq_KeyBefore(t, time);
        if (k >= 0) o->visible = t->keys[k].flag;
    }
}

// ----------------------------------------------------------------------------
// Text format: a header line, "length <seconds>", then "track ..." lines each followed by its
// "key ..." lines. Fields are name=value; a value with spaces is in double quotes.
// ----------------------------------------------------------------------------
typedef struct TextBuf { char *s; int len, cap; bool failed; } TextBuf;

static void Put(TextBuf *b, const char *fmt, ...)
{
    if (b->failed) return;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    if (b->len + n + 1 > b->cap)
    {
        int cap = b->cap ? b->cap*2 : 4096;
        while (cap < b->len + n + 1) cap *= 2;
        char *s = (char *)MemRealloc(b->s, (unsigned)cap);
        if (!s) { b->failed = true; return; }
        b->s = s; b->cap = cap;
    }
    memcpy(b->s + b->len, tmp, (size_t)n);
    b->len += n;
    b->s[b->len] = 0;
}

static void PutStr(TextBuf *b, const char *name, const char *v)
{
    char q[OBJ_NAME*2];
    int n = 0;
    for (const char *c = v; *c && n < (int)sizeof(q) - 2; c++) { if (*c == '"' || *c == '\\') q[n++] = '\\'; q[n++] = *c == '\n' ? ' ' : *c; }
    q[n] = 0;
    Put(b, " %s=\"%s\"", name, q);
}
static void PutVec(TextBuf *b, const char *name, Vector3 v) { Put(b, " %s=%.6g,%.6g,%.6g", name, v.x, v.y, v.z); }

char *Seq_ToText(const Sequence *s)
{
    TextBuf b = { 0 };
    Put(&b, "%s %d\nlength %.6g\n", SEQ_HEADER, Format_Version(FORMAT_SEQUENCE), s->length);
    for (int i = 0; i < s->trackCount; i++)
    {
        const SeqTrack *t = &s->tracks[i];
        Put(&b, "\ntrack %s", Seq_TrackNames[t->type]);
        if (t->role[0]) PutStr(&b, "role", t->role);
        if (t->type == SEQ_PROPERTY) PutStr(&b, "prop", t->prop);
        if (t->relative) Put(&b, " relative=1");
        if (t->smooth) Put(&b, " smooth=1");
        if (t->muted) Put(&b, " muted=1");
        Put(&b, "\n");
        for (int k = 0; k < t->keyCount; k++)
        {
            const SeqKey *key = &t->keys[k];
            Put(&b, "key %.6g", key->time);
            switch (t->type)
            {
                case SEQ_TRANSFORM:
                    PutVec(&b, "pos", key->pos); PutVec(&b, "rot", key->rot); PutVec(&b, "scale", key->scale);
                    Put(&b, " ease=%s", Seq_EaseNames[key->ease]);
                    break;
                case SEQ_ANIMATION: PutStr(&b, "clip", key->text); Put(&b, " fade=%.6g loop=%d", key->duration, key->flag); break;
                case SEQ_CAMERA: PutStr(&b, "camera", key->text); Put(&b, " blend=%.6g ease=%s", key->duration, Seq_EaseNames[key->ease]); break;
                case SEQ_SOUND:
                    PutStr(&b, "file", key->text); Put(&b, " volume=%.6g range=%.6g", key->volume, key->duration);
                    if (key->arg[0]) PutStr(&b, "bus", key->arg);
                    break;
                case SEQ_EVENT: PutStr(&b, "name", key->text); if (key->arg[0]) PutStr(&b, "arg", key->arg); break;
                case SEQ_VISIBLE: Put(&b, " shown=%d", key->flag); break;
                case SEQ_PROPERTY:
                    Put(&b, " value=%.6g,%.6g,%.6g,%.6g ease=%s", key->value[0], key->value[1], key->value[2], key->value[3], Seq_EaseNames[key->ease]);
                    break;
                default: break;
            }
            Put(&b, "\n");
        }
    }
    if (b.failed) { MemFree(b.s); return NULL; }
    return b.s;
}

// Next name=value field on the line; false at the end of it
static bool Field(const char **pp, char *name, int nameSize, char *val, int valSize)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || *p == '\n' || *p == '\r' || *p == '#') return false;
    int n = 0;
    while (*p && *p != '=' && !isspace((unsigned char)*p)) { if (n < nameSize - 1) name[n++] = *p; p++; }
    name[n] = 0;
    n = 0;
    if (*p == '=')
    {
        p++;
        if (*p == '"')
        {
            p++;
            while (*p && *p != '"' && *p != '\n')
            {
                if (*p == '\\' && p[1]) p++;
                if (n < valSize - 1) val[n++] = *p;
                p++;
            }
            if (*p == '"') p++;
        }
        else while (*p && !isspace((unsigned char)*p)) { if (n < valSize - 1) val[n++] = *p; p++; }
    }
    val[n] = 0;
    *pp = p;
    return true;
}

static int Named(const char *v, const char *const *names, int n)
{
    for (int i = 0; i < n; i++) if (strcmp(v, names[i]) == 0) return i;
    return -1;
}

static Vector3 ParseVec(const char *v)
{
    Vector3 r = { 0 };
    sscanf(v, "%f,%f,%f", &r.x, &r.y, &r.z);
    return r;
}

Sequence *Seq_Parse(const char *text, char *err, int errSize)
{
    if (err && errSize) err[0] = 0;
    if (!text || strncmp(text, "open-road sequence", 18) != 0)
    {
        if (err) snprintf(err, (size_t)errSize, "not a sequence file (the first line should be '%s %d')", SEQ_HEADER, Format_Version(FORMAT_SEQUENCE));
        return NULL;
    }
    int version = 1;                                        // "open-road sequence" alone: the first format
    if (text[18] == ' ' || text[18] == '\t') version = atoi(text + 19);
    if (!Format_Readable(FORMAT_SEQUENCE, version, NULL, err, errSize)) return NULL;
    Sequence *s = Seq_New();
    if (!s) { if (err) snprintf(err, (size_t)errSize, "out of memory"); return NULL; }
    SeqTrack *t = NULL;
    int lineNo = 1;
    for (const char *line = strchr(text, '\n'); line; line = strchr(line, '\n'))
    {
        line++;
        lineNo++;
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r' || *p == '#') continue;
        char word[16] = { 0 };
        int n = 0;
        while (*p && !isspace((unsigned char)*p) && n < 15) word[n++] = *p++;
        char name[24], val[OBJ_NAME*2];
        if (strcmp(word, "length") == 0) s->length = fmaxf((float)atof(p), 0.01f);
        else if (strcmp(word, "track") == 0)
        {
            while (*p == ' ') p++;
            char type[24] = { 0 };
            n = 0;
            while (*p && !isspace((unsigned char)*p) && n < 23) type[n++] = *p++;
            int ty = Named(type, Seq_TrackNames, SEQ_TRACK_TYPES);
            if (ty < 0) { if (err) snprintf(err, (size_t)errSize, "line %d: unknown track type '%s'", lineNo, type); Seq_Free(s); return NULL; }
            int ti = Seq_AddTrack(s, ty, "");
            if (ti < 0) { if (err) snprintf(err, (size_t)errSize, "line %d: more than %d tracks", lineNo, SEQ_MAX_TRACKS); Seq_Free(s); return NULL; }
            t = &s->tracks[ti];
            while (Field(&p, name, sizeof(name), val, sizeof(val)))
            {
                if (strcmp(name, "role") == 0) snprintf(t->role, sizeof(t->role), "%.47s", val);
                else if (strcmp(name, "prop") == 0) snprintf(t->prop, sizeof(t->prop), "%.47s", val);
                else if (strcmp(name, "relative") == 0) t->relative = atoi(val) != 0;
                else if (strcmp(name, "smooth") == 0) t->smooth = atoi(val) != 0;
                else if (strcmp(name, "muted") == 0) t->muted = atoi(val) != 0;
            }
        }
        else if (strcmp(word, "key") == 0)
        {
            if (!t) { if (err) snprintf(err, (size_t)errSize, "line %d: a key before any track", lineNo); Seq_Free(s); return NULL; }
            SeqKey k = Seq_DefaultKey(t->type, (float)atof(p));
            while (*p == ' ') p++;
            while (*p && !isspace((unsigned char)*p)) p++;     // the time
            while (Field(&p, name, sizeof(name), val, sizeof(val)))
            {
                if (strcmp(name, "pos") == 0) k.pos = ParseVec(val);
                else if (strcmp(name, "rot") == 0) k.rot = ParseVec(val);
                else if (strcmp(name, "scale") == 0) k.scale = ParseVec(val);
                else if (strcmp(name, "value") == 0) sscanf(val, "%f,%f,%f,%f", &k.value[0], &k.value[1], &k.value[2], &k.value[3]);
                else if (strcmp(name, "ease") == 0) { int e = Named(val, Seq_EaseNames, SEQ_EASES); k.ease = e < 0 ? SEQ_EASE_LINEAR : e; }
                else if (strcmp(name, "fade") == 0 || strcmp(name, "blend") == 0 || strcmp(name, "range") == 0) k.duration = (float)atof(val);
                else if (strcmp(name, "volume") == 0) k.volume = (float)atof(val);
                else if (strcmp(name, "loop") == 0 || strcmp(name, "shown") == 0) k.flag = atoi(val) != 0;
                else if (strcmp(name, "clip") == 0 || strcmp(name, "camera") == 0 || strcmp(name, "file") == 0 || strcmp(name, "name") == 0)
                    snprintf(k.text, sizeof(k.text), "%.47s", val);
                else if (strcmp(name, "arg") == 0 || strcmp(name, "bus") == 0) snprintf(k.arg, sizeof(k.arg), "%.47s", val);
            }
            if (Seq_AddKey(t, &k) < 0) { if (err) snprintf(err, (size_t)errSize, "out of memory"); Seq_Free(s); return NULL; }
        }
        else { if (err) snprintf(err, (size_t)errSize, "line %d: unknown line '%s'", lineNo, word); Seq_Free(s); return NULL; }
    }
    return s;
}

Sequence *Seq_Load(const char *rel, char *err, int errSize)
{
    const char *full = Data_Path(rel);
    if (!Data_FileExists(full)) { if (err) snprintf(err, (size_t)errSize, "no file '%s'", rel); return NULL; }
    char *text = LoadFileText(full);
    if (!text) { if (err) snprintf(err, (size_t)errSize, "cannot read '%s'", rel); return NULL; }
    char why[200];
    Sequence *s = Seq_Parse(text, why, sizeof(why));
    UnloadFileText(text);
    if (!s && err) snprintf(err, (size_t)errSize, "%s: %s", rel, why);
    return s;
}

bool Seq_Save(const Sequence *s, const char *rel)
{
    char *text = Seq_ToText(s);
    if (!text) return false;
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s", Data_Path(rel));
    const char *dir = GetDirectoryPath(full);
    if (dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    bool ok = SaveFileText(full, text);
    MemFree(text);
    return ok;
}

// ----------------------------------------------------------------------------
// Plays
// ----------------------------------------------------------------------------
#define MAX_BINDINGS 32
#define MAX_PENDING  128

typedef struct SeqRun {
    bool used;
    int gen;
    Sequence *seq;              // its own copy
    SeqPlayOptions opt;
    float t;
    bool paused, cameraSwitched;
    int prevCamera;
    int actor[SEQ_MAX_TRACKS];
    SeqBase base[SEQ_MAX_TRACKS];
    int next[SEQ_MAX_TRACKS];   // discrete tracks: the first key not yet crossed
    int bindCount;
    char roles[MAX_BINDINGS][OBJ_NAME];
    int nodes[MAX_BINDINGS];
} SeqRun;

typedef struct Pending { int h, actor; bool skipped, finish; char name[OBJ_NAME], arg[OBJ_NAME]; } Pending;

static SeqRun runs[SEQ_MAX_PLAYING];
static Pending pending[MAX_PENDING];
static int pendingCount;
static void (*listener)(int h, const char *name, const char *arg, bool skipped);
static lua_State *seqL;                 // the session state the dispatch ref belongs to
static int dispatchRef = LUA_NOREF;

void Seq_SetListener(void (*fn)(int h, const char *name, const char *arg, bool skipped)) { listener = fn; }

SeqPlayOptions Seq_DefaultOptions(void) { return (SeqPlayOptions){ .speed = 1, .restoreCamera = true, .blendOut = 0.5f, .skipAction = -1 }; }

static int Handle(int slot) { return slot | (runs[slot].gen << 6); }
static SeqRun *Run(int h)
{
    if (h < 0) return NULL;
    int slot = h & 63;
    if (slot >= SEQ_MAX_PLAYING || !runs[slot].used || runs[slot].gen != (h >> 6)) return NULL;
    return &runs[slot];
}

static int Resolve(const SeqRun *r, const char *role)
{
    if (!role || !role[0]) return -1;
    for (int i = 0; i < r->bindCount; i++) if (strcmp(r->roles[i], role) == 0) return Scene_Get(r->nodes[i]) ? r->nodes[i] : -1;
    return Seq_FindNode(role);
}

static void Queue(int h, int actor, const char *name, const char *arg, bool skipped, bool finish)
{
    if (pendingCount >= MAX_PENDING) { TraceLog(LOG_WARNING, "SEQ: too many events at once: '%s' dropped", name ? name : "finish"); return; }
    Pending *p = &pending[pendingCount++];
    p->h = h; p->actor = actor; p->skipped = skipped; p->finish = finish;
    snprintf(p->name, sizeof(p->name), "%s", name ? name : "");
    snprintf(p->arg, sizeof(p->arg), "%s", arg ? arg : "");
}

static float EaseFnLinear(float x) { return Seq_Ease(SEQ_EASE_LINEAR, x); }
static float EaseFnIn(float x) { return Seq_Ease(SEQ_EASE_IN, x); }
static float EaseFnOut(float x) { return Seq_Ease(SEQ_EASE_OUT, x); }
static float EaseFnInOut(float x) { return Seq_Ease(SEQ_EASE_IN_OUT, x); }
static float EaseFnStep(float x) { return Seq_Ease(SEQ_EASE_STEP, x); }
static float (*const easeFns[SEQ_EASES])(float) = { EaseFnLinear, EaseFnIn, EaseFnOut, EaseFnInOut, EaseFnStep };

// Discrete keys of track i crossed up to time; skipping: only the last of each kind matters, no sounds
static void Cross(SeqRun *r, int i, float time, bool skipping)
{
    const SeqTrack *t = &r->seq->tracks[i];
    int first = r->next[i], last = first;
    while (last < t->keyCount && t->keys[last].time <= time + 1e-5f) last++;
    if (last == first) return;
    r->next[i] = last;
    if (t->muted) return;
    int h = Handle((int)(r - runs)), actor = r->actor[i];
    const SeqKey *end = &t->keys[last - 1];
    switch (t->type)
    {
        case SEQ_ANIMATION:
            if (actor < 0) break;
            if (skipping) { Anim_Play(actor, end->text, 0, end->flag); Anim_SetTime(actor, time - end->time); }
            else for (int k = first; k < last; k++) Anim_Play(actor, t->keys[k].text, t->keys[k].duration, t->keys[k].flag);
            break;
        case SEQ_CAMERA:
        {
            int cam = Resolve(r, end->text);
            if (cam < 0 || !CAMERA_RIG_DATA(Scene_Get(cam))) { TraceLog(LOG_WARNING, "SEQ: no Camera node for camera role '%s'", end->text); break; }
            if (!r->cameraSwitched) { r->cameraSwitched = true; r->prevCamera = Camera_Active(); }
            Camera_Activate(cam, skipping ? 0 : end->duration, easeFns[end->ease % SEQ_EASES]);
            break;
        }
        case SEQ_SOUND:
            if (skipping) break;
            for (int k = first; k < last; k++)
            {
                const SeqKey *key = &t->keys[k];
                if (!key->text[0]) continue;
                Vector3 at = actor >= 0 ? Scene_WorldPos(actor) : (Vector3){ 0 };
                bool spatial = actor >= 0 && key->duration > 0;
                int bus = Audio_BusIndex(key->arg);
                if (bus < 0) { TraceLog(LOG_WARNING, "SEQ: no audio bus named '%s' (playing on master)", key->arg); bus = 0; }
                Audio_PlayOneShotOn(key->text, bus, key->volume, 1, spatial ? &at : NULL, key->duration);
            }
            break;
        case SEQ_EVENT:
            for (int k = first; k < last; k++) Queue(h, actor, t->keys[k].text, t->keys[k].arg, skipping, false);
            break;
        case SEQ_VISIBLE:
            if (actor >= 0) Scene_Get(actor)->visible = end->flag;
            break;
        default: break;
    }
}

// Moves the playhead to time: crosses the keys on the way, then the blended tracks take their values
static void Advance(SeqRun *r, float time, bool skipping)
{
    r->t = time;
    for (int i = 0; i < r->seq->trackCount; i++)
    {
        const SeqTrack *t = &r->seq->tracks[i];
        if (t->type == SEQ_TRANSFORM || t->type == SEQ_PROPERTY)
        {
            if (!t->muted && r->actor[i] >= 0) Seq_ApplyTrack(t, r->actor[i], &r->base[i], time);
        }
        else Cross(r, i, time, skipping);
    }
}

static void Finish(SeqRun *r, bool skipped, bool notify)
{
    int h = Handle((int)(r - runs));
    if (r->cameraSwitched && r->opt.restoreCamera && (r->prevCamera < 0 || Scene_Get(r->prevCamera)))
        Camera_Activate(r->prevCamera, skipped ? 0 : r->opt.blendOut, EaseFnInOut);
    Seq_Free(r->seq);
    r->seq = NULL;
    r->used = false;
    r->gen = (r->gen + 1) & 0xFFFFF;
    if (notify) Queue(h, -1, NULL, NULL, skipped, true);
}

int Seq_PlayData(const Sequence *s, const char *const *roles, const int *nodes, int bindCount, const SeqPlayOptions *opt)
{
    if (!s) return -1;
    int slot = -1;
    for (int i = 0; i < SEQ_MAX_PLAYING; i++) if (!runs[i].used) { slot = i; break; }
    if (slot < 0) { TraceLog(LOG_WARNING, "SEQ: more than %d sequences playing", SEQ_MAX_PLAYING); return -1; }
    SeqRun *r = &runs[slot];
    int gen = r->gen;
    memset(r, 0, sizeof(*r));
    r->gen = gen;
    r->seq = Seq_Clone(s);
    if (!r->seq) return -1;
    r->used = true;
    r->opt = opt ? *opt : Seq_DefaultOptions();
    if (r->opt.speed <= 0) r->opt.speed = 1;
    r->prevCamera = -1;
    r->bindCount = bindCount < MAX_BINDINGS ? bindCount : MAX_BINDINGS;
    for (int i = 0; i < r->bindCount; i++) { snprintf(r->roles[i], OBJ_NAME, "%s", roles[i]); r->nodes[i] = nodes[i]; }
    for (int i = 0; i < r->seq->trackCount; i++)
    {
        r->actor[i] = Resolve(r, r->seq->tracks[i].role);
        r->base[i] = Seq_BaseOf(r->actor[i]);
        if (r->seq->tracks[i].role[0] && r->actor[i] < 0)
            TraceLog(LOG_WARNING, "SEQ: no node for role '%s' (bind it, or name a node so)", r->seq->tracks[i].role);
    }
    Advance(r, 0, false);       // keys at 0 act at once
    return Handle(slot);
}

int Seq_Play(const char *rel, const char *const *roles, const int *nodes, int bindCount, const SeqPlayOptions *opt, char *err, int errSize)
{
    Sequence *s = Seq_Load(rel, err, errSize);
    if (!s) return -1;
    int h = Seq_PlayData(s, roles, nodes, bindCount, opt);
    Seq_Free(s);
    if (h < 0 && err) snprintf(err, (size_t)errSize, "too many sequences playing (%d)", SEQ_MAX_PLAYING);
    return h;
}

bool Seq_Playing(int h) { return Run(h) != NULL; }
float Seq_Time(int h) { SeqRun *r = Run(h); return r ? r->t : 0; }
float Seq_Length(int h) { SeqRun *r = Run(h); return r ? r->seq->length : 0; }
int Seq_Actor(int h, const char *role) { SeqRun *r = Run(h); return r ? Resolve(r, role) : -1; }
void Seq_SetPaused(int h, bool paused) { SeqRun *r = Run(h); if (r) r->paused = paused; }
void Seq_SetSpeed(int h, float speed) { SeqRun *r = Run(h); if (r && speed > 0) r->opt.speed = speed; }
void Seq_Stop(int h) { SeqRun *r = Run(h); if (r) Finish(r, false, false); }

void Seq_Skip(int h)
{
    SeqRun *r = Run(h);
    if (!r) return;
    Advance(r, r->seq->length, true);
    Finish(r, true, true);
}

void Seq_Seek(int h, float time)
{
    SeqRun *r = Run(h);
    if (!r) return;
    time = Clamp(time, 0, r->seq->length);
    if (time >= r->t) { Advance(r, time, true); return; }
    for (int i = 0; i < r->seq->trackCount; i++)        // back: keys after time may cross again, nothing fires now
    {
        const SeqTrack *t = &r->seq->tracks[i];
        r->next[i] = Seq_KeyBefore(t, time) + 1;
        if (!t->muted && r->actor[i] >= 0) Seq_ApplyTrack(t, r->actor[i], &r->base[i], time);
    }
    r->t = time;
}

int Seq_PlayingCount(void)
{
    int n = 0;
    for (int i = 0; i < SEQ_MAX_PLAYING; i++) if (runs[i].used) n++;
    return n;
}

void Seq_SkipAll(void) { for (int i = 0; i < SEQ_MAX_PLAYING; i++) if (runs[i].used) Seq_Skip(Handle(i)); }

static void Dispatch(void)
{
    // Events go out here, between updates, so skipping from a script never calls scripts back mid-call
    for (int i = 0; i < pendingCount; i++)
    {
        Pending p = pending[i];
        if (listener) listener(p.h, p.finish ? NULL : p.name, p.arg, p.skipped);
        if (!p.finish && p.actor >= 0) Script_CallHookStrings(p.actor, "on_sequence_event", p.name, p.arg);
        lua_State *S = Script_State();
        if (S && S == seqL && dispatchRef != LUA_NOREF)
        {
            lua_rawgeti(S, LUA_REGISTRYINDEX, dispatchRef);
            lua_pushinteger(S, p.h);
            lua_pushstring(S, p.finish ? "finish" : "event");
            lua_pushstring(S, p.name);
            lua_pushstring(S, p.arg);
            lua_pushboolean(S, p.skipped);
            if (lua_pcall(S, 5, 0, 0) != LUA_OK)
            {
                char msg[512];
                snprintf(msg, sizeof(msg), "%.400s (in a sequence callback)", lua_tostring(S, -1));
                Script_ReportError(-1, msg);
                lua_pop(S, 1);
            }
        }
    }
    pendingCount = 0;
}

void Seq_Update(float dt, float realDt)
{
    for (int i = 0; i < SEQ_MAX_PLAYING; i++)
    {
        SeqRun *r = &runs[i];
        if (!r->used) continue;
        if (r->opt.skipAction >= 0 && Input_ActionPressed(r->opt.skipAction)) { Seq_Skip(Handle(i)); continue; }
        if (r->paused) continue;
        float t = r->t + (r->opt.realTime ? realDt : dt)*r->opt.speed;
        if (t >= r->seq->length) { Advance(r, r->seq->length, false); Finish(r, false, true); }
        else Advance(r, t, false);
    }
    Dispatch();
}

void Seq_StopAll(void)
{
    for (int i = 0; i < SEQ_MAX_PLAYING; i++)
        if (runs[i].used) { Seq_Free(runs[i].seq); runs[i].seq = NULL; runs[i].used = false; runs[i].gen = (runs[i].gen + 1) & 0xFFFFF; }
    pendingCount = 0;
    seqL = NULL;
    dispatchRef = LUA_NOREF;
}

// ----------------------------------------------------------------------------
// Lua API: seq
// ----------------------------------------------------------------------------
static int LPlay(lua_State *S)          // C.play(path, bindings, opts) -> handle | nil, err
{
    const char *path = luaL_checkstring(S, 1);
    const char *roles[MAX_BINDINGS];
    int nodes[MAX_BINDINGS], n = 0;
    char names[MAX_BINDINGS][OBJ_NAME];
    if (lua_istable(S, 2))
    {
        lua_pushnil(S);
        while (lua_next(S, 2) && n < MAX_BINDINGS)
        {
            if (lua_type(S, -2) == LUA_TSTRING)
            {
                int id = lua_type(S, -1) == LUA_TSTRING ? Seq_FindNode(lua_tostring(S, -1)) : Script_ToNode(S, -1);
                if (id >= 0) { snprintf(names[n], OBJ_NAME, "%s", lua_tostring(S, -2)); roles[n] = names[n]; nodes[n] = id; n++; }
            }
            lua_pop(S, 1);
        }
    }
    SeqPlayOptions o = Seq_DefaultOptions();
    if (lua_istable(S, 3))
    {
        lua_getfield(S, 3, "speed"); if (lua_isnumber(S, -1)) o.speed = (float)lua_tonumber(S, -1); lua_pop(S, 1);
        lua_getfield(S, 3, "real_time"); o.realTime = lua_toboolean(S, -1); lua_pop(S, 1);
        lua_getfield(S, 3, "restore_camera"); if (!lua_isnil(S, -1)) o.restoreCamera = lua_toboolean(S, -1); lua_pop(S, 1);
        lua_getfield(S, 3, "blend_out"); if (lua_isnumber(S, -1)) o.blendOut = (float)lua_tonumber(S, -1); lua_pop(S, 1);
        lua_getfield(S, 3, "skip_action");
        if (lua_isstring(S, -1))
        {
            o.skipAction = Input_ActionIndex(lua_tostring(S, -1));
            if (o.skipAction < 0) return luaL_error(S, "seq.play: no input action named '%s' (skip_action)", lua_tostring(S, -1));
        }
        lua_pop(S, 1);
    }
    char err[256];
    int h = Seq_Play(path, roles, nodes, n, &o, err, sizeof(err));
    if (h < 0) { lua_pushnil(S); lua_pushstring(S, err); return 2; }
    lua_pushinteger(S, h);
    return 1;
}
static int LPlaying(lua_State *S) { lua_pushboolean(S, Seq_Playing((int)luaL_checkinteger(S, 1))); return 1; }
static int LTime(lua_State *S) { lua_pushnumber(S, Seq_Time((int)luaL_checkinteger(S, 1))); return 1; }
static int LLength(lua_State *S) { lua_pushnumber(S, Seq_Length((int)luaL_checkinteger(S, 1))); return 1; }
static int LSkip(lua_State *S) { Seq_Skip((int)luaL_checkinteger(S, 1)); return 0; }
static int LStop(lua_State *S) { Seq_Stop((int)luaL_checkinteger(S, 1)); return 0; }
static int LPause(lua_State *S) { Seq_SetPaused((int)luaL_checkinteger(S, 1), lua_toboolean(S, 2)); return 0; }
static int LSeek(lua_State *S) { Seq_Seek((int)luaL_checkinteger(S, 1), (float)luaL_checknumber(S, 2)); return 0; }
static int LSpeed(lua_State *S) { Seq_SetSpeed((int)luaL_checkinteger(S, 1), (float)luaL_checknumber(S, 2)); return 0; }
static int LActor(lua_State *S) { Script_PushNode(S, Seq_Actor((int)luaL_checkinteger(S, 1), luaL_checkstring(S, 2))); return 1; }
static int LCount(lua_State *S) { lua_pushinteger(S, Seq_PlayingCount()); return 1; }
static int LSkipAll(lua_State *S) { (void)S; Seq_SkipAll(); return 0; }

static const char *seqPrelude =
    "local C = ...\n"
    "local live = {}         -- timeline handles by id, for their callbacks\n"
    "local groups = {}       -- Lua sequences (seq.run) not finished\n"
    "local function own(h) local g = task._group(); if g then g.children[#g.children + 1] = h end end\n"
    "\n"
    "local T = {}\n"
    "T.__index = T\n"
    "T.__name = 'sequence'\n"
    "T.__tostring = function(h) return 'sequence ' .. h.path .. (C.playing(h.id) and ' (playing)' or ' (done)') end\n"
    "function T:done() return not C.playing(self.id) end\n"
    "function T:playing() return C.playing(self.id) end\n"
    "function T:skip() C.skip(self.id) end\n"
    "function T:stop() C.stop(self.id); live[self.id] = nil end\n"
    "function T:pause() C.pause(self.id, true) end\n"
    "function T:resume() C.pause(self.id, false) end\n"
    "function T:time() return C.time(self.id) end\n"
    "function T:length() return C.length(self.id) end\n"
    "function T:seek(t) C.seek(self.id, t) end\n"
    "function T:set_speed(s) C.speed(self.id, s) end\n"
    "function T:actor(role) return C.actor(self.id, role) end\n"
    "\n"
    "seq = {}\n"
    "function seq.play(path, bindings, opts)\n"
    "    if type(path) ~= 'string' then error('seq.play: expected the path of a .seq file, got ' .. type(path), 2) end\n"
    "    if bindings ~= nil and type(bindings) ~= 'table' then error('seq.play: bindings must be a table of role = node', 2) end\n"
    "    if opts ~= nil and type(opts) ~= 'table' then error('seq.play: options must be a table', 2) end\n"
    "    opts = opts or {}\n"
    "    local id, err = C.play(path, bindings, opts)\n"
    "    if not id then error('seq.play: ' .. err, 2) end\n"
    "    local h = setmetatable({ id = id, path = path, opts = opts }, T)\n"
    "    live[id] = h\n"
    "    own(h)\n"
    "    return h\n"
    "end\n"
    "\n"
    "local G = {}\n"
    "G.__index = G\n"
    "G.__name = 'sequence'\n"
    "G.__tostring = function(g) return g:done() and 'sequence (done)' or 'sequence (running)' end\n"
    "local function finish(g, skipped)\n"
    "    if g.finished then return end\n"
    "    g.finished = true; g.skipped = skipped; groups[g] = nil\n"
    "    if g.opts.on_finish then g.opts.on_finish(g, skipped) end\n"
    "end\n"
    "function G:done() return self.finished or (self.main ~= nil and self.main:done()) end\n"
    "function G:playing() return not self:done() end\n"
    "function G:skip()\n"
    "    if self:done() then return end\n"
    "    task._cancel_group(self)\n"
    "    for _, c in ipairs(self.children) do c:skip() end\n"
    "    if self.opts.on_skip then self.opts.on_skip(self) end\n"
    "    finish(self, true)\n"
    "end\n"
    "function G:stop()\n"
    "    if self:done() then return end\n"
    "    task._cancel_group(self)\n"
    "    for _, c in ipairs(self.children) do c:stop() end\n"
    "    self.finished = true; groups[self] = nil\n"
    "end\n"
    "function seq.run(fn, opts)\n"
    "    if type(fn) ~= 'function' then error('seq.run: expected a function, got ' .. type(fn), 2) end\n"
    "    if opts ~= nil and type(opts) ~= 'table' then error('seq.run: options must be a table', 2) end\n"
    "    local g = setmetatable({ children = {}, opts = opts or {}, finished = false, skipped = false }, G)\n"
    "    own(g)\n"
    "    groups[g] = true\n"
    "    g.main = task._start_in(g, function() fn(g); finish(g, false) end)\n"
    "    local action = g.opts.skip_action\n"
    "    if action and not g:done() then\n"
    "        task._start_in(nil, function()\n"
    "            while not g:done() do\n"
    "                if input.action_pressed(action) then g:skip() end\n"
    "                wait()\n"
    "            end\n"
    "        end)\n"
    "    end\n"
    "    return g\n"
    "end\n"
    "function seq.active()\n"
    "    local n = C.count()\n"
    "    for g in pairs(groups) do if not g:done() then n = n + 1 end end\n"
    "    return n\n"
    "end\n"
    "function seq.skip_all()\n"
    "    local list = {}\n"
    "    for g in pairs(groups) do list[#list + 1] = g end\n"
    "    for _, g in ipairs(list) do g:skip() end\n"
    "    C.skip_all()\n"
    "end\n"
    "\n"
    "return function(id, kind, name, arg, skipped)\n"
    "    local h = live[id]\n"
    "    if not h then return end\n"
    "    if kind == 'event' then\n"
    "        if h.opts.on_event then h.opts.on_event(name, arg, h, skipped) end\n"
    "    else\n"
    "        live[id] = nil\n"
    "        if h.opts.on_finish then h.opts.on_finish(h, skipped) end\n"
    "    end\n"
    "end\n";

void Seq_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "play", LPlay }, { "playing", LPlaying }, { "time", LTime }, { "length", LLength },
        { "skip", LSkip }, { "stop", LStop }, { "pause", LPause }, { "seek", LSeek }, { "speed", LSpeed }, { "actor", LActor },
        { "count", LCount }, { "skip_all", LSkipAll }, { NULL, NULL } };
    if (luaL_loadbuffer(S, seqPrelude, strlen(seqPrelude), "=seq") != LUA_OK)
    {
        TraceLog(LOG_ERROR, "SEQ: prelude: %s", lua_tostring(S, -1));
        lua_pop(S, 1);
        return;
    }
    luaL_newlib(S, fns);
    if (lua_pcall(S, 1, 1, 0) != LUA_OK)
    {
        TraceLog(LOG_ERROR, "SEQ: prelude: %s", lua_tostring(S, -1));
        lua_pop(S, 1);
        return;
    }
    seqL = S;
    dispatchRef = luaL_ref(S, LUA_REGISTRYINDEX);
}
