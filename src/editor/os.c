// Editor: the few operating-system services raylib has no function for - folder and file pickers, the
// running executable's path, starting a program, opening a file or folder with the system's program,
// the per-user settings and documents folders.
// On Windows this file includes windows.h, which clashes with raylib.h, so it includes neither raylib.h
// nor editor.h: editor.h declares these functions (Os_*). Paths are UTF-8 with '/' separators.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size);
bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size);
bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size);
bool Os_HasFileDialogs(void);
bool Os_ExePath(char *out, int size);
bool Os_Launch(const char *exe, const char *args);
bool Os_OpenPath(const char *path);
bool Os_ShowInFolder(const char *path);
bool Os_MakeExecutable(const char *path);
const char *Os_SettingsDir(void);
const char *Os_DocumentsDir(void);

#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shellapi.h>

static void Slashes(char *s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

static bool ToUtf8(const wchar_t *w, char *out, int size)
{
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, size, NULL, NULL) <= 0) return false;
    Slashes(out);
    return true;
}

static void ToWide(const char *s, wchar_t *out, int count)
{
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, count) <= 0) out[0] = 0;
    for (wchar_t *w = out; *w; w++) if (*w == L'/') *w = L'\\';
}

// The file dialogs need a single-threaded COM apartment; the audio code may already have made the
// main thread a multithreaded one, so a dialog runs on a thread of its own
enum { PICK_FOLDER, PICK_OPEN, PICK_SAVE };
typedef struct PickJob {
    HWND owner;
    int mode;
    wchar_t title[128], start[MAX_PATH], name[MAX_PATH];
    wchar_t filterName[64], filterSpec[256], defExt[16];    // file types: "Images", "*.png;*.jpg"; save: the extension without its dot
    char *out; int size; bool ok;
} PickJob;

static DWORD WINAPI PickThread(void *arg)
{
    PickJob *j = (PickJob *)arg;
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 0;
    IFileDialog *dlg = NULL;
    if (SUCCEEDED(CoCreateInstance(j->mode == PICK_SAVE ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void **)&dlg)))
    {
        DWORD opts = 0;
        IFileDialog_GetOptions(dlg, &opts);
        opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        if (j->mode == PICK_FOLDER) opts |= FOS_PICKFOLDERS;
        if (j->mode == PICK_OPEN) opts |= FOS_FILEMUSTEXIST;
        if (j->mode == PICK_SAVE) opts |= FOS_OVERWRITEPROMPT;
        IFileDialog_SetOptions(dlg, opts);
        if (j->title[0]) IFileDialog_SetTitle(dlg, j->title);
        if (j->filterSpec[0])
        {
            COMDLG_FILTERSPEC spec = { j->filterName, j->filterSpec };
            IFileDialog_SetFileTypes(dlg, 1, &spec);
        }
        if (j->defExt[0]) IFileDialog_SetDefaultExtension(dlg, j->defExt);
        if (j->name[0]) IFileDialog_SetFileName(dlg, j->name);
        IShellItem *startItem = NULL;
        if (j->start[0] && SUCCEEDED(SHCreateItemFromParsingName(j->start, NULL, &IID_IShellItem, (void **)&startItem)))
        {
            IFileDialog_SetFolder(dlg, startItem);
            IShellItem_Release(startItem);
        }
        if (SUCCEEDED(IFileDialog_Show(dlg, j->owner)))
        {
            IShellItem *item = NULL;
            if (SUCCEEDED(IFileDialog_GetResult(dlg, &item)))
            {
                wchar_t *path = NULL;
                if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)))
                {
                    j->ok = ToUtf8(path, j->out, j->size);
                    CoTaskMemFree(path);
                }
                IShellItem_Release(item);
            }
        }
        IFileDialog_Release(dlg);
    }
    CoUninitialize();
    return 0;
}

