// Shared by the editor's files (src/editor/*.c): state, types and functions used by more than one.
//   editor.c      state, layout and splitters, shortcuts, the main loop
//   documents.c   the scene, prefab and UI files open in tabs, the name dialog, saving
//   ui_doc.c      UI layout documents (.ui): the canvas, undo, widget operations, the UI ribbon groups
//   ui_panels.c   UI layout documents: the widget tree, the widget palette, the inspector
//   undo.c        undo / redo, edit tracking, the selection
//   ops.c         scene tree helpers, loading, creating, deleting, duplicating, reparenting nodes
//   prefabs.c     prefab instances: make, apply, revert, unpack, reload changed files
//   import.c      importing files: dropped on the window or dragged from the Assets dock
//   assets.c      the Assets dock: browses the project folder, opens files, drags them into the scene
//   play_mode.c   play in a window or in the viewport
//   viewport.c    the editor camera, viewport input and drawing
//   gizmo.c       the move / rotate / scale gizmo, selection boxes, colliders, skeletons
//   icons.c       icons drawn with shapes
//   ribbon.c      the ribbon, tooltips, the Add Node and Prefab menus
//   tree.c        dock tabs, the scene tree, the class list
//   inspector.c   the inspector
//   output.c      the output log and the bottom dock's panels
//   timeline.c    the Timeline dock: sequences (.seq) edited against the open scene and previewed in the viewport
#ifndef EDITOR_H
#define EDITOR_H
#include "engine.h"
#include "ui.h"
#include <stdarg.h>
#include <ctype.h>

// ---- Types and macros (grouped by the file they belong to)

// editor.c
#define SCENE_PATH (docs[curDoc].path)
#define PLAY_PATH  playPath
#define TITLE_H 26
#define RIBBON_H 84
#define TOP_H (TITLE_H + RIBBON_H)
#define TAB_H 28
#define DOCBAR_H 28        // the document tabs above the viewport
enum { TOOL_SELECT, TOOL_MOVE, TOOL_ROTATE, TOOL_SCALE };
typedef struct EdCam { Vector3 pivot; float yaw, pitch, dist, flySpeed; } EdCam;

// output.c
#define LOG_INFO_C  COL_TEXT
#define LOG_OK_C    (Color){ 130, 210, 120, 255 }
#define LOG_WARN_C  (Color){ 240, 190, 90, 255 }
#define LOG_ERR_C   (Color){ 240, 100, 100, 255 }

// undo.c
typedef struct UndoItem { int id; bool had0, had1; Object s0, s1; } UndoItem;
typedef struct UndoEntry { char label[64]; UndoItem *items; int count; int selBefore, selAfter; } UndoEntry;
#define UNDO_MAX 300

// documents.c
enum { DOC_SCENE, DOC_PREFAB, DOC_UI };
struct UiDocState;
typedef struct EdDoc {
    int kind;
    char path[DATA_PATH_MAX];       // full path of the file
    char rel[OBJ_NAME];             // the same, relative to the data folder
    long modTime;                   // the file's time when last loaded or saved (0: no file yet)
    // kept while the document is not the active one
    Object *objs; int objCount;
    UndoEntry *undo; int undoCount, undoPos;
    int sel; bool dirty;
    EdCam ec; float previewHour; bool previewFollow; float treeScroll;
    int prefabGen;                  // Prefab_Generation when it was put away: prefab files reread since then
    PrefabOverrides *overrides;     // its instances' overrides against the prefabs as they were then
    bool expanded[MAX_OBJECTS];
    struct UiDocState *ui;          // DOC_UI: the layout being edited (kept while put away too)
} EdDoc;
#define MAX_DOCS 12

