// Open Road - the game. Loads game_files/world.scene (made with editor.exe), or generates the default world.
//   game.exe [--scene path] [--shot]
#include "game.h"

int main(int argc, char **argv)
{
    const char *scenePath = SCENE_FILE;
    bool shotMode = false;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--shot") == 0) shotMode = true;
        else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) scenePath = argv[++i];
    }

    ChangeDirectory(GetApplicationDirectory());   // data paths are relative to the exe
    MakeDirectory(SHOT_DIR);

    // HIGHDPI: the window and HUD keep their size at 150%/200% display scaling
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI);
    InitWindow(1600, 900, "raylib - open road");
    Window_FitToMonitor();
    SetTargetFPS(144);

    BeginDrawing();
    ClearBackground((Color){ 20, 24, 32, 255 });
    DrawText("Generating world...", 40, 40, 30, RAYWHITE);
    EndDrawing();

    Render_Init();
    Game_Init();
    if (!FileExists(scenePath) || !Scene_Load(scenePath))
    {
        TraceLog(LOG_INFO, "SCENE: '%s' not found, generating default world", scenePath);
        Classes_GenerateDefault();
    }
    Scene_Sync();

    GameSession g;
    Game_Begin(&g);
    DisableCursor();

    int frame = 0;
    while (!WindowShouldClose())
    {
        float dt = fminf(GetFrameTime(), 1.0f/30.0f);
        if (shotMode)
        {
            dt = 1.0f/60.0f;
            g.timePaused = true;
            frame++;
            Object *pl = Scene_Get(g.follow), *car = Scene_Get(Scene_FindComp(COMP_CAR));
            if (frame == 2 && pl) { g.camYaw = pl->rot.y*DEG2RAD + PI*0.85f; g.camDist = 4.0f; g.camPitch = 0.12f; }
            if (frame == 90) TakeScreenshot(SHOT_DIR "/shot_player.png");
            if (frame == 91 && car)     // as if the player got in: hidden, the car driven
            {
                if (pl) pl->visible = false;
                CAR_DATA(car)->driven = true;
                g.follow = car->id; g.camYaw = car->rot.y*DEG2RAD + PI*0.78f; g.camDist = 7.0f; g.camPitch = 0.18f;
            }
            if (frame == 150) TakeScreenshot(SHOT_DIR "/shot_car.png");
            if (frame == 151) { g.timeOfDay = 21.0f; }
            if (frame == 220) TakeScreenshot(SHOT_DIR "/shot_night.png");
            if (frame == 221) break;
        }

        Game_Update(&g, dt, true);
        BeginDrawing();
        ClearBackground(BLACK);
        Game_Render(&g, (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() });
        EndDrawing();
    }

    Game_End(&g);
    Game_Shutdown();
    Render_Shutdown();
    CloseWindow();
    return 0;
}