// Shows a system dialog (modal to owner, the editor's window) and waits for it. The editor's thread
// keeps handling its window's messages meanwhile: the dialog disables its owner with a message that
// thread must answer.
static bool RunPick(PickJob *j)
{
    HANDLE t = CreateThread(NULL, 0, PickThread, j, 0, NULL);
    if (!t) return false;
    while (MsgWaitForMultipleObjects(1, &t, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    CloseHandle(t);
    return j->ok;
}

static PickJob NewJob(void *owner, int mode, const char *title, const char *start, char *out, int size)
{
    PickJob j = { .owner = (HWND)owner, .mode = mode, .out = out, .size = size };
    ToWide(title ? title : "", j.title, 128);
    ToWide(start ? start : "", j.start, MAX_PATH);
    return j;
}

// exts: ".png;.jpg" -> L"*.png;*.jpg"
static void FilterSpec(const char *exts, wchar_t *out, int count)
{
    char spec[256] = "";
    int n = 0;
    for (const char *s = exts; s && *s && n < 250; s++)
    {
        if (s == exts || s[-1] == ';') spec[n++] = '*';
        spec[n++] = *s;
    }
    spec[n] = 0;
    if (MultiByteToWideChar(CP_UTF8, 0, spec, -1, out, count) <= 0) out[0] = 0;
}

bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size)
{
    PickJob j = NewJob(owner, PICK_FOLDER, title, start, out, size);
    return RunPick(&j);
}

// An existing file of the types exts (".png;.jpg"), starting in the folder start
bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size)
{
    PickJob j = NewJob(owner, PICK_OPEN, title, start, out, size);
    if (MultiByteToWideChar(CP_UTF8, 0, filterName ? filterName : "Files", -1, j.filterName, 64) <= 0) j.filterName[0] = 0;
    FilterSpec(exts, j.filterSpec, 256);
    return RunPick(&j);
}

// A file to write: name suggested in the folder start, ext (".mat") added when left out; asks before replacing one
bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size)
{
    PickJob j = NewJob(owner, PICK_SAVE, title, start, out, size);
    if (MultiByteToWideChar(CP_UTF8, 0, filterName ? filterName : "Files", -1, j.filterName, 64) <= 0) j.filterName[0] = 0;
    FilterSpec(ext, j.filterSpec, 256);
    if (ext && ext[0] == '.' && MultiByteToWideChar(CP_UTF8, 0, ext + 1, -1, j.defExt, 16) <= 0) j.defExt[0] = 0;
    if (MultiByteToWideChar(CP_UTF8, 0, name ? name : "", -1, j.name, MAX_PATH) <= 0) j.name[0] = 0;
    return RunPick(&j);
}

bool Os_HasFileDialogs(void) { return true; }

bool Os_ExePath(char *out, int size)
{
    wchar_t w[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, w, MAX_PATH);
    return n > 0 && n < MAX_PATH && ToUtf8(w, out, size);
}

// Starts exe with a command line of args (already quoted as needed) and does not wait for it
bool Os_Launch(const char *exe, const char *args)
{
    static wchar_t cmd[4096];
    wchar_t wexe[MAX_PATH], wargs[2048];
    ToWide(exe, wexe, MAX_PATH);
    if (MultiByteToWideChar(CP_UTF8, 0, args ? args : "", -1, wargs, 2048) <= 0) wargs[0] = 0;
    _snwprintf(cmd, 4096, L"\"%ls\" %ls", wexe, wargs);
    cmd[4095] = 0;
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(wexe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Opens a file or folder with the program the system associates with it (a folder: Explorer)
bool Os_OpenPath(const char *path)
{
    wchar_t w[MAX_PATH];
    ToWide(path, w, MAX_PATH);
    return (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
}

// Opens the folder holding path in Explorer, with the file selected
bool Os_ShowInFolder(const char *path)
{
    wchar_t w[MAX_PATH], args[MAX_PATH + 16];
    ToWide(path, w, MAX_PATH);
    _snwprintf(args, MAX_PATH + 16, L"/select,\"%ls\"", w);
    args[MAX_PATH + 15] = 0;
    return (INT_PTR)ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL) > 32;
}

bool Os_MakeExecutable(const char *path) { (void)path; return true; }      // any .exe can run

// %APPDATA%/Open Road (made if missing): the editor's own settings, such as the recent projects
const char *Os_SettingsDir(void)
{
    static char dir[MAX_PATH*3] = "";
    if (dir[0]) return dir;
    wchar_t w[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, w)) && wcslen(w) + 12 < MAX_PATH)
    {
        wcscat(w, L"\\Open Road");
        CreateDirectoryW(w, NULL);
        ToUtf8(w, dir, sizeof(dir));
    }
    return dir;
}

