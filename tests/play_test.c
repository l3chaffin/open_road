// Play test: runs the sample world's scripts through a play session (no window shown)
#include "test.h"

static int errors = 0;
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) errors++; }

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

int main(void)
{
    Test_Open("play_test");
    Play_Init();
    Play_DefaultScene();
    Script_SetLogFunc(LogCb);
    int sails = Find("Sails"), crate = Find("Crate3"), windmill = Find("Windmill");
    CHECK(sails >= 0 && crate >= 0 && windmill >= 0, "sample nodes");
    if (testFails) return Test_Close("play_test");
    float z0 = Scene_Get(sails)->rot.z, y0 = Scene_Get(crate)->pos.y;
    static PlaySession s;
    Play_Begin(&s);
    s.timePaused = true;
    CHECK(s.follow == -1, "free camera until a script calls game.follow");
    for (int f = 0; f < 60; f++) Play_Update(&s, 1.0f/60, false);
    CHECK(fabsf(Scene_Get(sails)->rot.z - z0) > 5, "the sails turn (z %.2f -> %.2f)", z0, Scene_Get(sails)->rot.z);

    s.follow = crate;                              // game.player_position() is the followed node
    float maxY = 0;
    for (int f = 0; f < 30; f++) { Play_Update(&s, 1.0f/60, false); maxY = fmaxf(maxY, Scene_Get(crate)->pos.y); }
    CHECK(maxY > y0 + 0.1f, "the crate hops when the followed node is near (max y %.3f, start %.3f)", maxY, y0);
    Vector3 ct = s.camTarget, cp = Scene_WorldPos(crate);
    CHECK(Vector2Distance((Vector2){ ct.x, ct.z }, (Vector2){ cp.x, cp.z }) < 0.5f, "the camera follows the crate");
    s.follow = -1;

    Vector3 wp = Scene_WorldPos(sails), bp = Scene_WorldPos(windmill);
    CHECK(fabsf(wp.y - bp.y - 6.2f) < 0.01f, "the sails follow the windmill (%.2f m above its base)", wp.y - bp.y);

    // game.set_hour / game.hour from a script
    SaveFileText(Data_Path("scripts/_hour_t.lua"), "function on_update(self) game.set_hour(30); assert(game.hour() == 6, 'hour') end\n");
    int hn = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(hn), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_hour_t.lua");
    Play_End(&s);
    Play_Begin(&s);
    s.timePaused = true;
    Play_Update(&s, 1.0f/60, false);
    CHECK(fabsf(s.timeOfDay - 6) < 1e-4f, "game.set_hour wraps to 0..24 (%.2f)", s.timeOfDay);

    double t = GetTime();
    for (int f = 0; f < 120; f++) Play_Update(&s, 1.0f/60, false);
    printf("120 updates: %.1f ms each, chunk rebuilds %d\n", (GetTime() - t)/120*1000, Scene_ChunkRebuilds());
    Play_End(&s);
    remove(Data_Path("scripts/_hour_t.lua"));
    CHECK(errors == 0, "%d script errors", errors);
    return Test_Close("play_test");
}
