// Editor: the inspector (properties, components, prefab and animation sections)
#include "editor.h"

// --- Inspector ---
float inspScroll = 0;
bool compClosed[MAX_COMPONENT_TYPES];
static int addMenuComp[MAX_COMPONENT_TYPES], addMenuCompCount = 0, addMenuObj = -1;    // the open Add Component menu
static const char *addMenuCompNames[MAX_COMPONENT_TYPES];
bool openAddMenu = false;        // open the Add Component menu on the next inspector draw
#define MAX_FILE_MENU 40
static char fileMenuPaths[MAX_FILE_MENU][OBJ_NAME];     // the open file-picker menu of a PT_FILE row
static const char *fileMenuNames[MAX_FILE_MENU + 3];
static int fileMenuCount = 0, fileMenuPid = -1, fileMenuObj = -1;
static int fileMenuActions = 0, fileMenuNew = -1, fileMenuOpen = -1;   // entries before the file list
static char fileMenuOpenLabel[OBJ_NAME + 8];
static bool fileMenuNewBuild;           // "New script..." writes a build script (ProceduralMesh)
static bool fileMenuMat;                // a material property: "New material...", and Edit opens the material in the Inspector
#define MAX_CHOICE_MENU 64
static char choiceMenuValues[MAX_CHOICE_MENU][OBJ_NAME];    // a PT_STRING row's choices, this frame
static char choiceMenuShown[MAX_CHOICE_MENU][OBJ_NAME];     // the choices of the open menu
static const char *choiceMenuNames[MAX_CHOICE_MENU + 1];
static int choiceMenuCount = 0, choiceMenuPid = -1, choiceMenuObj = -1;

// Opens a file in the data folder with the program the system associates with it (e.g. a text editor for .lua)
void OpenDataFile(const char *path)
{
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", Data_Dir(), path);
    if (!FileExists(full)) { Log(LOG_ERR_C, "%s not found.", full); return; }
    if (!Os_OpenPath(full)) { Log(LOG_ERR_C, "Could not open %s.", full); return; }
    Log(LOG_INFO_C, "Opened %s", full);
}

