// Scene editor. Game-agnostic: it only uses the engine API and
// reaches the game through the GameModule interface (GameModule_Get).
//
// Viewport: RMB hold = freelook (WASD/QE move, Shift fast, wheel = speed), MMB drag = orbit,
//           Shift+MMB = pan, Ctrl+MMB / wheel = zoom, LMB = select / use gizmo, F = focus
// Tools:    Q select, W move, E rotate, R scale, T local/global, Y snap (hold Ctrl to snap)
// Edit:     Ctrl+S save, Ctrl+Z undo, Ctrl+Shift+Z / Ctrl+Y redo, Ctrl+D duplicate, Del delete, F2 rename
// Prefabs:  right-click a node > Save as Prefab; + > Prefab... or drop a .prefab file to place one;
//           Edit (inspector) or right-click > Edit Prefab opens the prefab file as a scene of its own
// Files:    scenes and prefabs open in tabs above the viewport: Open / New (ribbon or the tab bar's +),
//           drop a .scene file, Ctrl+Tab next tab, Ctrl+W close, Ctrl+Shift+S save all
// Play:     F5 play in a new window, F6 play in the viewport, F8 / Esc stop
#include "editor.h"

const GameModule *gm;                       // the hosted game
char playPath[DATA_PATH_MAX];               // set in main
const char *GameName(void) { return gm->name ? gm->name : Project_Get()->name; }

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
static float leftW = 300, rightW = 360, bottomH = 180;
static bool docksUserSized = false;
#define SPLIT 6
#define GUTTER 6           // space around the dock cards
Rectangle vpRect;
static Rectangle leftRect, rightRect, bottomRect;
int splitDrag = 0;
static int leftTab = 0, rightTab = 0, bottomTab = 0;

int sel = -1;
bool dirty = false;
int tool = TOOL_SELECT;
bool localSpace = false, snapOn = false;
bool expanded[MAX_OBJECTS];
bool sectionClosed[MAX_CLASSES];

EdCam ec = { { 0, 0, 0 }, 0.6f, 0.45f, 40, 20 };
Camera3D cam;
bool freelook = false, orbiting = false;

float previewHour = 16.3f;
bool previewFollow = true;

bool playing = false;
bool bakeProbesRequested = false;
bool bakeReflectionsRequested = false;

// Bakes every visible light probe volume of the scene in the light of the editor's preview hour
static void BakeProbes(void)
{
    Log(LOG_INFO_C, "Baking light probes at %02d:%02d...", (int)previewHour, (int)((previewHour - (int)previewHour)*60));
    Env env = Play_SkyEnv(previewHour);
    ProbeBakeStats st;
    char err[256];
    if (!Probes_Bake(&env, -1, &st, err, sizeof(err))) { Log(LOG_ERR_C, "Light probes were not baked: %s", err); return; }
    snprintf(trackLabel, sizeof(trackLabel), "Bake Light Probes");
    dirty = true;                       // the volumes' Baked Data paths changed (the scene must be saved to keep them)
    Log(LOG_OK_C, "Baked %d light probe volume%s (%d probes) in %.1f s. Save the scene to keep the links to the files.",
        st.volumes, st.volumes == 1 ? "" : "s", st.probes, st.seconds);
}
// Bakes every visible reflection probe of the scene in the light of the editor's preview hour
static void BakeReflections(void)
{
    Log(LOG_INFO_C, "Baking reflection probes at %02d:%02d...", (int)previewHour, (int)((previewHour - (int)previewHour)*60));
    Env env = Play_SkyEnv(previewHour);
    ReflectionBakeStats st;
    char err[256];
    if (!Reflections_Bake(&env, -1, &st, err, sizeof(err))) { Log(LOG_ERR_C, "Reflection probes were not baked: %s", err); return; }
    snprintf(trackLabel, sizeof(trackLabel), "Bake Reflection Probes");
    dirty = true;                       // the probes' Baked Data paths changed (the scene must be saved to keep them)
    Log(LOG_OK_C, "Baked %d reflection probe%s in %.1f s. Save the scene to keep the links to the files.",
        st.probes, st.probes == 1 ? "" : "s", st.seconds);
}

// Bakes every visible navigation volume of the scene
void BakeNav(void)
{
    NavBakeStats st;
    char err[256];
    if (!Nav_Bake(-1, &st, err, sizeof(err))) { Log(LOG_ERR_C, "Navigation was not baked: %s", err); return; }
    snprintf(trackLabel, sizeof(trackLabel), "Bake Navigation");
    dirty = true;                       // the volumes' Baked Data paths changed
    Log(LOG_OK_C, "Baked %d navigation volume%s (%d walkable cells, %d separate area%s) in %.2f s. Save the scene to keep the links to the files.",
        st.volumes, st.volumes == 1 ? "" : "s", st.cells, st.regions, st.regions == 1 ? "" : "s", st.seconds);
}