// ui_doc.c: a UI layout document (one per DOC_UI tab)
#define UIDOC_UNDO 64
typedef struct UiDocState {
    UiLayout lay;                       // being edited
    UiLayout *hist[UIDOC_UNDO];         // undo snapshots: hist[histPos] is the last committed state
    int histCount, histPos, savedPos;   // savedPos: histPos when saved (-1: not saved)
    int sel;                            // selected widget, -1: none (the layout itself)
    float zoom; Vector2 pan; bool fit;  // canvas view; fit: follows the viewport's size
    int viewW, viewH;                   // preview resolution (0: the layout's reference size)
    bool preview;                       // the canvas runs the layout (clicks, values) instead of editing it
    UiDrawState ds;
    float treeScroll, inspScroll;
} UiDocState;

// ops.c
#define CHILD(p, k) sortedIds[childStart[p] + (k)]

// documents.c
enum { NAME_NONE, NAME_SCENE, NAME_PREFAB, NAME_UI, NAME_SEQ };

// icons.c
enum { IC_SAVE, IC_RELOAD, IC_NEW, IC_UNDO, IC_REDO, IC_DUP, IC_DELETE, IC_SELECT, IC_MOVE, IC_ROTATE, IC_SCALE,
       IC_LOCAL, IC_SNAP, IC_FOCUS, IC_TOP, IC_PLAY, IC_PLAYVP, IC_STOP, IC_ADD, IC_PREFAB, IC_FILE_NEW, IC_OPEN, IC_ANIM, IC_BONES, IC_EXPORT };

// gizmo.c
enum { GZ_NONE, GZ_MOVE_AXIS, GZ_MOVE_PLANE, GZ_ROTATE, GZ_SCALE_AXIS, GZ_SCALE_UNIFORM };
// A gizmo drag in progress: the node's state when it started and where the mouse grabbed the handle
typedef struct GizmoDrag {
    int mode, axis;                         // GZ_*, and the axis (0..2) of the handle (-1: none)
    Vector3 origin, axes[3];                // the gizmo's frame when the drag started (world)
    Vector3 startPos, startRot, startScale; // the node's local transform (Esc puts it back)
    Vector3 startUnsnapped;                 // startPos in world space, before ground snapping
    Matrix parentWorld;
    float startAxisParam;                   // move / scale along an axis: where the mouse ray met the axis
    Vector3 startPlaneHit;                  // move in a plane: where the mouse ray hit the plane
    Vector3 startRingDir;                   // rotate: direction from the origin to the grabbed ring point
    float startMouseDist;                   // uniform scale: mouse distance from the origin on screen (pixels)
    float startMouseAngle;                  // rotate, fallback when the ring is seen edge on: mouse angle around the origin
} GizmoDrag;

// ribbon.c
#define MAX_PREFAB_MENU 40

// documents.c
enum { REQ_NONE, REQ_OPEN, REQ_NEW, REQ_ACTIVATE, REQ_CLOSE, REQ_SAVE_CLOSE, REQ_SAVE_ALL, REQ_SAVE_ALL_QUIT };

// ---- State (defined in the file named)

// documents.c
extern EdDoc docs[MAX_DOCS];
extern int docCount, curDoc;
extern int docReq;

// editor.c
extern const GameModule *gm;                       // the hosted game
extern char playPath[DATA_PATH_MAX];               // set in main
extern Rectangle vpRect;
extern int splitDrag;
extern int sel;
extern bool dirty;
extern int tool;
extern bool localSpace, snapOn;
extern bool expanded[MAX_OBJECTS];
extern bool sectionClosed[MAX_CLASSES];
extern EdCam ec;
extern Camera3D cam;
extern bool freelook, orbiting;
extern float previewHour;
extern bool previewFollow;
extern bool playing;
void BakeNav(void);                  // editor.c: bakes every visible navigation volume (the Inspector's button)
extern bool bakeProbesRequested;     // inspector.c asks, editor.c bakes the scene's light probes before the next frame draws
extern bool bakeReflectionsRequested;    // the same for the scene's reflection probes
extern bool quitRequested, quitNow;
extern bool animPreview;    // Animators with Play On Start play in the viewport (an animation session)
extern bool showBones;       // draw the skeletons of animated models in the selection
extern int classSel;

// gizmo.c
extern GizmoDrag gd;
extern int hoverMode, hoverAxis;
extern const Color axisCol[3];

