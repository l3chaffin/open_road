// Data packs: a project's data files in one file, and exporting a game (the player plus its pack)
//
// Layout of a pack (all numbers little-endian u32, offsets from the pack's first byte):
//   file data, one after another (each DEFLATE-compressed when that makes it smaller)
//   table:  count, then per file: u16 name length, name (relative to the data folder, '/'),
//           offset, stored size, size, flags (1: compressed)
//   footer: "ORPACK01", table offset, pack size (footer included)
// The footer is last, so a pack can be read from the end of any file: a .pak of its own, or the
// player executable with the pack appended (Windows ignores bytes after an executable's image).
#include "engine.h"
#include <ctype.h>

#define PACK_MAGIC      "ORPACK01"
#define PACK_FOOTER     16
#define PACK_COMPRESSED 1u
#define PACK_MAX_FILES  65536
#define PACK_COMPRESS_MAX (48*1024*1024)    // raylib's DecompressData stops at 64 MB: bigger files are stored as they are

#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void *module, char *name, unsigned long size);
#endif

typedef struct PackEntry { char *name; unsigned int offset, stored, size, flags; } PackEntry;

static FILE *packFile = NULL;
static long packBase = 0;
static PackEntry *entries = NULL;
static int entryCount = 0;

// ----------------------------------------------------------------------------
// Paths
// ----------------------------------------------------------------------------
static int CmpNoCase(const char *a, const char *b)
{
    for (;; a++, b++)
    {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

static bool IsAbs(const char *p) { return p[0] == '/' || p[0] == '\\' || (isalpha((unsigned char)p[0]) && p[1] == ':'); }

// p made absolute (against the current folder), '/' separators, no "." or ".." parts, no trailing '/'
static void NormPath(const char *p, char *out, int size)
{
    char tmp[1024];
    if (IsAbs(p)) snprintf(tmp, sizeof(tmp), "%s", p);
    else snprintf(tmp, sizeof(tmp), "%s/%s", GetWorkingDirectory(), p);
    for (char *s = tmp; *s; s++) if (*s == '\\') *s = '/';
    int n = 0, root = 0;
    char *s = tmp;
    if (isalpha((unsigned char)s[0]) && s[1] == ':') { n = snprintf(out, size, "%c:", s[0]); s += 2; }
    if (*s == '/') { if (n < size - 1) out[n++] = '/'; s++; }
    out[n] = 0;
    root = n;
    while (*s)
    {
        char *e = strchr(s, '/');
        int len = e ? (int)(e - s) : (int)strlen(s);
        if (len == 0 || (len == 1 && s[0] == '.')) { }
        else if (len == 2 && s[0] == '.' && s[1] == '.')
        {
            while (n > root && out[n - 1] != '/') n--;          // drop the last part
            if (n > root) n--;
            out[n] = 0;
        }
        else if (n + len + 2 < size)
        {
            if (n > root) out[n++] = '/';
            memcpy(out + n, s, len);
            n += len;
            out[n] = 0;
        }
        s += len + (e ? 1 : 0);
    }
}

// The pack name of file (a path inside the data folder); false if it is outside it
static bool PackName(const char *file, char *out, int size)
{
    char dir[1024], f[1024];
    NormPath(Data_Dir(), dir, sizeof(dir));
    NormPath(file, f, sizeof(f));
    int n = (int)strlen(dir);
    if (n > 0 && dir[n - 1] == '/') n--;                    // the root of a drive: "C:/"
    if ((int)strlen(f) <= n + 1 || f[n] != '/') return false;
    f[n] = 0;
    dir[n] = 0;
    if (CmpNoCase(f, dir) != 0) return false;
    snprintf(out, size, "%s", f + n + 1);
    return true;
}

static int CmpEntry(const void *a, const void *b) { return CmpNoCase(((const PackEntry *)a)->name, ((const PackEntry *)b)->name); }

static int Find(const char *file)
{
    if (!entryCount || !file) return -1;
    char name[1024];
    if (!PackName(file, name, sizeof(name))) return -1;
    PackEntry key = { .name = name };
    PackEntry *e = (PackEntry *)bsearch(&key, entries, entryCount, sizeof(PackEntry), CmpEntry);
    return e ? (int)(e - entries) : -1;
}

// ----------------------------------------------------------------------------
// Reading
// ----------------------------------------------------------------------------
static unsigned int GetU32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24); }

