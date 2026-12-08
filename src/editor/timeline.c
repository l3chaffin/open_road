// timeline.c: the Timeline dock. Edits one sequence (.seq) at a time against the open scene: tracks
// down the left, keys along time, the selected key's or track's fields on the right. While the
// Timeline shows, the scene takes the sequence's pose at the playhead (the actors' own values come
// back when it hides, before saving and before playing), and the viewport can look through the
// sequence's camera. Undo here is the Timeline's own (snapshots of the file's text).
#include "editor.h"

#define TL_BAR   30         // the toolbar
#define TL_RULER 22
#define TL_ROW   24
#define TL_HEAD  210        // track names
#define TL_INSP  270        // the fields on the right
#define TL_UNDO  64
#define TL_SNAP  0.05f      // seconds keys and the playhead snap to (Shift: free)
#define MAX_SNAPS 128
#define MAX_LIST 64

bool timelineShowReq = false;

static Sequence *seq;
static char seqRel[OBJ_NAME];
static bool seqDirty;
static float playhead, zoom = 120, viewStart, scrollY;    // zoom: pixels per second; viewStart: seconds at the left edge
static bool tlPlaying, preview = true, lookThrough, poseDirty = true, loopPlay, fitPending;
static int selTrack = -1, selKey = -1;
static Rectangle tlRect;
static bool tlHover;
static char *hist[TL_UNDO];
static int histCount, histPos;
static bool pendingUndo;
enum { TD_NONE, TD_SCRUB, TD_KEY };
static int drag = TD_NONE;
static float dragGrab;              // TD_KEY: mouse time minus the key's time when it was grabbed
static double lastClickTime;
static int lastClickTrack = -2;

// What the preview changed, to put back
enum { SNAP_TRANSFORM, SNAP_VISIBLE, SNAP_PROP };
typedef struct TlSnap { int id, kind; char prop[OBJ_NAME]; Vector3 pos, rot, scale; bool visible; float value[4]; } TlSnap;
static TlSnap snaps[MAX_SNAPS];
static int snapCount;
static int animActors[SEQ_MAX_TRACKS], animActorCount;

// Lists for menus (they must outlive the frame that opens the menu)
static char listNames[MAX_LIST][OBJ_NAME];
static const char *listPtrs[MAX_LIST];
static int listCount, listKind;
enum { LIST_NONE, LIST_CLIP, LIST_CAMERA, LIST_PROP, LIST_BUS };

static const Color trackColors[SEQ_TRACK_TYPES] = {
    { 78, 150, 240, 255 }, { 128, 200, 84, 255 }, { 245, 176, 65, 255 }, { 92, 206, 196, 255 },
    { 232, 88, 84, 255 }, { 190, 190, 190, 255 }, { 184, 156, 255, 255 } };

bool Timeline_Dirty(void) { return seq && seqDirty; }
bool Timeline_HasMouse(void) { return seq && tlHover && !UI_IsTyping(); }

// ----------------------------------------------------------------------------
// Properties of actors (property tracks)
// ----------------------------------------------------------------------------
static bool Animatable(int type) { return type == PT_FLOAT || type == PT_INT || type == PT_VEC3 || type == PT_COLOR || type == PT_BOOL; }

static bool ReadProp(int id, const char *key, float v[4], int *typeOut)
{
    const Object *o = Scene_Get(id);
    const PropDesc *p = NULL;
    void *at = o && key[0] ? Obj_FindProp(o, key, &p) : NULL;
    if (!at || !p || !Animatable(p->type)) return false;
    v[0] = v[1] = v[2] = v[3] = 0;
    switch (p->type)
    {
        case PT_FLOAT: v[0] = *(float *)at; break;
        case PT_INT: v[0] = (float)*(int *)at; break;
        case PT_BOOL: v[0] = *(bool *)at ? 1.0f : 0.0f; break;
        case PT_VEC3: { Vector3 x = *(Vector3 *)at; v[0] = x.x; v[1] = x.y; v[2] = x.z; break; }
        case PT_COLOR: { Color c = *(Color *)at; v[0] = c.r; v[1] = c.g; v[2] = c.b; v[3] = c.a; break; }
        default: break;
    }
    if (typeOut) *typeOut = p->type;
    return true;
}

static void WriteProp(int id, const char *key, const float v[4])
{
    SeqTrack t = { .type = SEQ_PROPERTY };      // through the engine's own setter: one key, held
    SeqKey k = { 0 };
    memcpy(k.value, v, sizeof(k.value));
    snprintf(t.prop, sizeof(t.prop), "%s", key);
    t.keys = &k; t.keyCount = 1;
    Seq_ApplyTrack(&t, id, NULL, 0);
}

// ----------------------------------------------------------------------------
// Preview: the scene at the playhead
// ----------------------------------------------------------------------------
static TlSnap *FindSnap(int id, int kind, const char *prop)
{
    for (int i = 0; i < snapCount; i++)
        if (snaps[i].id == id && snaps[i].kind == kind && (kind != SNAP_PROP || strcmp(snaps[i].prop, prop) == 0)) return &snaps[i];
    return NULL;
}

static void Capture(int id, int kind, const char *prop)
{
    const Object *o = Scene_Get(id);
    if (!o || FindSnap(id, kind, prop) || snapCount >= MAX_SNAPS) return;
    TlSnap *s = &snaps[snapCount];
    memset(s, 0, sizeof(*s));
    s->id = id; s->kind = kind;
    s->pos = o->pos; s->rot = o->rot; s->scale = o->scale; s->visible = o->visible;
    if (kind == SNAP_PROP) { snprintf(s->prop, sizeof(s->prop), "%s", prop); if (!ReadProp(id, prop, s->value, NULL)) return; }
    snapCount++;
}

static void PutBack(const TlSnap *s)
{
    Object *o = Scene_Get(s->id);
    if (!o) return;
    if (s->kind == SNAP_TRANSFORM) { o->pos = s->pos; o->rot = s->rot; o->scale = s->scale; }
    else if (s->kind == SNAP_VISIBLE) o->visible = s->visible;
    else WriteProp(s->id, s->prop, s->value);
}

static SeqBase BaseFor(int id)
{
    const TlSnap *s = FindSnap(id, SNAP_TRANSFORM, NULL);
    return s ? (SeqBase){ s->pos, s->rot, s->scale } : Seq_BaseOf(id);
}

void Timeline_StopPreview(void)
{
    bool any = snapCount > 0 || animActorCount > 0;
    for (int i = snapCount - 1; i >= 0; i--) PutBack(&snaps[i]);
    snapCount = 0;
    if (animActorCount && !animPreview) Anim_End();    // poses back to rest (the viewport's animation preview keeps its own)
    animActorCount = 0;
    tlPlaying = false;
    poseDirty = true;
    if (any) TrackReset();      // putting values back is not an edit
}

