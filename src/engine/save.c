// Saved games: Lua values written as text files in the project's saves folder, and the "save"
// table scripts use. The text looks like a Lua table constructor but is read by a small parser
// of its own, so a save file never runs code:
//
//   -- open-road save 1
//   {
//     coins = 12,
//     pos = vec3(1.5, 0, -3),
//     inventory = {
//       "key",
//       "lamp",
//     },
//   }
//
// Saved: nil (inside tables it is left out), booleans, numbers (integers stay integers), strings,
// tables (keys: strings, numbers or booleans), vec3 and color values. Other metatables are not
// kept (the table's fields are). Functions, nodes and other userdata cannot be saved.
#include "internal.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include "lua.h"
#include "lauxlib.h"

#define SAVE_HEADER    "-- open-road save"      // then the format version (text without it is read as version 1)
#define SAVE_MAX_DEPTH 64

// ----------------------------------------------------------------------------
// Text buffer
// ----------------------------------------------------------------------------
typedef struct Buf { char *p; size_t n, cap; bool failed; } Buf;

static void Put(Buf *b, const char *s, size_t n)
{
    if (b->failed) return;
    if (b->n + n + 1 > b->cap)
    {
        size_t cap = b->cap ? b->cap : 256;
        while (b->n + n + 1 > cap) cap *= 2;
        char *p = (char *)realloc(b->p, cap);
        if (!p) { b->failed = true; return; }
        b->p = p; b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void PutS(Buf *b, const char *s) { Put(b, s, strlen(s)); }
static void Indent(Buf *b, int depth) { for (int i = 0; i < depth; i++) Put(b, "  ", 2); }

// ----------------------------------------------------------------------------
// Encoding
// ----------------------------------------------------------------------------
static void PutNumber(Buf *b, lua_State *S, int idx)
{
    char s[64];
    if (lua_isinteger(S, idx)) { snprintf(s, sizeof(s), "%lld", (long long)lua_tointeger(S, idx)); PutS(b, s); return; }
    double d = lua_tonumber(S, idx);
    if (isnan(d)) { PutS(b, "nan"); return; }
    if (isinf(d)) { PutS(b, d > 0 ? "inf" : "-inf"); return; }
    snprintf(s, sizeof(s), "%.17g", d);
    if (!strpbrk(s, ".eE")) strcat(s, ".0");     // read back as a float, not an integer
    PutS(b, s);
}

static void PutString(Buf *b, const char *s, size_t n)
{
    Put(b, "\"", 1);
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)s[i];
        char e[8];
        if (c == '"') Put(b, "\\\"", 2);
        else if (c == '\\') Put(b, "\\\\", 2);
        else if (c == '\n') Put(b, "\\n", 2);
        else if (c == '\r') Put(b, "\\r", 2);
        else if (c == '\t') Put(b, "\\t", 2);
        else if (c < 32 || c == 127) { snprintf(e, sizeof(e), "\\%03d", c); PutS(b, e); }
        else Put(b, (const char *)&c, 1);
    }
    Put(b, "\"", 1);
}

static bool IsName(const char *s, size_t n)
{
    static const char *const keywords[] = { "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "global",
        "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while", "vec3", "color",
        "nan", "inf", NULL };
    if (n == 0 || n != strlen(s)) return false;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (size_t i = 1; i < n; i++) if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
    for (int k = 0; keywords[k]; k++) if (strcmp(s, keywords[k]) == 0) return false;
    return true;
}

// The table at idx has the metatable registered under name
static bool HasMeta(lua_State *S, int idx, const char *name)
{
    if (!lua_getmetatable(S, idx)) return false;
    luaL_getmetatable(S, name);
    bool same = lua_rawequal(S, -1, -2);
    lua_pop(S, 2);
    return same;
}

static double RawNumber(lua_State *S, int idx, const char *field)
{
    lua_getfield(S, idx, field);
    double d = lua_tonumber(S, -1);
    lua_pop(S, 1);
    return d;
}

// A key other than the array part 1..n, copied so the keys can be sorted
typedef struct Key { int type; bool isInt; lua_Integer i; double d; const char *s; size_t len; } Key;

