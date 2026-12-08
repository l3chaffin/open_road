// File format version test: every text format writes its version, reads files without one (the
// first format) and its own version, and refuses a newer version with a message instead of
// loading part of it (scenes, prefabs, materials, sequences, UI layouts, saves).
#include "test.h"
#include "lua.h"
#include "lauxlib.h"
#include <stdlib.h>
#include <string.h>

static void Write(const char *rel, const char *text)
{
    MakeDirectory(GetDirectoryPath(Data_Path(rel)));
    SaveFileText(Data_Path(rel), (char *)text);
}

static bool FileHas(const char *rel, const char *what)
{
    char *t = LoadFileText(Data_Path(rel));
    bool ok = t && strstr(t, what);
    if (t) UnloadFileText(t);
    return ok;
}

static void TestCheck(void)
{
    char err[256];
    for (int f = 0; f < FORMAT_COUNT; f++)
    {
        int v = Format_Version((FileFormat)f);
        CHECK(v >= 1, "%s has a version", Format_Name((FileFormat)f));
        CHECK(Format_Readable((FileFormat)f, 0, "x", err, sizeof(err)) && !err[0], "no version reads");
        CHECK(Format_Readable((FileFormat)f, v, "x", err, sizeof(err)), "its own version reads");
        CHECK(!Format_Readable((FileFormat)f, v + 1, "a/b.x", err, sizeof(err)) && strstr(err, "a/b.x") && strstr(err, "newer"), "newer: %s", err);
        CHECK(!Format_Readable((FileFormat)f, -3, NULL, NULL, 0), "a negative version is refused");
    }
}

static const char *nodeLine = "[node id=0 class=\"Node\" parent=-1 order=0]\nname = Root\n";

static void TestScene(void)
{
    char text[512];
    Write("scenes/_v_none.scene", nodeLine);
    CHECK(Scene_Load(Data_Path("scenes/_v_none.scene")), "a scene without a version loads");

    snprintf(text, sizeof(text), "[scene format=%d]\n%s", Format_Version(FORMAT_SCENE) + 1, nodeLine);
    Write("scenes/_v_new.scene", text);
    int before = Scene_Generation();
    CHECK(!Scene_Load(Data_Path("scenes/_v_new.scene")), "a newer scene is refused");
    CHECK(Scene_Generation() == before, "and the open scene is kept");

    CHECK(Scene_Save(Data_Path("scenes/_v_out.scene")), "saves");
    snprintf(text, sizeof(text), "[scene format=%d]", Format_Version(FORMAT_SCENE));
    CHECK(FileHas("scenes/_v_out.scene", text), "a saved scene names its version");
    CHECK(Scene_Load(Data_Path("scenes/_v_out.scene")), "and loads back");

    snprintf(text, sizeof(text), "; prefab file\n[scene format=%d]\n%s", Format_Version(FORMAT_SCENE) + 1, nodeLine);
    Write("prefabs/_v_new.prefab", text);
    CHECK(!Prefab_Loaded("prefabs/_v_new.prefab"), "a newer prefab is not loaded");
    CHECK(Prefab_Instantiate("prefabs/_v_new.prefab", -1) < 0, "nor placed");
}

static void TestMaterial(void)
{
    MaterialFile m;
    Mat_FileDefaults(&m);
    m.roughness = 0.3f;
    CHECK(Mat_WriteFile("materials/_v.mat", &m), "writes");
    char text[64];
    snprintf(text, sizeof(text), "format = %d", Format_Version(FORMAT_MATERIAL));
    CHECK(FileHas("materials/_v.mat", text), "a material names its version");
    MaterialFile g;
    CHECK(Mat_ReadFile("materials/_v.mat", &g) && g.roughness == 0.3f, "reads back");

    Write("materials/_v_none.mat", "roughness = 0.7\n");
    CHECK(Mat_ReadFile("materials/_v_none.mat", &g) && g.roughness == 0.7f, "no version reads");

    snprintf(text, sizeof(text), "format = %d\nroughness = 0.9\n", Format_Version(FORMAT_MATERIAL) + 1);
    Write("materials/_v_new.mat", text);
    MaterialFile def;
    Mat_FileDefaults(&def);
    CHECK(!Mat_ReadFile("materials/_v_new.mat", &g) && g.roughness == def.roughness, "a newer material is refused (defaults)");
}