static void ApplyPose(void)
{
    for (int i = 0; i < snapCount; i++) PutBack(&snaps[i]);     // from the actors' own values, so a track before its first key leaves them as they are
    for (int i = 0; i < seq->trackCount; i++)
    {
        const SeqTrack *t = &seq->tracks[i];
        int id = Seq_FindNode(t->role);
        if (t->muted || id < 0) continue;
        if (t->type == SEQ_TRANSFORM)
        {
            Capture(id, SNAP_TRANSFORM, NULL);
            SeqBase b = BaseFor(id);
            Seq_ApplyTrack(t, id, &b, playhead);
        }
        else if (t->type == SEQ_VISIBLE) { Capture(id, SNAP_VISIBLE, NULL); Seq_ApplyTrack(t, id, NULL, playhead); }
        else if (t->type == SEQ_PROPERTY && t->prop[0]) { Capture(id, SNAP_PROP, t->prop); Seq_ApplyTrack(t, id, NULL, playhead); }
        else if (t->type == SEQ_ANIMATION)
        {
            int k = Seq_KeyBefore(t, playhead);
            bool known = false;
            for (int a = 0; a < animActorCount; a++) if (animActors[a] == id) known = true;
            if (!known && animActorCount < SEQ_MAX_TRACKS) animActors[animActorCount++] = id;
            if (k < 0) { Anim_Stop(id); continue; }
            Anim_Play(id, t->keys[k].text, 0, t->keys[k].flag);
            Anim_SetTime(id, playhead - t->keys[k].time);
            Anim_SetPaused(id, true);
        }
    }
    TrackReset();               // the selected node's preview pose is not an edit
}

void Timeline_Update(bool visible, float dt)
{
    if (!seq || !visible || !preview)
    {
        if (snapCount || animActorCount) Timeline_StopPreview();
        if (!visible) tlPlaying = false;
        if (tlPlaying && seq) { playhead += dt; if (playhead >= seq->length) { playhead = loopPlay ? 0 : seq->length; tlPlaying = loopPlay; } }
        return;
    }
    if (tlPlaying)
    {
        playhead += dt;
        if (playhead >= seq->length) { playhead = loopPlay ? 0 : seq->length; tlPlaying = loopPlay; }
        poseDirty = true;
    }
    if (poseDirty) { ApplyPose(); poseDirty = false; }
}

static bool CamPose(int id, Vector3 *pos, Vector3 *at, float *fov)
{
    const Object *o = Scene_Get(id);
    const CameraRigData *cd = o ? CAMERA_RIG_DATA(o) : NULL;
    if (!cd) return false;
    Matrix w = Scene_World(id);
    *pos = (Vector3){ w.m12, w.m13, w.m14 };
    int target = Seq_FindNode(cd->target);
    Vector3 f = Vector3Normalize((Vector3){ w.m8, w.m9, w.m10 });
    *at = target >= 0 ? Vector3Add(Scene_WorldPos(target), (Vector3){ 0, cd->lookHeight, 0 }) : Vector3Add(*pos, f);
    *fov = cd->fov;
    return true;
}

bool Timeline_ViewCamera(Camera3D *c)
{
    if (!seq || !lookThrough || !preview || IsUiDoc()) return false;
    for (int i = 0; i < seq->trackCount; i++)
    {
        const SeqTrack *t = &seq->tracks[i];
        if (t->type != SEQ_CAMERA || t->muted) continue;
        int k = Seq_KeyBefore(t, playhead);
        if (k < 0) continue;
        const SeqKey *key = &t->keys[k];
        Vector3 p, a; float fov;
        if (!CamPose(Seq_FindNode(key->text), &p, &a, &fov)) continue;
        if (k > 0 && key->duration > 0 && playhead < key->time + key->duration)      // blending from the shot before
        {
            Vector3 p0, a0; float f0;
            if (CamPose(Seq_FindNode(t->keys[k - 1].text), &p0, &a0, &f0))
            {
                float u = Seq_Ease(key->ease, (playhead - key->time)/key->duration);
                p = Vector3Lerp(p0, p, u); a = Vector3Lerp(a0, a, u); fov = f0 + (fov - f0)*u;
            }
        }
        c->position = p; c->target = a; c->fovy = fov; c->up = (Vector3){ 0, 1, 0 };
        return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
// Files and undo
// ----------------------------------------------------------------------------
static void ClearHistory(void)
{
    for (int i = 0; i < histCount; i++) MemFree(hist[i]);
    histCount = histPos = 0;
}

static void PushHistory(void)
{
    char *text = Seq_ToText(seq);
    if (!text) return;
    while (histCount > histPos + 1) MemFree(hist[--histCount]);     // a new change drops the redo steps
    if (histCount == TL_UNDO) { MemFree(hist[0]); memmove(hist, hist + 1, sizeof(char *)*(TL_UNDO - 1)); histCount--; }
    hist[histCount++] = text;
    histPos = histCount - 1;
}

static void Changed(void) { seqDirty = true; pendingUndo = true; poseDirty = true; }

static void RestoreHistory(int pos)
{
    Sequence *s = Seq_Parse(hist[pos], NULL, 0);
    if (!s) return;
    Seq_Free(seq);
    seq = s;
    histPos = pos;
    seqDirty = true;
    poseDirty = true;
    if (selTrack >= seq->trackCount) selTrack = seq->trackCount - 1;
    if (selTrack < 0 || selKey >= seq->tracks[selTrack].keyCount) selKey = -1;
}

static void Undo(void) { if (histPos > 0) RestoreHistory(histPos - 1); }
static void Redo(void) { if (histPos + 1 < histCount) RestoreHistory(histPos + 1); }

static void SetSequence(Sequence *s, const char *rel)
{
    Timeline_StopPreview();
    Seq_Free(seq);
    seq = s;
    snprintf(seqRel, sizeof(seqRel), "%s", rel);
    seqDirty = false;
    playhead = 0; viewStart = 0; scrollY = 0;
    selTrack = selKey = -1;
    ClearHistory();
    PushHistory();
    timelineShowReq = true;
    fitPending = true;
}

void Timeline_Open(const char *rel)
{
    if (seq && seqDirty && strcmp(rel, seqRel) != 0) { Timeline_Save(); }
    char err[256];
    Sequence *s = Seq_Load(rel, err, sizeof(err));
    if (!s) { Log(LOG_ERR_C, "Cannot open the sequence: %s", err); return; }
    SetSequence(s, rel);
    Log(LOG_INFO_C, "Opened sequence %s in the Timeline", rel);
}

void Timeline_Create(const char *rel)
{
    if (seq && seqDirty) Timeline_Save();
    Sequence *s = Seq_New();
    if (!s) return;
    if (!Seq_Save(s, rel)) { Log(LOG_ERR_C, "Could not write %s", rel); Seq_Free(s); return; }
    SetSequence(s, rel);
    Log(LOG_OK_C, "Made sequence %s. Add tracks with + Track (nodes selected in the scene become their actors).", rel);
}

bool Timeline_Save(void)
{
    if (!seq) return true;
    if (!Seq_Save(seq, seqRel)) { Log(LOG_ERR_C, "Could not save %s", seqRel); return false; }
    seqDirty = false;
    Log(LOG_OK_C, "Saved sequence %s", seqRel);
    return true;
}

void Timeline_Shutdown(void)
{
    Timeline_StopPreview();
    Seq_Free(seq);
    seq = NULL;
    ClearHistory();
}

// ----------------------------------------------------------------------------
// Editing
// ----------------------------------------------------------------------------
static float Snap(float t)
{
    if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)) return fmaxf(t, 0);
    return fmaxf(roundf(t/TL_SNAP)*TL_SNAP, 0);
}

