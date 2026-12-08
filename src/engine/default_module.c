// The default game module: what the editor hosts when the program defines no GameModule_Get of
// its own. The linker takes this file from libengine.a only in that case, so it must define
// nothing else that other code calls. It edits the project's main scene (built by the project's
// generator script when there is none) and plays it with the
// Play_* functions (play.c); "Play in new window" runs the player.
#include "engine.h"

static PlaySession session;

static void Init(void) { Play_Init(); }
static void Shutdown(void) { }
static float PreviewHour(void) { const EnvironmentData *e = Scene_Environment(); return e ? e->startHour : 15.0f; }
static void Generate(void) { Play_GenerateScene(Project_Get()->generator); }
static void EditorView(Camera3D cam, Rectangle view, float hour)
{
    Env e = Play_SkyEnv(hour);
    Play_RenderView(cam, view, &e, cam.target);
}
static void PlayBegin(void) { Play_Begin(&session); }
static void PlayUpdate(float dt, bool input) { Play_Update(&session, dt, input); }
static void PlayRender(Rectangle view) { Play_Render(&session, view); }
static bool PlayCursorLocked(void) { return session.cursorLocked; }
static void PlaySetCursorLocked(bool locked) { session.cursorLocked = locked; }
static void PlayEnd(void) { Play_End(&session); }

static const GameModule module = {
    .name = NULL,                       // the project's name
    .exeName = "player" EXE_EXT,
    .sceneFile = NULL,                  // the project's main scene
    .focusClass = NULL,
    .init = Init,
    .shutdown = Shutdown,
    .generateDefaultScene = Generate,
    .defaultPreviewHour = PreviewHour,
    .renderEditorView = EditorView,
    .playBegin = PlayBegin,
    .playUpdate = PlayUpdate,
    .playRender = PlayRender,
    .playCursorLocked = PlayCursorLocked,
    .playSetCursorLocked = PlaySetCursorLocked,
    .playEnd = PlayEnd,
};

const GameModule *GameModule_Get(void) { return &module; }