static void TestSequence(void)
{
    char err[256], text[128];
    Sequence *s = Seq_Parse("open-road sequence\nlength 2\n", err, sizeof(err));
    CHECK(s != NULL, "no version reads: %s", err);
    if (s)
    {
        char *t = Seq_ToText(s);
        snprintf(text, sizeof(text), "open-road sequence %d\n", Format_Version(FORMAT_SEQUENCE));
        CHECK(t && strncmp(t, text, strlen(text)) == 0, "written with its version: %.30s", t ? t : "");
        Sequence *back = t ? Seq_Parse(t, err, sizeof(err)) : NULL;
        CHECK(back != NULL, "reads back: %s", err);
        Seq_Free(back);
        MemFree(t);
        Seq_Free(s);
    }
    snprintf(text, sizeof(text), "open-road sequence %d\nlength 2\n", Format_Version(FORMAT_SEQUENCE) + 1);
    CHECK(!Seq_Parse(text, err, sizeof(err)) && strstr(err, "newer"), "a newer sequence is refused: %s", err);
}

static void TestUi(void)
{
    char err[256], text[128];
    UiLayout *l = (UiLayout *)malloc(sizeof(UiLayout));
    if (!l) { CHECK(false, "out of memory"); return; }
    UiLayout_Init(l);
    char *t = UiLayout_ToText(l);
    snprintf(text, sizeof(text), "format = %d\n", Format_Version(FORMAT_UI));
    CHECK(t && strstr(t, text), "a layout names its version");
    CHECK(t && UiLayout_FromText(l, t, err, sizeof(err)) && !err[0], "and reads back (%s)", err);
    free(t);

    snprintf(text, sizeof(text), "layout\nformat = %d\nsize = 800 600\nwidget Label\nname = A\n", Format_Version(FORMAT_UI) + 1);
    CHECK(!UiLayout_FromText(l, text, err, sizeof(err)) && strstr(err, "newer") && l->widgetCount == 0, "a newer layout is refused: %s", err);
    Write("ui/_v_new.ui", text);
    CHECK(!UiLayout_Load(l, "ui/_v_new.ui", err, sizeof(err)), "and its file does not load");
    free(l);
}

static void TestSave(void)
{
    lua_State *S = luaL_newstate();
    char err[256], text[128];
    CHECK(Save_Decode(S, "{ coins = 3 }", err, sizeof(err)), "no version reads: %s", err);
    lua_settop(S, 0);
    lua_newtable(S);
    char *t = Save_Encode(S, 1, err, sizeof(err));
    snprintf(text, sizeof(text), "-- open-road save %d\n", Format_Version(FORMAT_SAVE));
    CHECK(t && strncmp(t, text, strlen(text)) == 0, "written with its version");
    CHECK(t && Save_Decode(S, t, err, sizeof(err)), "reads back: %s", err);
    free(t);
    snprintf(text, sizeof(text), "-- open-road save %d\n{ coins = 3 }\n", Format_Version(FORMAT_SAVE) + 1);
    CHECK(!Save_Decode(S, text, err, sizeof(err)) && strstr(err, "newer"), "a newer save is refused: %s", err);
    CHECK(Save_Decode(S, "-- open-road saves are text\n{ }", err, sizeof(err)), "a comment that is not the header is no version: %s", err);
    lua_close(S);
}

int main(void)
{
    Test_Open("format_test");
    TestCheck();
    TestScene();
    TestMaterial();
    TestSequence();
    TestUi();
    TestSave();
    return Test_Close("format_test");
}