static int FirstCameraNode(void)
{
    for (int i = 0; i < Scene_Capacity(); i++) { const Object *o = Scene_Get(i); if (o && CAMERA_RIG_DATA(o)) return i; }
    return -1;
}

static const char *FirstClip(int id)
{
    const ModelRes *r = Anim_Model(id);
    return r && r->skin && r->skin->clipCount > 0 ? r->skin->clips[0].name : "";
}

// A key for track t at time: the actor's values now (transform, property), else like the key before it
static SeqKey NewKey(const SeqTrack *t, float time)
{
    SeqKey k = Seq_DefaultKey(t->type, time);
    int before = Seq_KeyBefore(t, time);
    if (before >= 0) { k = t->keys[before]; k.time = time; }
    int id = Seq_FindNode(t->role);
    const Object *o = Scene_Get(id);
    switch (t->type)
    {
        case SEQ_TRANSFORM:
            if (!o) break;
            if (t->relative)
            {
                SeqBase b = BaseFor(id);
                Matrix inv = MatrixTranspose(RotYXZ(b.rot));        // a rotation's inverse
                k.pos = Vector3Transform(Vector3Subtract(o->pos, b.pos), inv);
                k.rot = EulerYXZFromMatrix(MatrixMultiply(RotYXZ(o->rot), inv));
                k.scale = (Vector3){ b.scale.x ? o->scale.x/b.scale.x : 1, b.scale.y ? o->scale.y/b.scale.y : 1, b.scale.z ? o->scale.z/b.scale.z : 1 };
            }
            else { k.pos = o->pos; k.rot = o->rot; k.scale = o->scale; }
            break;
        case SEQ_PROPERTY: if (o) ReadProp(id, t->prop, k.value, NULL); break;
        case SEQ_ANIMATION: if (before < 0) snprintf(k.text, sizeof(k.text), "%s", FirstClip(id)); break;
        case SEQ_CAMERA: if (before < 0) { const Object *c = Scene_Get(FirstCameraNode()); if (c) snprintf(k.text, sizeof(k.text), "%s", c->name); } break;
        case SEQ_VISIBLE: if (before >= 0) k.flag = !t->keys[before].flag; break;
        default: break;
    }
    return k;
}

static void AddKeyAt(int ti, float time)
{
    if (ti < 0 || ti >= seq->trackCount) return;
    SeqTrack *t = &seq->tracks[ti];
    SeqKey k = NewKey(t, time);
    int at = Seq_AddKey(t, &k);
    if (at < 0) return;
    selTrack = ti; selKey = at;
    if (time > seq->length) seq->length = time;
    Changed();
}

static void AddTrack(int type)
{
    const Object *o = Scene_Get(sel);
    const char *role = (type == SEQ_CAMERA || !o) ? "" : o->name;
    if (type == SEQ_CAMERA) for (int i = 0; i < seq->trackCount; i++) if (seq->tracks[i].type == SEQ_CAMERA) { Log(LOG_WARN_C, "The sequence has a Camera track already."); return; }
    int t = Seq_AddTrack(seq, type, role);
    if (t < 0) { Log(LOG_WARN_C, "A sequence has at most %d tracks.", SEQ_MAX_TRACKS); return; }
    if (type == SEQ_PROPERTY && o)          // the first property that can blend
    {
        PropDesc props[64];
        for (int c = 0; c < o->compCount && !seq->tracks[t].prop[0]; c++)
        {
            int n = Comp_Props(o->comps[c].type, o->comps[c].data, props, 64);
            for (int p = 0; p < n; p++) if (Animatable(props[p].type)) { snprintf(seq->tracks[t].prop, OBJ_NAME, "%s", props[p].key); break; }
        }
    }
    selTrack = t; selKey = -1;
    if (type != SEQ_CAMERA && !o) Log(LOG_INFO_C, "Type the actor's role on the right (a node's name, or a role scripts bind with seq.play).");
    Changed();
}

// The Key button / K: a key at the playhead on the selected track, or on the selected node's transform track
static void KeyNow(void)
{
    int ti = selTrack;
    const Object *o = Scene_Get(sel);
    if (o && (ti < 0 || strcmp(seq->tracks[ti].role, o->name) != 0 || seq->tracks[ti].type != SEQ_TRANSFORM))
    {
        ti = -1;
        for (int i = 0; i < seq->trackCount; i++) if (seq->tracks[i].type == SEQ_TRANSFORM && strcmp(seq->tracks[i].role, o->name) == 0) { ti = i; break; }
        if (ti < 0) ti = Seq_AddTrack(seq, SEQ_TRANSFORM, o->name);
    }
    if (ti < 0) { Log(LOG_INFO_C, "Select a node or a track to key."); return; }
    AddKeyAt(ti, playhead);
}

static void DeleteSelectedKey(void)
{
    if (selTrack < 0 || selTrack >= seq->trackCount || selKey < 0) return;
    Seq_RemoveKey(&seq->tracks[selTrack], selKey);
    selKey = -1;
    Changed();
}

// ----------------------------------------------------------------------------
// Drawing
// ----------------------------------------------------------------------------
static float TimeX(Rectangle lanes, float t) { return lanes.x + (t - viewStart)*zoom; }
static float XTime(Rectangle lanes, float x) { return viewStart + (x - lanes.x)/zoom; }

static const char *TrackTitle(const SeqTrack *t)
{
    if (t->type == SEQ_CAMERA) return "Camera";
    if (!t->role[0]) return TextFormat("%s (no actor)", Seq_TrackLabels[t->type]);
    if (t->type == SEQ_PROPERTY) return TextFormat("%s . %s", t->role, t->prop[0] ? t->prop : "?");
    return t->role;
}

