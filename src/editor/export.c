// Editor: the Export dialog - publishes the project as a game (the player with the project's files packed)
#include "editor.h"

static bool exportOpen = false;
static char outDir[PROJECT_DIR_MAX] = "";
static char exeName[64] = "";
static bool embed = true, hideConsole = true;
static int fileCount = 0;                   // files that would be packed (counted when the dialog opens)
static char status[300] = "";
static bool statusErr = false, exported = false;
static char lastProject[PROJECT_DIR_MAX] = "";

bool ExportDialogOpen(void) { return exportOpen; }

static void CountFiles(void)
{
    char **files = NULL;
    fileCount = Pack_ListDataFiles(outDir, &files);
    Pack_FreeList(files, fileCount);
}

void OpenExportDialog(void)
{
    if (playing) { Log(LOG_WARN_C, "Stop playing before exporting."); return; }
    if (strcmp(lastProject, Data_Dir()) != 0)          // defaults: <the project's parent folder>/export/<name>
    {
        snprintf(lastProject, sizeof(lastProject), "%s", Data_Dir());
        int n = 0;
        for (const char *s = Project_Get()->name; *s && n < (int)sizeof(exeName) - 1; s++)
            exeName[n++] = strchr("/\\:*?\"<>|", *s) ? '_' : *s;
        exeName[n] = 0;
        if (!n) snprintf(exeName, sizeof(exeName), "game");
        char data[DATA_PATH_MAX];
        const char *d = Data_Dir();
        if (d[0] == '/' || (d[0] && d[1] == ':')) snprintf(data, sizeof(data), "%s", d);
        else snprintf(data, sizeof(data), "%s/%s", GetWorkingDirectory(), d);
        for (char *s = data; *s; s++) if (*s == '\\') *s = '/';
        snprintf(outDir, sizeof(outDir), "%s/export/%s", GetPrevDirectoryPath(data), exeName);
        for (char *s = outDir; *s; s++) if (*s == '\\') *s = '/';
    }
    status[0] = 0; statusErr = false; exported = false;
    CountFiles();
    exportOpen = true;
    UI_SetModal(true);
}

static void CloseExportDialog(void)
{
    exportOpen = false;
    UI_ClearFocus();
    UI_SetModal(false);
}

static void DoExport(void)
{
    PackExport x = { .playerExe = PlayerExe(), .outDir = outDir, .exeName = exeName, .embed = embed, .hideConsole = hideConsole };
    PackStats st;
    char err[256];
    exported = false;
    if (!Pack_ExportGame(&x, &st, err, sizeof(err)))
    {
        snprintf(status, sizeof(status), "%s", err);
        statusErr = true;
        Log(LOG_ERR_C, "Export failed: %s", err);
        return;
    }
    const char *exe = TextFormat("%s%s", exeName, (!EXE_EXT[0] || IsFileExtension(exeName, EXE_EXT)) ? "" : EXE_EXT);
    double mb = 1024.0*1024.0;
    snprintf(status, sizeof(status), "Exported %d files (%.1f MB, packed %.1f MB) %s %s.", st.files, st.bytes/mb, st.packed/mb,
             embed ? "inside" : "next to", exe);
    statusErr = false;
    exported = true;
    Log(LOG_OK_C, "Exported the game to %s/%s: %d files, %.1f MB packed into %.1f MB%s.", outDir, exe, st.files, st.bytes/mb, st.packed/mb,
        embed ? " inside the executable" : TextFormat(" (%s)", PACK_FILE));
}

static void OpenFolder(void)
{
    if (!Os_OpenPath(outDir)) Log(LOG_ERR_C, "Could not open %s.", outDir);
}

