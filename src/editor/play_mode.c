// Editor: playing the scene in a new window or in the viewport
#include "editor.h"

// A UI tab has no scene to play; layouts with unsaved changes play as last saved
static bool PlayCheck(void)
{
    if (IsUiDoc())
    {
        Log(LOG_WARN_C, "A UI layout does not play by itself: switch to a scene tab to play (P previews the layout here).");
        return false;
    }
    for (int i = 0; i < docCount; i++)
        if (docs[i].kind == DOC_UI && DocDirty(i)) Log(LOG_WARN_C, "%s has unsaved changes: the game uses the saved file (Ctrl+Shift+S saves all).", docs[i].rel);
    return true;
}

void PlayInWindow(void)
{
    if (!PlayCheck()) return;
    Timeline_StopPreview();     // play the scene as it is saved
    TrackCommit();
    if (Mixer_Dirty()) Log(LOG_WARN_C, "The audio buses have unsaved changes: the game uses project.ini as saved (Save in the Audio tab).");
    const char *exe = PlayerExe();
    if (!exe) { Log(LOG_ERR_C, "%s not found - build it with 'make'.", gm->exeName); return; }
    if (!Scene_Save(PLAY_PATH)) { Log(LOG_ERR_C, "Could not write %s", PLAY_PATH); return; }
    if (!Os_Launch(exe, TextFormat("--project \"%s\" --scene editor_play.scene", Data_Dir()))) { Log(LOG_ERR_C, "Could not start %s.", exe); return; }
    Log(LOG_OK_C, "Launched %s in a new window (current scene, including unsaved changes).", GetFileName(exe));
}

// Play Here runs scripts that change the scene; a copy taken before play puts everything back
static Object *playSnap = NULL;
static int playSnapCount = 0;
int playSnapGeneration = 0;      // Scene_Generation when play started: changes if the game loads a scene
static char playSnapPath[OBJ_NAME];
bool playLoadWarned = false;

// False if out of memory: without a snapshot the scene could not be put back after playing
static bool TakePlaySnapshot(void)
{
    playSnapGeneration = Scene_Generation();
    snprintf(playSnapPath, sizeof(playSnapPath), "%s", Scene_Path());
    playLoadWarned = false;
    playSnapCount = Scene_Capacity();
    playSnap = (Object *)calloc(playSnapCount ? playSnapCount : 1, sizeof(Object));
    if (!playSnap) { playSnapCount = 0; return false; }
    for (int i = 0; i < playSnapCount; i++) Obj_CopyInto(&playSnap[i], Scene_Slot(i));
    return true;
}

static void RestorePlaySnapshot(void)
{
    if (!playSnap) return;
    int changed = 0;
    if (Scene_Generation() != playSnapGeneration)
    {
        // The game loaded another scene (game.load_scene): put the whole editor scene back
        Scene_Clear();
        for (int i = 0; i < playSnapCount; i++) Scene_SetSlot(i, &playSnap[i]);
        Scene_SetPath(playSnapPath);
        changed = playSnapCount;
    }
    else
    {
        for (int i = 0; i < playSnapCount; i++)
            if (!Obj_Equal(Scene_Slot(i), &playSnap[i])) { Scene_SetSlot(i, &playSnap[i]); changed++; }
        for (int i = playSnapCount; i < Scene_Capacity(); i++)       // created while playing
            if (Scene_Get(i)) { Scene_Get(i)->alive = false; changed++; }
    }
    for (int i = 0; i < playSnapCount; i++) Obj_Release(&playSnap[i]);
    free(playSnap);
    playSnap = NULL;
    if (!Scene_Get(sel)) sel = -1;
    TrackReset();
    if (changed) Log(LOG_INFO_C, "Restored %d node%s changed while playing.", changed, changed == 1 ? "" : "s");
}

void PlayInViewport(void)
{
    if (playing) return;
    if (!PlayCheck()) return;
    Timeline_StopPreview();
    TrackCommit();
    UI_ClearFocus();
    if (!TakePlaySnapshot()) { Log(LOG_ERR_C, "Cannot play: out of memory for a copy of the scene."); return; }
    animPreview = false;            // the play session starts its own animations
    Mixer_PlayBegin();
    gm->playBegin();
    playing = true;
    DisableCursor();
    gm->playSetCursorLocked(true);
    Log(LOG_OK_C, "Playing in the viewport. Esc or F8 stops, Tab frees the mouse.");
}

void StopPlaying(void)
{
    if (!playing) return;
    playing = false;
    if (gm->playEnd) gm->playEnd();
    Mixer_PlayEnd();
    RestorePlaySnapshot();
    EnableCursor();
    Log(LOG_INFO_C, "Stopped playing.");
}