static void Diamond(Vector2 c, float r, Color fill, bool selected)
{
    if (selected) { DrawPoly(c, 4, r + 3, 45, COL_ACCENT); }
    DrawPoly(c, 4, r, 45, fill);
    DrawPolyLines(c, 4, r, 45, COL_BORDER);
}

static void DrawRuler(Rectangle r, Rectangle lanes)
{
    DrawRectangleRec(r, COL_PANEL2);
    static const float steps[] = { 0.05f, 0.1f, 0.25f, 0.5f, 1, 2, 5, 10, 30, 60 };
    float step = 60;
    for (int i = 0; i < 10; i++) if (steps[i]*zoom >= 60) { step = steps[i]; break; }
    float t0 = floorf(viewStart/step)*step;
    UI_PushClip(r);
    for (float t = t0; TimeX(lanes, t) < r.x + r.width; t += step)
    {
        float x = TimeX(lanes, t);
        if (x < r.x - 1) continue;
        DrawLineV((Vector2){ x, r.y + r.height - 7 }, (Vector2){ x, r.y + r.height }, COL_DIM);
        UI_Text(step < 1 ? TextFormat("%.2f", t) : TextFormat("%.0f s", t), x + 3, r.y + 3, 13, COL_DIM);
        float xm = TimeX(lanes, t + step/2);
        DrawLineV((Vector2){ xm, r.y + r.height - 4 }, (Vector2){ xm, r.y + r.height }, COL_BORDER);
    }
    UI_PopClip();
}

static void LaneKeys(const SeqTrack *t, int ti, Rectangle row, Rectangle lanes)
{
    Color col = trackColors[t->type];
    if (t->muted) col = Fade(col, 0.35f);
    float cy = row.y + row.height/2;
    if ((t->type == SEQ_TRANSFORM || t->type == SEQ_PROPERTY) && t->keyCount > 1)       // blended spans
        for (int k = 0; k + 1 < t->keyCount; k++)
        {
            float a = TimeX(lanes, t->keys[k].time), b = TimeX(lanes, t->keys[k + 1].time);
            DrawRectangleRec((Rectangle){ a, cy - 2, b - a, 4 }, Fade(col, t->keys[k].ease == SEQ_EASE_STEP ? 0.15f : 0.4f));
        }
    for (int k = 0; k < t->keyCount; k++)
    {
        const SeqKey *key = &t->keys[k];
        float x = TimeX(lanes, key->time);
        if (x < lanes.x - 200 || x > lanes.x + lanes.width + 10) continue;
        if ((t->type == SEQ_CAMERA || t->type == SEQ_ANIMATION) && key->duration > 0)          // blend / fade
            DrawRectangleRec((Rectangle){ x, cy - 6, key->duration*zoom, 12 }, Fade(col, 0.25f));
        const char *label = NULL;
        if (t->type == SEQ_ANIMATION || t->type == SEQ_CAMERA || t->type == SEQ_EVENT) label = key->text;
        else if (t->type == SEQ_SOUND) label = GetFileName(key->text);
        else if (t->type == SEQ_VISIBLE) label = key->flag ? "show" : "hide";
        if (label && label[0])
        {
            float next = k + 1 < t->keyCount ? TimeX(lanes, t->keys[k + 1].time) - 8 : lanes.x + lanes.width;
            UI_TextIn(label, (Rectangle){ x + 8, row.y, fmaxf(next - x - 8, 0), row.height }, 13, t->muted ? COL_DIM : COL_TEXT, 0);
        }
        Diamond((Vector2){ x, cy }, 6, col, ti == selTrack && k == selKey);
    }
}

// The list menu for the selected key or track (clips, cameras, properties)
static void OpenList(int kind, Rectangle at, int actor)
{
    listCount = 0;
    listKind = kind;
    if (kind == LIST_CLIP)
    {
        const ModelRes *r = Anim_Model(actor);
        if (r && r->skin) for (int i = 0; i < r->skin->clipCount && listCount < MAX_LIST; i++) snprintf(listNames[listCount++], OBJ_NAME, "%s", r->skin->clips[i].name);
    }
    else if (kind == LIST_CAMERA)
    {
        for (int i = 0; i < Scene_Capacity() && listCount < MAX_LIST; i++)
        { const Object *o = Scene_Get(i); if (o && CAMERA_RIG_DATA(o)) snprintf(listNames[listCount++], OBJ_NAME, "%s", o->name); }
    }
    else if (kind == LIST_BUS)
    {
        for (int b = 0; b < Audio_BusCount() && listCount < MAX_LIST; b++) snprintf(listNames[listCount++], OBJ_NAME, "%s", Audio_BusName(b));
    }
    else if (kind == LIST_PROP)
    {
        const Object *o = Scene_Get(actor);
        PropDesc props[64];
        if (o)
            for (int c = 0; c < o->compCount; c++)
            {
                int n = Comp_Props(o->comps[c].type, o->comps[c].data, props, 64);
                for (int p = 0; p < n && listCount < MAX_LIST; p++) if (Animatable(props[p].type)) snprintf(listNames[listCount++], OBJ_NAME, "%s", props[p].key);
            }
    }
    if (listCount == 0)
    {
        Log(LOG_INFO_C, kind == LIST_CLIP ? "The actor has no animation clips (it needs a skinned Model and an Animator)." :
                        kind == LIST_CAMERA ? "The scene has no Camera nodes: add one, then pick it here." : "The actor has no property that can blend.");
        return;
    }
    for (int i = 0; i < listCount; i++) listPtrs[i] = listNames[i];
    UI_OpenMenu(UID(0x7A, 0x900), (Vector2){ at.x, at.y + at.height + 2 }, listPtrs, listCount);
}

static void ListResult(void)
{
    int r = UI_MenuResult(UID(0x7A, 0x900));
    if (r < 0 || r >= listCount || selTrack < 0 || selTrack >= seq->trackCount) return;
    SeqTrack *t = &seq->tracks[selTrack];
    if (listKind == LIST_PROP) { snprintf(t->prop, OBJ_NAME, "%s", listNames[r]); for (int k = 0; k < t->keyCount; k++) ReadProp(Seq_FindNode(t->role), t->prop, t->keys[k].value, NULL); }
    else if (listKind == LIST_BUS && selKey >= 0 && selKey < t->keyCount) snprintf(t->keys[selKey].arg, OBJ_NAME, "%s", r == 0 ? "" : listNames[r]);
    else if (selKey >= 0 && selKey < t->keyCount) snprintf(t->keys[selKey].text, OBJ_NAME, "%s", listNames[r]);
    Changed();
}