bool quitRequested = false, quitNow = false;
bool animPreview = false;    // Animators with Play On Start play in the viewport (an animation session)
bool showBones = true;       // draw the skeletons of animated models in the selection
int classSel = CLS_NODE3D;


// ----------------------------------------------------------------------------
// Shortcuts
// ----------------------------------------------------------------------------
static void Shortcuts(void)
{
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (playing)
    {
        if (IsKeyPressed(KEY_F8) || IsKeyPressed(KEY_ESCAPE)) StopPlaying();
        if (IsKeyPressed(KEY_F5)) PlayInWindow();
        return;
    }
    if (UI_IsTyping() || freelook || gd.mode != GZ_NONE || quitRequested || ExportDialogOpen() || ProjectsDialogOpen()) return;
    if (ctrl && IsKeyPressed(KEY_S)) { if (shift) SaveAllDocs(); else if (Timeline_HasMouse()) Timeline_Save(); else SaveScene(); }
    if (ctrl && IsKeyPressed(KEY_TAB) && docCount > 1) ActivateDoc((curDoc + (shift ? docCount - 1 : 1)) % docCount);
    if (ctrl && IsKeyPressed(KEY_W)) RequestCloseDoc(curDoc);
    if (ctrl && IsKeyPressed(KEY_O)) OpenFileMenu(0x9200, (Vector2){ vpRect.x, vpRect.y });
    if (ctrl && IsKeyPressed(KEY_N)) NewSceneDoc();
    if (IsUiDoc())      // a UI layout tab: its own editing keys
    {
        if (IsKeyPressed(KEY_F5) || IsKeyPressed(KEY_F6)) PlayInWindow();      // explains why it does not play
        if (!UI_PopupOpen()) UiDoc_Shortcuts(ctrl, shift);
        return;
    }
    if (Timeline_HasMouse() && ctrl && (IsKeyPressed(KEY_Z) || IsKeyPressed(KEY_Y))) return;     // the Timeline's undo
    if (ctrl && IsKeyPressed(KEY_Z)) { if (shift) DoRedo(); else DoUndo(); }
    if (ctrl && IsKeyPressed(KEY_Y)) DoRedo();
    if (ctrl && IsKeyPressed(KEY_D)) DuplicateSelected();
    if (IsKeyPressed(KEY_DELETE) && !Timeline_HasMouse()) DeleteSelected();    // over the Timeline, Delete removes its key
    if (IsKeyPressed(KEY_F5)) PlayInWindow();
    if (IsKeyPressed(KEY_F6)) PlayInViewport();
    if (ctrl) return;
    if (IsKeyPressed(KEY_F)) FocusSelection();
    if (IsKeyPressed(KEY_Q)) tool = TOOL_SELECT;
    if (IsKeyPressed(KEY_W)) tool = TOOL_MOVE;
    if (IsKeyPressed(KEY_E)) tool = TOOL_ROTATE;
    if (IsKeyPressed(KEY_R)) tool = TOOL_SCALE;
    if (IsKeyPressed(KEY_T)) localSpace = !localSpace;
    if (IsKeyPressed(KEY_Y)) snapOn = !snapOn;
    if (IsKeyPressed(KEY_KP_7)) { ec.pitch = 1.55f; ec.yaw = 0; }
    if (IsKeyPressed(KEY_KP_1)) { ec.pitch = 0; ec.yaw = PI; }
    if (IsKeyPressed(KEY_KP_3)) { ec.pitch = 0; ec.yaw = -PI/2; }
    if (IsKeyPressed(KEY_ESCAPE)) Select(-1);
}

// ----------------------------------------------------------------------------
// Layout & splitters
// ----------------------------------------------------------------------------
static void Layout(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    if (!docksUserSized)     // proportional defaults until a splitter is dragged
    {
        leftW = Clamp(sw*0.19f, 200, 300);
        rightW = Clamp(sw*0.23f, 250, 360);
        bottomH = Clamp((sh - TOP_H)*0.2f, 110, 180);
    }
    leftW = Clamp(leftW, 160, sw*0.4f);
    rightW = Clamp(rightW, 200, sw*0.45f);
    float maxDocks = fmaxf(sw - 320, 360);      // always leave room for the viewport
    if (leftW + rightW > maxDocks) { float k = maxDocks/(leftW + rightW); leftW *= k; rightW *= k; }
    bottomH = Clamp(bottomH, 60, (sh - TOP_H)*0.6f);
    // the docks are cards with a gutter around them; the splitters are the gutters between them
    leftRect = (Rectangle){ GUTTER, TOP_H + GUTTER, leftW - GUTTER, sh - TOP_H - 2*GUTTER };
    rightRect = (Rectangle){ sw - rightW, TOP_H + GUTTER, rightW - GUTTER, sh - TOP_H - 2*GUTTER };
    float cx = leftW + SPLIT, cw = sw - leftW - rightW - 2*SPLIT;
    bottomRect = (Rectangle){ cx, sh - bottomH, cw, bottomH - GUTTER };
    vpRect = (Rectangle){ cx, TOP_H + GUTTER + DOCBAR_H, cw, sh - TOP_H - GUTTER - DOCBAR_H - bottomH - SPLIT };   // the tab bar above it
    if (vpRect.width < 50) vpRect.width = 50;
    if (vpRect.height < 50) vpRect.height = 50;
}