static int KeyRank(const Key *k) { return k->type == LUA_TBOOLEAN ? 0 : k->type == LUA_TNUMBER ? 1 : 2; }
static int CompareKeys(const void *pa, const void *pb)
{
    const Key *a = (const Key *)pa, *b = (const Key *)pb;
    if (KeyRank(a) != KeyRank(b)) return KeyRank(a) - KeyRank(b);
    if (a->type == LUA_TBOOLEAN) return (int)a->i - (int)b->i;
    if (a->type == LUA_TNUMBER) return a->d < b->d ? -1 : a->d > b->d ? 1 : 0;
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->s, b->s, n);
    return c ? c : (a->len < b->len ? -1 : a->len > b->len ? 1 : 0);
}

static void PushKey(lua_State *S, const Key *k)
{
    if (k->type == LUA_TBOOLEAN) lua_pushboolean(S, (int)k->i);
    else if (k->type == LUA_TNUMBER) { if (k->isInt) lua_pushinteger(S, k->i); else lua_pushnumber(S, k->d); }
    else lua_pushlstring(S, k->s, k->len);
}

static bool Encode(Buf *b, lua_State *S, int idx, int depth, char *err, int errSize);

static bool EncodeTable(Buf *b, lua_State *S, int idx, int depth, char *err, int errSize)
{
    if (HasMeta(S, idx, SCRIPT_VEC3_MT))
    {
        char s[200];
        snprintf(s, sizeof(s), "vec3(%.9g, %.9g, %.9g)", RawNumber(S, idx, "x"), RawNumber(S, idx, "y"), RawNumber(S, idx, "z"));
        PutS(b, s);
        return true;
    }
    if (HasMeta(S, idx, SCRIPT_COLOR_MT))
    {
        char s[200];
        snprintf(s, sizeof(s), "color(%.9g, %.9g, %.9g, %.9g)", RawNumber(S, idx, "r"), RawNumber(S, idx, "g"), RawNumber(S, idx, "b"), RawNumber(S, idx, "a"));
        PutS(b, s);
        return true;
    }
    if (depth >= SAVE_MAX_DEPTH) { snprintf(err, errSize, "tables nested more than %d deep (does a table contain itself?)", SAVE_MAX_DEPTH); return false; }
    if (!lua_checkstack(S, 8)) { snprintf(err, errSize, "out of Lua stack"); return false; }

    // The array part 1..n, then the other keys sorted, so the same table always gives the same text
    lua_Integer n = 0;
    while (lua_rawgeti(S, idx, n + 1) != LUA_TNIL) { lua_pop(S, 1); n++; }
    lua_pop(S, 1);
    int keyCount = 0, keyCap = 0;
    Key *keys = NULL;
    bool ok = true;
    lua_pushnil(S);
    while (lua_next(S, idx))
    {
        lua_pop(S, 1);              // the value; the key stays for lua_next (and keeps a string key alive)
        int t = lua_type(S, -1);
        if (t == LUA_TNUMBER && lua_isinteger(S, -1) && lua_tointeger(S, -1) >= 1 && lua_tointeger(S, -1) <= n) continue;
        if (t != LUA_TBOOLEAN && t != LUA_TNUMBER && t != LUA_TSTRING)
        {
            snprintf(err, errSize, "a table key is a %s (keys must be strings, numbers or booleans)", lua_typename(S, t));
            lua_pop(S, 1);
            ok = false;
            break;
        }
        if (keyCount == keyCap)
        {
            keyCap = keyCap ? keyCap*2 : 16;
            Key *k = (Key *)realloc(keys, sizeof(Key)*keyCap);
            if (!k) { snprintf(err, errSize, "out of memory"); lua_pop(S, 1); ok = false; break; }
            keys = k;
        }
        Key *k = &keys[keyCount++];
        memset(k, 0, sizeof(*k));
        k->type = t;
        if (t == LUA_TBOOLEAN) k->i = lua_toboolean(S, -1);
        else if (t == LUA_TNUMBER) { k->isInt = lua_isinteger(S, -1); k->i = lua_tointeger(S, -1); k->d = lua_tonumber(S, -1); }
        else k->s = lua_tolstring(S, -1, &k->len);      // the table holds the string while we use it
    }
    if (!ok) { free(keys); return false; }
    if (n == 0 && keyCount == 0) { PutS(b, "{}"); free(keys); return true; }
    qsort(keys, keyCount, sizeof(Key), CompareKeys);

    PutS(b, "{\n");
    for (lua_Integer i = 1; i <= n && ok; i++)
    {
        Indent(b, depth + 1);
        lua_rawgeti(S, idx, i);
        ok = Encode(b, S, lua_gettop(S), depth + 1, err, errSize);
        lua_pop(S, 1);
        PutS(b, ",\n");
    }
    for (int i = 0; i < keyCount && ok; i++)
    {
        Key *k = &keys[i];
        Indent(b, depth + 1);
        if (k->type == LUA_TSTRING && IsName(k->s, k->len)) Put(b, k->s, k->len);
        else
        {
            Put(b, "[", 1);
            PushKey(S, k);
            if (k->type == LUA_TSTRING) PutString(b, k->s, k->len);
            else if (k->type == LUA_TBOOLEAN) PutS(b, k->i ? "true" : "false");
            else PutNumber(b, S, -1);
            lua_pop(S, 1);
            Put(b, "]", 1);
        }
        PutS(b, " = ");
        PushKey(S, k);
        lua_rawget(S, idx);
        ok = Encode(b, S, lua_gettop(S), depth + 1, err, errSize);
        lua_pop(S, 1);
        PutS(b, ",\n");
    }
    free(keys);
    Indent(b, depth);
    PutS(b, "}");
    return ok;
}