// "New script...": writes scripts/<node name>.lua from a template and points the property at it.
// build: the build-script template (a ProceduralMesh), else the play-script one.
static void NewScriptFor(char *path, bool build)
{
    const Object *o = Scene_Get(sel);
    char name[OBJ_NAME] = "script";
    if (o && o->name[0])
    {
        int n = 0;
        for (const char *s = o->name; *s && n < 30; s++)
            name[n++] = (isalnum((unsigned char)*s) || *s == '-') ? (char)tolower((unsigned char)*s) : '_';
        name[n] = 0;
    }
    char rel[OBJ_NAME];
    for (int k = 1; k < 100; k++)
    {
        if (k == 1) snprintf(rel, sizeof(rel), "scripts/%s.lua", name);
        else snprintf(rel, sizeof(rel), "scripts/%s_%d.lua", name, k);
        if (build ? Script_NewBuildFile(rel) : Script_NewFile(rel))
        {
            snprintf(path, OBJ_NAME, "%s", rel);
            if (build) Log(LOG_OK_C, "Created %s/%s. Click ... > Open to edit it; the mesh is rebuilt each time you save.", Data_Dir(), rel);
            else Log(LOG_OK_C, "Created %s/%s. Click ... > Open to edit it; it reloads while playing when you save.", Data_Dir(), rel);
            return;
        }
        char full[DATA_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", Data_Dir(), rel);
        if (!FileExists(full)) break;           // could not write it
    }
    Log(LOG_ERR_C, "Could not create a script file in %s/scripts.", Data_Dir());
}

// Add or remove a component on the selected object (one undo step each)
void AddComponent(int type)
{
    Object *o = Scene_Get(sel);
    if (!o || Obj_Comp(o, type)) return;
    if (playing) { Log(LOG_WARN_C, "Stop playing before adding components."); return; }
    TrackCommit();      // earlier edits become their own undo step
    if (!Obj_AddComp(o, type)) { Log(LOG_WARN_C, "%s already has %d components.", o->name, MAX_COMPONENTS); return; }
    compClosed[type] = false;
    snprintf(trackLabel, sizeof(trackLabel), "Add %s", Comp_Info(type)->name);
    TrackCommit();
    Log(LOG_INFO_C, "Added component %s to %s", Comp_Info(type)->name, o->name);
}

static void RemoveComponent(int type)
{
    Object *o = Scene_Get(sel);
    if (!o) return;
    if (playing) { Log(LOG_WARN_C, "Stop playing before removing components."); return; }
    if (Obj_CompRequired(o, type)) { Log(LOG_WARN_C, "%s is part of the %s class and cannot be removed.", Comp_Info(type)->name, Scene_Class(o->cls)->name); return; }
    TrackCommit();
    if (!Obj_RemoveComp(o, type)) return;
    snprintf(trackLabel, sizeof(trackLabel), "Remove %s", Comp_Info(type)->name);
    TrackCommit();
    Log(LOG_INFO_C, "Removed component %s from %s", Comp_Info(type)->name, o->name);
}

// Read-only lines from a class's describe hook; the first line is the headline
static float DrawDescription(const ClassInfo *sc, const Object *o, Rectangle area, float cy)
{
    char buf[512] = "";
    sc->describe(o, buf, sizeof(buf));
    char *line = buf;
    for (int k = 0; line && *line; k++)
    {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        UI_TextIn(line, (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, k == 0 ? 15 : 13, k == 0 ? COL_TEXT : COL_DIM, 0);
        cy += 22;
        line = nl ? nl + 1 : NULL;
    }
    return cy + 2;
}

// data: the Object for class props, the component data for component props
// overridden: the value differs from the prefab the node comes from (shown in the prefab color)
float Insp_PropRow(const PropDesc *p, void *data, float x, float y, float w, int pid, bool overridden, const ComponentInfo *ki)
{
    float labelW = fminf(w*0.42f, 150);
    float h = 26;
    if (overridden) DrawRectangle((int)x + 5, (int)y + 4, 3, (int)h - 8, COL_PREFAB);
    UI_TextIn(p->label, (Rectangle){ x + 12, y, labelW - 12, h }, 15, overridden ? COL_PREFAB : COL_DIM, 0);
    Rectangle f = { x + labelW, y + 2, w - labelW - 8, h - 4 };
    char *base = (char *)data + p->offset;
    switch (p->type)
    {
        case PT_FLOAT: UI_FloatField(UID(pid, 0), f, (float *)base, p->step, p->min, p->max, (Color){ 0 }, NULL); break;
        case PT_INT: UI_IntField(UID(pid, 0), f, (int *)base, (int)p->min, (int)p->max); break;
        case PT_BOOL: UI_Checkbox(UID(pid, 0), f, (bool *)base); break;
        case PT_COLOR: UI_ColorField(UID(pid, 0), f, (Color *)base); break;
        case PT_ENUM: UI_EnumField(UID(pid, 0), f, (int *)base, p->enumNames, p->enumCount); break;
        case PT_STRING:
        {
            const Object *o = Scene_Get(sel);
            int nc = (ki && ki->choices && o) ? ki->choices(o, data, p->key, choiceMenuValues, MAX_CHOICE_MENU) : 0;
            if (nc == 0) { UI_TextField(UID(pid, 0), f, base, OBJ_NAME, NULL); break; }
            // A field plus a button listing the values the component accepts (clip names, bones)
            Rectangle tf = { f.x, f.y, f.width - 30, f.height }, bt = { f.x + f.width - 27, f.y, 27, f.height };
            UI_TextField(UID(pid, 0), tf, base, OBJ_NAME, "(none)");
            if (UI_Button(UID(pid, 1), bt, "v", false))
            {
                choiceMenuNames[0] = "(none)";
                for (int i = 0; i < nc; i++) { memcpy(choiceMenuShown[i], choiceMenuValues[i], OBJ_NAME); choiceMenuNames[i + 1] = choiceMenuShown[i]; }
                choiceMenuCount = nc;
                choiceMenuPid = pid; choiceMenuObj = sel;
                UI_OpenMenu(0x6310, (Vector2){ f.x, f.y + f.height }, choiceMenuNames, nc + 1);
            }
            if (choiceMenuPid == pid && choiceMenuObj == sel)
            {
                int r = UI_MenuResult(0x6310);
                if (r == 0) base[0] = 0;
                else if (r > 0 && r <= choiceMenuCount) snprintf(base, OBJ_NAME, "%s", choiceMenuShown[r - 1]);
                if (r >= 0) choiceMenuPid = -1;
            }
        } break;
        case PT_FILE:
        {
            // A material's texture map: "..." opens a file window, x clears the map
            if (p->enumNames == Mat_TextureExtensions)
            {
                bool set = base[0] != 0;
                Rectangle tf = { f.x, f.y, f.width - (set ? 58 : 30), f.height }, xb = { f.x + f.width - 57, f.y, 27, f.height }, bt = { f.x + f.width - 27, f.y, 27, f.height };
                UI_TextField(UID(pid, 0), tf, base, OBJ_NAME, "(none)");
                if (set && UI_Button(UID(pid, 2), xb, "x", false)) base[0] = 0;
                if (set && UI_Hover(xb)) Tooltip("No map", GetMousePosition());
                if (UI_Button(UID(pid, 1), bt, "...", false))
                {
                    char rel[OBJ_NAME];
                    if (MatEdit_PickTexture(base, rel)) snprintf(base, OBJ_NAME, "%s", rel);
                }
                if (UI_Hover(bt)) Tooltip("Choose an image", GetMousePosition());
                break;
            }
            // Path field plus a "..." button listing the matching files in the data folder
            Rectangle tf = { f.x, f.y, f.width - 30, f.height }, bt = { f.x + f.width - 27, f.y, 27, f.height };
            UI_TextField(UID(pid, 0), tf, base, OBJ_NAME, "(none)");
            bool isBuild = p->enumNames == ProcMesh_Extensions;
            bool isScript = p->enumNames == Script_Extensions || isBuild;
            bool isMat = p->enumNames == Mat_Extensions;
            if (UI_Button(UID(pid, 1), bt, "...", false))
            {
                // Menu: (none), [New script...], [Open <file>], then the matching files
                fileMenuActions = 0;
                fileMenuNames[fileMenuActions++] = "(none)";
                fileMenuNew = isScript || isMat ? fileMenuActions : -1;
                fileMenuNewBuild = isBuild;
                fileMenuMat = isMat;
                if (isScript || isMat) fileMenuNames[fileMenuActions++] = isMat ? "New material..." : isBuild ? "New build script..." : "New script...";
                fileMenuOpen = base[0] ? fileMenuActions : -1;
                if (base[0]) { snprintf(fileMenuOpenLabel, sizeof(fileMenuOpenLabel), "%s %s", isMat ? "Edit" : "Open", GetFileName(base)); fileMenuNames[fileMenuActions++] = fileMenuOpenLabel; }
                fileMenuCount = Res_ListFiles(p->enumNames, p->enumCount, fileMenuPaths, MAX_FILE_MENU);
                for (int i = 0; i < fileMenuCount; i++) fileMenuNames[fileMenuActions + i] = fileMenuPaths[i];
                fileMenuPid = pid; fileMenuObj = sel;
                UI_OpenMenu(0x6300, (Vector2){ f.x, f.y + f.height }, fileMenuNames, fileMenuActions + fileMenuCount);
                if (fileMenuCount == 0 && !isScript && !isMat) Log(LOG_WARN_C, "No matching files in %s (drop a file on the viewport or copy it into the project folder).", Data_Dir());
            }
            if (fileMenuPid == pid && fileMenuObj == sel)
            {
                int r = UI_MenuResult(0x6300);
                if (r == 0) base[0] = 0;
                else if (r >= 0 && r == fileMenuNew && fileMenuMat)
                {
                    const Object *so = Scene_Get(sel);
                    char rel[OBJ_NAME];
                    if (MatEdit_New(so ? so->name : NULL, rel)) { snprintf(base, OBJ_NAME, "%s", rel); MatEdit_Open(rel); }
                }
                else if (r >= 0 && r == fileMenuNew) NewScriptFor(base, fileMenuNewBuild);
                else if (r >= 0 && r == fileMenuOpen && fileMenuMat) MatEdit_Open(base);
                else if (r >= 0 && r == fileMenuOpen) OpenDataFile(base);
                else if (r >= fileMenuActions && r < fileMenuActions + fileMenuCount) snprintf(base, OBJ_NAME, "%s", fileMenuPaths[r - fileMenuActions]);
                if (r >= 0) fileMenuPid = -1;
            }
        } break;
        case PT_VEC3:
        {
            float *v = (float *)base;
            Rectangle row = f;
            if (f.width < 190)          // narrow: the three fields span the whole width below the label
            {
                row = (Rectangle){ x + 12, y + h, w - 20, h - 4 };
                h *= 2;
            }
            float fw = (row.width - 8)/3;
            for (int k = 0; k < 3; k++) UI_FloatField(UID(pid, k + 1), (Rectangle){ row.x + k*(fw + 4), row.y, fw, row.height }, &v[k], p->step, p->min, p->max, axisCol[k], NULL);
        } break;
    }
    return h;
}

// Instance roots: the prefab file, how many values differ from it, and Apply / Revert / Unpack.
// Parts: where they come from.
static float DrawPrefabSection(const Object *o, int inst, Rectangle area, float cy)
{
    const Object *root = Scene_Get(inst);
    Rectangle box = { area.x + 4, cy, area.width - 8, o->prefabPart ? 74 : 88 };
    UI_RoundRect(box, UI_RADIUS, Fade(COL_PREFAB, 0.11f));
    UI_RoundRect((Rectangle){ box.x, box.y + 4, 3, box.height - 8 }, 1.5f, COL_PREFAB);
    if (!o->prefabPart)
    {
        int n = Prefab_OverrideCount(inst);
        UI_TextIn(TextFormat("Prefab: %s", root->prefab), (Rectangle){ box.x + 10, cy + 4, box.width - 16, 20 }, 15, COL_PREFAB, 0);
        UI_TextIn(!Prefab_Loaded(root->prefab) ? "The file is missing or unreadable: values saved in the scene are kept."
                  : n ? TextFormat("%d override%s (marked in violet)", n, n == 1 ? "" : "s") : "Matches the prefab",
                  (Rectangle){ box.x + 10, cy + 24, box.width - 16, 18 }, 13, COL_DIM, 0);
        float bw = (box.width - 32)/4;
        Rectangle b0 = { box.x + 10, cy + 50, bw, 28 }, b1 = { b0.x + bw + 4, b0.y, bw, 28 }, b2 = { b1.x + bw + 4, b0.y, bw, 28 }, b3 = { b2.x + bw + 4, b0.y, bw, 28 };
        bool edit = UI_Button(0x6404, b3, "Edit", false) && !playing;
        if (UI_Button(0x6400, b0, "Apply", false) && !playing) ApplyInstance(inst);
        if (UI_Button(0x6401, b1, "Revert", false) && !playing) RevertInstance(inst);
        if (UI_Button(0x6402, b2, "Unpack", false) && !playing) UnpackInstance(inst);
        if (UI_Hover(b0)) UI_TextIn("Save this instance into the prefab file: every instance updates", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b1)) UI_TextIn("Drop the overrides (keeps name and transform)", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b2)) UI_TextIn("Turn the instance into plain nodes, no longer linked", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (UI_Hover(b3)) UI_TextIn("Open the prefab file in its own tab", (Rectangle){ box.x + 10, cy + box.height, box.width, 18 }, 13, COL_DIM, 0);
        if (edit) { char p[OBJ_NAME]; snprintf(p, sizeof(p), "%s", root->prefab); OpenDoc(p, DOC_PREFAB); return cy + box.height + 22; }
        return cy + box.height + 22;
    }
    UI_TextIn(TextFormat("Part of '%s' (%s)", root->name, root->prefab), (Rectangle){ box.x + 10, cy + 4, box.width - 16, 20 }, 15, COL_PREFAB_PART, 0);
    UI_TextIn("Values you change here are saved as overrides.", (Rectangle){ box.x + 10, cy + 24, box.width - 16, 18 }, 13, COL_DIM, 0);
    if (UI_Button(0x6403, (Rectangle){ box.x + 10, cy + 44, box.width - 20, 24 }, "Select Instance", false)) { Select(inst); scrollToSel = true; }
    return cy + box.height + 8;
}

// Animator: preview the model's clips in the viewport. Only the playback state changes (nothing is
// saved), except the Start buttons, which set the Animator's clip.
static bool animScrub = false;      // dragging on the timeline

static float DrawAnimationTools(const Object *o, AnimatorData *ad, Rectangle area, float cy)
{
    const ModelRes *r = Anim_Model(o->id);
    if (!r || r->skin->clipCount == 0) return cy;
    const ModelSkin *s = r->skin;
    int id = o->id, clip = Anim_Clip(id);
    bool on = Anim_IsPlaying(id);
    float x = area.x + 12, w = area.width - 24;
    UI_Text(playing ? "Preview (stop playing to use it)" : "Preview", x, cy + 4, 13, COL_DIM);
    cy += 22;
    // Transport: play / pause, stop, one frame forward
    float bw = (w - 8)/3;
    if (UI_Button(0x6500, (Rectangle){ x, cy, bw, 26 }, on ? "Pause" : "Play", on) && !playing)
    {
        if (on) Anim_SetPaused(id, true);
        else if (Anim_Time(id) > 0) Anim_SetPaused(id, false);
        else Anim_Play(id, NULL, 0, ad->loop);
    }
    if (UI_Button(0x6501, (Rectangle){ x + bw + 4, cy, bw, 26 }, "Stop", false) && !playing) Anim_Stop(id);
    if (UI_Button(0x6502, (Rectangle){ x + 2*(bw + 4), cy, bw, 26 }, "Frame >", false) && !playing)
    {
        Anim_SetPaused(id, true);
        Anim_SetTime(id, Anim_Time(id) + 1.0f/ANIM_FPS);
    }
    cy += 32;
    // Timeline: drag to scrub (pauses)
    float len = clip >= 0 ? s->clips[clip].duration : 0, t = Anim_Time(id);
    Rectangle bar = { x, cy, w, 24 };
    UI_RoundRect(bar, 4, COL_PANEL2);
    if (len > 0)
    {
        float px = x + w*Clamp(t/len, 0, 1);
        UI_RoundRect((Rectangle){ x, cy, px - x, bar.height }, 4, Fade(COL_ACCENT, 0.3f));
        for (float k = 0.25f; k < len; k += 0.25f)
        {
            float tx = x + w*k/len;
            bool sec = fmodf(k + 0.001f, 1.0f) < 0.01f;
            DrawLineEx((Vector2){ tx, cy + bar.height - (sec ? 9 : 5) }, (Vector2){ tx, cy + bar.height }, 1, COL_DIM);
        }
        DrawLineEx((Vector2){ px, cy - 2 }, (Vector2){ px, cy + bar.height + 2 }, 2, COL_ACCENT);
    }
    UI_TextIn(TextFormat("%.2f / %.2f s    frame %d / %d", t, len, (int)roundf(t*ANIM_FPS), clip >= 0 ? s->clips[clip].frameCount - 1 : 0), bar, 13, COL_TEXT, 1);
    if (UI_Hover(bar) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !UI_InputBlocked() && !playing) animScrub = true;
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT) || playing) animScrub = false;
    if (animScrub && len > 0)
    {
        Anim_SetPaused(id, true);
        Anim_SetTime(id, Clamp((GetMousePosition().x - x)/w, 0, 1)*len);
    }
    cy += 32;
    // The clips: click one to preview it; Start makes it the clip the Animator starts with
    int startClip = Anim_ClipIndex(r, ad->clip);
    if (startClip < 0) startClip = 0;
    for (int i = 0; i < s->clipCount; i++)
    {
        Rectangle row = { x, cy, w - 62, 24 }, sb = { x + w - 58, cy, 58, 24 };
        if (UI_Button(0x6510 + i*2, row, TextFormat("%s   (%.2f s)", s->clips[i].name, s->clips[i].duration), i == clip) && !playing)
            Anim_Play(id, s->clips[i].name, 0, ad->loop);
        if (UI_Button(0x6511 + i*2, sb, i == startClip ? "Start" : "Use", i == startClip) && !playing && i != startClip)
        {
            snprintf(ad->clip, OBJ_NAME, "%s", s->clips[i].name);
            snprintf(trackLabel, sizeof(trackLabel), "Animator clip");
        }
        if (UI_Hover(sb)) Tooltip(i == startClip ? "The Animator starts with this clip" : "Start with this clip when play starts", GetMousePosition());
        cy += 28;
        if (i >= 30) break;
    }
    UI_TextIn(TextFormat("%d bones. Previews are not saved; Animate (ribbon) plays every Animator.", s->boneCount), (Rectangle){ x, cy, w, 20 }, 13, COL_DIM, 0);
    return cy + 26;
}

