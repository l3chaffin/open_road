// File format versions: the version each text format is written with, and the check every reader
// makes before it parses a file.
//
// Changing a format:
//   1. Raise its number in formatVersion below.
//   2. In its reader, handle the old layout where the file's version is lower ("if (version < N)"):
//      rename keys, convert units, fill in new fields. Files are written back in the new version.
//   3. Add a file of the old version to tests/format_test.c and check it loads as it did.
// Never reuse a key for a different meaning without raising the version.
#include "internal.h"

static const int formatVersion[FORMAT_COUNT] = {
    [FORMAT_SCENE]    = 2,      // 1: properties under the node, no [component] sections
    [FORMAT_MATERIAL] = 1,
    [FORMAT_SEQUENCE] = 1,
    [FORMAT_UI]       = 1,
    [FORMAT_SAVE]     = 1,
};

static const char *formatName[FORMAT_COUNT] = {
    [FORMAT_SCENE] = "scene", [FORMAT_MATERIAL] = "material", [FORMAT_SEQUENCE] = "sequence",
    [FORMAT_UI] = "UI layout", [FORMAT_SAVE] = "save",
};

int Format_Version(FileFormat f) { return (f >= 0 && f < FORMAT_COUNT) ? formatVersion[f] : 0; }

const char *Format_Name(FileFormat f) { return (f >= 0 && f < FORMAT_COUNT) ? formatName[f] : "unknown"; }

bool Format_Readable(FileFormat f, int version, const char *path, char *err, int errSize)
{
    if (err && errSize > 0) err[0] = 0;
    int cur = Format_Version(f);
    if (version >= 0 && version <= cur) return true;
    if (err && errSize > 0)
    {
        if (version < 0) snprintf(err, (size_t)errSize, "%s%s%s has a bad format version (%d)", path ? path : "", path ? ": " : "", Format_Name(f), version);
        else snprintf(err, (size_t)errSize, "%s%sa %s file of format %d, newer than this engine reads (%d): update the engine to open it",
                      path ? path : "", path ? " is " : "this is ", Format_Name(f), version, cur);
    }
    return false;
}