static bool Encode(Buf *b, lua_State *S, int idx, int depth, char *err, int errSize)
{
    switch (lua_type(S, idx))
    {
    case LUA_TNIL: PutS(b, "nil"); return true;
    case LUA_TBOOLEAN: PutS(b, lua_toboolean(S, idx) ? "true" : "false"); return true;
    case LUA_TNUMBER: PutNumber(b, S, idx); return true;
    case LUA_TSTRING: { size_t n; const char *s = lua_tolstring(S, idx, &n); PutString(b, s, n); return true; }
    case LUA_TTABLE: return EncodeTable(b, S, idx, depth, err, errSize);
    case LUA_TUSERDATA:
        if (luaL_testudata(S, idx, SCRIPT_NODE_MT)) { snprintf(err, errSize, "a node cannot be saved (save its name instead)"); return false; }
        // fall through
    default:
        snprintf(err, errSize, "a %s cannot be saved", luaL_typename(S, idx));
        return false;
    }
}

char *Save_Encode(lua_State *S, int idx, char *err, int errSize)
{
    idx = lua_absindex(S, idx);
    Buf b = { 0 };
    char header[48];
    snprintf(header, sizeof(header), "%s %d\n", SAVE_HEADER, Format_Version(FORMAT_SAVE));
    PutS(&b, header);
    err[0] = 0;
    bool ok = Encode(&b, S, idx, 0, err, errSize);
    PutS(&b, "\n");
    if (b.failed && ok) { snprintf(err, errSize, "out of memory"); ok = false; }
    if (!ok) { free(b.p); return NULL; }
    return b.p;
}

// ----------------------------------------------------------------------------
// Decoding: a parser for exactly what Save_Encode writes (and hand edits of it)
// ----------------------------------------------------------------------------
typedef struct Parser { const char *s, *p; lua_State *S; char *err; int errSize; bool failed; } Parser;

static int LineOf(const Parser *ps) { int line = 1; for (const char *c = ps->s; c < ps->p; c++) if (*c == '\n') line++; return line; }

static bool Fail(Parser *ps, const char *what)
{
    if (!ps->failed) snprintf(ps->err, ps->errSize, "line %d: %s", LineOf(ps), what);
    ps->failed = true;
    return false;
}

static void SkipSpace(Parser *ps)
{
    for (;;)
    {
        while (*ps->p && isspace((unsigned char)*ps->p)) ps->p++;
        if (ps->p[0] == '-' && ps->p[1] == '-') { while (*ps->p && *ps->p != '\n') ps->p++; continue; }
        return;
    }
}

static bool Accept(Parser *ps, char c) { SkipSpace(ps); if (*ps->p != c) return false; ps->p++; return true; }

static bool Word(Parser *ps, const char *w)
{
    SkipSpace(ps);
    size_t n = strlen(w);
    if (strncmp(ps->p, w, n) != 0 || isalnum((unsigned char)ps->p[n]) || ps->p[n] == '_') return false;
    ps->p += n;
    return true;
}

