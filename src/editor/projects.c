// Editor: the Projects dialog - the recent projects, opening a project folder and making a new one.
// It opens at startup when there is no project folder (the editor sent on its own), and from the
// ribbon's Projects button. Opening another project from a running editor restarts the editor on it
// (after asking about unsaved tabs): every cache then starts empty for the new folder.
// The recent list is a text file of folders, most recent first, in the user's settings folder.
#include "editor.h"

#define RECENT_MAX 8
#define RECENT_FILE "recent_projects.txt"

static char recent[RECENT_MAX][PROJECT_DIR_MAX];
static char recentName[RECENT_MAX][64];
static bool recentFound[RECENT_MAX];
static int recentCount = 0;

static bool dlgOpen = false, dlgStartup = false, newMode = false;
static char newName[64] = "My Game";
static char newLocation[PROJECT_DIR_MAX] = "";
static char message[PROJECT_DIR_MAX + 200] = "";    // an error shown in the dialog
static char chosen[PROJECT_DIR_MAX] = "";      // startup: the folder picked
static bool chosenNew = false;

char switchProject[PROJECT_DIR_MAX] = "";      // a running editor: the folder to restart on
bool switchProjectNew = false, switchAsk = false;

static const char *RecentPath(void)
{
    const char *d = Os_SettingsDir();
    return d[0] ? TextFormat("%s/%s", d, RECENT_FILE) : RECENT_FILE;
}

// An absolute path with '/' separators and no trailing '/'
static void Absolute(const char *dir, char *out, int size)
{
    if (dir[0] == '/' || (dir[0] && dir[1] == ':')) snprintf(out, size, "%s", dir);
    else snprintf(out, size, "%s/%s", GetWorkingDirectory(), dir);
    for (char *s = out; *s; s++) if (*s == '\\') *s = '/';
    int n = (int)strlen(out);
    while (n > 3 && out[n - 1] == '/') out[--n] = 0;
}

static bool SamePath(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == *b;
}

// The game's name from the folder's project.ini, else the folder's name
static void ReadName(const char *dir, char *out, int size)
{
    snprintf(out, size, "%s", GetFileName(dir));
    const char *ini = TextFormat("%s/%s", dir, PROJECT_FILE);
    if (!FileExists(ini)) return;
    char *text = LoadFileText(ini);
    if (!text) return;
    for (char *line = text; line && *line; )
    {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '[') break;                        // the name is in the first section
        if (strncmp(line, "name", 4) == 0 && (line[4] == ' ' || line[4] == '=' || line[4] == '\t'))
        {
            char *v = strchr(line, '=');
            if (v)
            {
                v++;
                while (*v == ' ' || *v == '\t') v++;
                int n = (int)strlen(v);
                while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = 0;
                if (n) snprintf(out, size, "%s", v);
            }
            break;
        }
        line = end ? end + 1 : NULL;
    }
    UnloadFileText(text);
}

static void LoadRecent(void)
{
    recentCount = 0;
    if (!FileExists(RecentPath())) return;
    char *text = LoadFileText(RecentPath());
    if (!text) return;
    for (char *line = text; line && *line && recentCount < RECENT_MAX; )
    {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        int n = (int)strlen(line);
        while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
        if (n) snprintf(recent[recentCount++], PROJECT_DIR_MAX, "%s", line);
        line = end ? end + 1 : NULL;
    }
    UnloadFileText(text);
    for (int i = 0; i < recentCount; i++)
    {
        recentFound[i] = DirectoryExists(recent[i]);
        if (recentFound[i]) ReadName(recent[i], recentName[i], sizeof(recentName[i]));
        else snprintf(recentName[i], sizeof(recentName[i]), "%s", GetFileName(recent[i]));
    }
}