// The user's Documents folder ("" if unknown)
const char *Os_DocumentsDir(void)
{
    static char dir[MAX_PATH*3] = "";
    if (dir[0]) return dir;
    wchar_t w[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, 0, w))) ToUtf8(w, dir, sizeof(dir));
    return dir;
}

#else   // Linux and macOS: file dialogs from zenity or kdialog (Linux) or AppleScript (macOS)
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <stdint.h>
#include <mach-o/dyld.h>
#endif

// s in single quotes for the shell: ' becomes '\''
static void ShellQuote(const char *s, char *out, int size)
{
    int n = 0;
    if (n < size - 1) out[n++] = '\'';
    for (; s && *s && n < size - 6; s++)
    {
        if (*s == '\'') { memcpy(out + n, "'\\''", 4); n += 4; }
        else out[n++] = *s;
    }
    if (n < size - 1) out[n++] = '\'';
    out[n] = 0;
}

static bool IsDir(const char *path) { struct stat st; return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode); }

// Runs a dialog command and reads the path it prints; false when it was cancelled or failed
static bool RunDialog(const char *cmd, char *out, int size)
{
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    char line[4096] = "";
    bool got = fgets(line, sizeof(line), p) != NULL;
    int status = pclose(p);
    if (!got || status != 0) return false;
    int n = (int)strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    while (n > 1 && line[n - 1] == '/') line[--n] = 0;              // a folder's trailing '/'
    if (!n || n >= size) return false;
    memcpy(out, line, n + 1);
    return true;
}

#ifdef __APPLE__
// s as an AppleScript string ("..." with \ and " escaped)
static void AppleString(const char *s, char *out, int size)
{
    int n = 0;
    if (n < size - 1) out[n++] = '"';
    for (; s && *s && n < size - 4; s++)
    {
        if (*s == '"' || *s == '\\') out[n++] = '\\';
        out[n++] = *s;
    }
    if (n < size - 1) out[n++] = '"';
    out[n] = 0;
}

// Runs "POSIX path of (<what> with prompt <title> ... default location <start>)" with osascript
static bool AppleDialog(const char *what, const char *title, const char *start, const char *extra, char *out, int size)
{
    char t[512], loc[2200] = "", script[4096], cmd[8400];
    AppleString(title ? title : "", t, sizeof(t));
    if (IsDir(start))
    {
        char st[2048];
        AppleString(start, st, sizeof(st));
        snprintf(loc, sizeof(loc), " default location (POSIX file %s)", st);
    }
    snprintf(script, sizeof(script), "POSIX path of (%s with prompt %s%s%s)", what, t, extra ? extra : "", loc);
    char q[8200];
    ShellQuote(script, q, sizeof(q));
    snprintf(cmd, sizeof(cmd), "osascript -e %s 2>/dev/null", q);
    return RunDialog(cmd, out, size);
}
#else
static int HasTool(const char *name)
{
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "command -v %s >/dev/null 2>&1", name);
    return system(cmd) == 0;
}

