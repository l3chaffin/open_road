// Editor: the player built into the editor, so the editor works on its own (Play in a new window and
// Export need a player). The build puts the player's bytes in this object (.incbin of PLAYER_FILE, the
// Makefile's player$(EXE): it makes the player first). A player next to the editor is used instead
// when there is one.
#include "editor.h"

#ifndef PLAYER_FILE
#define PLAYER_FILE player
#endif
#define STR_(x) #x
#define STR(x) STR_(x)

// The read-only data section and symbol names differ by object format: PE (Windows), Mach-O (macOS), ELF
#if defined(_WIN32)
#define EMBED_SECTION ".section .rdata,\"dr\"\n"
#define EMBED_SYM(name) #name
#define EMBED_END ".text\n"                     // back to code (GNU as for Windows has no .pushsection)
#elif defined(__APPLE__)
#define EMBED_SECTION ".const_data\n"
#define EMBED_SYM(name) "_" #name               // C names get a leading _ in Mach-O
#define EMBED_END ".text\n"
#else
#define EMBED_SECTION ".pushsection .rodata\n"
#define EMBED_SYM(name) #name
#define EMBED_END ".popsection\n"
#endif

__asm__(EMBED_SECTION
        ".p2align 4\n"
        ".globl " EMBED_SYM(embeddedPlayer) "\n"
        EMBED_SYM(embeddedPlayer) ":\n"
        ".incbin \"" STR(PLAYER_FILE) "\"\n"
        ".globl " EMBED_SYM(embeddedPlayerEnd) "\n"
        EMBED_SYM(embeddedPlayerEnd) ":\n"
        EMBED_END);
extern const unsigned char embeddedPlayer[], embeddedPlayerEnd[];

// True if the file at path holds exactly these bytes
static bool SameFile(const char *path, const unsigned char *data, int size)
{
    if (!FileExists(path) || GetFileLength(path) != size) return false;
    int n = 0;
    unsigned char *disk = LoadFileData(path, &n);
    bool same = disk && n == size && memcmp(disk, data, size) == 0;
    UnloadFileData(disk);
    return same;
}

// The player to run or to export with: gm->exeName next to the editor, else (for the engine's
// default player) the built-in one, written to the user's settings folder when it is missing or
// out of date. NULL if there is none.
const char *PlayerExe(void)
{
    static char path[PROJECT_DIR_MAX + 32];
    if (FileExists(gm->exeName))
    {
        snprintf(path, sizeof(path), "%s/%s", GetWorkingDirectory(), gm->exeName);     // the editor's folder (main made it current)
        for (char *s = path; *s; s++) if (*s == '\\') *s = '/';
        return path;
    }
    if (strcmp(gm->exeName, "player" EXE_EXT) != 0) return NULL;  // a game's own player: only its build makes it
    const char *dir = Os_SettingsDir();
    if (!dir[0]) return NULL;
    snprintf(path, sizeof(path), "%s/player" EXE_EXT, dir);
    int size = (int)(embeddedPlayerEnd - embeddedPlayer);
    if (!SameFile(path, embeddedPlayer, size) && !SaveFileData(path, (void *)embeddedPlayer, size))
    {
        Log(LOG_ERR_C, "Could not write the built-in player to %s.", path);
        return NULL;
    }
    Os_MakeExecutable(path);
    return path;
}