static void SaveRecent(void)
{
    static char text[RECENT_MAX*(PROJECT_DIR_MAX + 2)];
    int n = 0;
    text[0] = 0;
    for (int i = 0; i < recentCount; i++) n += snprintf(text + n, sizeof(text) - n, "%s\n", recent[i]);
    SaveFileText(RecentPath(), text);
}

static void RemoveRecent(int i)
{
    for (int k = i; k < recentCount - 1; k++)
    {
        memcpy(recent[k], recent[k + 1], sizeof(recent[k]));
        memcpy(recentName[k], recentName[k + 1], sizeof(recentName[k]));
        recentFound[k] = recentFound[k + 1];
    }
    recentCount--;
}

void Projects_Remember(const char *dir)
{
    char abs[PROJECT_DIR_MAX];
    Absolute(dir, abs, sizeof(abs));
    LoadRecent();
    for (int i = 0; i < recentCount; i++) if (SamePath(recent[i], abs)) { RemoveRecent(i); break; }
    if (recentCount == RECENT_MAX) recentCount--;
    memmove(recent[1], recent[0], sizeof(recent[0])*recentCount);
    snprintf(recent[0], PROJECT_DIR_MAX, "%s", abs);
    recentCount++;
    SaveRecent();
}

bool ProjectsDialogOpen(void) { return dlgOpen; }
const char *Projects_Chosen(void) { return chosen; }
bool Projects_ChosenIsNew(void) { return chosenNew; }

void OpenProjectsDialog(bool startup)
{
    if (playing) { Log(LOG_WARN_C, "Stop playing before switching projects."); return; }
    LoadRecent();
    dlgOpen = true;
    dlgStartup = startup;
    newMode = false;
    message[0] = 0;
    if (!newLocation[0])
    {
        const char *docsDir = Os_DocumentsDir();
        snprintf(newLocation, sizeof(newLocation), "%s/Open Road Projects", docsDir[0] ? docsDir : GetWorkingDirectory());
    }
    UI_SetModal(true);
}

static void CloseProjectsDialog(void)
{
    dlgOpen = false;
    UI_ClearFocus();
    UI_SetModal(false);
}

// Startup: remembers the folder for main(); a running editor restarts on it
static void Choose(const char *dir, bool isNew)
{
    char abs[PROJECT_DIR_MAX];
    Absolute(dir, abs, sizeof(abs));
    if (!DirectoryExists(abs)) { snprintf(message, sizeof(message), "The folder %s was not found.", abs); return; }
    if (!dlgStartup && SamePath(abs, TextFormat("%s", Data_Dir())) && !isNew) { CloseProjectsDialog(); return; }   // already open
    if (dlgStartup) { snprintf(chosen, sizeof(chosen), "%s", abs); chosenNew = isNew; }
    else { snprintf(switchProject, sizeof(switchProject), "%s", abs); switchProjectNew = isNew; switchAsk = true; }
    CloseProjectsDialog();
}

static void BrowseOpen(void)
{
    char dir[PROJECT_DIR_MAX];
    const char *start = recentCount && recentFound[0] ? GetPrevDirectoryPath(recent[0]) : Os_DocumentsDir();
    if (!Os_PickFolder(GetWindowHandle(), "Open a project folder", start, dir, sizeof(dir))) return;
    if (!FileExists(TextFormat("%s/%s", dir, PROJECT_FILE)))
        Log(LOG_WARN_C, "%s has no %s: it opens as a project with the default settings.", dir, PROJECT_FILE);
    Choose(dir, false);
}

static void BrowseLocation(void)
{
    char dir[PROJECT_DIR_MAX];
    const char *start = DirectoryExists(newLocation) ? newLocation : Os_DocumentsDir();
    if (Os_PickFolder(GetWindowHandle(), "Where to make the project", start, dir, sizeof(dir)))
        snprintf(newLocation, sizeof(newLocation), "%s", dir);
}