// 1: zenity, 2: kdialog, 0: neither (looked up once)
static int DialogTool(void)
{
    static int tool = -1;
    if (tool < 0) tool = HasTool("zenity") ? 1 : HasTool("kdialog") ? 2 : 0;
    return tool;
}

// exts ".png;.jpg" -> "*.png *.jpg"
static void Patterns(const char *exts, char *out, int size)
{
    int n = 0;
    out[0] = 0;
    for (const char *s = exts; s && *s && n < size - 4; s++)
    {
        if (s == exts || s[-1] == ';') { if (s != exts) out[n++] = ' '; out[n++] = '*'; }
        if (*s != ';') out[n++] = *s;
    }
    out[n] = 0;
}

// mode: 0 folder, 1 open, 2 save. start: a folder; name: the suggested file name (save)
static bool LinuxDialog(int mode, const char *title, const char *start, const char *name, const char *filterName, const char *exts, char *out, int size)
{
    char t[512], loc[2400], filter[600], pats[256], where[2200];
    ShellQuote(title ? title : "", t, sizeof(t));
    snprintf(where, sizeof(where), "%s/%s", IsDir(start) ? start : ".", name ? name : "");
    Patterns(exts, pats, sizeof(pats));
    char cmd[8192];
    if (DialogTool() == 1)
    {
        ShellQuote(where, loc, sizeof(loc));
        char f[400];
        snprintf(f, sizeof(f), "%s | %s", filterName ? filterName : "Files", pats);
        ShellQuote(f, filter, sizeof(filter));
        snprintf(cmd, sizeof(cmd), "zenity --file-selection%s --title=%s --filename=%s%s%s 2>/dev/null",
                 mode == 0 ? " --directory" : mode == 2 ? " --save --confirm-overwrite" : "", t, loc,
                 pats[0] ? " --file-filter=" : "", pats[0] ? filter : "");
    }
    else if (DialogTool() == 2)
    {
        ShellQuote(mode == 2 ? where : (IsDir(start) ? start : "."), loc, sizeof(loc));
        char f[400];
        snprintf(f, sizeof(f), "%s (%s)", filterName ? filterName : "Files", pats);
        ShellQuote(f, filter, sizeof(filter));
        snprintf(cmd, sizeof(cmd), "kdialog --title %s %s %s %s 2>/dev/null", t,
                 mode == 0 ? "--getexistingdirectory" : mode == 1 ? "--getopenfilename" : "--getsavefilename", loc,
                 mode != 0 && pats[0] ? filter : "");
    }
    else return false;
    return RunDialog(cmd, out, size);
}
#endif

bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size)
{
    (void)owner;
#ifdef __APPLE__
    return AppleDialog("choose folder", title, start, NULL, out, size);
#else
    return LinuxDialog(0, title, start, NULL, NULL, NULL, out, size);
#endif
}

// An existing file of the types exts (".png;.jpg"), starting in the folder start
bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size)
{
    (void)owner;
#ifdef __APPLE__
    (void)filterName;
    char types[300] = "";                   // of type {"png", "jpg"}
    int n = snprintf(types, sizeof(types), " of type {");
    for (const char *s = exts; s && *s && n < (int)sizeof(types) - 8; s++)
    {
        if (*s == '.') { n += snprintf(types + n, sizeof(types) - n, "%s\"", (s != exts && s[-1] == ';') ? ", " : ""); continue; }
        if (*s == ';') { types[n++] = '"'; continue; }
        types[n++] = *s;
    }
    if (exts && exts[0]) { types[n++] = '"'; types[n++] = '}'; types[n] = 0; }
    else types[0] = 0;
    return AppleDialog("choose file", title, start, types, out, size);
#else
    return LinuxDialog(1, title, start, NULL, filterName, exts, out, size);
#endif
}