// The file's bytes (allocated with MemAlloc, so UnloadFileData frees them), plus `extra` zero bytes
static unsigned char *ReadEntry(int i, int *dataSize, int extra)
{
    const PackEntry *e = &entries[i];
    *dataSize = 0;
    unsigned char *raw = (unsigned char *)MemAlloc(e->stored + (unsigned int)extra + 1);
    if (!raw) return NULL;
    if (fseek(packFile, packBase + (long)e->offset, SEEK_SET) != 0 || fread(raw, 1, e->stored, packFile) != e->stored)
    {
        TraceLog(LOG_WARNING, "PACK: cannot read %s", e->name);
        MemFree(raw);
        return NULL;
    }
    if (!(e->flags & PACK_COMPRESSED)) { *dataSize = (int)e->size; return raw; }
    int n = 0;
    unsigned char *data = DecompressData(raw, (int)e->stored, &n);
    MemFree(raw);
    if (!data || n != (int)e->size)
    {
        TraceLog(LOG_WARNING, "PACK: %s is damaged", e->name);
        if (data) MemFree(data);
        return NULL;
    }
    unsigned char *grown = (unsigned char *)MemRealloc(data, e->size + (unsigned int)extra + 1);
    if (!grown) { MemFree(data); return NULL; }
    memset(grown + e->size, 0, (size_t)extra + 1);
    *dataSize = n;
    return grown;
}

static unsigned char *PackLoadData(const char *fileName, int *dataSize);
static char *PackLoadText(const char *fileName);

static unsigned char *PackLoadData(const char *fileName, int *dataSize)
{
    int i = Find(fileName);
    if (i >= 0) return ReadEntry(i, dataSize, 0);
    SetLoadFileDataCallback(NULL);              // not packed: raylib reads it from disk
    unsigned char *d = LoadFileData(fileName, dataSize);
    SetLoadFileDataCallback(PackLoadData);
    return d;
}

static char *PackLoadText(const char *fileName)
{
    int i = Find(fileName);
    if (i < 0)
    {
        SetLoadFileTextCallback(NULL);
        char *t = LoadFileText(fileName);
        SetLoadFileTextCallback(PackLoadText);
        return t;
    }
    int n = 0;
    char *t = (char *)ReadEntry(i, &n, 0);
    if (!t) return NULL;
    int w = 0;                                  // like reading in text mode: "\r\n" becomes "\n"
    for (int r = 0; r < n; r++) if (!(t[r] == '\r' && r + 1 < n && t[r + 1] == '\n')) t[w++] = t[r];
    t[w] = 0;
    return t;
}

void Pack_Unmount(void)
{
    if (!packFile) return;
    for (int i = 0; i < entryCount; i++) free(entries[i].name);
    free(entries);
    entries = NULL;
    entryCount = 0;
    fclose(packFile);
    packFile = NULL;
    SetLoadFileDataCallback(NULL);
    SetLoadFileTextCallback(NULL);
}