// Inspector rows
static float iy, ix, iw;
static Rectangle IRow(const char *label)
{
    UI_TextIn(label, (Rectangle){ ix, iy, 84, 24 }, 14, COL_DIM, 0);
    Rectangle r = { ix + 86, iy + 1, iw - 86, 22 };
    iy += 27;
    return r;
}
static bool IFloat(int id, const char *label, float *v, float step, float mn, float mx)
{
    if (UI_FloatField(UID(0x7A, id), IRow(label), v, step, mn, mx, (Color){ 0 }, NULL)) { Changed(); return true; }
    return false;
}
static void IVec(int id, const char *label, Vector3 *v, float step)
{
    Rectangle r = IRow(label);
    float w = (r.width - 4)/3;
    float *c[3] = { &v->x, &v->y, &v->z };
    for (int i = 0; i < 3; i++)
        if (UI_FloatField(UID(0x7A, id + i), (Rectangle){ r.x + i*(w + 2), r.y, w, r.height }, c[i], step, -1e6f, 1e6f, axisCol[i], NULL)) Changed();
}
static void IBool(int id, const char *label, bool *v)
{
    Rectangle r = IRow(label);
    if (UI_Checkbox(UID(0x7A, id), (Rectangle){ r.x, r.y + 2, 18, 18 }, v)) Changed();
}
static void IText(int id, const char *label, char *buf, const char *placeholder)
{
    if (UI_TextField(UID(0x7A, id), IRow(label), buf, OBJ_NAME, placeholder)) Changed();
}
static void IEase(int id, int *ease)
{
    static int shown = -1, owner = -1;      // the popup writes later: pick the change up on a following frame
    if (owner == id && shown != *ease && shown >= 0) { *ease = shown; Changed(); }
    shown = *ease; owner = id;
    UI_EnumField(UID(0x7A, id), IRow("Ease"), &shown, Seq_EaseNames, SEQ_EASES);
}
static void IList(int id, const char *label, char *buf, int kind, int actor, const char *placeholder)
{
    Rectangle r = IRow(label);
    Rectangle tf = { r.x, r.y, r.width - 26, r.height };
    if (UI_TextField(UID(0x7A, id), tf, buf, OBJ_NAME, placeholder)) Changed();
    if (UI_Button(UID(0x7A, id + 1), (Rectangle){ r.x + r.width - 24, r.y, 24, r.height }, "...", false)) OpenList(kind, r, actor);
}

static void KeyInspector(SeqTrack *t, SeqKey *k)
{
    int actor = Seq_FindNode(t->role);
    UI_Text(TextFormat("%s key", Seq_TrackLabels[t->type]), ix, iy, 15, trackColors[t->type]);
    iy += 24;
    float time = k->time;
    if (IFloat(0x700, "Time", &time, 0.01f, 0, 3600))
    {
        k->time = time;
        selKey = Seq_ResortKey(t, selKey);
        k = &t->keys[selKey];
        if (time > seq->length) seq->length = time;
    }
    switch (t->type)
    {
        case SEQ_TRANSFORM:
            IVec(0x710, "Position", &k->pos, 0.05f);
            IVec(0x714, "Rotation", &k->rot, 1);
            IVec(0x718, "Scale", &k->scale, 0.05f);
            IEase(0x71C, &k->ease);
            if (UI_Button(UID(0x7A, 0x71D), IRow(""), "Set from the actor", false))
            {
                if (actor < 0) Log(LOG_WARN_C, "No node named '%s' in this scene.", t->role);
                else { float keep = k->time; int e = k->ease; *k = NewKey(t, keep); k->ease = e; Changed(); }
            }
            break;
        case SEQ_ANIMATION:
            IList(0x720, "Clip", k->text, LIST_CLIP, actor, "clip name");
            IFloat(0x722, "Fade", &k->duration, 0.01f, 0, 10);
            IBool(0x723, "Loop", &k->flag);
            break;
        case SEQ_CAMERA:
            IList(0x730, "Camera", k->text, LIST_CAMERA, -1, "Camera node or role");
            IFloat(0x732, "Blend", &k->duration, 0.05f, 0, 30);
            IEase(0x733, &k->ease);
            break;
        case SEQ_SOUND:
            IText(0x740, "File", k->text, "sounds/....wav");
            IFloat(0x741, "Volume", &k->volume, 0.05f, 0, 4);
            IFloat(0x742, "Range", &k->duration, 0.5f, 0, 500);
            IList(0x744, "Bus", k->arg, LIST_BUS, -1, "master");
            UI_TextIn(t->role[0] ? "Range 0: heard everywhere" : "No actor: heard everywhere", (Rectangle){ ix, iy, iw, 18 }, 12, COL_DIM, 0);
            iy += 20;
            break;
        case SEQ_EVENT:
            IText(0x750, "Name", k->text, "event name");
            IText(0x751, "Argument", k->arg, "(optional)");
            UI_TextIn("Scripts get on_event(name, arg) and", (Rectangle){ ix, iy, iw, 16 }, 12, COL_DIM, 0); iy += 16;
            UI_TextIn("the actor's on_sequence_event(name, arg)", (Rectangle){ ix, iy, iw, 16 }, 12, COL_DIM, 0); iy += 20;
            break;
        case SEQ_VISIBLE: IBool(0x760, "Shown", &k->flag); break;
        case SEQ_PROPERTY:
        {
            int type = PT_FLOAT;
            float now[4];
            ReadProp(actor, t->prop, now, &type);
            if (type == PT_VEC3) { Vector3 v = { k->value[0], k->value[1], k->value[2] }; IVec(0x770, "Value", &v, 0.05f); k->value[0] = v.x; k->value[1] = v.y; k->value[2] = v.z; }
            else if (type == PT_COLOR)
            {
                static Color shown, last;
                static int owner = -1;
                int me = selTrack*4096 + selKey;
                if (owner == me && memcmp(&shown, &last, sizeof(Color)) != 0)
                { k->value[0] = shown.r; k->value[1] = shown.g; k->value[2] = shown.b; k->value[3] = shown.a; Changed(); }
                shown = last = (Color){ (unsigned char)k->value[0], (unsigned char)k->value[1], (unsigned char)k->value[2], (unsigned char)k->value[3] };
                owner = me;
                UI_ColorField(UID(0x7A, 0x774), IRow("Value"), &shown);
            }
            else IFloat(0x775, "Value", &k->value[0], 0.05f, -1e6f, 1e6f);
            IEase(0x776, &k->ease);
            if (UI_Button(UID(0x7A, 0x777), IRow(""), "Set from the actor", false) && actor >= 0) { ReadProp(actor, t->prop, k->value, NULL); Changed(); }
            break;
        }
        default: break;
    }
    iy += 4;
    if (UI_Button(UID(0x7A, 0x7F0), (Rectangle){ ix, iy, iw, 24 }, "Delete Key", false)) DeleteSelectedKey();
}