void DrawExportDialog(void)
{
    if (!exportOpen) return;
    if (playing) { CloseExportDialog(); return; }
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)sw, (int)sh, Fade(BLACK, 0.45f));
    Rectangle box = { floorf(sw/2 - 280), floorf(sh/2 - 170), 560, 340 };
    UI_RoundRect(box, UI_RADIUS, COL_PANEL);
    DrawRectangleRoundedLinesEx(box, UI_RADIUS*2/box.height, 6, 1, COL_BORDER);
    UI_ModalBegin();
    float x = box.x + 18, w = box.width - 36, y = box.y + 14;
    UI_Text("Export Game", x, y, 18, COL_TEXT);
    y += 28;
    UI_TextIn("Makes a folder you can publish: the player with this project's files packed in.", (Rectangle){ x, y, w, 18 }, 14, COL_DIM, 0);
    y += 28;

    float lw = 132;
    UI_TextIn("Output folder", (Rectangle){ x, y + 5, lw, 18 }, 15, COL_TEXT, 0);
    if (UI_TextField(0x9600, (Rectangle){ x + lw, y, w - lw, 28 }, outDir, sizeof(outDir), "folder for the game")) { exported = false; CountFiles(); }
    y += 36;
    UI_TextIn("Executable", (Rectangle){ x, y + 5, lw, 18 }, 15, COL_TEXT, 0);
    float ew = EXE_EXT[0] ? UI_TextWidth(EXE_EXT, 15) + 6 : 0;
    UI_TextField(0x9601, (Rectangle){ x + lw, y, w - lw - ew, 28 }, exeName, sizeof(exeName), "name");
    if (EXE_EXT[0]) UI_Text(EXE_EXT, x + w - ew + 6, y + 5, 15, COL_DIM);
    y += 40;

    UI_Checkbox(0x9602, (Rectangle){ x, y, 20, 20 }, &embed);
    UI_TextIn(embed ? "Pack the data inside the executable (one file to ship)" : TextFormat("Pack the data in %s next to the executable", PACK_FILE),
              (Rectangle){ x + 28, y + 2, w - 28, 18 }, 15, COL_TEXT, 0);
    y += 28;
#ifdef _WIN32
    UI_Checkbox(0x9603, (Rectangle){ x, y, 20, 20 }, &hideConsole);
    UI_TextIn("No console window", (Rectangle){ x + 28, y + 2, w - 28, 18 }, 15, COL_TEXT, 0);
#endif
    y += 32;                    // other systems open no console window: the row stays empty there

    UI_TextIn(TextFormat("%d files from %s (screenshots, saves, backups and dot-folders are left out).", fileCount, Data_Dir()),
              (Rectangle){ x, y, w, 18 }, 13, COL_DIM, 0);
    y += 20;
    int unsaved = 0;
    for (int i = 0; i < docCount; i++) if (DocDirty(i)) unsaved++;
    if (unsaved) UI_TextIn(TextFormat("%d tab%s unsaved changes: the export uses the saved files (Ctrl+Shift+S saves all).", unsaved, unsaved == 1 ? " has" : "s have"),
                           (Rectangle){ x, y, w, 18 }, 13, COL_ACCENT, 0);
    y += 24;
    if (status[0]) UI_TextIn(status, (Rectangle){ x, y, w, 18 }, 14, statusErr ? LOG_ERR_C : LOG_OK_C, 0);

    bool esc = IsKeyPressed(KEY_ESCAPE) && !UI_IsTyping();
    Rectangle close = { box.x + box.width - 18 - 96, box.y + box.height - 46, 96, 30 };
    Rectangle go = { close.x - 106, close.y, 96, 30 };
    Rectangle folder = { go.x - 126, close.y, 116, 30 };
    bool doExport = UI_Button(0x9604, go, "Export", true);
    bool doFolder = exported && UI_Button(0x9605, folder, "Open Folder", false);
    bool doClose = UI_Button(0x9606, close, "Close", false) || esc;
    UI_ModalEnd();
    if (doExport) DoExport();
    else if (doFolder) OpenFolder();
    else if (doClose) CloseExportDialog();
}