void DrawInspector(Rectangle r)
{
    if (MatEdit_Active()) { DrawMaterialInspector(r); return; }
    Object *o = Scene_Get(sel);
    if (!o)
    {
        UI_TextIn("Select a node in the Scene dock or the viewport.", (Rectangle){ r.x, r.y + 10, r.width, 24 }, 15, COL_DIM, 1);
        return;
    }
    const ClassInfo *ci = Scene_Class(o->cls);
    // header
    float y = r.y + 6;
    NodeIcon(o->id, (Vector2){ r.x + 16, y + 13 }, 8);
    if (o->prefabPart) UI_TextIn(o->name, (Rectangle){ r.x + 34, y, r.width - 40, 26 }, 15, COL_PREFAB_PART, 0);     // names of parts come from the prefab
    else UI_TextField(0x6001, (Rectangle){ r.x + 30, y, r.width - 36, 26 }, o->name, OBJ_NAME, "Name");
    y += 32;
    int inst = Prefab_InstanceRoot(sel);
    // the class and the classes it extends, as chips: [Model] extends [Node3D] [Node]
    float chx = r.x + 10;
    for (int c = o->cls; c >= 0 && chx < r.x + r.width - 40; c = Scene_Class(c)->parent)
    {
        const char *nm = Scene_Class(c)->name;
        float cw = UI_TextWidth(nm, 13) + 16;
        UI_Chip((Rectangle){ chx, y, cw, 18 }, nm, c == o->cls ? COL_ACCENT_D : COL_PANEL2, c == o->cls ? COL_TEXT : COL_DIM);
        chx += cw + 5;
        if (c == o->cls && Scene_Class(c)->parent >= 0) { UI_Text("extends", chx, y + 1, 13, COL_DIM); chx += UI_TextWidth("extends", 13) + 6; }
    }
    y += 26;

    Rectangle area = { r.x, y, r.width, r.y + r.height - y };
    if (UI_Hover(area)) inspScroll -= GetMouseWheelMove()*60;
    UI_PushClip(area);
    float cy = area.y - inspScroll;
    if (inst >= 0) cy = DrawPrefabSection(o, inst, area, cy);
    // sections: the node's own class first, then the classes it extends
    for (int c = o->cls; c >= 0; c = Scene_Class(c)->parent)
    {
        const ClassInfo *sc = Scene_Class(c);
        int nprops = 0;
        for (int i = 0; i < sc->propCount; i++) if (sc->props[i].type != PT_STRING) nprops++;
        bool info = (c == CLS_NODE) || sc->describe;
        if (nprops == 0 && !info) continue;
        Rectangle hdr = { area.x + 6, cy, area.width - 12, 24 };
        bool hh = UI_Hover(hdr);
        UI_RoundRect(hdr, 4, hh ? COL_HOVER : COL_PANEL2);
        bool open = !sectionClosed[c];
        Vector2 ac = { hdr.x + hdr.width - 14, hdr.y + 12 };      // the fold arrow sits on the right
        if (open) DrawTriangle((Vector2){ ac.x - 4, ac.y - 2 }, (Vector2){ ac.x, ac.y + 3 }, (Vector2){ ac.x + 4, ac.y - 2 }, COL_DIM);
        else DrawTriangle((Vector2){ ac.x - 2, ac.y - 4 }, (Vector2){ ac.x - 2, ac.y + 4 }, (Vector2){ ac.x + 3, ac.y }, COL_DIM);
        ClassIcon(c, (Vector2){ hdr.x + 14, hdr.y + 12 }, 6);
        UI_Text(sc->name, hdr.x + 28, hdr.y + 4, 15, COL_TEXT);        // as written, like the class chips and component headers
        if (hh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) sectionClosed[c] = !sectionClosed[c];
        cy += 28;
        if (!open) continue;
        for (int i = 0; i < sc->propCount; i++)
        {
            if (sc->props[i].type == PT_STRING) continue;
            cy += Insp_PropRow(&sc->props[i], o, area.x, cy, area.width, c*64 + i + 1, Prefab_IsOverridden(sel, -1, &sc->props[i]), NULL) + 2;
        }
        if (c == CLS_NODE)
        {
            UI_TextIn(TextFormat("Node ID: %d     Children: %d", sel, childCount[sel]), (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, 13, COL_DIM, 0);
            cy += 24;
            if (Scene_Class(o->cls)->singleton) { UI_TextIn("Required by the game (cannot be deleted)", (Rectangle){ area.x + 12, cy, area.width - 20, 20 }, 13, (Color){ 240, 190, 90, 255 }, 0); cy += 22; }
        }
        if (sc->describe) cy = DrawDescription(sc, o, area, cy);
        cy += 4;
    }
    // One section per component, in the order they were added
    int removeType = -1;
    for (int k = 0; k < o->compCount; k++)
    {
        int type = o->comps[k].type;
        const ComponentInfo *ki = Comp_Info(type);
        if (!ki) continue;
        bool fromPrefab = inst >= 0 && !Prefab_IsOverridden(sel, type, NULL);     // the prefab has it
        bool required = Obj_CompRequired(o, type) || fromPrefab;
        Rectangle hdr = { area.x + 6, cy, area.width - 12, 24 };
        Rectangle xBtn = { hdr.x + hdr.width - 46, hdr.y + 2, 20, 20 };
        bool overX = !required && UI_Hover(xBtn);
        bool hh = UI_Hover(hdr) && !overX;
        UI_RoundRect(hdr, 4, hh ? COL_HOVER : COL_PANEL2);
        UI_RoundRect((Rectangle){ hdr.x, hdr.y + 4, 3, hdr.height - 8 }, 1.5f, COL_ACCENT);
        bool open = !compClosed[type];
        Vector2 ac = { hdr.x + hdr.width - 14, hdr.y + 12 };
        if (open) DrawTriangle((Vector2){ ac.x - 4, ac.y - 2 }, (Vector2){ ac.x, ac.y + 3 }, (Vector2){ ac.x + 4, ac.y - 2 }, COL_DIM);
        else DrawTriangle((Vector2){ ac.x - 2, ac.y - 4 }, (Vector2){ ac.x - 2, ac.y + 4 }, (Vector2){ ac.x + 3, ac.y }, COL_DIM);
        for (int q = 0; q < 4; q++)        // a 2 x 2 block: a component
            DrawRectangle((int)hdr.x + 10 + (q % 2)*5, (int)hdr.y + 7 + (q/2)*5, 4, 4, q == 0 ? COL_ACCENT : COL_DIM);
        UI_Text(ki->name, hdr.x + 28, hdr.y + 4, 15, inst >= 0 && !fromPrefab ? COL_PREFAB : COL_TEXT);
        const char *tag = Obj_CompRequired(o, type) ? "from class" : (fromPrefab ? "from prefab" : "added");
        UI_Text(tag, hdr.x + hdr.width - UI_TextWidth(tag, 13) - (required ? 28 : 50), hdr.y + 5, 13, COL_DIM);
        if (!required)
        {
            Color xc = overX ? (Color){ 240, 100, 100, 255 } : COL_DIM;
            Vector2 xc0 = { xBtn.x + 10, xBtn.y + 10 };
            DrawLineEx((Vector2){ xc0.x - 4, xc0.y - 4 }, (Vector2){ xc0.x + 4, xc0.y + 4 }, 2, xc);
            DrawLineEx((Vector2){ xc0.x - 4, xc0.y + 4 }, (Vector2){ xc0.x + 4, xc0.y - 4 }, 2, xc);
            if (overX && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !playing) removeType = type;
        }
        if (hh && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) compClosed[type] = !compClosed[type];
        cy += 28;
        if (!open) continue;
        PropDesc props[MAX_PROPS];          // fixed properties, then per-data ones (a build script's parameters)
        int np = Comp_Props(type, o->comps[k].data, props, MAX_PROPS);
        for (int i = 0; i < np; i++)
        {
            if (props[i].flags & PROP_RUNTIME) continue;        // set by scripts while playing
            cy += Insp_PropRow(&props[i], o->comps[k].data, area.x, cy, area.width, (MAX_CLASSES + type)*64 + i + 1,
                          Prefab_IsOverridden(sel, type, &props[i]), ki) + 2;
        }
        if (type == COMP_ANIMATOR) cy = DrawAnimationTools(o, (AnimatorData *)o->comps[k].data, area, cy);
        if (type == COMP_RAGDOLL || type == COMP_RAGDOLL_BONE) cy = DrawRagdollTools(o, area, cy);
        if (ki->describe)
        {
            char buf[512] = "";
            ki->describe(o, o->comps[k].data, buf, sizeof(buf));
            for (char *line = buf; line && *line; )
            {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                UI_TextIn(line, (Rectangle){ area.x + 12, cy, area.width - 20, 22 }, 13, COL_DIM, 0);
                cy += 22;
                line = nl ? nl + 1 : NULL;
            }
        }
        cy += 4;
    }
    if (removeType >= 0) RemoveComponent(removeType);
    // Add Component: addable types the object does not have yet
    int avail[MAX_COMPONENT_TYPES], addable = 0;
    for (int t = 0; t < Comp_TypeCount(); t++) if (Comp_Info(t)->addable && !Obj_Comp(o, t)) avail[addable++] = t;
    for (int i = 1; i < addable; i++)       // by name, so a long list is easy to scan
        for (int j = i; j > 0 && strcmp(Comp_Info(avail[j - 1])->name, Comp_Info(avail[j])->name) > 0; j--) { int k = avail[j]; avail[j] = avail[j - 1]; avail[j - 1] = k; }
    if (addable > 0 && o->compCount < MAX_COMPONENTS && !playing)
    {
        Rectangle b = { area.x + 12, cy + 4, area.width - 24, 26 };
        if (UI_Button(0x6200, b, "Add Component...", false) || openAddMenu)
        {
            for (int i = 0; i < addable; i++) { addMenuComp[i] = avail[i]; addMenuCompNames[i] = Comp_Info(avail[i])->name; }
            addMenuCompCount = addable;
            addMenuObj = sel;
            UI_OpenMenu(0x6201, (Vector2){ b.x, b.y + b.height }, addMenuCompNames, addable);
        }
        cy += 36;
    }
    openAddMenu = false;
    int added = UI_MenuResult(0x6201);
    if (added >= 0 && added < addMenuCompCount && addMenuObj == sel) AddComponent(addMenuComp[added]);
    // Objects with a variation seed get a shuffle button
    const PropDesc *seedProp = NULL;
    int *seed = (int *)Obj_FindProp(o, "seed", &seedProp);
    if (seed && seedProp->type == PT_INT)
    {
        if (UI_Button(0x6100, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Randomize Variation Seed", false))
            *seed = GetRandomValue((int)seedProp->min, (int)seedProp->max);
        cy += 36;
    }
    // Light probe volumes are baked from here (all of the scene's at once: their light bounces between them)
    if (PROBE_VOLUME_DATA(o))
    {
        if (UI_Button(0x6102, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Bake Light Probes", false) && !playing)
            bakeProbesRequested = true;
        cy += 36;
    }
    // Reflection probes too (all of the scene's at once; bake the light probes first: the captures use their light)
    if (REFLECTION_PROBE_DATA(o))
    {
        if (UI_Button(0x6104, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Bake Reflection Probes", false) && !playing)
            bakeReflectionsRequested = true;
        cy += 36;
    }
    // Navigation volumes too (all of the scene's at once)
    if (NAV_VOLUME_DATA(o))
    {
        if (UI_Button(0x6103, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Bake Navigation", false) && !playing)
            BakeNav();
        cy += 36;
    }
    // A collider can be fitted around the node's geometry (one undo step, like any property edit)
    if (COLLIDER_DATA(o))
    {
        if (UI_Button(0x6101, (Rectangle){ area.x + 12, cy + 4, area.width - 24, 26 }, "Fit Collider to Geometry", false))
        {
            if (Collision_FitToGeometry(sel)) snprintf(trackLabel, sizeof(trackLabel), "Fit Collider");
            else Log(LOG_WARN_C, "%s has no geometry to fit the collider to", o->name);
        }
        cy += 36;
    }
    (void)ci;
    UI_PopClip();
    float content = cy + inspScroll - area.y;
    inspScroll = Clamp(inspScroll, 0, fmaxf(0, content - area.height + 20));
}

