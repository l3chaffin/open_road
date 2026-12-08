// Editor: the few operating-system services raylib has no function for - folder and file pickers, the
// running executable's path, starting a program, the per-user settings and documents folders.
// This file includes windows.h, which clashes with raylib.h, so it includes neither raylib.h nor
// editor.h: editor.h declares these functions (Os_*). Paths are UTF-8 with '/' separators.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size);
bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size);
bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size);
bool Os_HasFileDialogs(void);
bool Os_ExePath(char *out, int size);
bool Os_Launch(const char *exe, const char *args);
const char *Os_SettingsDir(void);
const char *Os_DocumentsDir(void);

#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>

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

#else   // other systems: no file dialogs; settings in ~/.config/open-road
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

bool Os_PickFolder(void *owner, const char *title, const char *start, char *out, int size)
{
    (void)owner; (void)title; (void)start; (void)out; (void)size;
    return false;
}

bool Os_PickFile(void *owner, const char *title, const char *start, const char *filterName, const char *exts, char *out, int size)
{
    (void)owner; (void)title; (void)start; (void)filterName; (void)exts; (void)out; (void)size;
    return false;
}

bool Os_SaveFile(void *owner, const char *title, const char *start, const char *name, const char *filterName, const char *ext, char *out, int size)
{
    (void)owner; (void)title; (void)start; (void)name; (void)filterName; (void)ext; (void)out; (void)size;
    return false;
}

bool Os_HasFileDialogs(void) { return false; }

bool Os_ExePath(char *out, int size)
{
    ssize_t n = readlink("/proc/self/exe", out, size - 1);
    if (n <= 0) return false;
    out[n] = 0;
    return true;
}

bool Os_Launch(const char *exe, const char *args)
{
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "\"%s\" %s &", exe, args ? args : "");
    return system(cmd) == 0;
}

const char *Os_SettingsDir(void)
{
    static char dir[1024] = "";
    const char *home = getenv("HOME");
    if (!dir[0] && home)
    {
        snprintf(dir, sizeof(dir), "%s/.config", home);
        mkdir(dir, 0755);
        snprintf(dir, sizeof(dir), "%s/.config/open-road", home);
        mkdir(dir, 0755);
    }
    return dir;
}

const char *Os_DocumentsDir(void)
{
    static char dir[1024] = "";
    const char *home = getenv("HOME");
    if (!dir[0] && home) snprintf(dir, sizeof(dir), "%s/Documents", home);
    return dir;
}
#endif