bool Pack_Mount(const char *file)
{
    Pack_Unmount();
    FILE *f = file ? fopen(file, "rb") : NULL;
    if (!f) return false;
    unsigned char foot[PACK_FOOTER];
    long end = (fseek(f, 0, SEEK_END) == 0) ? ftell(f) : -1;
    if (end < PACK_FOOTER || fseek(f, end - PACK_FOOTER, SEEK_SET) != 0 || fread(foot, 1, PACK_FOOTER, f) != PACK_FOOTER ||
        memcmp(foot, PACK_MAGIC, 8) != 0) { fclose(f); return false; }
    unsigned int tocOff = GetU32(foot + 8), packSize = GetU32(foot + 12);
    if (packSize < PACK_FOOTER + 4 || (long)packSize > end || tocOff > packSize - PACK_FOOTER - 4) { fclose(f); return false; }
    long base = end - (long)packSize;
    unsigned int tocSize = packSize - PACK_FOOTER - tocOff;
    unsigned char *toc = (unsigned char *)malloc(tocSize);
    bool ok = toc && fseek(f, base + (long)tocOff, SEEK_SET) == 0 && fread(toc, 1, tocSize, f) == tocSize;
    unsigned int count = ok ? GetU32(toc) : 0;
    if (count > PACK_MAX_FILES) ok = false;
    PackEntry *es = ok ? (PackEntry *)calloc(count ? count : 1, sizeof(PackEntry)) : NULL;
    unsigned int at = 4, n = 0;
    for (; ok && es && n < count; n++)
    {
        if (at + 2 > tocSize) { ok = false; break; }
        unsigned int len = toc[at] | (toc[at + 1] << 8);
        at += 2;
        if (len == 0 || at + len + 16 > tocSize) { ok = false; break; }
        PackEntry *e = &es[n];
        e->name = (char *)malloc(len + 1);
        if (!e->name) { ok = false; break; }
        memcpy(e->name, toc + at, len);
        e->name[len] = 0;
        at += len;
        e->offset = GetU32(toc + at); e->stored = GetU32(toc + at + 4); e->size = GetU32(toc + at + 8); e->flags = GetU32(toc + at + 12);
        at += 16;
        if (e->offset > tocOff || e->stored > tocOff - e->offset) { n++; ok = false; break; }
    }
    free(toc);
    if (!ok || !es)
    {
        if (es) for (unsigned int i = 0; i < n; i++) free(es[i].name);
        free(es);
        fclose(f);
        TraceLog(LOG_WARNING, "PACK: %s has a damaged file table", file);
        return false;
    }
    qsort(es, count, sizeof(PackEntry), CmpEntry);
    packFile = f;
    packBase = base;
    entries = es;
    entryCount = (int)count;
    SetLoadFileDataCallback(PackLoadData);
    SetLoadFileTextCallback(PackLoadText);
    TraceLog(LOG_INFO, "PACK: mounted %s (%d files)", file, entryCount);
    return true;
}

bool Pack_MountGame(void)
{
    char exe[1024] = "";
#ifdef _WIN32
    unsigned long n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) exe[0] = 0;
#endif
    if (exe[0] && Pack_Mount(exe)) return true;
    return Pack_Mount(TextFormat("%s%s", GetApplicationDirectory(), PACK_FILE));
}

bool Pack_Mounted(void) { return packFile != NULL; }
int Pack_FileCount(void) { return entryCount; }
const char *Pack_FileName(int i) { return (i >= 0 && i < entryCount) ? entries[i].name : NULL; }
bool Pack_Has(const char *file) { return Find(file) >= 0; }
bool Data_FileExists(const char *file) { return Pack_Has(file) || FileExists(file); }

