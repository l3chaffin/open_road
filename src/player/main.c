// Player: runs a scene made with the editor, using the engine's Play session (play.c).
// Loads game_files/main.scene, or generates the world with scripts/world.lua if there is none.
//   player.exe [--scene path] [--shot] [--generate]
// --generate builds the world with scripts/world.lua and saves it as the scene file (replacing it).
// --shot takes a screenshot (game_files/screenshots/shot_player.png) after a second and exits.
#include "engine.h"

int main(int argc, char **argv)
{
    const char *scenePath = DATA_DIR "/main.scene";
    bool shotMode = false, generate = false;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--shot") == 0) shotMode = true;
        else if (strcmp(argv[i], "--generate") == 0) generate = true;
        else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) scenePath = argv[++i];
    }

    ChangeDirectory(GetApplicationDirectory());   // data paths are relative to the exe
    MakeDirectory(SHOT_DIR);

    // HIGHDPI: the window and HUD keep their size at 150%/200% display scaling
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
    InitWindow(1600, 900, "raylib engine - player");
    Window_FitToMonitor();
    SetTargetFPS(144);

    Render_Init();
    Play_Init();
    if (generate)
    {
        if (Play_GenerateScene("scripts/world.lua") && Scene_Save(scenePath)) TraceLog(LOG_INFO, "SCENE: generated and saved %s", scenePath);
    }
    else if (!FileExists(scenePath) || !Scene_Load(scenePath))
    {
        TraceLog(LOG_INFO, "SCENE: '%s' not found, generating the world", scenePath);
        Play_GenerateScene("scripts/world.lua");
    }
    Scene_Sync();

    PlaySession s;
    Play_Begin(&s);
    DisableCursor();

    int frame = 0;
    while (!WindowShouldClose())
    {
        float dt = fminf(GetFrameTime(), 1.0f/30.0f);
        if (shotMode)
        {
            dt = 1.0f/60.0f;
            if (++frame == 60) TakeScreenshot(SHOT_DIR "/shot_player.png");
            if (frame == 61) break;
        }
        Play_Update(&s, dt, true);
        BeginDrawing();
        ClearBackground(BLACK);
        Play_Render(&s, (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() });
        EndDrawing();
    }

    Play_End(&s);
    Render_Shutdown();
    CloseWindow();
    return 0;
}
