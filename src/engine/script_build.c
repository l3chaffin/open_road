// Scripting: build scripts (the ProceduralMesh component), files with params used by other
// components, and world generators.
//
// Build scripts run in a second Lua state that lives as long as the program. Their build(node,
// mesh) function is called whenever a node's geometry is rebuilt; it can read nodes but not
// change them. A changed build file is run again and every node that uses it is rebuilt.
#include "script_internal.h"

static lua_State *B = NULL;         // the build state (created on first use)
static bool inBuild = false;        // a build function is running: do not run files again

// ----------------------------------------------------------------------------
// Lua API for build scripts: the mesh, and nodes that can be read but not changed
// ----------------------------------------------------------------------------
typedef struct MeshRef { ObjGeometry *g; } MeshRef;

static ObjGeometry *CheckMesh(lua_State *S)
{
    MeshRef *m = (MeshRef *)luaL_checkudata(S, 1, MESH_MT);
    if (!m->g) luaL_error(S, "this mesh is finished: use a mesh only inside the build call it was given to");
    return m->g;
}

static Vector3 FaceNormal(Vector3 a, Vector3 b, Vector3 c) { return Vector3Normalize(Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a))); }

// mesh:triangle(a, b, c, color [, normal | na, nb, nc]): the normal defaults to the face's, with
// a, b, c counter-clockwise seen from outside; three normals (one per corner) give smooth shading
static int MeshTriangle(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    Vector3 a = Script_ToVec3(S, 2), b = Script_ToVec3(S, 3), c = Script_ToVec3(S, 4);
    Color col = Script_ToColor(S, 5);
    if (!lua_isnoneornil(S, 7))
    {
        Vector3 na = Vector3Normalize(Script_ToVec3(S, 6)), nb = Vector3Normalize(Script_ToVec3(S, 7)), nc = Vector3Normalize(Script_ToVec3(S, 8));
        MB_Tri(&g->mesh, a, b, c, na, nb, nc, col, col, col);
        return 0;
    }
    Vector3 n = lua_isnoneornil(S, 6) ? FaceNormal(a, b, c) : Vector3Normalize(Script_ToVec3(S, 6));
    MB_Tri(&g->mesh, a, b, c, n, n, n, col, col, col);
    return 0;
}

// mesh:quad(a, b, c, d, color): two triangles, corners in order around the face
static int MeshQuad(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    Vector3 a = Script_ToVec3(S, 2), b = Script_ToVec3(S, 3), c = Script_ToVec3(S, 4), d = Script_ToVec3(S, 5);
    Color col = Script_ToColor(S, 6);
    Vector3 n = FaceNormal(a, b, c);
    MB_Tri(&g->mesh, a, b, c, n, n, n, col, col, col);
    MB_Tri(&g->mesh, a, c, d, n, n, n, col, col, col);
    return 0;
}

static const char *const meshKinds[SHAPE_MESH_KIND_COUNT + 1] = { "Box", "Sphere", "Low-poly Sphere", "Cylinder", "Cone", "Pyramid", "Tiny Sphere", "Tiny Cylinder", NULL };

// mesh:shape(kind, center, size, color [, rotation]): a Shape node's mesh; rotation in degrees like a node's
static int MeshShape(lua_State *S)
{
    ObjGeometry *g = CheckMesh(S);
    int kind = luaL_checkoption(S, 2, NULL, meshKinds);
    Vector3 center = Script_ToVec3(S, 3), size = Script_ToVec3(S, 4);
    Color col = Script_ToColor(S, 5);
    Vector3 rot = lua_isnoneornil(S, 6) ? (Vector3){ 0 } : Script_ToVec3(S, 6);
    Matrix xf;
    Mesh m = Shape_Mesh(kind, size, &xf);
    MB_Append(&g->mesh, m, MatrixMultiply(MatrixMultiply(xf, RotYXZ(rot)), MatrixTranslate(center.x, center.y, center.z)), col);
    return 0;
}