static void Splitters(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    Rectangle sL = { leftW, TOP_H, SPLIT, sh - TOP_H };
    Rectangle sR = { sw - rightW - SPLIT, TOP_H, SPLIT, sh - TOP_H };
    Rectangle sB = { leftW + SPLIT, sh - bottomH - SPLIT, sw - leftW - rightW - 2*SPLIT, SPLIT };
    Vector2 m = GetMousePosition();
    bool free = !UI_MouseCaptured() && !freelook && !orbiting && gd.mode == GZ_NONE && !UI_InputBlocked();
    int hover = 0;
    if (free && CheckCollisionPointRec(m, sL)) hover = 1;
    else if (free && CheckCollisionPointRec(m, sR)) hover = 2;
    else if (free && CheckCollisionPointRec(m, sB)) hover = 3;
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { splitDrag = hover; docksUserSized = true; }
    if (splitDrag)
    {
        if (splitDrag == 1) leftW = m.x;
        if (splitDrag == 2) rightW = sw - m.x - SPLIT/2;
        if (splitDrag == 3) bottomH = sh - m.y - SPLIT/2;
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) splitDrag = 0;
    }
    int s = splitDrag ? splitDrag : hover;
    SetMouseCursor(s == 1 || s == 2 ? MOUSE_CURSOR_RESIZE_EW : (s == 3 ? MOUSE_CURSOR_RESIZE_NS : MOUSE_CURSOR_DEFAULT));
    // a thin amber line in the middle of the gutter being hovered or dragged
    if (s == 1) DrawRectangle((int)(sL.x + SPLIT/2 - 1), (int)sL.y + 4, 2, (int)sL.height - 8, COL_ACCENT);
    if (s == 2) DrawRectangle((int)(sR.x + SPLIT/2 - 1), (int)sR.y + 4, 2, (int)sR.height - 8, COL_ACCENT);
    if (s == 3) DrawRectangle((int)sB.x + 4, (int)(sB.y + SPLIT/2 - 1), (int)sB.width - 8, 2, COL_ACCENT);
}
// ----------------------------------------------------------------------------
// --shot mode: the first node with this name
static int ShotFind(const char *name)
{
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i;
    return -1;
}