// The new project's folder: <location>/<name>, the name without characters a folder cannot have
static void NewFolder(char *out, int size)
{
    char clean[64];
    int n = 0;
    for (const char *s = newName; *s && n < (int)sizeof(clean) - 1; s++)
        clean[n++] = strchr("/\\:*?\"<>|", *s) ? '_' : *s;
    while (n > 0 && (clean[n - 1] == ' ' || clean[n - 1] == '.')) n--;      // Windows drops these
    clean[n] = 0;
    int l = (int)strlen(newLocation);
    while (l > 0 && (newLocation[l - 1] == '/' || newLocation[l - 1] == '\\')) l--;
    snprintf(out, size, "%.*s/%s", l, newLocation, clean);
    for (char *s = out; *s; s++) if (*s == '\\') *s = '/';
}

static const char *const projectIni =
    "# %s: an Open Road project (see \"Projects\" in the engine docs for every setting)\n"
    "name = %s\n"
    "main_scene = main.scene\n"
    "window_width = 1600\n"
    "window_height = 900\n"
    "\n"
    "# Named actions for scripts (input.action, input.action_value, input.axis...).\n"
    "# Bindings: key:<name>, mouse:<button>, pad:<button>, pad:<axis>+ / pad:<axis>-\n"
    "[input]\n"
    "forward = key:w, key:up, pad:left_y-, pad:dpad_up\n"
    "back = key:s, key:down, pad:left_y+, pad:dpad_down\n"
    "left = key:a, key:left, pad:left_x-, pad:dpad_left\n"
    "right = key:d, key:right, pad:left_x+, pad:dpad_right\n"
    "run = key:shift, pad:left_stick\n"
    "jump = key:space, pad:a\n"
    "interact = key:e, pad:y\n";

// Makes the folder, its project.ini and the usual subfolders. The main scene is made when the
// editor first opens the project (the default world, saved at once).
static void CreateProject(void)
{
    if (!newName[0]) { snprintf(message, sizeof(message), "Type a name for the project."); return; }
    if (!newLocation[0]) { snprintf(message, sizeof(message), "Pick a folder to make the project in."); return; }
    char dir[PROJECT_DIR_MAX];
    NewFolder(dir, sizeof(dir));
    if (DirectoryExists(dir))
    {
        FilePathList files = LoadDirectoryFiles(dir);
        unsigned count = files.count;
        UnloadDirectoryFiles(files);
        if (count) { snprintf(message, sizeof(message), "%s already exists and is not empty: pick another name or folder.", dir); return; }
    }
    if (MakeDirectory(dir) != 0 || !DirectoryExists(dir)) { snprintf(message, sizeof(message), "Could not make the folder %s.", dir); return; }
    if (!SaveFileText(TextFormat("%s/%s", dir, PROJECT_FILE), TextFormat(projectIni, newName, newName)))
    {
        snprintf(message, sizeof(message), "Could not write %s/%s.", dir, PROJECT_FILE);
        return;
    }
    static const char *folders[] = { "models", "prefabs", "scripts", "sounds", "ui" };
    for (int i = 0; i < 5; i++) MakeDirectory(TextFormat("%s/%s", dir, folders[i]));
    Log(LOG_OK_C, "Made the project %s in %s.", newName, dir);
    Choose(dir, true);
}