static void TrackInspector(SeqTrack *t)
{
    UI_Text(TextFormat("%s track", Seq_TrackLabels[t->type]), ix, iy, 15, trackColors[t->type]);
    iy += 24;
    if (t->type != SEQ_CAMERA)
    {
        IText(0x800, "Actor", t->role, "node name or role");
        if (t->role[0] && Seq_FindNode(t->role) < 0) { UI_TextIn("No node with that name: scripts must bind it", (Rectangle){ ix, iy - 4, iw, 16 }, 12, LOG_WARN_C, 0); iy += 14; }
        else if (sel >= 0 && Scene_Get(sel) && strcmp(Scene_Get(sel)->name, t->role) != 0 &&
                 UI_Button(UID(0x7A, 0x801), IRow(""), TextFormat("Use '%s'", Scene_Get(sel)->name), false))
        { snprintf(t->role, OBJ_NAME, "%s", Scene_Get(sel)->name); Changed(); }
    }
    if (t->type == SEQ_PROPERTY) IList(0x810, "Property", t->prop, LIST_PROP, Seq_FindNode(t->role), "property key");
    if (t->type == SEQ_TRANSFORM)
    {
        bool was = t->relative;
        IBool(0x820, "Relative", &t->relative);
        if (was != t->relative) Log(LOG_INFO_C, t->relative ? "Keys now add to where the actor is when the sequence starts (re-key them)." : "Keys are now the actor's own position, rotation and scale.");
        IBool(0x821, "Smooth path", &t->smooth);
    }
    IBool(0x830, "Muted", &t->muted);
    Rectangle r = IRow("Order");
    if (UI_Button(UID(0x7A, 0x831), (Rectangle){ r.x, r.y, r.width/2 - 2, r.height }, "Up", false) && selTrack > 0) { Seq_MoveTrack(seq, selTrack, selTrack - 1); selTrack--; Changed(); return; }
    if (UI_Button(UID(0x7A, 0x832), (Rectangle){ r.x + r.width/2 + 2, r.y, r.width/2 - 2, r.height }, "Down", false) && selTrack < seq->trackCount - 1) { Seq_MoveTrack(seq, selTrack, selTrack + 1); selTrack++; Changed(); return; }
    UI_TextIn(TextFormat("%d key%s. Double-click the lane to add one.", t->keyCount, t->keyCount == 1 ? "" : "s"), (Rectangle){ ix, iy, iw, 18 }, 12, COL_DIM, 0);
    iy += 24;
    if (UI_Button(UID(0x7A, 0x8F0), (Rectangle){ ix, iy, iw, 24 }, "Delete Track", false)) { Seq_RemoveTrack(seq, selTrack); selTrack = -1; selKey = -1; Changed(); }
}

static void SequenceInspector(void)
{
    UI_Text("Sequence", ix, iy, 15, COL_TEXT);
    iy += 24;
    IFloat(0x600, "Length", &seq->length, 0.1f, 0.1f, 3600);
    float last = Seq_LastKeyTime(seq);
    if (last > seq->length && UI_Button(UID(0x7A, 0x601), IRow(""), "Fit to the last key", false)) { seq->length = last; Changed(); }
    iy += 4;
    static const char *const lines[] = {
        "Play it from a script:",
        "  seq.play('%s')",
        "Bind roles to other nodes:",
        "  seq.play(path, { Hero = node })",
        "Wait for it in a task: wait(h)",
        "",
        "Space plays, K keys the selection,",
        "Delete removes the key, Ctrl+Z undoes,",
        "Ctrl+wheel zooms, Shift drags freely." };
    for (int i = 0; i < 9; i++)
    {
        UI_TextIn(i == 1 ? TextFormat(lines[i], seqRel) : lines[i], (Rectangle){ ix, iy, iw, 16 }, 12, i == 1 || i == 3 ? COL_TEXT : COL_DIM, 0);
        iy += 16;
    }
}

static void Tip(Rectangle r, const char *text) { if (UI_Hover(r)) Tooltip(text, (Vector2){ r.x, r.y + r.height + 4 }); }

static void Toolbar(Rectangle bar)
{
    float x = bar.x + 6, y = bar.y + 3, h = bar.height - 6;
    if (UI_Button(UID(0x7A, 1), (Rectangle){ x, y, 46, h }, "New", false)) AskName(NAME_SEQ, -1, "cutscene");
    Tip((Rectangle){ x, y, 46, h }, "A new sequence file in sequences/");
    x += 50;
    if (UI_Button(UID(0x7A, 2), (Rectangle){ x, y, 46, h }, "Save", seqDirty)) Timeline_Save();
    Tip((Rectangle){ x, y, 46, h }, "Save the sequence (Ctrl+S with the mouse over the Timeline)");
    x += 54;
    UI_TextIn(TextFormat("%s%s", GetFileName(seqRel), seqDirty ? " *" : ""), (Rectangle){ x, y, 120, h }, 14, COL_TEXT, 0);
    x += 124;
    if (UI_Button(UID(0x7A, 3), (Rectangle){ x, y, 28, h }, "|<", false)) { playhead = 0; poseDirty = true; }
    Tip((Rectangle){ x, y, 28, h }, "Back to the start");
    x += 30;
    if (UI_Button(UID(0x7A, 4), (Rectangle){ x, y, 52, h }, tlPlaying ? "Pause" : "Play", tlPlaying))
    { tlPlaying = !tlPlaying; if (tlPlaying && playhead >= seq->length - 1e-4f) playhead = 0; }
    x += 54;
    if (UI_Button(UID(0x7A, 5), (Rectangle){ x, y, 46, h }, "Loop", loopPlay)) loopPlay = !loopPlay;
    Tip((Rectangle){ x, y, 46, h }, "Play it again from the start when it ends (here only, not in the game)");
    x += 52;
    UI_TextIn(TextFormat("%.2f / %.2f s", playhead, seq->length), (Rectangle){ x, y, 100, h }, 14, COL_ACCENT, 0);
    x += 102;
    if (UI_Button(UID(0x7A, 6), (Rectangle){ x, y, 70, h }, "Preview", preview)) preview = !preview;
    Tip((Rectangle){ x, y, 70, h }, "Pose the scene at the playhead (put back on save, play or closing the tab)");
    x += 72;
    if (UI_Button(UID(0x7A, 7), (Rectangle){ x, y, 92, h }, "Camera view", lookThrough)) lookThrough = !lookThrough;
    Tip((Rectangle){ x, y, 92, h }, "Look through the sequence's camera track in the viewport");
}

