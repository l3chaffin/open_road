// Editor: the scene, prefab and UI layout files open in tabs, the name dialog, saving
#include "editor.h"

// ----------------------------------------------------------------------------
// Documents: the scene and prefab files open in tabs. Only the active one is in the engine's
// scene; the others keep a copy of their nodes with their own undo history, selection and camera.
// ----------------------------------------------------------------------------
EdDoc docs[MAX_DOCS];
int docCount = 1, curDoc = 0;
bool IsPrefabDoc(void) { return docs[curDoc].kind == DOC_PREFAB; }
bool DocDirty(int i) { return i == curDoc ? dirty : docs[i].dirty; }

// ----------------------------------------------------------------------------
// Name dialog: a new scene's first save and "Save as Prefab..." ask for the file's name
// ----------------------------------------------------------------------------
static int nameAsk = NAME_NONE, nameAskId = -1;     // what is being named (the node, for a prefab)
static bool nameAskClose = false;                   // close the tab once it is saved (Save and Close)
static char nameBuf[OBJ_NAME], nameErr[OBJ_NAME + 128];
static int FindDoc(const char *rel);
static void RequestCloseNow(int i);

void AskName(int what, int id, const char *suggested)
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
    else if (nameAsk == NAME_SEQ)
    {
        if (!NameToRel(nameBuf, "sequences/", ".seq", rel, sizeof(rel))) return;
        CloseNameDialog();
        Timeline_Create(rel);
    }
    else if (nameAsk == NAME_UI)
    {
        if (!NameToRel(nameBuf, "ui/", ".ui", rel, sizeof(rel))) return;
        MakeDirectory(GetDirectoryPath(Data_Path(rel)));
        if (!UiDoc_WriteTemplate(rel, nameAskId)) { snprintf(nameErr, sizeof(nameErr), "Could not write %s.", rel); return; }
        CloseNameDialog();
        OpenDoc(rel, DOC_UI);
    }
}

void DrawNameDialog(void)
{
    if (nameAsk == NAME_NONE) return;
    if (nameAsk == NAME_PREFAB && (playing || !Scene_Get(nameAskId))) { CloseNameDialog(); return; }
    bool scene = nameAsk == NAME_SCENE, ui = nameAsk == NAME_UI, sq = nameAsk == NAME_SEQ;
    static const char *const uiKinds[] = { "HUD", "menu", "empty layout" };
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)sw, (int)sh, Fade(BLACK, 0.45f));
    Rectangle box = { floorf(sw/2 - 230), floorf(sh/2 - 95), 460, 190 };
    UI_RoundRect(box, UI_RADIUS, COL_PANEL);
    DrawRectangleRoundedLinesEx(box, UI_RADIUS*2/box.height, 6, 1, COL_BORDER);
    UI_ModalBegin();
    float x = box.x + 18, w = box.width - 36;
    UI_Text(scene ? "Save New Scene" : sq ? "New Sequence" : (ui ? "New UI Layout" : "Save as Prefab"), x, box.y + 14, 18, COL_TEXT);
    UI_TextIn(scene ? "Name of the scene file:" : sq ? "Name of the sequence file:" : ui ? TextFormat("Name of the new %s's file:", uiKinds[nameAskId >= 0 && nameAskId < 3 ? nameAskId : 2])
                                                     : TextFormat("Name of the prefab file for '%s':", Scene_Get(nameAskId)->name),
              (Rectangle){ x, box.y + 44, w, 20 }, 15, COL_DIM, 0);
    const char *pre = scene ? "" : sq ? "sequences/" : (ui ? "ui/" : "prefabs/"), *ext = scene ? ".scene" : sq ? ".seq" : (ui ? ".ui" : ".prefab");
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
    bool doOk = UI_Button(0x9301, ok, ui || sq ? "Create" : "Save", true) || enter;
    bool doCancel = UI_Button(0x9302, cancel, "Cancel", false) || esc;
    UI_ModalEnd();
    if (doCancel) { Log(LOG_INFO_C, scene ? "Save cancelled: the scene is not saved." : sq ? "New sequence cancelled." : (ui ? "New UI layout cancelled." : "Save as Prefab cancelled.")); CloseNameDialog(); }
    else if (doOk) ConfirmName();
}

// Saves the active document; a scene that has no file yet is named first
void SaveScene(void)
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

// ----------------------------------------------------------------------------
// Document tabs
// ----------------------------------------------------------------------------
// Requests from the UI run at the end of the frame (DocRequests), once nothing still draws the
// scene that is being swapped out
int docReq = REQ_NONE;
static int docReqIndex = -1, docReqKind = DOC_SCENE;
static char docReqRel[OBJ_NAME];
static int closeAsk = -1;                   // the tab whose "unsaved changes" menu is open

bool OpenDoc(const char *rel, int kind)
{
    if (playing) { Log(LOG_WARN_C, "Stop playing before opening another file."); return false; }
    docReq = REQ_OPEN; docReqKind = kind;
    snprintf(docReqRel, sizeof(docReqRel), "%s", rel);
    return true;
}
void ActivateDoc(int i) { if (!playing && i != curDoc && i >= 0 && i < docCount) { docReq = REQ_ACTIVATE; docReqIndex = i; } }
void NewSceneDoc(void) { if (!playing) docReq = REQ_NEW; }
void SaveAllDocs(void) { docReq = REQ_SAVE_ALL; }
static void RequestCloseNow(int i) { docReq = REQ_CLOSE; docReqIndex = i; }