// inspector.c
extern float inspScroll;
extern bool compClosed[MAX_COMPONENT_TYPES];
extern bool openAddMenu;        // open the Add Component menu on the next inspector draw

// ops.c
extern int sortedIds[MAX_OBJECTS], childStart[MAX_OBJECTS], childCount[MAX_OBJECTS];
extern int rootList[64], rootCount;

// play_mode.c
extern int playSnapGeneration;      // Scene_Generation when play started: changes if the game loads a scene
extern bool playLoadWarned;

// ribbon.c
extern int rbLevel;
extern float rbLevelW[3];          // width each step needed when last drawn (0: not measured yet)
extern float rbScroll;
extern int addMenuCls[MAX_CLASSES];
extern int addMenuCount;
extern char prefabMenuPaths[MAX_PREFAB_MENU][OBJ_NAME];
extern int prefabMenuCount;

// tree.c
extern float treeScroll;
extern int treeDragId, treePressId;
extern int renameId;
extern int contextId;
extern int lastClickId;
extern bool scrollToSel;

// undo.c
extern UndoEntry undoStack[UNDO_MAX];
extern int undoCount, undoPos;
extern char trackLabel[64];

// ---- Functions (defined in the file named)

// documents.c
bool IsPrefabDoc(void);
bool DocDirty(int i);
void AskName(int what, int id, const char *suggested);
void DrawNameDialog(void);
// export.c: the Export Game dialog
void OpenExportDialog(void);
void DrawExportDialog(void);
bool ExportDialogOpen(void);
// projects.c: the Projects dialog (recent projects, open a folder, new project)
extern char switchProject[PROJECT_DIR_MAX];  // the project a running editor restarts on ("" = none)
extern bool switchProjectNew, switchAsk;     // switchAsk: ask about unsaved tabs, then quit and restart
void OpenProjectsDialog(bool startup);
void DrawProjectsDialog(void);
bool ProjectsDialogOpen(void);
void Projects_Remember(const char *dir);     // puts the folder at the top of the recent list
bool Projects_PickAtStartup(void);
bool Projects_ChosenIsNew(void);
const char *Projects_Chosen(void);
void Projects_LaunchSwitch(void);
// player_embed.c: the player to run or export with (next to the editor, else the built-in one)
const char *PlayerExe(void);
// os.c: what raylib has no function for (paths are UTF-8 with '/')
bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size);
// An existing file of the types exts (".png;.jpg"; filterName labels them), starting in the folder start
bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size);
// Where to write a new file: name suggested in start, ext (".mat") added when left out; asks before replacing
bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size);
bool Os_HasFileDialogs(void);           // false (Linux without zenity or kdialog): the pickers always return false
bool Os_ExePath(char *out, int size);
bool Os_Launch(const char *exe, const char *args);
bool Os_OpenPath(const char *path);           // opens a file or folder with the system's program for it
bool Os_ShowInFolder(const char *path);       // shows a file in the system's file browser
bool Os_MakeExecutable(const char *path);     // lets a written program run (chmod 755 outside Windows)
const char *Os_SettingsDir(void);            // the editor's per-user settings folder
const char *Os_DocumentsDir(void);
void SaveScene(void);
bool OpenDoc(const char *rel, int kind);
void ActivateDoc(int i);
void NewSceneDoc(void);
void SaveAllDocs(void);
void RequestCloseDoc(int i);
void DocRequests(void);
bool AnyDocDirty(void);
void OpenFileMenu(int menuId, Vector2 pos);
void DrawDocTabs(void);

// editor.c
const char *GameName(void);