// The list of recent projects; a click opens one (the dialog then closes)
static void DrawRecentList(Rectangle area)
{
    UI_RoundRect(area, 4, COL_FIELD);
    if (!recentCount)
    {
        UI_TextIn("No recent projects. Make a new one, or open a project folder.", (Rectangle){ area.x + 12, area.y + 14, area.width - 24, 18 }, 14, COL_DIM, 0);
        return;
    }
    float rowH = 46;
    int remove = -1;
    for (int i = 0; i < recentCount; i++)
    {
        Rectangle row = { area.x + 4, area.y + 4 + i*rowH, area.width - 8, rowH - 4 };
        Rectangle x = { row.x + row.width - 30, row.y + (row.height - 24)/2, 24, 24 };
        bool overX = UI_Hover(x), over = UI_Hover(row);
        bool current = !dlgStartup && SamePath(recent[i], Data_Dir());
        if (over || current) UI_RoundRect(row, 4, over && !overX ? COL_HOVER : COL_PANEL2);
        Color nameC = recentFound[i] ? COL_TEXT : COL_DIM;
        const char *label = current ? TextFormat("%s  (open)", recentName[i]) : recentFound[i] ? recentName[i] : TextFormat("%s  (not found)", recentName[i]);
        UI_TextIn(label, (Rectangle){ row.x + 10, row.y + 5, row.width - 50, 18 }, 16, nameC, 0);
        UI_TextIn(recent[i], (Rectangle){ row.x + 10, row.y + 24, row.width - 50, 16 }, 13, COL_DIM, 0);
        if (over)
        {
            UI_RoundRect(x, 4, overX ? COL_PRESS : COL_PANEL2);
            UI_TextIn("x", x, 15, overX ? COL_TEXT : COL_DIM, 1);
        }
        if (over && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        {
            if (overX) remove = i;
            else if (recentFound[i]) { Choose(recent[i], false); return; }
            else snprintf(message, sizeof(message), "%.400s was moved or deleted. Open its new folder with Open Folder.", recent[i]);
        }
    }
    if (remove >= 0) { RemoveRecent(remove); SaveRecent(); }
}

void DrawProjectsDialog(void)
{
    if (!dlgOpen) return;
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)sw, (int)sh, Fade(BLACK, dlgStartup ? 0.0f : 0.45f));
    Rectangle box = { floorf(sw/2 - 300), floorf(sh/2 - 250), 600, 500 };
    UI_RoundRect(box, UI_RADIUS, COL_PANEL);
    DrawRectangleRoundedLinesEx(box, UI_RADIUS*2/box.height, 6, 1, COL_BORDER);
    UI_ModalBegin();
    float x = box.x + 18, w = box.width - 36, y = box.y + 14;
    bool esc = IsKeyPressed(KEY_ESCAPE) && !UI_IsTyping();
    Rectangle b3 = { box.x + box.width - 18 - 110, box.y + box.height - 46, 110, 30 };
    Rectangle b2 = { b3.x - 130, b3.y, 120, 30 };
    Rectangle b1 = { b2.x - 130, b3.y, 120, 30 };

    // a folder dropped on the window opens as a project
    if (IsFileDropped())
    {
        FilePathList files = LoadDroppedFiles();
        char dropped[PROJECT_DIR_MAX] = "";
        if (files.count) snprintf(dropped, sizeof(dropped), "%s", files.paths[0]);
        UnloadDroppedFiles(files);
        if (dropped[0] && !DirectoryExists(dropped)) snprintf(dropped, sizeof(dropped), "%s", GetDirectoryPath(dropped));   // a file: its folder
        if (dropped[0] && !newMode) { Choose(dropped, false); UI_ModalEnd(); return; }
        if (dropped[0]) snprintf(newLocation, sizeof(newLocation), "%s", dropped);
    }

    if (!newMode)
    {
        UI_Text("Projects", x, y, 18, COL_TEXT);
        y += 28;
        UI_TextIn("Open a recent project, open a project folder (or drop one here), or make a new project.", (Rectangle){ x, y, w, 18 }, 14, COL_DIM, 0);
        y += 28;
        DrawRecentList((Rectangle){ x, y, w, RECENT_MAX*46 + 8 - 20 });
        if (!dlgOpen) { UI_ModalEnd(); return; }      // a project was chosen
        y = b3.y - 28;
        if (message[0]) UI_TextIn(message, (Rectangle){ x, y, w, 18 }, 14, LOG_ERR_C, 0);
        bool doNew = UI_Button(0x9701, b1, "New Project", true);
        bool doOpen = UI_Button(0x9702, b2, "Open Folder...", false);
        bool doClose = UI_Button(0x9703, b3, dlgStartup ? "Quit" : "Close", false) || (esc && !dlgStartup);
        UI_ModalEnd();
        if (doNew) { newMode = true; message[0] = 0; UI_FocusTextField(0x9710, newName, true); }
        else if (doOpen) BrowseOpen();
        else if (doClose) { if (dlgStartup) quitNow = true; CloseProjectsDialog(); }
        return;
    }

    UI_Text("New Project", x, y, 18, COL_TEXT);
    y += 28;
    UI_TextIn("Makes a project folder with a project.ini and a starting scene you can build on.", (Rectangle){ x, y, w, 18 }, 14, COL_DIM, 0);
    y += 34;
    float lw = 90, bw = 100;
    UI_TextIn("Name", (Rectangle){ x, y + 5, lw, 18 }, 15, COL_TEXT, 0);
    bool enter = UI_TextField(0x9710, (Rectangle){ x + lw, y, w - lw, 28 }, newName, sizeof(newName), "the game's name") && IsKeyPressed(KEY_ENTER);
    y += 36;
    UI_TextIn("Location", (Rectangle){ x, y + 5, lw, 18 }, 15, COL_TEXT, 0);
    UI_TextField(0x9711, (Rectangle){ x + lw, y, w - lw - bw - 8, 28 }, newLocation, sizeof(newLocation), "the folder to make it in");
    bool doBrowse = UI_Button(0x9712, (Rectangle){ x + w - bw, y, bw, 28 }, "Browse...", false);
    y += 40;
    char dir[PROJECT_DIR_MAX];
    NewFolder(dir, sizeof(dir));
    UI_TextIn(TextFormat("Makes %s", dir), (Rectangle){ x, y, w, 18 }, 13, COL_DIM, 0);
    y += 20;
    UI_TextIn("with project.ini, main.scene and the folders models, prefabs, scripts, sounds and ui.", (Rectangle){ x, y, w, 18 }, 13, COL_DIM, 0);
    y += 30;
    if (message[0]) UI_TextIn(message, (Rectangle){ x, y, w, 18 }, 14, LOG_ERR_C, 0);
    bool doCreate = UI_Button(0x9713, b2, "Create", true) || enter;
    bool doBack = UI_Button(0x9714, b3, "Back", false) || esc;
    UI_ModalEnd();
    if (doCreate) CreateProject();
    else if (doBrowse) BrowseLocation();
    else if (doBack) { newMode = false; message[0] = 0; UI_ClearFocus(); }
}

