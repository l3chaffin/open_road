// Lamp test: a street lamp prefab is off by day, on at night, and only lights what is near it
#include "test.h"

int main(void)
{
    Test_Open("lamp_test");
    Game_Init();                                        // registers the classes, writes missing prefabs
    Scene_Clear();
    Scene_Create(CLS_NODE3D, -1);                       // an empty world: just a root
    int lamp = Prefab_Instantiate("prefabs/street_lamp.prefab", Scene_Root());
    CHECK(lamp >= 0, "the street lamp prefab loads");
    if (lamp < 0) return Test_Close("lamp_test");
    Scene_Get(lamp)->pos = (Vector3){ 40, 0, 40 };
    Scene_Sync();

    Env day = { 0 }, night = { 0 }, far = { 0 };
    CHECK(Scene_AddLights(&day, (Vector3){ 40, 0, 40 }, 0, 30) == 0, "off by day");
    CHECK(Scene_AddLights(&night, (Vector3){ 40, 0, 40 }, 1, 30) == 1, "on at night");
    CHECK(Scene_AddLights(&far, (Vector3){ -40, 0, -40 }, 1, 30) == 0, "out of range from far away");
    float above = night.lights[0].pos.y - Scene_WorldPos(lamp).y;     // the post stands on the terrain
    CHECK(above > 5, "the light hangs from the top of the post (%.2f m above its base)", above);
    return Test_Close("lamp_test");
}