// ----------------------------------------------------------------------------
// Writing
// ----------------------------------------------------------------------------
static bool PutU32(FILE *f, unsigned int v)
{
    unsigned char b[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    return fwrite(b, 1, 4, f) == 4;
}

// The whole file, malloc'ed (raylib's LoadFileData would go through a mounted pack)
static unsigned char *ReadDisk(const char *path, long *size)
{
    *size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long n = (fseek(f, 0, SEEK_END) == 0) ? ftell(f) : -1;
    unsigned char *d = (n >= 0 && fseek(f, 0, SEEK_SET) == 0) ? (unsigned char *)malloc(n ? (size_t)n : 1) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (d) *size = n;
    return d;
}

bool Pack_Write(const char *outFile, bool append, const char *dataDir, const char *const *files, int count, PackStats *stats, char *err, int errSize)
{
    PackStats st = { 0 };
    if (stats) *stats = st;
    if (count < 0 || count > PACK_MAX_FILES) { snprintf(err, errSize, "Too many files (%d, at most %d).", count, PACK_MAX_FILES); return false; }
    FILE *f = fopen(outFile, append ? "ab" : "wb");
    if (!f) { snprintf(err, errSize, "Cannot write %s.", outFile); return false; }
    long base = (fseek(f, 0, SEEK_END) == 0) ? ftell(f) : -1;
    PackEntry *es = (PackEntry *)calloc(count ? count : 1, sizeof(PackEntry));
    bool ok = base >= 0 && es;
    if (!ok) snprintf(err, errSize, "Out of memory.");
    unsigned long long at = 0;
    for (int i = 0; ok && i < count; i++)
    {
        long size = 0;
        unsigned char *d = ReadDisk(TextFormat("%s/%s", dataDir, files[i]), &size);
        if (!d) { snprintf(err, errSize, "Cannot read %s.", files[i]); ok = false; break; }
        const unsigned char *out = d;
        int stored = (int)size;
        unsigned char *comp = NULL;
        unsigned int flags = 0;
        if (size >= 64 && size <= PACK_COMPRESS_MAX)
        {
            int cn = 0;
            comp = CompressData(d, (int)size, &cn);
            if (comp && cn > 0 && cn < size - size/20) { out = comp; stored = cn; flags = PACK_COMPRESSED; }   // keep it if 5% smaller
        }
        if (at + (unsigned long long)stored > 0x7FFFFFFFull - (unsigned long long)base) { snprintf(err, errSize, "The data is over 2 GB: too big for one pack."); ok = false; }
        else if (fwrite(out, 1, (size_t)stored, f) != (size_t)stored) { snprintf(err, errSize, "Cannot write %s (disk full?).", outFile); ok = false; }
        else
        {
            es[i] = (PackEntry){ .name = (char *)files[i], .offset = (unsigned int)at, .stored = (unsigned int)stored, .size = (unsigned int)size, .flags = flags };
            at += (unsigned long long)stored;
            st.files++;
            st.bytes += (unsigned long long)size;
        }
        if (comp) MemFree(comp);
        free(d);
    }
    if (ok)
    {
        unsigned int tocOff = (unsigned int)at;
        ok = PutU32(f, (unsigned int)count);
        unsigned long long tocSize = 4;
        for (int i = 0; ok && i < count; i++)
        {
            size_t len = strlen(es[i].name);
            unsigned char l[2] = { (unsigned char)len, (unsigned char)(len >> 8) };
            ok = len > 0 && len < 65536 && fwrite(l, 1, 2, f) == 2 && fwrite(es[i].name, 1, len, f) == len &&
                 PutU32(f, es[i].offset) && PutU32(f, es[i].stored) && PutU32(f, es[i].size) && PutU32(f, es[i].flags);
            tocSize += 18 + len;
        }
        unsigned long long total = at + tocSize + PACK_FOOTER;
        ok = ok && total < 0x7FFFFFFFull && fwrite(PACK_MAGIC, 1, 8, f) == 8 && PutU32(f, tocOff) && PutU32(f, (unsigned int)total);
        if (!ok) snprintf(err, errSize, "Cannot write %s (disk full?).", outFile);
        st.packed = total;
    }
    free(es);
    if (fclose(f) != 0 && ok) { snprintf(err, errSize, "Cannot write %s.", outFile); ok = false; }
    if (ok && stats) *stats = st;
    return ok;
}

// ----------------------------------------------------------------------------
// Exporting a game
// ----------------------------------------------------------------------------
// Files of the data folder that a game never reads: the editor's and the player's own output
static bool ExportSkips(const char *rel, const char *outRel)
{
    if (outRel[0])
    {
        size_t n = strlen(outRel);
        if (strncmp(rel, outRel, n) == 0 && (rel[n] == '/' || rel[n] == 0)) return true;   // the export folder itself
    }
    static const char *const dirs[] = { "screenshots/", "saves/", "export/" };
    for (int i = 0; i < 3; i++) if (strncmp(rel, dirs[i], strlen(dirs[i])) == 0) return true;
    for (const char *s = rel; *s; s++) if (*s == '.' && (s == rel || s[-1] == '/')) return true;   // .git/, .vscode, ...
    static const char *const exts[] = { ".old", ".bak", ".tmp", ".sav", ".pak" };
    for (int i = 0; i < 5; i++) if (IsFileExtension(rel, exts[i])) return true;
    return strcmp(rel, "editor_play.scene") == 0;
}

static int CmpStr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

int Pack_ListDataFiles(const char *outDir, char ***out)
{
    *out = NULL;
    if (!DirectoryExists(Data_Dir())) return 0;
    char outRel[1024] = "";
    if (outDir && outDir[0] && !Data_RelativePath(outDir, outRel, sizeof(outRel))) outRel[0] = 0;
    for (char *s = outRel; *s; s++) if (*s == '\\') *s = '/';
    size_t l = strlen(outRel);
    if (l && outRel[l - 1] == '/') outRel[l - 1] = 0;
    FilePathList list = LoadDirectoryFilesEx(Data_Dir(), NULL, true);
    char **names = (char **)calloc(list.count ? list.count : 1, sizeof(char *));
    int n = 0;
    for (unsigned int i = 0; names && i < list.count; i++)
    {
        char rel[1024];
        if (!Data_RelativePath(list.paths[i], rel, sizeof(rel))) continue;
        for (char *s = rel; *s; s++) if (*s == '\\') *s = '/';
        if (!rel[0] || ExportSkips(rel, outRel)) continue;
        names[n] = (char *)malloc(strlen(rel) + 1);
        if (names[n]) strcpy(names[n++], rel);
    }
    UnloadDirectoryFiles(list);
    if (names) qsort(names, n, sizeof(char *), CmpStr);
    *out = names;
    return n;
}

void Pack_FreeList(char **list, int count)
{
    for (int i = 0; list && i < count; i++) free(list[i]);
    free(list);
}

// Marks a Windows executable as a GUI program: it opens no console window
static bool SetGuiSubsystem(unsigned char *exe, long size)
{
    if (size < 0x40 || exe[0] != 'M' || exe[1] != 'Z') return false;
    unsigned int pe = GetU32(exe + 0x3C);
    if ((long)pe + 24 + 70 > size || memcmp(exe + pe, "PE\0\0", 4) != 0) return false;
    unsigned char *sub = exe + pe + 24 + 68;        // the optional header's Subsystem (same place in PE32 and PE32+)
    if (sub[0] == 3 && sub[1] == 0) sub[0] = 2;     // 3: console, 2: windows GUI
    return true;
}

bool Pack_ExportGame(const PackExport *x, PackStats *stats, char *err, int errSize)
{
    if (stats) *stats = (PackStats){ 0 };
    if (!x->playerExe || !FileExists(x->playerExe)) { snprintf(err, errSize, "The player %s was not found: build it with 'make'.", x->playerExe ? x->playerExe : "(none)"); return false; }
    if (!x->outDir || !x->outDir[0]) { snprintf(err, errSize, "Choose an output folder."); return false; }
    if (!x->exeName || !x->exeName[0] || strpbrk(x->exeName, "/\\:*?\"<>|")) { snprintf(err, errSize, "The executable's name cannot contain / \\ : * ? \" < > |"); return false; }
    char outAbs[1024], dataAbs[1024];
    NormPath(x->outDir, outAbs, sizeof(outAbs));
    NormPath(Data_Dir(), dataAbs, sizeof(dataAbs));
    if (CmpNoCase(outAbs, dataAbs) == 0) { snprintf(err, errSize, "The output folder cannot be the project folder itself."); return false; }
    if (!DirectoryExists(x->outDir) && MakeDirectory(x->outDir) != 0) { snprintf(err, errSize, "Cannot make the folder %s.", x->outDir); return false; }

    char exeOut[1200];
    snprintf(exeOut, sizeof(exeOut), "%s/%s%s", x->outDir, x->exeName, IsFileExtension(x->exeName, ".exe") ? "" : ".exe");
    char exeOutAbs[1200], playerAbs[1024];
    NormPath(exeOut, exeOutAbs, sizeof(exeOutAbs));
    NormPath(x->playerExe, playerAbs, sizeof(playerAbs));
    if (CmpNoCase(exeOutAbs, playerAbs) == 0) { snprintf(err, errSize, "The export would overwrite the player itself: choose another folder."); return false; }

    long size = 0;
    unsigned char *exe = ReadDisk(x->playerExe, &size);
    if (!exe) { snprintf(err, errSize, "Cannot read %s.", x->playerExe); return false; }
    if (x->hideConsole && !SetGuiSubsystem(exe, size)) TraceLog(LOG_WARNING, "PACK: %s is not a Windows executable: the console setting is unchanged", x->playerExe);
    FILE *f = fopen(exeOut, "wb");
    bool ok = f && fwrite(exe, 1, (size_t)size, f) == (size_t)size;
    if (f && fclose(f) != 0) ok = false;
    free(exe);
    if (!ok) { snprintf(err, errSize, "Cannot write %s (is the game still running?).", exeOut); return false; }

    char **files = NULL;
    int count = Pack_ListDataFiles(x->outDir, &files);
    if (count == 0) { Pack_FreeList(files, count); snprintf(err, errSize, "The project folder %s has no files to pack.", Data_Dir()); return false; }
    char pakOut[1200];
    snprintf(pakOut, sizeof(pakOut), "%s/%s", x->outDir, PACK_FILE);
    ok = Pack_Write(x->embed ? exeOut : pakOut, x->embed, Data_Dir(), (const char *const *)files, count, stats, err, errSize);
    Pack_FreeList(files, count);
    if (ok && stats) stats->exeBytes = (unsigned long long)size;
    return ok;
}