static int MeshVertexCount(lua_State *S) { lua_pushinteger(S, CheckMesh(S)->mesh.count); return 1; }

void Script_OpenMeshApi(lua_State *S)
{
    luaL_newmetatable(S, MESH_MT);
    static const luaL_Reg meshFns[] = { { "triangle", MeshTriangle }, { "quad", MeshQuad }, { "shape", MeshShape }, { "vertex_count", MeshVertexCount }, { NULL, NULL } };
    luaL_newlib(S, meshFns);
    lua_setfield(S, -2, "__index");
    lua_pop(S, 1);
}

// ----------------------------------------------------------------------------
// Build scripts and the ProceduralMesh component
// ----------------------------------------------------------------------------
const char *const ProcMesh_Extensions[1] = { ".lua" };

static void BuildError(int f, const char *msg)
{
    snprintf(scriptFiles[f].buildError, sizeof(scriptFiles[f].buildError), "%.*s", (int)sizeof(scriptFiles[f].buildError) - 1, msg);
    Script_ReportError(-1, msg);
}

// Parsed by ParseParams (a protected call: malformed entries raise Lua errors)
static ParamDecl parsedDecl[PROC_MAX_PARAMS];
static int parsedCount;

// ParseParams(params): fills parsedDecl from a file's params table
static int ParseParams(lua_State *S)
{
    parsedCount = 0;
    if (lua_isnil(S, 1)) return 0;
    luaL_argexpected(S, lua_istable(S, 1), 1, "table");
    int n = (int)lua_rawlen(S, 1);
    if (n > PROC_MAX_PARAMS) luaL_error(S, "params has %d entries; at most %d are allowed", n, PROC_MAX_PARAMS);
    for (int i = 1; i <= n; i++)
    {
        lua_settop(S, 1);
        lua_rawgeti(S, 1, i);
        ParamDecl *d = &parsedDecl[parsedCount];
        memset(d, 0, sizeof(*d));
        if (!lua_istable(S, 2)) luaL_error(S, "params entry %d must look like { \"name\", default }", i);
        lua_rawgeti(S, 2, 1);
        const char *key = lua_type(S, 3) == LUA_TSTRING ? lua_tostring(S, 3) : NULL;
        if (!key || !key[0] || strlen(key) >= PROC_PARAM_KEY) luaL_error(S, "params entry %d needs a name of 1 to %d characters first", i, PROC_PARAM_KEY - 1);
        for (int k = 0; k < parsedCount; k++) if (strcmp(parsedDecl[k].def.key, key) == 0) luaL_error(S, "params has '%s' twice", key);
        snprintf(d->def.key, PROC_PARAM_KEY, "%s", key);
        lua_rawgeti(S, 2, 2);               // 4: the default, which decides the type
        int t = lua_type(S, 4);
        if (t == LUA_TBOOLEAN) { d->def.type = PT_BOOL; d->def.value.b = lua_toboolean(S, 4); }
        else if (t == LUA_TNUMBER && lua_isinteger(S, 4)) { d->def.type = PT_INT; d->def.value.i = (int)lua_tointeger(S, 4); }
        else if (t == LUA_TNUMBER) { d->def.type = PT_FLOAT; d->def.value.f = (float)lua_tonumber(S, 4); }
        else if (t == LUA_TTABLE && lua_getfield(S, 4, "r") != LUA_TNIL) { d->def.type = PT_COLOR; d->def.value.c = Script_ToColor(S, 4); }
        else if (t == LUA_TTABLE && lua_getfield(S, 4, "x") != LUA_TNIL) { d->def.type = PT_VEC3; d->def.value.v = Script_ToVec3(S, 4); }
        else luaL_error(S, "the default of '%s' must be a number, true/false, vec3(...) or color(...)", key);
        bool isInt = d->def.type == PT_INT;
        lua_getfield(S, 2, "min"); d->min = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : -1e6f;
        lua_getfield(S, 2, "max"); d->max = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : 1e6f;
        lua_getfield(S, 2, "step"); d->step = lua_isnumber(S, -1) ? (float)lua_tonumber(S, -1) : (isInt ? 1 : 0.05f);
        lua_getfield(S, 2, "runtime"); d->runtime = lua_toboolean(S, -1);
        lua_getfield(S, 2, "label");
        if (lua_type(S, -1) == LUA_TSTRING) snprintf(d->label, sizeof(d->label), "%s", lua_tostring(S, -1));
        else                                // "flower_color" -> "Flower color"
        {
            memcpy(d->label, d->def.key, PROC_PARAM_KEY);       // the key fits: PROC_PARAM_KEY < sizeof(label)
            for (char *c = d->label; *c; c++) if (*c == '_') *c = ' ';
            if (d->label[0] >= 'a' && d->label[0] <= 'z') d->label[0] -= 32;
        }
        parsedCount++;
    }
    return 0;
}