int main(int argc, char **argv)
{
    Log_Start("editor");        // logs/editor.log next to the executable
    Crash_Install(true);
    bool projectOk = Project_LoadFromArgs(argc, argv);   // also makes the executable's folder current
    bool newProject = false;        // made by the Projects dialog: its main scene is saved at once
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--new-project") == 0) newProject = true;
    gm = GameModule_Get();
    // HIGHDPI: all layout is in DPI-independent units, so the UI keeps its size at 150%/200% scaling
    SetConfigFlags(Window_MsaaFlag() | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
    InitWindow(1600, 940, projectOk ? TextFormat("%s Editor", GameName()) : "Open Road Editor");
    Window_FitToMonitor();
    SetExitKey(KEY_NULL);
    SetTargetFPS(144);
    UI_Init();

    // No project folder (the editor on its own, or a --project folder that is gone): pick one first
    if (!projectOk)
    {
        if (!Projects_PickAtStartup()) { UI_Shutdown(); CloseWindow(); return 0; }
        newProject = Projects_ChosenIsNew();
        projectOk = Project_Load(Projects_Chosen());
        SetWindowTitle(TextFormat("%s Editor", GameName()));
    }
    Projects_Remember(Data_Dir());
    {   // the first tab: the game's scene
        const char *rel = gm->sceneFile ? gm->sceneFile : Project_Get()->mainScene;
        docs[0].kind = DOC_SCENE;
        snprintf(docs[0].rel, sizeof(docs[0].rel), "%s", rel);
        snprintf(docs[0].path, sizeof(docs[0].path), "%s", Data_Path(rel));
    }
    snprintf(playPath, sizeof(playPath), "%s", Data_Path("editor_play.scene"));
    Audio_Init();

    BeginDrawing();
    ClearBackground(COL_BG);
    DrawText("Loading editor...", 40, 40, 30, RAYWHITE);
    EndDrawing();

    Render_Init();
    gm->init();
    LoadScene();
    if (newProject && dirty && IsMainScene(&docs[0])) SaveScene();     // the new project's starting scene
    Scene_Sync();
    BuildChildren();
    Script_SetLogFunc(ScriptLog);
    Log(LOG_INFO_C, "Welcome to the %s Editor. See the Shortcuts tab for the controls.", GameName());
    if (!projectOk) Log(LOG_WARN_C, "Project folder %s not found: open another one with Projects.", Data_Dir());
    else Log(LOG_INFO_C, "Project: %s (%s)", Project_Get()->name, Data_Dir());

    // Start the camera looking at the game's focus object (the car), else the scene root
    int cid = -1;
    if (gm->focusClass)     // a class name, else a component name
    {
        int fc = Scene_ClassByName(gm->focusClass);
        cid = fc >= 0 ? Scene_FindClass(fc) : Scene_FindComp(Comp_ByName(gm->focusClass));
    }
    if (cid < 0) cid = Scene_Root();
    if (cid >= 0) { ec.pivot = Scene_WorldPos(cid); ec.yaw = Scene_Get(cid)->rot.y*DEG2RAD + 2.4f; ec.pitch = 0.35f; ec.dist = 18; }

    bool shotMode = false;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--shot") == 0) shotMode = true;
    if (shotMode) MakeDirectory(Data_Path("screenshots"));
    int frame = 0;
    MaximizeWindow();

    while (!quitNow)
    {
        bool closeAsked = WindowShouldClose();
        if (switchAsk) { switchAsk = false; closeAsked = true; }     // another project picked: quit, then restart on it
        if (closeAsked)
        {
            bool anyDirty = AnyDocDirty();
            if (anyDirty && !quitRequested)
            {
                quitRequested = true;
                static const char *items[] = { "Save All and Quit", "Quit Without Saving", "Cancel" };
                UI_OpenMenu(0x9100, (Vector2){ GetScreenWidth()/2.0f - 90, GetScreenHeight()/2.0f - 20 }, items, 3);
            }
            else if (!anyDirty) quitNow = true;
        }
        float dt = fminf(GetFrameTime(), 1.0f/20.0f);

        UI_BeginFrame();
        Layout();
        BuildChildren();
        Shortcuts();
        UpdateCamera3D();
        if (!playing) Timeline_ViewCamera(&cam);       // looking through a sequence's camera
        if (!playing && !IsUiDoc()) ViewportInput(dt);
        UpdateCamera3D();
        if (!playing) Timeline_ViewCamera(&cam);
        ImportDroppedFiles();
        { int n = Res_PollChanges(); if (n) Log(LOG_OK_C, "Reloaded %d changed model file%s.", n, n == 1 ? "" : "s"); }
        PollPrefabs();
        // While playing, the play session syncs after its scripts run. A second sync here would see
        // nothing move, and the engine treats a node as moving only when it moves in two syncs in a
        // row: moving nodes would then stay in their static chunks, rebuilt every frame.
        if (!playing) Timeline_Update(bottomTab == 4 && !IsUiDoc(), dt);    // the sequence's pose at the playhead
        if (!playing) { Anim_Update(dt); Particles_Update(dt); Scene_Sync(); }    // previews (the play session updates its own animations and particles)
        if (bakeProbesRequested) { bakeProbesRequested = false; if (!playing) BakeProbes(); }   // renders offscreen: outside BeginDrawing
        if (bakeReflectionsRequested) { bakeReflectionsRequested = false; if (!playing) BakeReflections(); }

        BeginDrawing();
        ClearBackground(COL_BG);
        bool uiDoc = IsUiDoc();
        if (uiDoc) DrawUiCanvas(dt); else DrawViewport(dt);
        DrawDocTabs();
        DrawRibbon();

        static const char *leftTabs[] = { "Scene", "Classes" };
        static const char *uiLeftTabs[] = { "Widgets", "Add" };
        static int uiLeftTab = 0;
        Rectangle lc = uiDoc ? DockTabs(1, leftRect, uiLeftTabs, 2, &uiLeftTab) : DockTabs(1, leftRect, leftTabs, 2, &leftTab);
        UI_PushClip(lc);
        if (uiDoc) { if (uiLeftTab == 0) DrawUiTree(lc); else DrawUiPalette(lc); }
        else if (leftTab == 0) DrawSceneTree(lc); else DrawClasses(lc);
        UI_PopClip();

        static const char *rightTabs[] = { "Inspector" };
        Rectangle rc = DockTabs(2, rightRect, rightTabs, 1, &rightTab);
        UI_PushClip(rc);
        if (uiDoc) DrawUiInspector(rc); else DrawInspector(rc);
        UI_PopClip();
        UiDoc_MenuResults();

        static const char *bottomTabs[] = { "Output", "Assets", "Scene Info", "Shortcuts", "Timeline", "Audio" };
        if (timelineShowReq)        // a sequence was opened: the Timeline needs room
        {
            timelineShowReq = false;
            bottomTab = 4;
            if (bottomH < 280) { bottomH = fminf(280, (GetScreenHeight() - TOP_H)*0.5f); docksUserSized = true; Layout(); }
        }
        Rectangle bc = DockTabs(3, bottomRect, bottomTabs, 6, &bottomTab);
        UI_PushClip(bc);
        if (bottomTab == 0) DrawOutput(bc); else if (bottomTab == 1) DrawAssets(bc); else if (bottomTab == 2) DrawInfo(bc); else if (bottomTab == 3) DrawShortcuts(bc); else if (bottomTab == 4) DrawTimeline(bc); else DrawMixer(bc);
        UI_PopClip();
        AssetDrag();

        Splitters();
        DrawTooltip();

        if (quitRequested)
        {
            DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Fade(BLACK, 0.45f));
            int unsaved = 0;
            for (int i = 0; i < docCount; i++) if (DocDirty(i)) unsaved++;
            UI_Text(unsaved > 1 ? TextFormat("%d tabs have unsaved changes.", unsaved) : "You have unsaved changes.", GetScreenWidth()/2.0f - 90, GetScreenHeight()/2.0f - 50, 18, WHITE);
            int r = UI_MenuResult(0x9100);
            if (r == 0) docReq = REQ_SAVE_ALL_QUIT;
            else if (r == 1) quitNow = true;
            else if (r == 2 || !UI_PopupOpen()) quitRequested = false;
        }
        DrawNameDialog();
        DrawExportDialog();
        DrawProjectsDialog();
        UI_EndFrame();
        EndDrawing();
        DocRequests();
        if (!quitRequested && !quitNow && !switchAsk) switchProject[0] = 0;   // the quit was cancelled (or saving failed)

        if (sel >= 0 && !Scene_Get(sel)) { sel = -1; TrackReset(); }
        if (!playing && !UI_MouseCaptured() && !UI_IsTyping() && gd.mode == GZ_NONE && !UI_PopupOpen()) TrackCommit();
        if (!playing && !UI_PopupOpen()) UiDoc_Track();
        { static int prevSel = -1; if (sel != prevSel) { scrollToSel = true; prevSel = sel; } }

        if (shotMode)
        {
            frame++;
            if (frame == 30) { int t = ShotFind("House1"); Select(t >= 0 ? t : cid); FocusSelection(); tool = TOOL_MOVE; }
            if (frame == 90) Window_Screenshot(Data_Path("screenshots/editor_shot1.png"));
            if (frame == 91) { int c = ShotFind("Car"); Select(c >= 0 ? c : cid); FocusSelection(); tool = TOOL_ROTATE; leftTab = 1; bottomTab = 3; previewHour = 20.5f; previewFollow = false; }
            if (frame == 150) Window_Screenshot(Data_Path("screenshots/editor_shot2.png"));
            if (frame == 151) { PlayInViewport(); }
            if (frame == 220) Window_Screenshot(Data_Path("screenshots/editor_shot3.png"));
            if (frame == 221)       // components: a House with an added Lamp, and the Add Component menu open
            {
                StopPlaying();
                int h = ShotFind("House1");
                Select(h >= 0 ? h : cid); FocusSelection(); tool = TOOL_SELECT;
                leftTab = 0; bottomTab = 0; previewHour = 21.0f;
                sectionClosed[CLS_NODE3D] = true;
                int lamp = Comp_ByName("Light");
                if (lamp >= 0) AddComponent(lamp);
                inspScroll = 1e6f;
            }
            if (frame == 230) openAddMenu = true;
            if (frame == 290) Window_Screenshot(Data_Path("screenshots/editor_shot4.png"));
            if (frame == 291)       // models: the imported windmill selected, the model cache in Scene Info
            {
                UI_ClosePopup();
                DoUndo();
                int w = ShotFind("Windmill");
                if (w >= 0) { Select(w); FocusSelection(); ec.yaw = Scene_Get(w)->rot.y*DEG2RAD + 0.5f; ec.dist *= 1.2f; ec.pitch = 0.18f; }
                tool = TOOL_MOVE; bottomTab = 2; previewHour = 16.5f; inspScroll = 0;
                sectionClosed[CLS_NODE3D] = false;
            }
            if (frame == 350) Window_Screenshot(Data_Path("screenshots/editor_shot5.png"));
            if (frame == 351)       // scripting: the windmill's Sails with their Script component, then play and stop
            {
                int s = ShotFind("Sails");
                if (s >= 0) { Select(s); inspScroll = 1e6f; }
                bottomTab = 0;
            }
            if (frame == 352) PlayInViewport();
            if (frame == 420) Window_Screenshot(Data_Path("screenshots/editor_shot6.png"));
            if (frame == 421) StopPlaying();
            if (frame == 425)
            {
                const Object *s = Scene_Get(sel);
                TraceLog(LOG_WARNING, "SHOT: after play, %s rotation z = %.2f, undo steps %d", s ? s->name : "?", s ? s->rot.z : 0, undoCount);
            }
            if (frame == 426)       // prefabs: an instance with overrides (the top crate), its Prefab section
            {
                int c = ShotFind("Crate3");
                if (c >= 0) { Select(c); FocusSelection(); ec.dist = 7; ec.pitch = 0.3f; }
                tool = TOOL_SELECT; inspScroll = 0; previewHour = 15.0f;
                sectionClosed[CLS_NODE3D] = sectionClosed[CLS_NODE] = compClosed[COMP_MODEL] = true;   // the Collider override in view
                { int pc = Comp_ByName("Prop"); if (pc >= 0) compClosed[pc] = true; }
            }
            if (frame == 486) Window_Screenshot(Data_Path("screenshots/editor_shot7.png"));
            if (frame == 487)       // the Add Node menu's prefab list
            {
                sectionClosed[CLS_NODE3D] = sectionClosed[CLS_NODE] = compClosed[COMP_MODEL] = false;
                { int pc = Comp_ByName("Prop"); if (pc >= 0) compClosed[pc] = false; }
                OpenPrefabMenu(0x3010, (Vector2){ leftRect.x + 30, leftRect.y + 60 });
            }
            if (frame == 520) Window_Screenshot(Data_Path("screenshots/editor_shot8.png"));
            if (frame == 521)
            {
                UI_ClosePopup();
                TraceLog(LOG_WARNING, "SHOT: Crate3 overrides %d", Prefab_OverrideCount(ShotFind("Crate3")));
                TraceLog(LOG_WARNING, "SHOT: ribbon widths %.0f %.0f %.0f, screen %d", rbLevelW[0], rbLevelW[1], rbLevelW[2], GetScreenWidth());
            }
            // narrow windows: the ribbon folds the Create group, then goes icon-only, then scrolls
            static int shotW0 = 0, shotH0 = 0;
            if (frame == 522) { shotW0 = GetScreenWidth(); shotH0 = GetScreenHeight(); }
            if (frame == 522 || frame == 562 || frame == 602)
            {
                Vector2 dpi = GetWindowScaleDPI();
                int w = frame == 522 ? 1250 : (frame == 562 ? 1000 : 860);
                SetWindowSize((int)(w*dpi.x), (int)(GetScreenHeight()*dpi.y));
            }
            if (frame == 620) rbScroll = 50;    // part-way, so both scroll arrows show
            if (frame == 530) OpenAddNodeMenu(0x9003, (Vector2){ 300, TOP_H }, false);
            if (frame == 560 || frame == 600 || frame == 640)
            {
                TraceLog(LOG_WARNING, "SHOT: width %d ribbon step %d scroll max %.0f", GetScreenWidth(), rbLevel, rbLevelW[2] - GetScreenWidth());
                Window_Screenshot(frame == 560 ? Data_Path("screenshots/editor_shot9.png") : (frame == 600 ? Data_Path("screenshots/editor_shot10.png") : Data_Path("screenshots/editor_shot11.png")));
                UI_ClosePopup();
            }
            if (frame == 641)       // full width again: a Shape part of a house selected (the Shape inspector)
            {
                Vector2 dpi = GetWindowScaleDPI();
                SetWindowSize((int)(shotW0*dpi.x), (int)(shotH0*dpi.y));
                rbScroll = 0;
            }
            if (frame == 650)
            {
                int h = ShotFind("House1"), w = ShotFind("Window1");
                if (h >= 0) { Select(h); FocusSelection(); }
                if (w >= 0) Select(w);
                tool = TOOL_SELECT; inspScroll = 0; previewHour = 19.5f; leftTab = 0; bottomTab = 0;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 710) Window_Screenshot(Data_Path("screenshots/editor_shot12.png"));
            if (frame == 711)       // a street lamp's Light part at night (the Light inspector)
            {
                int l = ShotFind("Light");
                if (l >= 0) { Select(Scene_Get(l)->parent); FocusSelection(); Select(l); ec.pitch = 0.25f; }
                previewHour = 22.0f;
            }
            if (frame == 770) Window_Screenshot(Data_Path("screenshots/editor_shot13.png"));
            if (frame == 771)       // a flower patch: a ProceduralMesh node and its script parameters
            {
                int f = -1;             // the lowest patch: near the road, not in the snow
                for (int k = 1; k <= 80; k++)
                {
                    int c = ShotFind(TextFormat("Flowers%d", k));
                    if (c >= 0 && (f < 0 || Scene_WorldPos(c).y < Scene_WorldPos(f).y)) f = c;
                }
                if (f >= 0) { Select(f); FocusSelection(); ec.dist = 7; ec.pitch = 0.5f; }
                previewHour = 14.0f; inspScroll = 0;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 830) Window_Screenshot(Data_Path("screenshots/editor_shot14.png"));
            if (frame == 831)       // collision: a house with its collider's wireframe and the Collider section
            {
                int h = ShotFind("House1");
                if (h >= 0) { Select(h); FocusSelection(); ec.dist = 17; ec.pitch = 0.3f; ec.yaw += 0.6f; }
                tool = TOOL_SELECT; previewHour = 11.0f; inspScroll = 1e6f;
                sectionClosed[CLS_NODE3D] = true;
            }
            if (frame == 890) Window_Screenshot(Data_Path("screenshots/editor_shot15.png"));
            if (frame == 891)       // tabs: the crate prefab open as a scene of its own
            {
                int c = ShotFind("Crate1");
                if (c >= 0) Select(c);
                inspScroll = 0; sectionClosed[CLS_NODE3D] = false;
                OpenDoc("prefabs/crate.prefab", DOC_PREFAB);
            }
            if (frame == 893) { TraceLog(LOG_WARNING, "SHOT: tabs %d, active %s, root %s", docCount, docs[curDoc].rel, Scene_Get(Scene_Root()) ? Scene_Get(Scene_Root())->name : "?"); Select(Scene_Root()); }
            if (frame == 950) Window_Screenshot(Data_Path("screenshots/editor_shot16.png"));
            // a change saved in the prefab tab reaches the scene's instances (the file is put back after)
            static char *shotCrate = NULL;
            if (frame == 951)
            {
                shotCrate = LoadFileText(Data_Path("prefabs/crate.prefab"));
                ModelData *md = MODEL_DATA(Scene_Get(Scene_Root()));
                if (md) md->tint = (Color){ 255, 40, 40, 255 };
                SaveScene();
            }
            if (frame == 1150) ActivateDoc(0);  // after the prefab tab's change poll (once a second) has run
            if (frame == 1152)
            {
                const Object *c1 = Scene_Get(ShotFind("Crate1"));
                Color t = c1 && MODEL_DATA(c1) ? MODEL_DATA(c1)->tint : (Color){ 0 };
                TraceLog(LOG_WARNING, "SHOT: back in %s, selected %s, Crate1 tint %d %d %d", docs[curDoc].rel, Scene_Get(sel) ? Scene_Get(sel)->name : "-", t.r, t.g, t.b);
                RequestCloseDoc(1);
                if (shotCrate) { SaveFileText(Data_Path("prefabs/crate.prefab"), shotCrate); UnloadFileText(shotCrate); shotCrate = NULL; }
                Prefab_ReloadAll();
            }
            if (frame == 1154) TraceLog(LOG_WARNING, "SHOT: tabs after close %d", docCount);
            // UI layouts: the pause menu in a UI tab with its Resume button selected, then previewed
            if (frame == 1155) OpenDoc("ui/pause_menu.ui", DOC_UI);
            if (frame == 1157)
            {
                UiDocState *u = CurUi();
                if (u) UiDoc_Select(UiLayout_Find(&u->lay, "Resume"));
                TraceLog(LOG_WARNING, "SHOT: UI tab %s, %d widgets, selected %s", docs[curDoc].rel, u ? u->lay.widgetCount : -1, u && u->sel >= 0 ? u->lay.widgets[u->sel].name : "-");
            }
            if (frame == 1210) Window_Screenshot(Data_Path("screenshots/editor_shot17.png"));
            if (frame == 1211) UiDoc_SetPreview(true);
            if (frame == 1260) Window_Screenshot(Data_Path("screenshots/editor_shot18.png"));
            if (frame == 1261)      // a template, undone and redone
            {
                UiDoc_SetPreview(false);
                UiDocState *u = CurUi();
                int n0 = u ? u->lay.widgetCount : -1;
                UiDoc_Select(-1);
                UiDoc_AddTemplate(1);
                UiDoc_Track();
                int n1 = u ? u->lay.widgetCount : -1;
                UiDoc_Undo();
                int n2 = u ? u->lay.widgetCount : -1;
                UiDoc_Redo();
                TraceLog(LOG_WARNING, "SHOT: UI widgets %d, with a health bar %d, undone %d, redone %d, unsaved %d", n0, n1, n2, u ? u->lay.widgetCount : -1, dirty);
            }
            if (frame == 1300) Window_Screenshot(Data_Path("screenshots/editor_shot19.png"));
            if (frame == 1301)      // the Assets dock: the prefabs folder, the crate selected; a model placed from it
            {
                ActivateDoc(0);
                bottomTab = 1; bottomH = 300; docksUserSized = true;
                Assets_Show("prefabs", "prefabs/crate.prefab");
            }
            if (frame == 1303)
            {
                int n0 = 0, n1 = 0;
                for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i)) n0++;
                bool made = ImportFile(Data_Path("models/crate.glb"), ImportParent(), (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f });
                for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i)) n1++;
                TraceLog(LOG_WARNING, "SHOT: assets: placed %d, nodes %d -> %d, tab %s", made, n0, n1, docs[curDoc].rel);
                DoUndo();
            }
            if (frame == 1360) Window_Screenshot(Data_Path("screenshots/editor_shot20.png"));
            if (frame == 1361)      // the Timeline: a sequence that drives the car, shows the playhead halfway with a key selected
            {
                int c = ShotFind("Car");
                const Object *car = Scene_Get(c);
                Vector3 p = car ? car->pos : (Vector3){ 0 }, r = car ? car->rot : (Vector3){ 0 };
                if (!DirectoryExists(Data_Path("sequences"))) MakeDirectory(Data_Path("sequences"));
                SaveFileText(Data_Path("sequences/_shot.seq"), (char *)TextFormat(
                    "open-road sequence 1\nlength 6\n"
                    "track transform role=\"Car\" smooth=1\n"
                    "key 0 pos=%g,%g,%g rot=%g,%g,%g scale=1,1,1 ease=in_out\n"
                    "key 2.5 pos=%g,%g,%g rot=%g,%g,%g scale=1,1,1 ease=linear\n"
                    "key 5 pos=%g,%g,%g rot=%g,%g,%g scale=1,1,1 ease=linear\n"
                    "track visible role=\"House1\"\nkey 0 shown=1\nkey 3.5 shown=0\n"
                    "track event\nkey 1 name=\"horn\"\nkey 4.5 name=\"arrive\" arg=\"garage\"\n",
                    p.x, p.y, p.z, r.x, r.y, r.z, p.x + 6, p.y, p.z + 4, r.x, r.y + 40, r.z, p.x + 14, p.y, p.z + 2, r.x, r.y + 90, r.z));
                if (c >= 0) { Select(c); FocusSelection(); ec.dist = 30; }
                Timeline_Open("sequences/_shot.seq");
            }
            if (frame == 1363) { Timeline_ShotSelect(0, 1, 3.0f); }
            if (frame == 1420)
            {
                const Object *car = Scene_Get(ShotFind("Car"));
                TraceLog(LOG_WARNING, "SHOT: timeline: car at %.2f %.2f, house shown %d", car ? car->pos.x : 0, car ? car->pos.z : 0, Scene_Get(ShotFind("House1")) ? Scene_Get(ShotFind("House1"))->visible : -1);
                Window_Screenshot(Data_Path("screenshots/editor_shot21.png"));
            }
            if (frame == 1421)
            {
                Timeline_StopPreview();
                const Object *car = Scene_Get(ShotFind("Car"));
                TraceLog(LOG_WARNING, "SHOT: timeline put back: car at %.2f %.2f, house shown %d, scene unsaved %d", car ? car->pos.x : 0, car ? car->pos.z : 0, Scene_Get(ShotFind("House1")) ? Scene_Get(ShotFind("House1"))->visible : -1, dirty);
                remove(Data_Path("sequences/_shot.seq"));
            }
            // the Audio tab: the project's buses, a delay added to music (live only, not saved)
            if (frame == 1422)
            {
                bottomTab = 5; bottomH = 330; docksUserSized = true;
                int music = Audio_BusIndex("music");
                if (music > 0) { int s = Audio_AddEffect(music, AUDIO_FX_DELAY); Audio_SetEffectParam(music, s, "time", 0.25f); }
            }
            if (frame == 1440) Window_Screenshot(Data_Path("screenshots/editor_shot22.png"));
            if (frame == 1441) { int music = Audio_BusIndex("music"); for (int s = 0; s < AUDIO_MAX_EFFECTS; s++) if (Audio_EffectType(music, s) == AUDIO_FX_DELAY) Audio_RemoveEffect(music, s); }
            if (frame == 1442) break;
        }
    }

    if (playing) StopPlaying();
    for (int i = 0; i < docCount; i++) { UiDoc_Free(docs[i].ui); docs[i].ui = NULL; }
    UiDoc_Shutdown();
    Timeline_Shutdown();
    MatEdit_Close();
    Ui_ClearCache();
    gm->shutdown();
    Audio_Shutdown();
    Nav_FreeAll();
    Render_Shutdown();
    UI_Shutdown();
    CloseWindow();
    Projects_LaunchSwitch();        // after the window and audio device are released
    return 0;
}
