// Play test: runs the default world's sample scripts through a game session (no window shown)
#include "test.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

int main(void)
{
    Test_Open("play_test");
    Game_Init();
    Classes_GenerateDefault();
    Scene_Sync();
    Script_SetLogFunc(LogCb);
    int sails = Find("Sails"), crate = Find("Crate3"), windmill = Find("Windmill");
    CHECK(sails >= 0 && crate >= 0 && windmill >= 0, "sample nodes");
    if (testFails) return Test_Close("play_test");
    float z0 = Scene_Get(sails)->rot.z, y0 = Scene_Get(crate)->pos.y;
    static GameSession g;
    Game_Begin(&g);
    g.timePaused = true;
    for (int f = 0; f < 60; f++) Game_Update(&g, 1.0f/60, false);
    CHECK(fabsf(Scene_Get(sails)->rot.z - z0) > 5, "the sails turn (z %.2f -> %.2f)", z0, Scene_Get(sails)->rot.z);

    int player = g.follow;
    g.follow = crate;                              // game.player_position() is the followed node: as if the player stood there
    float maxY = 0;
    for (int f = 0; f < 30; f++) { Game_Update(&g, 1.0f/60, false); maxY = fmaxf(maxY, Scene_Get(crate)->pos.y); }
    g.follow = player;
    CHECK(maxY > y0 + 0.1f, "the crate hops when the player is near (max y %.3f, start %.3f)", maxY, y0);

    Vector3 wp = Scene_WorldPos(sails), bp = Scene_WorldPos(windmill);
    CHECK(fabsf(wp.y - bp.y - 6.2f) < 0.01f, "the sails follow the windmill (%.2f m above its base)", wp.y - bp.y);

    double t = GetTime();
    for (int f = 0; f < 120; f++) Game_Update(&g, 1.0f/60, false);
    printf("120 updates: %.1f ms each, chunk rebuilds %d\n", (GetTime() - t)/120*1000, Scene_ChunkRebuilds());
    Game_End(&g);
    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("play_test");
}