// Above the track names: add a track, key the selection
static void TrackButtons(Rectangle r)
{
    float h = r.height - 2;
    if (UI_Button(UID(0x7A, 8), (Rectangle){ r.x + 2, r.y + 1, 76, h }, "+ Track", false))
    {
        static const char *items[SEQ_TRACK_TYPES];
        for (int i = 0; i < SEQ_TRACK_TYPES; i++) items[i] = Seq_TrackLabels[i];
        UI_OpenMenu(UID(0x7A, 0x901), (Vector2){ r.x + 2, r.y + r.height + 2 }, items, SEQ_TRACK_TYPES);
    }
    Tip((Rectangle){ r.x + 2, r.y + 1, 76, h }, "Add a track (the selected node is its actor)");
    if (UI_Button(UID(0x7A, 9), (Rectangle){ r.x + 82, r.y + 1, 56, h }, "+ Key", false)) KeyNow();
    Tip((Rectangle){ r.x + 82, r.y + 1, 56, h }, "Add a key to the selected track at the playhead");
    if (UI_Button(UID(0x7A, 10), (Rectangle){ r.x + 142, r.y + 1, r.width - 146, h }, "Fit", false)) fitPending = true;
    Tip((Rectangle){ r.x + 142, r.y + 1, r.width - 146, h }, "Zoom to show the whole sequence");
    int add = UI_MenuResult(UID(0x7A, 0x901));
    if (add >= 0) AddTrack(add);
}

