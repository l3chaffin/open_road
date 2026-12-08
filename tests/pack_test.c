// Pack test: listing a project's files, exporting a game (pack in the executable or in game.pak),
// mounting a pack and loading files through raylib from it, falling back to disk, and bad packs
#include "test.h"
#ifndef _WIN32
#include <unistd.h>      // access
#endif

static unsigned char *ReadAll(const char *path, int *size)
{
    *size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = (unsigned char *)malloc(n ? n : 1);
    if (d && fread(d, 1, n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (d) *size = (int)n;
    return d;
}

static bool SameAsDisk(const char *rel, const unsigned char *disk, int diskSize)
{
    int n = 0;
    unsigned char *d = LoadFileData(Data_Path(rel), &n);
    bool same = d && n == diskSize && memcmp(d, disk, n) == 0;
    UnloadFileData(d);
    return same;
}

static bool Listed(char **list, int n, const char *rel)
{
    for (int i = 0; i < n; i++) if (strcmp(list[i], rel) == 0) return true;
    return false;
}

int main(void)
{
    Test_Open("pack_test");
    const char *player = "../pack_test" EXE_EXT;      // stands in for the player: any executable will do

    // ---- files that are left out of a pack ----
    MakeDirectory(Data_Path("screenshots"));
    SaveFileText(Data_Path("screenshots/shot.png"), "not really a png");
    SaveFileText(Data_Path("prefabs/crate.prefab.old"), "backup");
    MakeDirectory(Data_Path(".git"));
    SaveFileText(Data_Path(".git/config"), "x");
    SaveFileText(Data_Path("editor_play.scene"), "x");
    MakeDirectory(Data_Path("notes"));
    FILE *crlf = fopen(Data_Path("notes/crlf.txt"), "wb");
    fputs("one\r\ntwo\r\n", crlf);
    fclose(crlf);
    char big[4000];                                 // compresses well
    for (int i = 0; i < (int)sizeof(big) - 1; i++) big[i] = "abcabcabd"[i % 9];
    big[sizeof(big) - 1] = 0;
    SaveFileText(Data_Path("notes/big.txt"), big);

    char **list = NULL;
    int n = Pack_ListDataFiles(NULL, &list);
    CHECK(n > 10, "%d files", n);
    CHECK(Listed(list, n, "project.ini") && Listed(list, n, "models/crate.glb") && Listed(list, n, "scripts/car.lua") && Listed(list, n, "notes/crlf.txt"), "game files listed");
    CHECK(!Listed(list, n, "screenshots/shot.png") && !Listed(list, n, "prefabs/crate.prefab.old") && !Listed(list, n, ".git/config") &&
          !Listed(list, n, "editor_play.scene"), "editor output left out");
    bool sorted = true;
    for (int i = 1; i < n; i++) if (strcmp(list[i - 1], list[i]) >= 0) sorted = false;
    CHECK(sorted, "sorted");
    Pack_FreeList(list, n);

    // the originals, to compare with what the pack gives back
    int crateSize = 0, luaSize = 0, iniSize = 0;
    unsigned char *crate = ReadAll(Data_Path("models/crate.glb"), &crateSize);
    unsigned char *lua = ReadAll(Data_Path("scripts/car.lua"), &luaSize);
    unsigned char *ini = ReadAll(Data_Path("project.ini"), &iniSize);
    CHECK(crate && lua && ini, "originals read");

    // ---- export with the pack inside the executable ----
    PackStats st;
    char err[256] = "";
    PackExport x = { .playerExe = player, .outDir = "out_exe", .exeName = "My Game", .embed = true, .hideConsole = true };
    CHECK(Pack_ExportGame(&x, &st, err, sizeof(err)), "export: %s", err);
    CHECK(st.files == n && st.bytes > 0 && st.packed > 0 && st.packed < st.bytes, "%d files, %llu bytes packed into %llu", st.files, st.bytes, st.packed);
    int exeSize = 0;
    unsigned char *exe = ReadAll("out_exe/My Game" EXE_EXT, &exeSize);
    CHECK(exe && (unsigned long long)exeSize == st.exeBytes + st.packed, "the executable holds the pack (%d bytes)", exeSize);
#ifdef _WIN32
    if (exe && exeSize > 0x200)
    {
        unsigned int pe = exe[0x3C] | (exe[0x3D] << 8);
        CHECK(exe[pe + 24 + 68] == 2, "GUI subsystem: no console window");
    }
#else
    CHECK(access("out_exe/My Game", X_OK) == 0, "the exported game can be run");
#endif
    free(exe);
    CHECK(!FileExists("out_exe/" PACK_FILE), "no separate pack");

    // the export folder inside the data folder is left out of the next export
    MakeDirectory(Data_Path("export_here"));
    SaveFileText(Data_Path("export_here/old.txt"), "x");
    list = NULL;
    int n2 = Pack_ListDataFiles(Data_Path("export_here"), &list);
    CHECK(n2 == n && !Listed(list, n2, "export_here/old.txt"), "the output folder is not packed");
    Pack_FreeList(list, n2);

    // ---- mount it, with a data folder that has none of the files on disk ----
    CHECK(Pack_Mount("out_exe/My Game" EXE_EXT), "mount the executable");
    CHECK(Pack_Mounted() && Pack_FileCount() == n, "%d files mounted", Pack_FileCount());
    MakeDirectory("packed_root");
    CHECK(Project_Load("packed_root"), "project folder");
    CHECK(Project_Get()->hasFile && strcmp(Project_Get()->name, "Open Road") == 0, "project.ini read from the pack ('%s')", Project_Get()->name);
    CHECK(SameAsDisk("models/crate.glb", crate, crateSize), "binary file");
    CHECK(SameAsDisk("scripts/car.lua", lua, luaSize), "script");
    CHECK(SameAsDisk("project.ini", ini, iniSize), "project.ini");
    char *t = LoadFileText(Data_Path("notes/crlf.txt"));
    CHECK(t && strcmp(t, "one\ntwo\n") == 0, "text: line ends like text mode ('%s')", t ? t : "(null)");
    UnloadFileText(t);
    t = LoadFileText(Data_Path("notes/big.txt"));
    CHECK(t && strcmp(t, big) == 0, "compressed text");
    UnloadFileText(t);
    CHECK(Data_FileExists(Data_Path("MODELS/Crate.GLB")) && Data_FileExists(Data_Path("models/../scripts/./car.lua")), "case and . / .. in paths");
    CHECK(Data_FileExists(Data_Path("models/crate.glb")) && !FileExists(Data_Path("models/crate.glb")), "packed, not on disk");
    CHECK(!Data_FileExists(Data_Path("screenshots/shot.png")) && !Data_FileExists(Data_Path("nope.txt")), "missing files");
    CHECK(!Pack_Has("models/crate.glb"), "paths outside the data folder are not in the pack");
    char models[8][OBJ_NAME];
    int nm = Res_ListFiles(Res_ModelExtensions, 3, models, 8);
    bool hasCrate = false;
    for (int i = 0; i < nm; i++) if (strcmp(models[i], "models/crate.glb") == 0) hasCrate = true;
    CHECK(nm >= 3 && hasCrate, "model list from the pack (%d)", nm);
    const ModelRes *m = Res_Model("models/crate.glb");
    CHECK(m->ok && m->triangleCount > 0, "a model loads from the pack");

    // files the pack does not hold come from disk; saves are written to disk
    SaveFileText(Data_Path("loose.txt"), "on disk");
    t = LoadFileText(Data_Path("loose.txt"));
    CHECK(t && strcmp(t, "on disk") == 0, "falls back to disk");
    UnloadFileText(t);
    int ln = 0;
    unsigned char *ld = LoadFileData(Data_Path("loose.txt"), &ln);
    CHECK(ld && ln == 7, "binary falls back to disk");
    UnloadFileData(ld);

    Pack_Unmount();
    CHECK(!Pack_Mounted() && !Data_FileExists(Data_Path("models/crate.glb")), "unmounted");
    t = LoadFileText(Data_Path("project.ini"));
    CHECK(t == NULL, "the pack's files are gone");
    UnloadFileText(t);

    // ---- export with game.pak next to the executable ----
    CHECK(Project_Load(DEFAULT_PROJECT_DIR), "back to the project");
    x = (PackExport){ .playerExe = player, .outDir = "out_pak", .exeName = "game.exe", .embed = false, .hideConsole = false };
    CHECK(Pack_ExportGame(&x, &st, err, sizeof(err)), "export with a pack file: %s", err);
    CHECK(FileExists("out_pak/game.exe") && FileExists("out_pak/" PACK_FILE), "two files");
    CHECK(!Pack_Mount("out_pak/game.exe"), "the executable holds no pack");
    exe = ReadAll("out_pak/game.exe", &exeSize);
#ifdef _WIN32
    if (exe && exeSize > 0x200) { unsigned int pe = exe[0x3C] | (exe[0x3D] << 8); CHECK(exe[pe + 24 + 68] == 3, "console kept"); }
#endif
    free(exe);
    CHECK(Pack_Mount("out_pak/" PACK_FILE) && Pack_FileCount() == st.files && st.files == n + 1, "mount game.pak (%d files)", Pack_FileCount());
    CHECK(SameAsDisk("models/crate.glb", crate, crateSize), "same files");
    Pack_Unmount();

    // ---- bad exports and packs ----
    x = (PackExport){ .playerExe = "nope.exe", .outDir = "out_bad", .exeName = "g" };
    CHECK(!Pack_ExportGame(&x, &st, err, sizeof(err)) && strstr(err, "not found"), "missing player: %s", err);
    x = (PackExport){ .playerExe = player, .outDir = Data_Dir(), .exeName = "g" };
    CHECK(!Pack_ExportGame(&x, &st, err, sizeof(err)), "into the data folder: %s", err);
    x = (PackExport){ .playerExe = player, .outDir = "out_bad", .exeName = "a/b" };
    CHECK(!Pack_ExportGame(&x, &st, err, sizeof(err)), "bad name: %s", err);
    x = (PackExport){ .playerExe = player, .outDir = "..", .exeName = "pack_test" };
    CHECK(!Pack_ExportGame(&x, &st, err, sizeof(err)), "over the player itself: %s", err);
    CHECK(!Pack_Mount(player) && !Pack_Mount("nope.pak") && !Pack_Mount(NULL), "not packs");
    FILE *bad = fopen("bad.pak", "wb");
    fwrite("xxxxORPACK01\xff\xff\xff\x7f\x10\0\0\0", 1, 20, bad);
    fclose(bad);
    CHECK(!Pack_Mount("bad.pak") && !Pack_Mounted(), "damaged pack");

    free(crate); free(lua); free(ini);
    return Test_Close("pack_test");
}
