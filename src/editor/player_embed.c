// Editor: the player built into the editor, so editor.exe works on its own (Play in a new window and
// Export need a player). The build puts player.exe's bytes in this object (.incbin: the Makefile
// makes player.exe first). A player.exe next to the editor is used instead when there is one.
#include "editor.h"

__asm__(".section .rdata,\"dr\"\n"
        ".balign 16\n"
        ".globl embeddedPlayer\n"
        "embeddedPlayer:\n"
        ".incbin \"player.exe\"\n"
        ".globl embeddedPlayerEnd\n"
        "embeddedPlayerEnd:\n"
        ".text\n");          // back to code (GNU as for Windows has no .pushsection)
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
    if (strcmp(gm->exeName, "player.exe") != 0) return NULL;      // a game's own player: only its build makes it
    const char *dir = Os_SettingsDir();
    if (!dir[0]) return NULL;
    snprintf(path, sizeof(path), "%s/player.exe", dir);
    int size = (int)(embeddedPlayerEnd - embeddedPlayer);
    if (!SameFile(path, embeddedPlayer, size) && !SaveFileData(path, (void *)embeddedPlayer, size))
    {
        Log(LOG_ERR_C, "Could not write the built-in player to %s.", path);
        return NULL;
    }
    return path;
}