void RequestCloseDoc(int i)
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
    Timeline_StopPreview();     // its actors belong to this document's scene
    TrackCommit();
    d->objCount = Scene_Capacity();
    d->objs = (Object *)calloc(d->objCount ? d->objCount : 1, sizeof(Object));
    d->undo = (UndoEntry *)malloc(sizeof(UndoEntry)*(undoCount ? undoCount : 1));
    // Out of memory: end with a message (LOG_FATAL exits) rather than lose the document's nodes
    if (!d->objs || !d->undo) TraceLog(LOG_FATAL, "EDITOR: out of memory putting a document away");
    for (int i = 0; i < d->objCount; i++) Obj_CopyInto(&d->objs[i], Scene_Slot(i));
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
    if (!exists && kind != DOC_SCENE) { Log(LOG_ERR_C, "%s not found.", full); return; }
    if (kind == DOC_UI)     // a layout: the engine's scene stays empty while its tab is active
    {
        UiDocState *u = UiDoc_Open(rel);
        if (!u) return;
        StashDoc(&docs[curDoc]);
        EdDoc *d = &docs[docCount];
        memset(d, 0, sizeof(*d));
        d->kind = DOC_UI; d->ui = u;
        snprintf(d->path, sizeof(d->path), "%s", full);
        snprintf(d->rel, sizeof(d->rel), "%s", rel);
        curDoc = docCount++;
        Scene_Clear();
        Scene_SetPath(d->rel);
        d->modTime = GetFileModTime(full);
        ResetSceneView();
        ResetTreeState();
        dirty = false;
        Log(LOG_OK_C, "Editing the UI layout %s: drag widgets on the canvas, P previews it, Ctrl+S saves.", rel);
        return;
    }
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
    UiDoc_Free(docs[i].ui); docs[i].ui = NULL;
    Log(LOG_INFO_C, "Closed %s", docs[i].rel);
    memmove(&docs[i], &docs[i + 1], sizeof(EdDoc)*(docCount - i - 1));
    docCount--;
    if (curDoc > i) curDoc--;
}

// Saves every tab with unsaved changes; false if one could not be saved
static bool DoSaveAll(void)
{
    int keep = curDoc;
    bool ok = !Timeline_Dirty() || Timeline_Save();
    if (Mixer_Dirty() && !playing && !Mixer_Save()) ok = false;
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

void DocRequests(void)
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

bool AnyDocDirty(void)
{
    if (Timeline_Dirty() || (!playing && Mixer_Dirty())) return true;
    for (int i = 0; i < docCount; i++) if (DocDirty(i)) return true;
    return false;
}

// The Open menu: a new scene, then the project's scene and prefab files
#define MAX_OPEN_MENU 64
static char openMenuPaths[MAX_OPEN_MENU][OBJ_NAME];
static const char *openMenuNames[MAX_OPEN_MENU + 2];
static char openMenuLabels[MAX_OPEN_MENU][OBJ_NAME + 16];
static int openMenuKind[MAX_OPEN_MENU], openMenuCount = 0;

void OpenFileMenu(int menuId, Vector2 pos)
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
    int nu = Res_ListFiles(Ui_Extensions, 1, files, MAX_OPEN_MENU);
    for (int i = 0; i < nu && n < MAX_OPEN_MENU; i++) { memcpy(openMenuPaths[n], files[i], OBJ_NAME); openMenuKind[n++] = DOC_UI; }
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
void DrawDocTabs(void)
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
        Color kc = docs[i].kind == DOC_PREFAB ? COL_PREFAB : (docs[i].kind == DOC_UI ? COL_UI_DOC : COL_ACCENT);
        if (act) UI_RoundRect((Rectangle){ t.x + 6, t.y, t.width - 12, 3 }, 1.5f, kc);
        // a small mark: a violet box for prefabs, a blue frame for UI layouts, an amber diamond for scenes
        Vector2 ic = { t.x + 13, t.y + t.height/2 + 1 };
        if (docs[i].kind == DOC_PREFAB) DrawRectangleRec((Rectangle){ ic.x - 4, ic.y - 4, 8, 8 }, act ? kc : Fade(kc, 0.6f));
        else if (docs[i].kind == DOC_UI)
        {
            DrawRectangleLinesEx((Rectangle){ ic.x - 5, ic.y - 4, 10, 8 }, 1.5f, act ? kc : Fade(kc, 0.6f));
            DrawRectangle((int)ic.x - 2, (int)ic.y - 1, 4, 2, act ? kc : Fade(kc, 0.6f));
        }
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
        Tooltip(TextFormat("%s%s", docs[hoverTab].kind == DOC_PREFAB ? "Prefab: " : (docs[hoverTab].kind == DOC_UI ? "UI layout: " : ""), docs[hoverTab].rel), (Vector2){ m.x + 12, m.y + 18 });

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