// A file to write: name suggested in the folder start, ext (".mat") added when left out; asks before replacing one
bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size)
{
    (void)owner;
#ifdef __APPLE__
    (void)filterName;
    char n[600], extra[640];
    AppleString(name ? name : "", n, sizeof(n));
    snprintf(extra, sizeof(extra), " default name %s", n);
    bool ok = AppleDialog("choose file name", title, start, name && name[0] ? extra : NULL, out, size);
#else
    bool ok = LinuxDialog(2, title, start, name, filterName, ext, out, size);
#endif
    if (!ok) return false;
    int len = (int)strlen(out), el = ext ? (int)strlen(ext) : 0;
    if (el && (len < el || strcmp(out + len - el, ext) != 0) && len + el < size) strcat(out, ext);
    return true;
}

bool Os_HasFileDialogs(void)
{
#ifdef __APPLE__
    return true;
#else
    return DialogTool() != 0;
#endif
}

bool Os_ExePath(char *out, int size)
{
#ifdef __APPLE__
    uint32_t n = (uint32_t)size;
    return _NSGetExecutablePath(out, &n) == 0;
#else
    ssize_t n = readlink("/proc/self/exe", out, size - 1);
    if (n <= 0) return false;
    out[n] = 0;
    return true;
#endif
}

// Starts exe with a command line of args (already quoted as needed) and does not wait for it
bool Os_Launch(const char *exe, const char *args)
{
    char q[2100], cmd[4096];
    ShellQuote(exe, q, sizeof(q));
    snprintf(cmd, sizeof(cmd), "%s %s &", q, args ? args : "");
    return system(cmd) == 0;
}

// Opens a file or folder with the program the desktop associates with it (xdg-open, or open on macOS)
bool Os_OpenPath(const char *path)
{
    char q[2100], cmd[2200];
    ShellQuote(path, q, sizeof(q));
#ifdef __APPLE__
    snprintf(cmd, sizeof(cmd), "open %s", q);
#else
    snprintf(cmd, sizeof(cmd), "xdg-open %s >/dev/null 2>&1 &", q);
#endif
    return system(cmd) == 0;
}

// Shows the file in the system's file browser (macOS selects it; Linux opens its folder)
bool Os_ShowInFolder(const char *path)
{
#ifdef __APPLE__
    char q[2100], cmd[2200];
    ShellQuote(path, q, sizeof(q));
    snprintf(cmd, sizeof(cmd), "open -R %s", q);
    return system(cmd) == 0;
#else
    char dir[2048];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) *slash = 0;
    return Os_OpenPath(dir);
#endif
}

bool Os_MakeExecutable(const char *path) { return chmod(path, 0755) == 0; }

// The editor's own settings, such as the recent projects (made if missing):
// macOS ~/Library/Application Support/Open Road; Linux $XDG_CONFIG_HOME/open-road (~/.config/open-road)
const char *Os_SettingsDir(void)
{
    static char dir[1024] = "";
    if (dir[0]) return dir;
    const char *home = getenv("HOME");
#ifdef __APPLE__
    if (!home) return dir;
    snprintf(dir, sizeof(dir), "%s/Library/Application Support/Open Road", home);
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char base[1000];
    if (xdg && xdg[0] == '/') snprintf(base, sizeof(base), "%s", xdg);
    else if (home) snprintf(base, sizeof(base), "%s/.config", home);
    else return dir;
    mkdir(base, 0755);
    snprintf(dir, sizeof(dir), "%s/open-road", base);
#endif
    mkdir(dir, 0755);
    if (!IsDir(dir)) dir[0] = 0;
    return dir;
}

// ~/Documents, else the home folder ("" if unknown)
const char *Os_DocumentsDir(void)
{
    static char dir[1024] = "";
    const char *home = getenv("HOME");
    if (!dir[0] && home)
    {
        snprintf(dir, sizeof(dir), "%s/Documents", home);
        if (!IsDir(dir)) snprintf(dir, sizeof(dir), "%s", home);
    }
    return dir;
}
#endif