// Reads the params table of a file just run in the build state. Returns false (with err) if it is malformed.
static bool ReadDecls(int f, char *err, int errSize)
{
    ScriptFile *sf = &scriptFiles[f];
    lua_pushcfunction(B, ParseParams);
    lua_rawgeti(B, LUA_REGISTRYINDEX, sf->buildEnv);
    lua_getfield(B, -1, "params");
    lua_remove(B, -2);
    char msg[256];
    if (!Script_PCall(B, 1, msg, sizeof(msg))) { snprintf(err, errSize, "%.*s: %.200s", OBJ_NAME, sf->path, msg); return false; }
    memcpy(sf->decl, parsedDecl, sizeof(ParamDecl)*parsedCount);
    sf->declCount = parsedCount;
    sf->declsKnown = true;
    return true;
}

// A full garbage collection of the build state: what build scripts left behind while a session ran
void Script_CollectBuildGarbage(void) { if (B) lua_gc(B, LUA_GCCOLLECT); }

// Bytes the build state holds after a full collection (0 when there is none)
size_t Script_BuildStateBytes(void)
{
    if (!B) return 0;
    lua_gc(B, LUA_GCCOLLECT);
    return (size_t)lua_gc(B, LUA_GCCOUNT)*1024 + (size_t)lua_gc(B, LUA_GCCOUNTB);
}

// Closes the build state; files are run in a new one when next needed
void Script_FreeBuildState(void)
{
    if (!B) return;
    for (int i = 0; i < MAX_SCRIPT_FILES; i++)
    {
        scriptFiles[i].buildEnv = LUA_NOREF;
        scriptFiles[i].buildTried = scriptFiles[i].hasBuild = false;
    }
    lua_close(B);
    B = NULL;
}

// The file's index, after running it in the build state if it is new or changed on disk
// (checked at most once a second). -1 for an empty path or too many files.
// quiet (node scripts, run only to read their params): a file that never mentions params is not
// run, and errors are kept for the Inspector instead of being reported.
static int BuildFile(const char *path, bool quiet)
{
    if (!path[0]) return -1;
    int f = Script_FileIndex(path);
    if (f < 0 || inBuild) return f;
    ScriptFile *sf = &scriptFiles[f];
    double now = GetTime();
    if (sf->buildTried && now - sf->buildCheckedAt < 1.0) return f;
    sf->buildCheckedAt = now;
    long t = Script_FileTime(path);
    if (sf->buildTried && t == sf->buildTime) return f;
    sf->buildTried = true;
    sf->buildTime = t;
    sf->buildVersion++;
    sf->buildError[0] = 0;
    sf->windWarned = false;
    if (quiet && t)
    {
        char full[DATA_PATH_MAX];
        Script_FullPath(path, full, sizeof(full));
        char *text = LoadFileText(full);
        bool mentions = text && strstr(text, "params") != NULL;
        UnloadFileText(text);
        if (!mentions) { sf->declCount = 0; sf->declsKnown = true; sf->hasBuild = false; return f; }
    }
    if (!B)
    {
        B = luaL_newstate();
        if (!B) { TraceLog(LOG_ERROR, "SCRIPT: cannot create the build state"); return f; }
        Script_OpenApi(B, true);
    }
    char err[512];
    int env = Script_RunFileIn(B, path, err, sizeof(err));
    if (env == LUA_NOREF)                                       // keeps the last good version
    {
        if (quiet) snprintf(sf->buildError, sizeof(sf->buildError), "%s", err);
        else BuildError(f, err);
        return f;
    }
    if (sf->buildEnv != LUA_NOREF) luaL_unref(B, LUA_REGISTRYINDEX, sf->buildEnv);
    sf->buildEnv = env;
    if (!ReadDecls(f, err, sizeof(err)))
    {
        if (quiet) snprintf(sf->buildError, sizeof(sf->buildError), "%s", err);
        else BuildError(f, err);
    }
    lua_rawgeti(B, LUA_REGISTRYINDEX, env);
    lua_getfield(B, -1, "build");
    sf->hasBuild = lua_isfunction(B, -1);
    lua_pop(B, 2);
    return f;
}

