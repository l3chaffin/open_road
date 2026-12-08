// Player: runs a scene made with the editor, using the engine's Play session (play.c).
// Loads the project's main scene, or builds it with the project's generator script if there is none.
//   player.exe [--project dir] [--scene path] [--shot] [--bench] [--generate]
// --project: the project's data folder (default: game_files next to the executable; an exported game,
// whose data is packed in the executable or in game.pak next to it, uses the executable's folder).
// --scene: a scene file to play instead of the main scene, relative to the data folder.
// --generate builds the scene with the generator and saves it as the main scene (replacing it).
// --shot takes a screenshot (screenshots/shot_player.png in the data folder) after a second and exits.
// --bench renders without vsync or a frame cap: after a second of warm-up, it times 300 frames of the
// scene as it stands (nothing moves the camera), prints the average frame time and the draw calls per
// frame, and exits.
#include "engine.h"

int main(int argc, char **argv)
{
    Log_Start("player");        // logs/player.log next to the executable
    Crash_Install(true);        // a crash writes logs/crash-player-*.txt and .dmp, then says so in a message box
    Pack_MountGame();           // an exported game: its data is packed in the executable or in game.pak
    if (!Project_LoadFromArgs(argc, argv)) TraceLog(LOG_WARNING, "PLAYER: project folder '%s' not found", Data_Dir());
    const Project *pj = Project_Get();
    char scenePath[DATA_PATH_MAX];
    snprintf(scenePath, sizeof(scenePath), "%s", Data_Path(pj->mainScene));
    bool shotMode = false, benchMode = false, generate = false;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--shot") == 0) shotMode = true;
        else if (strcmp(argv[i], "--bench") == 0) benchMode = true;
        else if (strcmp(argv[i], "--generate") == 0) generate = true;
        else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) snprintf(scenePath, sizeof(scenePath), "%s", Data_Path(argv[++i]));
        else if (strcmp(argv[i], "--project") == 0) i++;
    }

    // HIGHDPI: the window and HUD keep their size at 150%/200% display scaling; no MSAA at 175% and more (memory)
    SetConfigFlags(Window_MsaaFlag() | (benchMode ? 0 : FLAG_VSYNC_HINT) | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
    InitWindow(pj->windowWidth, pj->windowHeight, pj->name);
    Window_FitToMonitor();
    SetTargetFPS(benchMode ? 0 : 144);
    Audio_Init();

    Render_Init();
    Play_Init();
    if (generate)
    {
        if (Play_GenerateScene(pj->generator) && Scene_Save(scenePath))
        {
            char rel[OBJ_NAME];
            if (Data_RelativePath(scenePath, rel, sizeof(rel))) Scene_SetPath(rel);     // game.reload_scene loads it
            TraceLog(LOG_INFO, "SCENE: generated and saved %s", scenePath);
        }
    }
    else if (!Data_FileExists(scenePath) || !Scene_Load(scenePath))
    {
        TraceLog(LOG_INFO, "SCENE: '%s' not found, generating the scene", scenePath);
        Play_GenerateScene(pj->generator);
    }
    Scene_Sync();

    PlaySession s;
    Play_Begin(&s);
    DisableCursor();
    if (pj->pauseMenu[0]) SetExitKey(KEY_NULL);     // Esc may open the pause menu: its Quit button ends the game

    int frame = 0;
    const int benchWarm = 60, benchFrames = 300;
    double benchStart = 0;
    long benchDraws = 0;
    while (!WindowShouldClose() && !UiRun_QuitRequested())
    {
        float dt = fminf(GetFrameTime(), 1.0f/30.0f);
        if (shotMode)
        {
            dt = 1.0f/60.0f;
            if (++frame == 60)
            {
                MakeDirectory(Data_Path("screenshots"));
                Window_Screenshot(Data_Path("screenshots/shot_player.png"));
            }
            if (frame == 61) break;
        }
        if (benchMode)
        {
            dt = 1.0f/60.0f;
            frame++;
            if (frame == benchWarm) { benchStart = GetTime(); Render_TakeDrawCount(); }
            if (frame == benchWarm + benchFrames)
            {
                double ms = (GetTime() - benchStart)*1000.0/benchFrames;
                benchDraws = Render_TakeDrawCount();
                printf("BENCH: %.2f ms per frame (%.0f FPS), %ld draw calls per frame, %dx%d\n",
                       ms, 1000.0/ms, benchDraws/benchFrames, GetRenderWidth(), GetRenderHeight());
                break;
            }
        }
        Play_Update(&s, dt, true);
        BeginDrawing();
        ClearBackground(BLACK);
        Play_Render(&s, (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() });
        EndDrawing();
    }

    Play_End(&s);
    Ui_ClearCache();
    Audio_Shutdown();
    Nav_FreeAll();
    Render_Shutdown();
    CloseWindow();
    Pack_Unmount();
    return 0;
}