void DrawTimeline(Rectangle r)
{
    tlRect = r;
    Vector2 m = GetMousePosition();
    tlHover = CheckCollisionPointRec(m, r) && !UI_PopupOpen();
    if (!seq)
    {
        UI_TextIn("No sequence open. Sequences are timelines for cutscenes: tracks move nodes, play clips, switch cameras and fire events.",
                  (Rectangle){ r.x + 12, r.y + 10, r.width - 24, 20 }, 14, COL_DIM, 0);
        if (UI_Button(UID(0x7A, 0x10), (Rectangle){ r.x + 12, r.y + 38, 150, 28 }, "New Sequence...", true)) AskName(NAME_SEQ, -1, "cutscene");
        UI_TextIn("or double-click a .seq file in Assets", (Rectangle){ r.x + 172, r.y + 38, 300, 28 }, 14, COL_DIM, 0);
        return;
    }
    if (pendingUndo && !UI_MouseCaptured() && !UI_IsTyping() && drag == TD_NONE) { PushHistory(); pendingUndo = false; }
    ListResult();

    Rectangle bar = { r.x, r.y, r.width, TL_BAR };
    DrawRectangleRec(bar, COL_PANEL);
    Toolbar(bar);

    bool showInsp = r.width > TL_HEAD + TL_INSP + 200;
    Rectangle body = { r.x, r.y + TL_BAR, r.width - (showInsp ? TL_INSP : 0), r.height - TL_BAR };
    Rectangle heads = { body.x, body.y + TL_RULER, TL_HEAD, body.height - TL_RULER };
    Rectangle lanes = { body.x + TL_HEAD, body.y + TL_RULER, body.width - TL_HEAD, body.height - TL_RULER };
    Rectangle ruler = { lanes.x, body.y, lanes.width, TL_RULER };
    DrawRectangleRec((Rectangle){ body.x, body.y, TL_HEAD, TL_RULER }, COL_PANEL2);
    TrackButtons((Rectangle){ body.x, body.y, TL_HEAD, TL_RULER });
    if (fitPending && lanes.width > 50)     // the whole sequence in view
    {
        fitPending = false;
        zoom = Clamp((lanes.width - 16)/fmaxf(seq->length, 0.5f), 10, 2000);
        viewStart = 0;
    }
    DrawRuler(ruler, lanes);
    DrawRectangleRec(lanes, COL_FIELD);

    // Scrolling and zoom
    float wheel = GetMouseWheelMove();
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL), shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (wheel != 0 && !UI_InputBlocked() && CheckCollisionPointRec(m, (Rectangle){ body.x, body.y, body.width, body.height }))
    {
        if (ctrl) { float at = XTime(lanes, m.x); zoom = Clamp(zoom*(wheel > 0 ? 1.2f : 1/1.2f), 10, 2000); viewStart = fmaxf(at - (m.x - lanes.x)/zoom, 0); }
        else if (shift) viewStart = fmaxf(viewStart - wheel*60/zoom, 0);
        else scrollY = Clamp(scrollY - wheel*TL_ROW*2, 0, fmaxf(seq->trackCount*TL_ROW - heads.height + 10, 0));
    }

    // Past the end
    float endX = TimeX(lanes, seq->length);
    if (endX < lanes.x + lanes.width)
    {
        float from = fmaxf(endX, lanes.x);
        DrawRectangleRec((Rectangle){ from, lanes.y, lanes.x + lanes.width - from, lanes.height }, Fade(BLACK, 0.35f));
        if (endX >= lanes.x) DrawLineEx((Vector2){ endX, ruler.y }, (Vector2){ endX, lanes.y + lanes.height }, 2, COL_DIM);
    }

    // Tracks
    UI_PushClip((Rectangle){ body.x, lanes.y, body.width, lanes.height });
    int hoverTrack = -1, hoverKey = -1;
    for (int i = 0; i < seq->trackCount; i++)
    {
        SeqTrack *t = &seq->tracks[i];
        float y = lanes.y + i*TL_ROW - scrollY;
        if (y + TL_ROW < lanes.y || y > lanes.y + lanes.height) continue;
        Rectangle head = { heads.x, y, heads.width, TL_ROW }, row = { lanes.x, y, lanes.width, TL_ROW };
        bool selected = i == selTrack;
        DrawRectangleRec(head, selected ? COL_ACCENT_D : (i % 2 ? COL_PANEL : COL_PANEL2));
        DrawRectangleRec((Rectangle){ head.x, head.y + 3, 4, head.height - 6 }, trackColors[t->type]);
        UI_TextIn(TrackTitle(t), (Rectangle){ head.x + 10, head.y, head.width - 70, head.height }, 14, t->muted ? COL_DIM : COL_TEXT, 0);
        UI_TextIn(Seq_TrackLabels[t->type], (Rectangle){ head.x + head.width - 92, head.y, 64, head.height }, 12, COL_DIM, 2);
        Rectangle muteBtn = { head.x + head.width - 24, head.y + 3, 20, head.height - 6 };
        if (UI_Button(UID(0x7A, 0x100 + i), muteBtn, "M", t->muted)) { t->muted = !t->muted; Changed(); }
        Tip(muteBtn, t->muted ? "Muted: the track does nothing (click to turn it on)" : "Mute the track");
        if (t->role[0] && t->type != SEQ_CAMERA && Seq_FindNode(t->role) < 0)
        {
            DrawCircle((int)(head.x + head.width - 32), (int)(head.y + head.height/2), 3, LOG_WARN_C);
            Tip((Rectangle){ head.x + head.width - 38, head.y, 12, head.height }, TextFormat("No node named '%s' in this scene", t->role));
        }
        if (i % 2) DrawRectangleRec(row, Fade(WHITE, 0.02f));
        if (selected) DrawRectangleRec(row, Fade(COL_ACCENT, 0.06f));
        DrawLineV((Vector2){ row.x, row.y + row.height }, (Vector2){ row.x + row.width, row.y + row.height }, COL_BORDER);
        LaneKeys(t, i, row, lanes);
        if (CheckCollisionPointRec(m, head) && m.x < head.x + head.width - 26) hoverTrack = i;
        if (CheckCollisionPointRec(m, row))
        {
            hoverTrack = i;
            for (int k = 0; k < t->keyCount; k++) if (fabsf(TimeX(lanes, t->keys[k].time) - m.x) <= 7) hoverKey = k;
        }
    }
    UI_PopClip();
    if (seq->trackCount == 0)
        UI_TextIn("Select a node in the scene, then + Track. Or move a node and press Key (K) to key its transform.", (Rectangle){ lanes.x + 10, lanes.y + 8, lanes.width - 20, 20 }, 14, COL_DIM, 0);

    // Playhead
    float px = TimeX(lanes, playhead);
    if (px >= lanes.x && px <= lanes.x + lanes.width)
    {
        DrawLineEx((Vector2){ px, ruler.y }, (Vector2){ px, lanes.y + lanes.height }, 2, COL_ACCENT);
        DrawTriangle((Vector2){ px - 6, ruler.y }, (Vector2){ px, ruler.y + 8 }, (Vector2){ px + 6, ruler.y }, COL_ACCENT);
    }

    // Mouse
    bool blocked = UI_InputBlocked() || UI_MouseCaptured() || UI_IsTyping();
    if (!blocked && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        bool inLanes = CheckCollisionPointRec(m, lanes), inRuler = CheckCollisionPointRec(m, ruler), inHeads = CheckCollisionPointRec(m, heads);
        if (inRuler) { drag = TD_SCRUB; tlPlaying = false; }
        else if (inLanes && hoverTrack >= 0 && hoverKey >= 0)
        {
            selTrack = hoverTrack; selKey = hoverKey;
            drag = TD_KEY;
            dragGrab = XTime(lanes, m.x) - seq->tracks[selTrack].keys[selKey].time;
            playhead = seq->tracks[selTrack].keys[selKey].time;
            poseDirty = true;
        }
        else if (inLanes)
        {
            bool dbl = GetTime() - lastClickTime < 0.35 && lastClickTrack == hoverTrack;
            if (dbl && hoverTrack >= 0) AddKeyAt(hoverTrack, Snap(XTime(lanes, m.x)));
            else
            {
                if (hoverTrack >= 0) { selTrack = hoverTrack; selKey = -1; }
                drag = TD_SCRUB; tlPlaying = false;
            }
            lastClickTime = GetTime();
            lastClickTrack = hoverTrack;
        }
        else if (inHeads) { selTrack = hoverTrack; selKey = -1; }
    }
    if (drag != TD_NONE)
    {
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) drag = TD_NONE;
        else if (drag == TD_SCRUB) { float t = Clamp(Snap(XTime(lanes, m.x)), 0, seq->length); if (t != playhead) { playhead = t; poseDirty = true; } }
        else if (drag == TD_KEY && selTrack >= 0 && selKey >= 0)
        {
            SeqTrack *t = &seq->tracks[selTrack];
            float nt = Snap(XTime(lanes, m.x) - dragGrab);
            if (nt != t->keys[selKey].time)
            {
                t->keys[selKey].time = nt;
                selKey = Seq_ResortKey(t, selKey);
                if (nt > seq->length) seq->length = nt;
                playhead = nt;
                Changed();
            }
        }
        if (drag == TD_NONE && selTrack >= 0 && selKey >= 0)    // dropped on another key's time: keep the one dropped
        {
            SeqTrack *t = &seq->tracks[selTrack];
            for (int k = 0; k < t->keyCount; k++)
                if (k != selKey && fabsf(t->keys[k].time - t->keys[selKey].time) < 1e-4f) { Seq_RemoveKey(t, k); if (k < selKey) selKey--; Changed(); break; }
        }
    }

    // Keys
    if (tlHover && !UI_IsTyping() && !UI_PopupOpen())
    {
        if (IsKeyPressed(KEY_SPACE)) { tlPlaying = !tlPlaying; if (tlPlaying && playhead >= seq->length - 1e-4f) playhead = 0; }
        if (IsKeyPressed(KEY_DELETE) || IsKeyPressed(KEY_BACKSPACE)) DeleteSelectedKey();
        if (IsKeyPressed(KEY_K)) KeyNow();
        if (IsKeyPressed(KEY_HOME)) { playhead = 0; poseDirty = true; }
        if (IsKeyPressed(KEY_END)) { playhead = seq->length; poseDirty = true; }
        if (IsKeyPressed(KEY_LEFT)) { playhead = fmaxf(playhead - TL_SNAP, 0); poseDirty = true; }
        if (IsKeyPressed(KEY_RIGHT)) { playhead = fminf(playhead + TL_SNAP, seq->length); poseDirty = true; }
        if (ctrl && IsKeyPressed(KEY_Z)) { if (shift) Redo(); else Undo(); }
        if (ctrl && IsKeyPressed(KEY_Y)) Redo();
    }

    // Fields on the right
    if (showInsp)
    {
        Rectangle insp = { r.x + r.width - TL_INSP, r.y + TL_BAR, TL_INSP, r.height - TL_BAR };
        DrawRectangleRec(insp, COL_PANEL);
        DrawLineV((Vector2){ insp.x, insp.y }, (Vector2){ insp.x, insp.y + insp.height }, COL_BORDER);
        UI_PushClip(insp);
        ix = insp.x + 10; iy = insp.y + 8; iw = insp.width - 20;
        if (selTrack >= 0 && selTrack < seq->trackCount)
        {
            SeqTrack *t = &seq->tracks[selTrack];
            if (selKey >= 0 && selKey < t->keyCount) KeyInspector(t, &t->keys[selKey]);
            else TrackInspector(t);
        }
        else SequenceInspector();
        UI_PopClip();
    }
}

// The editor's screenshot script (--shot): select a key and put the playhead somewhere
void Timeline_ShotSelect(int track, int key, float time)
{
    if (!seq) return;
    selTrack = track < seq->trackCount ? track : -1;
    selKey = selTrack >= 0 && key < seq->tracks[selTrack].keyCount ? key : -1;
    playhead = Clamp(time, 0, seq->length);
    poseDirty = true;
}