// Brings a parameter list in line with what its file declares: same names in the same order,
// keeping the values of names it already had (numbers convert between int and float)
static void SyncParams(const char *path, ProcParam *params, int *count, bool quiet)
{
    if (!path[0]) { *count = 0; return; }
    int f = BuildFile(path, quiet);
    if (f < 0 || !scriptFiles[f].declsKnown) return;          // unknown (missing or broken file): keep what we have
    const ScriptFile *sf = &scriptFiles[f];
    bool same = *count == sf->declCount;
    for (int i = 0; i < sf->declCount && same; i++)
        same = params[i].type == sf->decl[i].def.type && strcmp(params[i].key, sf->decl[i].def.key) == 0;
    if (same) return;
    ProcParam np[PROC_MAX_PARAMS];
    memset(np, 0, sizeof(np));
    for (int i = 0; i < sf->declCount; i++)
    {
        np[i] = sf->decl[i].def;
        for (int j = 0; j < *count; j++)
        {
            const ProcParam *old = &params[j];
            if (strcmp(old->key, np[i].key) != 0) continue;
            if (old->type == np[i].type) np[i].value = old->value;
            else if (old->type == PT_INT && np[i].type == PT_FLOAT) np[i].value.f = (float)old->value.i;
            else if (old->type == PT_FLOAT && np[i].type == PT_INT) np[i].value.i = (int)roundf(old->value.f);
        }
    }
    memcpy(params, np, sizeof(np));
    *count = sf->declCount;
}

// Property descriptors for a parameter list stored at offset base of the component data
static int ParamProps(const char *path, const ProcParam *params, int count, size_t base, PropDesc *out, int max)
{
    int f = path[0] ? Script_FileIndex(path) : -1;
    const ScriptFile *sf = f >= 0 ? &scriptFiles[f] : NULL;
    int n = 0;
    for (int i = 0; i < count && n < max; i++)
    {
        const ProcParam *p = &params[i];
        const ParamDecl *dc = (sf && sf->declsKnown && i < sf->declCount && strcmp(sf->decl[i].def.key, p->key) == 0) ? &sf->decl[i] : NULL;
        bool isInt = p->type == PT_INT;
        out[n++] = (PropDesc){ p->key, dc ? dc->label : p->key, (PropType)p->type,
                               (int)(base + i*sizeof(ProcParam) + offsetof(ProcParam, value)),
                               dc ? dc->min : -1e6f, dc ? dc->max : 1e6f, dc ? dc->step : (isInt ? 1 : 0.05f), NULL, 0,
                               PROP_PARAM | (dc && dc->runtime ? PROP_RUNTIME : 0) };
    }
    return n;
}

static int ProcDataProps(void *data, PropDesc *out, int max)
{
    ProcMeshData *d = (ProcMeshData *)data;
    SyncParams(d->path, d->params, &d->paramCount, false);
    return ParamProps(d->path, d->params, d->paramCount, offsetof(ProcMeshData, params), out, max);
}