// main(), when there is no project folder: shows the dialog until a project is picked. False if
// the editor was closed instead.
bool Projects_PickAtStartup(void)
{
    OpenProjectsDialog(true);
    while (!WindowShouldClose() && !quitNow)
    {
        UI_BeginFrame();
        BeginDrawing();
        ClearBackground(COL_BG);
        const char *t = "Open Road Editor";
        UI_Text(t, (GetScreenWidth() - UI_TextWidth(t, 28))/2, 40, 28, COL_DIM);
        DrawProjectsDialog();
        UI_EndFrame();
        EndDrawing();
        if (chosen[0]) return true;
    }
    CloseProjectsDialog();
    return false;
}

// After the editor's loop, when the user picked another project: start a new editor on it
void Projects_LaunchSwitch(void)
{
    if (!switchProject[0]) return;
    char exe[PROJECT_DIR_MAX];
    if (!Os_ExePath(exe, sizeof(exe))) { TraceLog(LOG_WARNING, "EDITOR: cannot find the editor's executable to open %s", switchProject); return; }
    if (!Os_Launch(exe, TextFormat("--project \"%s\"%s", switchProject, switchProjectNew ? " --new-project" : "")))
        TraceLog(LOG_WARNING, "EDITOR: could not start %s for %s", exe, switchProject);
}