static bool ParseString(Parser *ps)
{
    ps->p++;                        // the opening quote
    Buf b = { 0 };
    Put(&b, "", 0);
    while (*ps->p && *ps->p != '"')
    {
        char c = *ps->p++;
        if (c == '\n') { free(b.p); return Fail(ps, "a string runs past the end of its line"); }
        if (c != '\\') { Put(&b, &c, 1); continue; }
        char e = *ps->p++;
        if (e == 'n') Put(&b, "\n", 1);
        else if (e == 'r') Put(&b, "\r", 1);
        else if (e == 't') Put(&b, "\t", 1);
        else if (e == '"' || e == '\\' || e == '\'') Put(&b, &e, 1);
        else if (isdigit((unsigned char)e))
        {
            int v = e - '0';
            for (int k = 0; k < 2 && isdigit((unsigned char)*ps->p); k++) v = v*10 + (*ps->p++ - '0');
            if (v > 255) { free(b.p); return Fail(ps, "a \\ddd escape above 255"); }
            char ch = (char)v;
            Put(&b, &ch, 1);
        }
        else { free(b.p); return Fail(ps, "an unknown escape in a string"); }
    }
    if (*ps->p != '"') { free(b.p); return Fail(ps, "a string has no closing quote"); }
    ps->p++;
    if (b.failed) { free(b.p); return Fail(ps, "out of memory"); }
    lua_pushlstring(ps->S, b.p, b.n);
    free(b.p);
    return true;
}

static bool ParseNumber(Parser *ps)
{
    const char *start = ps->p;
    bool neg = *ps->p == '-';
    if (neg) ps->p++;
    if (Word(ps, "inf")) { lua_pushnumber(ps->S, neg ? -HUGE_VAL : HUGE_VAL); return true; }
    if (!neg && Word(ps, "nan")) { lua_pushnumber(ps->S, (lua_Number)NAN); return true; }
    ps->p = start;
    char *end;
    errno = 0;
    double d = strtod(start, &end);
    if (end == start) return Fail(ps, "a value expected");
    bool isFloat = false;
    for (const char *c = start; c < end; c++) if (*c == '.' || *c == 'e' || *c == 'E' || *c == 'x' || *c == 'X' || *c == 'n' || *c == 'i') isFloat = true;
    if (!isFloat)
    {
        errno = 0;
        long long v = strtoll(start, NULL, 10);
        if (errno == 0) { ps->p = end; lua_pushinteger(ps->S, (lua_Integer)v); return true; }
    }
    ps->p = end;
    lua_pushnumber(ps->S, d);
    return true;
}

// vec3(x, y, z) or color(r, g, b, a): the numbers, then a table with the registered metatable
static bool ParseCall(Parser *ps, const char *const *fields, int count, const char *meta)
{
    if (!Accept(ps, '(')) return Fail(ps, "'(' expected");
    lua_createtable(ps->S, 0, count);
    for (int i = 0; i < count; i++)
    {
        if (i && !Accept(ps, ',')) return Fail(ps, "',' expected");
        SkipSpace(ps);
        if (!ParseNumber(ps)) return false;
        if (!lua_isnumber(ps->S, -1)) return Fail(ps, "a number expected");
        lua_setfield(ps->S, -2, fields[i]);
    }
    if (!Accept(ps, ')')) return Fail(ps, "')' expected");
    luaL_setmetatable(ps->S, meta);
    return true;
}

static bool ParseValue(Parser *ps, int depth);

static bool ParseTable(Parser *ps, int depth)
{
    if (depth >= SAVE_MAX_DEPTH) return Fail(ps, "tables nested too deep");
    if (!lua_checkstack(ps->S, 8)) return Fail(ps, "out of Lua stack");
    ps->p++;                        // '{'
    lua_newtable(ps->S);
    lua_Integer next = 1;
    for (;;)
    {
        if (Accept(ps, '}')) return true;
        SkipSpace(ps);
        const char *p = ps->p;
        if (*p == '[')
        {
            ps->p++;
            if (!ParseValue(ps, depth + 1)) return false;
            if (lua_isnil(ps->S, -1) || (lua_type(ps->S, -1) == LUA_TNUMBER && isnan(lua_tonumber(ps->S, -1))))
                return Fail(ps, "a table key is nil or nan");
            if (!Accept(ps, ']')) return Fail(ps, "']' expected");
            if (!Accept(ps, '=')) return Fail(ps, "'=' expected");
            if (!ParseValue(ps, depth + 1)) return false;
            lua_rawset(ps->S, -3);
        }
        else
        {
            // name = value, or a value for the next array slot
            const char *q = p;
            if (isalpha((unsigned char)*q) || *q == '_') { while (isalnum((unsigned char)*q) || *q == '_') q++; }
            const char *after = q;
            while (*after == ' ' || *after == '\t') after++;
            if (q > p && *after == '=' && after[1] != '=')
            {
                lua_pushlstring(ps->S, p, (size_t)(q - p));
                ps->p = after + 1;
                if (!ParseValue(ps, depth + 1)) return false;
                lua_rawset(ps->S, -3);
            }
            else
            {
                if (!ParseValue(ps, depth + 1)) return false;
                lua_rawseti(ps->S, -2, next++);
            }
        }
        if (Accept(ps, '}')) return true;
        if (!Accept(ps, ',') && !Accept(ps, ';')) return Fail(ps, "',' or '}' expected");
    }
}