int Script_NodeDataProps(void *data, PropDesc *out, int max)
{
    ScriptData *d = (ScriptData *)data;
    SyncParams(d->path, d->params, &d->paramCount, true);
    return ParamProps(d->path, d->params, d->paramCount, offsetof(ScriptData, params), out, max);
}

static void ProcBuild(const Object *o, const void *data, ObjGeometry *g)
{
    ProcMeshData *d = (ProcMeshData *)data;       // the scene owns it: SyncParams may update it
    SyncParams(d->path, d->params, &d->paramCount, false);
    int f = BuildFile(d->path, false);
    if (f < 0 || !B) return;
    ScriptFile *sf = &scriptFiles[f];
    if (sf->buildEnv == LUA_NOREF || !sf->hasBuild) return;
    lua_rawgeti(B, LUA_REGISTRYINDEX, sf->buildEnv);
    lua_getfield(B, -1, "build");
    lua_remove(B, -2);
    Script_PushNode(B, o->id);
    MeshRef *m = (MeshRef *)lua_newuserdatauv(B, sizeof(MeshRef), 0);
    m->g = g;
    luaL_setmetatable(B, MESH_MT);
    char err[512];
    int first = g->mesh.count;      // this component's triangles start here
    inBuild = true;
    bool ok = Script_PCall(B, 2, err, sizeof(err));
    inBuild = false;
    m->g = NULL;                    // a mesh kept by the script cannot write here later
    lua_settop(B, 0);
    if (!ok && !sf->buildError[0])  // the first error per version of the file (not one per node)
    {
        char msg[1024];
        bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
        snprintf(msg, sizeof(msg), "%.*s%s%.300s (in build on '%s')", OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, o->name);
        BuildError(f, msg);
    }
    if (ok && !sf->windWarned)      // once per version of the file: triangles facing away from their normals are culled
    {
        int bad = 0, tris = 0;
        const MeshBuilder *mb = &g->mesh;
        for (int k = first; k + 2 < mb->count; k += 3)
        {
            const float *p = &mb->pos[k*3], *n = &mb->nrm[k*3];
            Vector3 a = { p[0], p[1], p[2] }, b = { p[3], p[4], p[5] }, c = { p[6], p[7], p[8] };
            Vector3 fn = Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a));
            if (Vector3Length(fn) <= 1e-4f*Vector3Distance(a, b)*Vector3Distance(a, c)) continue;
            tris++;
            if (Vector3DotProduct(fn, (Vector3){ n[0] + n[3] + n[6], n[1] + n[4] + n[7], n[2] + n[5] + n[8] }) <= 0) bad++;
        }
        if (bad > 0 && bad*10 >= tris)
        {
            sf->windWarned = true;
            Script_Say(LOG_WARNING, "%s: %d of %d triangles are clockwise seen from the side their normals point to, so they are hidden "
                       "from the front (back faces are culled). List each triangle's corners counter-clockwise seen from outside.", sf->path, bad, tris);
        }
    }
}

static int ProcVersion(const void *data)
{
    int f = BuildFile(((const ProcMeshData *)data)->path, false);
    return f < 0 ? 0 : scriptFiles[f].buildVersion*131 + f;
}

static bool ProcCastsShadow(const void *data) { return ((const ProcMeshData *)data)->castShadow; }
static void ProcDefaults(void *data) { ((ProcMeshData *)data)->castShadow = true; }

static void ProcDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const ProcMeshData *d = (const ProcMeshData *)data;
    if (!d->path[0]) { snprintf(buf, size, "No build script chosen.\nClick ... to create or pick one."); return; }
    int f = BuildFile(d->path, false);
    if (f < 0) { snprintf(buf, size, "Too many script files (%d).", MAX_SCRIPT_FILES); return; }
    const ScriptFile *sf = &scriptFiles[f];
    if (sf->buildTime == 0) snprintf(buf, size, "File not found:\n%s", d->path);
    else if (sf->buildError[0]) snprintf(buf, size, "Build error:\n%s", sf->buildError);
    else if (!sf->hasBuild) snprintf(buf, size, "The file has no build(node, mesh) function.");
    else snprintf(buf, size, "Built by build() in %s.\nRebuilt when a value changes or the file is saved.", GetFileName(d->path));
}