// gizmo.c
void GizmoHitTest(Vector2 mouse, int *mode, int *axis);
void GizmoBegin(int mode, int axis);
void GizmoUpdate(void);
void GizmoCancel(void);
void DrawGizmo(void);
void DrawSelectionBox(int id, Color c);
void DrawColliders(int id);
void DrawProbeVolume(int id);     // the selected light probe volume's box and probes
void DrawReflectionProbe(int id); // the selected reflection probe's box and capture point
void DrawNavVolume(int id);       // the selected navigation volume's box and its baked walkable outline
void DrawCameraRigs(int sel);     // every Camera node's view pyramid
// ragdoll_tool.c: the ragdoll tool (Inspector buttons, the viewport overlay, the rest-pose preview)
int RagdollOf(int id);                  // the Ragdoll node of a selection (itself or a part's parent), -1: none
void RagdollTool_Update(void);          // each frame: the selected ragdoll shows its rest pose (not while playing)
float DrawRagdollTools(const Object *o, Rectangle area, float cy);
void DrawRagdoll(int selId);            // the selected ragdoll's skeleton, part shapes and joint limits
void DrawJoint(int id);               // the selected node's Joint: its pivot, axis and the node it ties to
void DrawCharacterCapsule(int id);    // the selected node's CharacterController capsule
void DrawSkeletons(int id);

// icons.c
void Arrow(Vector2 a, Vector2 b, float w, Color c);
void Icon(int k, Vector2 c, float s, Color col);
void ClassIcon(int cls, Vector2 c, float s);
void NodeIcon(int id, Vector2 c, float s);

// import.c
int ImportParent(void);
bool ImportFile(const char *path, int parent, Vector2 at);
void ImportDroppedFiles(void);

// assets.c
void DrawAssets(Rectangle r);
void AssetDrag(void);           // after the docks: draws a file being dragged and drops it on the viewport
void Assets_Show(const char *dir, const char *selected);

// inspector.c
void OpenDataFile(const char *path);     // with the program Windows associates with the file
void AddComponent(int type);
void DrawInspector(Rectangle r);
// One property row (label and field) of data at (x, y), w wide; returns its height. pid: a unique row id.
float Insp_PropRow(const PropDesc *p, void *data, float x, float y, float w, int pid, bool overridden, const ComponentInfo *ki);

// material_edit.c: a material file (.mat) edited in the Inspector, in place of the node
void MatEdit_Open(const char *rel);
void MatEdit_Close(void);               // saves first
bool MatEdit_Active(void);              // closes when another node is selected
const char *MatEdit_Path(void);
bool MatEdit_New(const char *base, char *outRel);   // asks where to save a new material (suggesting <base>.mat) and writes it with defaults
// Asks for an image for a material map; a file outside the project is copied into textures/. False if cancelled.
bool MatEdit_PickTexture(const char *current, char *outRel);
void DrawMaterialInspector(Rectangle r);

// ops.c
void BuildChildren(void);
void CollectSubtree(int id, int *out, int *n, int max);
void WriteDoc(void);
void ResetSceneView(void);
void EmptyScene(void);
bool IsMainScene(const EdDoc *d);
void LoadScene(void);
int ParentFor(int parent);
void PlaceAt(int id, int parent, Vector2 at);
int CreateObjectAt(int cls, int parent, Vector2 at, const char *model);
int CreateObject(int cls, int parent);
bool SameNoCase(const char *a, const char *b, int n);
void DeleteSelected(void);
void DuplicateSelected(void);
void Reparent(int id, int target, int mode);

// output.c
void Log(Color c, const char *fmt, ...);
void ScriptLog(int level, const char *text);
void DrawOutput(Rectangle r);
void DrawInfo(Rectangle r);
void DrawShortcuts(Rectangle r);

// play_mode.c
void PlayInWindow(void);
void PlayInViewport(void);
void StopPlaying(void);

// prefabs.c
void PartWarning(int id, const char *what);
int InstantiateAt(const char *path, int parent, Vector2 at);
void MakePrefab(int id, const char *rel);
void SaveAsPrefab(int id);
void RevertInstance(int id);
void UnpackInstance(int id);
void ApplyInstance(int id);
void PollPrefabs(void);

// ribbon.c
void Tooltip(const char *text, Vector2 pos);
void DrawTooltip(void);
void OpenAddNodeMenu(int menuId, Vector2 pos, bool withNode);
void OpenPrefabMenu(int menuId, Vector2 pos);
void DrawRibbon(void);