static bool ParseValue(Parser *ps, int depth)
{
    static const char *const vecFields[3] = { "x", "y", "z" }, *const colorFields[4] = { "r", "g", "b", "a" };
    SkipSpace(ps);
    char c = *ps->p;
    if (c == '{') return ParseTable(ps, depth);
    if (c == '"') return ParseString(ps);
    if (c == '-' || c == '.' || isdigit((unsigned char)c)) return ParseNumber(ps);
    if (Word(ps, "nil")) { lua_pushnil(ps->S); return true; }
    if (Word(ps, "true")) { lua_pushboolean(ps->S, 1); return true; }
    if (Word(ps, "false")) { lua_pushboolean(ps->S, 0); return true; }
    if (Word(ps, "inf") || Word(ps, "nan")) { ps->p -= 3; return ParseNumber(ps); }
    if (Word(ps, "vec3")) return ParseCall(ps, vecFields, 3, SCRIPT_VEC3_MT);
    if (Word(ps, "color")) return ParseCall(ps, colorFields, 4, SCRIPT_COLOR_MT);
    return Fail(ps, c ? "a value expected" : "the text ends too early");
}

bool Save_Decode(lua_State *S, const char *text, char *err, int errSize)
{
    int top = lua_gettop(S);
    Parser ps = { text, text, S, err, errSize, false };
    err[0] = 0;
    const char *h = text;
    while (isspace((unsigned char)*h)) h++;
    size_t hn = strlen(SAVE_HEADER);
    if (strncmp(h, SAVE_HEADER, hn) == 0 && (h[hn] == ' ' || h[hn] == '\t') &&
        !Format_Readable(FORMAT_SAVE, atoi(h + hn + 1), NULL, err, errSize)) return false;
    bool ok = ParseValue(&ps, 0);
    if (ok) { SkipSpace(&ps); if (*ps.p) ok = Fail(&ps, "text after the value"); }
    if (!ok) { lua_settop(S, top); return false; }
    lua_settop(S, top + 1);
    return true;
}

// ----------------------------------------------------------------------------
// Files
// ----------------------------------------------------------------------------
bool Save_ValidName(const char *name)
{
    int n = (int)strlen(name);
    if (n == 0 || n > SAVE_NAME_MAX) return false;
    for (int i = 0; i < n; i++) if (!(isalnum((unsigned char)name[i]) || name[i] == '_' || name[i] == '-')) return false;
    return true;
}

const char *Save_Dir(void) { return Data_Path("saves"); }

static void SavePath(const char *name, const char *ext, char *out, int size) { snprintf(out, size, "%s/%s%s", Save_Dir(), name, ext); }

bool Save_WriteText(const char *name, const char *text)
{
    if (!Save_ValidName(name)) return false;
    MakeDirectory(Save_Dir());
    char path[DATA_PATH_MAX + 80], tmp[DATA_PATH_MAX + 80];
    SavePath(name, ".sav", path, sizeof(path));
    SavePath(name, ".sav.tmp", tmp, sizeof(tmp));
    // Write a new file, then swap it in, so a crash never leaves half a save
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    ok = (fclose(f) == 0) && ok;
    if (!ok) { remove(tmp); return false; }
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return false; }
    return true;
}

char *Save_ReadText(const char *name)
{
    if (!Save_ValidName(name)) return NULL;
    char path[DATA_PATH_MAX + 80];
    SavePath(name, ".sav", path, sizeof(path));
    if (!FileExists(path)) return NULL;
    char *raylibText = LoadFileText(path);
    if (!raylibText) return NULL;
    char *text = (char *)malloc(strlen(raylibText) + 1);
    if (text) strcpy(text, raylibText);
    UnloadFileText(raylibText);
    return text;
}