static const PropDesc propsProc[] = {
    { "script", "Build Script", PT_FILE, PROP_OFFSET(ProcMeshData, path), 0, 0, 0, ProcMesh_Extensions, 1, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(ProcMeshData, castShadow), 0, 0, 0, NULL, 0, 0 },
};

const ComponentInfo Engine_ProcMeshComponent = {
    .name = "ProceduralMesh", .desc = "Geometry made by the build(node, mesh) function of a Lua file, with parameters declared by the file.",
    .size = sizeof(ProcMeshData), .props = propsProc, .propCount = sizeof(propsProc)/sizeof(propsProc[0]), .addable = true,
    .defaults = ProcDefaults, .build = ProcBuild, .buildVersion = ProcVersion, .castsShadow = ProcCastsShadow,
    .describe = ProcDescribe, .dataProps = ProcDataProps, .icon = "procedural",
};

// ----------------------------------------------------------------------------
// Files with params used by other components (the Terrain's height script, world.c)
// ----------------------------------------------------------------------------
void Script_SyncParams(const char *path, ProcParam *params, int *count) { SyncParams(path, params, count, false); }
int Script_ParamProps(const char *path, const ProcParam *params, int count, size_t base, PropDesc *out, int max)
{
    return ParamProps(path, params, count, base, out, max);
}
int Script_FileVersion(const char *path) { int f = BuildFile(path, false); return f < 0 ? 0 : scriptFiles[f].buildVersion*131 + f; }
const char *Script_FileError(const char *path) { int f = BuildFile(path, false); return f < 0 ? "" : scriptFiles[f].buildError; }

bool Script_HasFunction(const char *path, const char *fn)
{
    int f = BuildFile(path, false);
    if (f < 0 || !B || scriptFiles[f].buildEnv == LUA_NOREF) return false;
    lua_rawgeti(B, LUA_REGISTRYINDEX, scriptFiles[f].buildEnv);
    lua_getfield(B, -1, fn);
    bool has = lua_isfunction(B, -1);
    lua_pop(B, 2);
    return has;
}

// Pushes the file's function fn and the node; returns the file index, or -1 (nothing pushed)
static int PushGridFunction(int id, const char *path, const char *fn)
{
    int f = BuildFile(path, false);
    if (f < 0 || !B || scriptFiles[f].buildEnv == LUA_NOREF) return -1;
    lua_settop(B, 0);
    lua_rawgeti(B, LUA_REGISTRYINDEX, scriptFiles[f].buildEnv);
    lua_getfield(B, -1, fn);
    lua_remove(B, -2);
    if (!lua_isfunction(B, -1)) { lua_settop(B, 0); return -1; }
    Script_PushNode(B, id);
    return f;
}

static void GridError(int f, int id, const char *fn, const char *err)
{
    ScriptFile *sf = &scriptFiles[f];
    if (sf->buildError[0]) return;            // the first error per version of the file
    const Object *o = Scene_Get(id);
    char msg[1024];
    bool hasFile = strncmp(err, sf->path, strlen(sf->path)) == 0;
    snprintf(msg, sizeof(msg), "%.*s%s%.300s (in %s on '%s')", OBJ_NAME, hasFile ? "" : sf->path, hasFile ? "" : ": ", err, fn, o ? o->name : "?");
    BuildError(f, msg);
}

