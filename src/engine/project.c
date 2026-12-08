// Projects: the data folder every data path is relative to, and its project.ini
#include "internal.h"
#include <ctype.h>

static Project project = { .dir = DEFAULT_PROJECT_DIR, .name = "game_files", .mainScene = "main.scene", .windowWidth = 1600, .windowHeight = 900, .gravity = { 0, -9.81f, 0 } };

const Project *Project_Get(void) { return &project; }
const char *Data_Dir(void) { return project.dir; }

const char *Data_Path(const char *rel)
{
    static char bufs[16][DATA_PATH_MAX];
    static int next = 0;
    char *b = bufs[next];
    next = (next + 1) % 16;
    snprintf(b, DATA_PATH_MAX, "%s/%s", project.dir, rel ? rel : "");
    return b;
}

static void Slashes(char *s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

bool Path_IsAbsolute(const char *path)
{
    return path[0] == '/' || path[0] == '\\' || (isalpha((unsigned char)path[0]) && path[1] == ':');
}

void Path_Normalize(const char *path, char *out, int size)
{
    char full[1024];
    if (Path_IsAbsolute(path)) snprintf(full, sizeof(full), "%s", path);
    else snprintf(full, sizeof(full), "%s/%s", GetWorkingDirectory(), path);
    Slashes(full);
    // the root ("C:/" or "/") is kept as it is; the parts after it are copied one by one
    int len = 0;
    const char *part = full;
    if (isalpha((unsigned char)part[0]) && part[1] == ':') { len = snprintf(out, size, "%c:", part[0]); part += 2; }
    if (*part == '/') { if (len < size - 1) out[len++] = '/'; part++; }
    out[len] = 0;
    int rootLen = len;
    while (*part)
    {
        const char *slash = strchr(part, '/');
        int partLen = slash ? (int)(slash - part) : (int)strlen(part);
        bool dot = partLen == 1 && part[0] == '.', dotDot = partLen == 2 && part[0] == '.' && part[1] == '.';
        if (dotDot)                     // ".." drops the last part copied
        {
            while (len > rootLen && out[len - 1] != '/') len--;
            if (len > rootLen) len--;
            out[len] = 0;
        }
        else if (partLen > 0 && !dot && len + partLen + 2 < size)   // "" (from "//") and "." are skipped
        {
            if (len > rootLen) out[len++] = '/';
            memcpy(out + len, part, partLen);
            len += partLen;
            out[len] = 0;
        }
        part += partLen + (slash ? 1 : 0);
    }
}

static bool SameNoCase(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

bool Data_RelativePath(const char *file, char *out, int size)
{
    char data[DATA_PATH_MAX + 8], f[1024];
    Path_Normalize(project.dir, data, sizeof(data) - 1);
    strcat(data, "/");
    Path_Normalize(file, f, sizeof(f));
    int n = (int)strlen(data);
    if ((int)strlen(f) <= n || !SameNoCase(f, data, n)) return false;   // Windows paths ignore case
    snprintf(out, size, "%s", f + n);
    return true;
}

static char *Trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

// Reads one key = value line of the main section
static void SetValue(const char *key, const char *value, int line)
{
    if (strcmp(key, "name") == 0) snprintf(project.name, sizeof(project.name), "%s", value);
    else if (strcmp(key, "main_scene") == 0) snprintf(project.mainScene, OBJ_NAME, "%s", value);
    else if (strcmp(key, "generator") == 0) snprintf(project.generator, OBJ_NAME, "%s", value);
    else if (strcmp(key, "hud") == 0) snprintf(project.hud, OBJ_NAME, "%s", value);
    else if (strcmp(key, "start_menu") == 0) snprintf(project.startMenu, OBJ_NAME, "%s", value);
    else if (strcmp(key, "pause_menu") == 0) snprintf(project.pauseMenu, OBJ_NAME, "%s", value);
    else if (strcmp(key, "window_width") == 0) project.windowWidth = atoi(value);
    else if (strcmp(key, "window_height") == 0) project.windowHeight = atoi(value);
    else if (strcmp(key, "gravity") == 0)
    {
        Vector3 g;
        if (sscanf(value, "%f %f %f", &g.x, &g.y, &g.z) == 3) project.gravity = g;
        else TraceLog(LOG_WARNING, "PROJECT: %s line %d: gravity needs three numbers (x y z)", PROJECT_FILE, line);
    }
    else TraceLog(LOG_WARNING, "PROJECT: %s line %d: unknown key '%s'", PROJECT_FILE, line, key);
}

// [layers]: "<index> = <name> [: <layers>]". The lists are read after every name is known.
static char layerLists[32][256];
static int layerLines[32];
static bool layersReady;        // the defaults are set (the project before any Project_Load has them too)
static void DefaultLayers(void);

static void SetLayer(const char *key, char *value, int line)
{
    char *end;
    long i = strtol(key, &end, 10);
    if (*end || end == key || i < 0 || i > 31) { TraceLog(LOG_WARNING, "PROJECT: %s line %d: a layer is a number 0..31, not '%s'", PROJECT_FILE, line, key); return; }
    char *colon = strchr(value, ':');
    if (colon) { *colon = 0; snprintf(layerLists[i], sizeof(layerLists[i]), "%s", Trim(colon + 1)); layerLines[i] = line; }
    snprintf(project.layerNames[i], sizeof(project.layerNames[i]), "%s", Trim(value));
}

static void ResolveLayerLists(void)
{
    for (int i = 0; i < 32; i++)
    {
        if (!layerLists[i][0]) continue;
        unsigned mask = 0;
        char list[256];
        memcpy(list, layerLists[i], sizeof(list));
        for (char *w = strtok(list, " ,\t"); w; w = strtok(NULL, " ,\t"))
        {
            int l = Project_LayerIndex(w);
            if (l < 0) TraceLog(LOG_WARNING, "PROJECT: %s line %d: no layer named '%s'", PROJECT_FILE, layerLines[i], w);
            else mask |= 1u << l;
        }
        project.layerMask[i] = mask;
    }
}

int Project_LayerIndex(const char *name)
{
    if (!layersReady) DefaultLayers();
    if (!name || !name[0]) return -1;
    char *end;
    long i = strtol(name, &end, 10);
    if (!*end) return i >= 0 && i <= 31 ? (int)i : -1;
    for (int l = 0; l < 32; l++) if (strcmp(project.layerNames[l], name) == 0) return l;
    return -1;
}

unsigned Project_LayerMask(int layer)
{
    if (!layersReady) DefaultLayers();
    return layer >= 0 && layer < 32 ? project.layerMask[layer] : 0xFFFFFFFFu;
}

static void DefaultLayers(void)
{
    memset(layerLists, 0, sizeof(layerLists));
    for (int i = 0; i < 32; i++) { project.layerMask[i] = 0xFFFFFFFFu; project.layerNames[i][0] = 0; }
    snprintf(project.layerNames[0], sizeof(project.layerNames[0]), "default");
    layersReady = true;
}

bool Project_Load(const char *dir)
{
    char d[PROJECT_DIR_MAX];
    snprintf(d, sizeof(d), "%s", dir && dir[0] ? dir : DEFAULT_PROJECT_DIR);
    Slashes(d);
    int n = (int)strlen(d);
    while (n > 1 && d[n - 1] == '/') d[--n] = 0;
    project = (Project){ .mainScene = "main.scene", .windowWidth = 1600, .windowHeight = 900, .gravity = { 0, -9.81f, 0 } };
    snprintf(project.dir, sizeof(project.dir), "%s", d);
    DefaultLayers();
    char abs[DATA_PATH_MAX];
    Path_Normalize(d, abs, sizeof(abs));
    snprintf(project.name, sizeof(project.name), "%s", GetFileName(abs));
    Input_ClearActions();
    Audio_ClearBusDefs();
    Audio_ResetBuses();
    if (!DirectoryExists(d)) { TraceLog(LOG_WARNING, "PROJECT: folder '%s' not found", d); return false; }

    char *text = LoadFileText(Data_Path(PROJECT_FILE));
    if (!text) return true;          // a folder without project.ini: defaults
    project.hasFile = true;
    int section = 0;            // 0: main, 1: [input], 2: [layers], 3: [audio]
    int line = 0;
    for (char *s = text; s && *s; )
    {
        char *e = strchr(s, '\n');
        if (e) *e = 0;
        line++;
        char *hash = strchr(s, '#');
        if (hash) *hash = 0;
        char *t = Trim(s);
        if (t[0] == '[')
        {
            char *close = strchr(t, ']');
            if (close) *close = 0;
            const char *name = Trim(t + 1);
            section = strcmp(name, "input") == 0 ? 1 : strcmp(name, "layers") == 0 ? 2 : strcmp(name, "audio") == 0 ? 3 : -1;
            if (section < 0) TraceLog(LOG_WARNING, "PROJECT: %s line %d: unknown section [%s]", PROJECT_FILE, line, Trim(t + 1));
        }
        else if (t[0])
        {
            char *eq = strchr(t, '=');
            if (!eq) TraceLog(LOG_WARNING, "PROJECT: %s line %d: expected key = value", PROJECT_FILE, line);
            else
            {
                *eq = 0;
                char *key = Trim(t), *value = Trim(eq + 1);
                if (section == 3) Audio_DefineBus(key, value);
                else if (section == 2) SetLayer(key, value, line);
                else if (section == 1) { if (!Input_Bind(key, value)) TraceLog(LOG_WARNING, "PROJECT: %s line %d: bad binding in '%s'", PROJECT_FILE, line, value); }
                else if (section == 0) SetValue(key, value, line);
            }
        }
        s = e ? e + 1 : NULL;
    }
    UnloadFileText(text);
    ResolveLayerLists();
    Audio_ResetBuses();
    if (project.windowWidth < 160) project.windowWidth = 160;
    if (project.windowHeight < 120) project.windowHeight = 120;
    TraceLog(LOG_INFO, "PROJECT: '%s' in %s (%d input actions)", project.name, project.dir, Input_ActionCount());
    return true;
}

bool Project_LoadFromArgs(int argc, char **argv)
{
    char dir[PROJECT_DIR_MAX] = "";
    for (int i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], "--project") == 0) { Path_Normalize(argv[i + 1], dir, sizeof(dir)); break; }   // before the folder changes
    ChangeDirectory(GetApplicationDirectory());       // the default data folder is next to the executable
    // an exported game (Pack_MountGame): its files are in the pack, its saves next to the executable
    return Project_Load(dir[0] ? dir : Pack_Mounted() ? "." : DEFAULT_PROJECT_DIR);
}