bool Save_Exists(const char *name)
{
    if (!Save_ValidName(name)) return false;
    char path[DATA_PATH_MAX + 80];
    SavePath(name, ".sav", path, sizeof(path));
    return FileExists(path);
}

bool Save_Delete(const char *name)
{
    if (!Save_ValidName(name)) return false;
    char path[DATA_PATH_MAX + 80];
    SavePath(name, ".sav", path, sizeof(path));
    return remove(path) == 0;
}

static int CompareNames(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

int Save_List(char out[][SAVE_NAME_MAX + 1], int max)
{
    if (!DirectoryExists(Save_Dir())) return 0;
    FilePathList list = LoadDirectoryFilesEx(Save_Dir(), ".sav", false);
    const char **names = (const char **)malloc(sizeof(char *)*(list.count ? list.count : 1));
    int count = 0;
    for (unsigned i = 0; names && i < list.count; i++)
    {
        const char *file = GetFileName(list.paths[i]);
        size_t n = strlen(file);
        if (n <= 4 || strcmp(file + n - 4, ".sav") != 0) continue;     // not .sav.tmp
        names[count++] = list.paths[i];
    }
    if (names) qsort(names, count, sizeof(char *), CompareNames);
    int k = 0;
    for (int i = 0; i < count && k < max; i++)
    {
        const char *stem = GetFileNameWithoutExt(names[i]);
        if (Save_ValidName(stem)) snprintf(out[k++], SAVE_NAME_MAX + 1, "%s", stem);
    }
    free(names);
    UnloadDirectoryFiles(list);
    return k;
}

// ----------------------------------------------------------------------------
// Lua: the "save" table
// ----------------------------------------------------------------------------
static const char *CheckName(lua_State *S, int idx)
{
    const char *name = luaL_checkstring(S, idx);
    if (!Save_ValidName(name)) luaL_error(S, "bad save name '%s' (use 1-%d letters, digits, _ or -)", name, SAVE_NAME_MAX);
    return name;
}

static int LuaWrite(lua_State *S)            // save.write(name, value): true, or false and a message
{
    const char *name = CheckName(S, 1);
    luaL_checkany(S, 2);
    if (lua_isnil(S, 2)) return luaL_error(S, "save.write: nothing to save (nil); use save.delete to remove a save");
    char err[256];
    char *text = Save_Encode(S, 2, err, sizeof(err));
    if (!text) return luaL_error(S, "save.write('%s'): %s", name, err);
    bool ok = Save_WriteText(name, text);
    free(text);
    lua_pushboolean(S, ok);
    if (ok) return 1;
    lua_pushfstring(S, "cannot write %s/%s.sav", Save_Dir(), name);
    return 2;
}

static int LuaRead(lua_State *S)             // save.read(name): the value, or nil and a message
{
    const char *name = CheckName(S, 1);
    char *text = Save_ReadText(name);
    if (!text) { lua_pushnil(S); lua_pushfstring(S, "no save named '%s'", name); return 2; }
    char err[256];
    bool ok = Save_Decode(S, text, err, sizeof(err));
    free(text);
    if (ok) return 1;
    lua_pushnil(S);
    lua_pushfstring(S, "save '%s' is damaged: %s", name, err);
    return 2;
}

static int LuaExists(lua_State *S) { lua_pushboolean(S, Save_Exists(CheckName(S, 1))); return 1; }
static int LuaDelete(lua_State *S) { lua_pushboolean(S, Save_Delete(CheckName(S, 1))); return 1; }

static int LuaList(lua_State *S)
{
    static char names[256][SAVE_NAME_MAX + 1];
    int n = Save_List(names, 256);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(S, names[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int LuaEncode(lua_State *S)           // save.encode(value): the text a save file would hold
{
    luaL_checkany(S, 1);
    char err[256];
    char *text = Save_Encode(S, 1, err, sizeof(err));
    if (!text) return luaL_error(S, "save.encode: %s", err);
    lua_pushstring(S, text);
    free(text);
    return 1;
}

static int LuaDecode(lua_State *S)           // save.decode(text): the value, or nil and a message
{
    char err[256];
    if (Save_Decode(S, luaL_checkstring(S, 1), err, sizeof(err))) return 1;
    lua_pushnil(S);
    lua_pushstring(S, err);
    return 2;
}

void Save_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "write", LuaWrite }, { "read", LuaRead }, { "exists", LuaExists }, { "delete", LuaDelete },
        { "list", LuaList }, { "encode", LuaEncode }, { "decode", LuaDecode }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "save");
}