bool Script_EvalHeights(int id, const char *path, int n, float x0, float z0, float step, float *out)
{
    int f = PushGridFunction(id, path, "height");     // 1: height, 2: node
    if (f < 0) return false;
    char err[512];
    bool ok = true;
    inBuild = true;
    for (int iz = 0; iz < n && ok; iz++)
        for (int ix = 0; ix < n && ok; ix++)
        {
            lua_pushvalue(B, 1); lua_pushvalue(B, 2);
            lua_pushnumber(B, x0 + ix*step); lua_pushnumber(B, z0 + iz*step);
            if (!Script_PCallR(B, 3, 1, err, sizeof(err))) { ok = false; break; }
            int isNum = 0;
            float h = (float)lua_tonumberx(B, -1, &isNum);
            lua_pop(B, 1);
            if (!isNum || h != h) { snprintf(err, sizeof(err), "height() must return a number"); ok = false; break; }
            out[iz*n + ix] = h;
        }
    inBuild = false;
    lua_settop(B, 0);
    if (!ok) GridError(f, id, "height", err);
    return ok;
}

static float ColorField(lua_State *S, const char *name, int pos, float def)
{
    if (lua_getfield(S, -1, name) == LUA_TNIL) { lua_pop(S, 1); lua_rawgeti(S, -1, pos); }
    int isNum = 0;
    float v = (float)lua_tonumberx(S, -1, &isNum);
    lua_pop(S, 1);
    return isNum ? v : def;
}

bool Script_EvalColors(int id, const char *path, int n, float x0, float z0, float step,
                       const float *h, const float *slope, const float *pathDist, Color *out)
{
    int f = PushGridFunction(id, path, "ground_color");   // 1: ground_color, 2: node
    if (f < 0) return false;
    char err[512];
    bool ok = true;
    inBuild = true;
    for (int iz = 0; iz < n && ok; iz++)
        for (int ix = 0; ix < n && ok; ix++)
        {
            int i = iz*n + ix;
            lua_pushvalue(B, 1); lua_pushvalue(B, 2);
            lua_pushnumber(B, x0 + ix*step); lua_pushnumber(B, z0 + iz*step);
            lua_pushnumber(B, h[i]); lua_pushnumber(B, slope[i]); lua_pushnumber(B, pathDist[i]);
            if (!Script_PCallR(B, 6, 1, err, sizeof(err))) { ok = false; break; }
            if (!lua_istable(B, -1)) { lua_pop(B, 1); snprintf(err, sizeof(err), "ground_color() must return a color"); ok = false; break; }
            float c[4] = { ColorField(B, "r", 1, 0), ColorField(B, "g", 2, 0), ColorField(B, "b", 3, 0), ColorField(B, "a", 4, 255) };
            lua_pop(B, 1);
            out[i] = (Color){ (unsigned char)Clamp(c[0], 0, 255), (unsigned char)Clamp(c[1], 0, 255), (unsigned char)Clamp(c[2], 0, 255), (unsigned char)Clamp(c[3], 0, 255) };
        }
    inBuild = false;
    lua_settop(B, 0);
    if (!ok) GridError(f, id, "ground_color", err);
    return ok;
}

// ----------------------------------------------------------------------------
// World generators
// ----------------------------------------------------------------------------
bool Script_RunGenerator(const char *path)
{
    lua_State *S = luaL_newstate();
    if (!S) return false;
    Script_OpenApi(S, false);
    int saved = scriptBudgetLimit;
    scriptBudgetLimit = HOOK_LIMIT*50;
    char err[512];
    int env = Script_RunFileIn(S, path, err, sizeof(err));
    bool ok = env != LUA_NOREF;
    if (ok)
    {
        lua_rawgeti(S, LUA_REGISTRYINDEX, env);
        lua_getfield(S, -1, "generate");
        lua_remove(S, -2);
        if (!lua_isfunction(S, -1)) { snprintf(err, sizeof(err), "%s has no generate() function", path); ok = false; }
        else ok = Script_PCall(S, 0, err, sizeof(err));
    }
    scriptBudgetLimit = saved;
    lua_close(S);
    if (!ok) Script_ReportError(-1, err);
    return ok;
}