// tree.c
Rectangle DockTabs(int id, Rectangle r, const char *const *names, int n, int *active);
void DrawSceneTree(Rectangle r);
void DrawClasses(Rectangle r);

// undo.c
void FreeUndoItems(UndoItem *items, int n);
void UBegin(void);
void USnap(int id);
void USnapNew(int id);
void UCommit(const char *label);
void URefreshLast(int id);
void UCancel(void);
void TrackReset(void);
void TrackCommit(void);
void Select(int id);
void DoUndo(void);
void DoRedo(void);
void ClearUndo(void);

// viewport.c
void UpdateCamera3D(void);
Ray MouseRay(void);
bool W2S(Vector3 p, Vector2 *out);
bool RayTerrain(Ray r, Vector3 *hit);
void FocusSelection(void);
void ViewportInput(float dt);
void DrawViewport(float dt);

// ui_doc.c
bool IsUiDoc(void);
UiDocState *CurUi(void);                // the active tab's layout state, NULL if it is not a UI tab
UiDocState *UiDoc_Open(const char *rel);    // NULL if the file cannot be read (logged)
void UiDoc_Free(UiDocState *u);
bool UiDoc_Save(EdDoc *d);
void UiDoc_Revert(EdDoc *d);
bool UiDoc_WriteTemplate(const char *rel, int tmpl);     // a new .ui file: 0 HUD, 1 menu, 2 empty
void UiDoc_Track(void);                 // commits changes as an undo step when nothing is being edited
void UiDoc_Undo(void);
void UiDoc_Redo(void);
bool UiDoc_CanUndo(void);
bool UiDoc_CanRedo(void);
void UiDoc_Select(int i);
int UiDoc_AddWidget(int type);          // into the selected container (or next to the selection); returns its index
void UiDoc_AddTemplate(int t);
int UiDoc_TemplateCount(void);
const char *UiDoc_TemplateName(int t);
void UiDoc_DeleteSelected(void);
void UiDoc_DuplicateSelected(void);
void UiDoc_Copy(void);
void UiDoc_Paste(void);
void UiDoc_MoveSelected(int dir);
void UiDoc_Fit(void);
void UiDoc_SetPreview(bool on);
void UiDoc_Shortcuts(bool ctrl, bool shift);
void UiDoc_OpenAddMenu(int menuId, Vector2 pos);
void UiDoc_MenuResults(void);
void UiDoc_OpenResolutionMenu(int menuId, Vector2 pos);
void UiDoc_OpenNewMenu(int menuId, Vector2 pos);
void DrawUiCanvas(float dt);
void UiDoc_Shutdown(void);
extern bool uiSnap;

// timeline.c
extern bool timelineShowReq;            // the Timeline tab should come to the front (editor.c shows it)
void DrawTimeline(Rectangle r);
void Timeline_Open(const char *rel);    // a .seq file (and shows the Timeline)
void Timeline_Create(const char *rel);  // a new, empty .seq file (the name dialog's result)
void Timeline_Update(bool visible, float dt);   // before Scene_Sync: the preview's pose at the playhead
void Timeline_StopPreview(void);        // puts back what the preview changed (save, play, switching tabs)
bool Timeline_ViewCamera(Camera3D *c);  // looking through the sequence's camera: its view at the playhead
bool Timeline_HasMouse(void);           // the mouse is over the Timeline: its keys win over the viewport's
bool Timeline_Dirty(void);
bool Timeline_Save(void);
void Timeline_Shutdown(void);
void Timeline_ShotSelect(int track, int key, float time);     // the screenshot script

// mixer.c: the Audio tab (project.ini [audio] buses)
void DrawMixer(Rectangle r);
bool Mixer_Dirty(void);                 // the buses differ from project.ini
bool Mixer_Save(void);                  // writes them to project.ini [audio]
void Mixer_PlayBegin(void);             // play in the viewport: what scripts change is undone at the end
void Mixer_PlayEnd(void);

// ui_panels.c
void DrawUiTree(Rectangle r);
void DrawUiPalette(Rectangle r);
void DrawUiInspector(Rectangle r);

#endif
