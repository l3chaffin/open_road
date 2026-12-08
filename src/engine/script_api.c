// Scripting: the Lua API every state has (play sessions, the build state, world generators):
// vec3 and color, nodes, log, hash and noise; and scene and collision (not in the build state).
#include "script_internal.h"

// Lua API: vec3 and color
// ----------------------------------------------------------------------------
void Script_PushVec3(lua_State *S, Vector3 v)
{
    lua_createtable(S, 0, 3);
    lua_pushnumber(S, v.x); lua_setfield(S, -2, "x");
    lua_pushnumber(S, v.y); lua_setfield(S, -2, "y");
    lua_pushnumber(S, v.z); lua_setfield(S, -2, "z");
    luaL_setmetatable(S, VEC3_MT);
}

static float Field(lua_State *S, int idx, const char *name, int pos, float def, bool *ok)
{
    lua_getfield(S, idx, name);
    if (lua_isnil(S, -1)) { lua_pop(S, 1); lua_rawgeti(S, idx, pos); }
    float v = def;
    if (lua_isnumber(S, -1)) v = (float)lua_tonumber(S, -1);
    else if (!lua_isnil(S, -1)) *ok = false;
    lua_pop(S, 1);
    return v;
}

Vector3 Script_ToVec3(lua_State *S, int idx)
{
    idx = lua_absindex(S, idx);
    if (!lua_istable(S, idx)) luaL_error(S, "vec3 expected, got %s", luaL_typename(S, idx));
    bool ok = true;
    Vector3 v = { Field(S, idx, "x", 1, 0, &ok), Field(S, idx, "y", 2, 0, &ok), Field(S, idx, "z", 3, 0, &ok) };
    if (!ok) luaL_error(S, "vec3 fields must be numbers");
    return v;
}

static void PushColor(lua_State *S, Color c)
{
    lua_getglobal(S, "color");
    lua_pushinteger(S, c.r); lua_pushinteger(S, c.g); lua_pushinteger(S, c.b); lua_pushinteger(S, c.a);
    lua_call(S, 4, 1);
}

Color Script_ToColor(lua_State *S, int idx)
{
    idx = lua_absindex(S, idx);
    if (!lua_istable(S, idx)) luaL_error(S, "color expected, got %s", luaL_typename(S, idx));
    bool ok = true;
    float c[4] = { Field(S, idx, "r", 1, 0, &ok), Field(S, idx, "g", 2, 0, &ok), Field(S, idx, "b", 3, 0, &ok), Field(S, idx, "a", 4, 255, &ok) };
    if (!ok) luaL_error(S, "color fields must be numbers");
    unsigned char u[4];
    for (int i = 0; i < 4; i++) u[i] = (unsigned char)Clamp(c[i], 0, 255);
    return (Color){ u[0], u[1], u[2], u[3] };
}

// vec3 and color helpers are plain Lua, run when a session starts (the VEC3_MT and COLOR_MT metatables are passed in)
static const char *prelude =
    "local V, C = ...\n"
    "V.__index = V\n"
    "function vec3(x, y, z) return setmetatable({ x = x or 0, y = y or 0, z = z or 0 }, V) end\n"
    "V.__add = function(a, b) return vec3(a.x + b.x, a.y + b.y, a.z + b.z) end\n"
    "V.__sub = function(a, b) return vec3(a.x - b.x, a.y - b.y, a.z - b.z) end\n"
    "V.__unm = function(a) return vec3(-a.x, -a.y, -a.z) end\n"
    "V.__mul = function(a, b)\n"
    "    if type(a) == 'number' then return vec3(a * b.x, a * b.y, a * b.z) end\n"
    "    return vec3(a.x * b, a.y * b, a.z * b)\n"
    "end\n"
    "V.__div = function(a, b) return vec3(a.x / b, a.y / b, a.z / b) end\n"
    "V.__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end\n"
    "V.__tostring = function(a) return string.format('vec3(%g, %g, %g)', a.x, a.y, a.z) end\n"
    "function V.length(a) return math.sqrt(a.x * a.x + a.y * a.y + a.z * a.z) end\n"
    "function V.distance(a, b) return (a - b):length() end\n"
    "function V.dot(a, b) return a.x * b.x + a.y * b.y + a.z * b.z end\n"
    "function V.normalized(a) local l = a:length(); if l == 0 then return vec3() end; return a / l end\n"
    "function V.lerp(a, b, t) return a + (b - a) * t end\n"
    "C.__tostring = function(c) return string.format('color(%d, %d, %d, %d)', c.r, c.g, c.b, c.a) end\n"
    "function color(r, g, b, a) return setmetatable({ r = r or 0, g = g or 0, b = b or 0, a = a or 255 }, C) end\n"
    // random(seed): the same seed always gives the same numbers (the engine's Rng, seeded like the C code)
    "local R = {}\n"
    "R.__index = R\n"
    "function random(seed)\n"
    "    local s = math.floor(tonumber(seed) or 0) & 0xffffffff\n"
    "    return setmetatable({ s = (s * 2654435761 + 12345) & 0xffffffff }, R)\n"
    "end\n"
    "function R:float(a, b)\n"
    "    self.s = (self.s * 1664525 + 1013904223) & 0xffffffff\n"
    "    local t = (self.s >> 8) / 16777216\n"
    "    if a == nil then return t end\n"
    "    if b == nil then return a * t end\n"
    "    return a + (b - a) * t\n"
    "end\n"
    "function R:int(a, b)\n"
    "    local v = a + math.floor(self:float() * (b - a + 1))\n"
    "    return v > b and b or v\n"
    "end\n";

// ----------------------------------------------------------------------------
// Lua API: nodes
// ----------------------------------------------------------------------------
typedef struct NodeRef { int id; } NodeRef;

void Script_PushNode(lua_State *S, int id)
{
    if (!Scene_Get(id)) { lua_pushnil(S); return; }
    NodeRef *r = (NodeRef *)lua_newuserdatauv(S, sizeof(NodeRef), 0);
    r->id = id;
    luaL_setmetatable(S, NODE_MT);
}

int Script_ToNode(lua_State *S, int idx)
{
    NodeRef *r = (NodeRef *)luaL_checkudata(S, idx, NODE_MT);
    if (!Scene_Get(r->id)) luaL_error(S, "node %d was deleted", r->id);
    return r->id;
}

static Object *CheckNode(lua_State *S, int idx) { return Scene_Get(Script_ToNode(S, idx)); }

static void PushProp(lua_State *S, const PropDesc *p, const void *v)
{
    switch (p->type)
    {
        case PT_FLOAT: lua_pushnumber(S, *(const float *)v); break;
        case PT_INT: lua_pushinteger(S, *(const int *)v); break;
        case PT_BOOL: lua_pushboolean(S, *(const bool *)v); break;
        case PT_VEC3: Script_PushVec3(S, *(const Vector3 *)v); break;
        case PT_COLOR: PushColor(S, *(const Color *)v); break;
        case PT_ENUM:
        {
            int e = *(const int *)v;
            if (p->enumNames && e >= 0 && e < p->enumCount) lua_pushstring(S, p->enumNames[e]);
            else lua_pushinteger(S, e);
        } break;
        case PT_STRING: case PT_FILE: lua_pushstring(S, (const char *)v); break;
    }
}

static float ClampProp(const PropDesc *p, float v) { return p->max > p->min ? Clamp(v, p->min, p->max) : v; }

static void WriteProp(lua_State *S, const PropDesc *p, void *v, int idx)
{
    switch (p->type)
    {
        case PT_FLOAT: *(float *)v = ClampProp(p, (float)luaL_checknumber(S, idx)); break;
        case PT_INT: *(int *)v = (int)ClampProp(p, (float)luaL_checkinteger(S, idx)); break;
        case PT_BOOL: *(bool *)v = lua_toboolean(S, idx); break;
        case PT_VEC3: *(Vector3 *)v = Script_ToVec3(S, idx); break;
        case PT_COLOR: *(Color *)v = Script_ToColor(S, idx); break;
        case PT_ENUM:
            if (lua_type(S, idx) == LUA_TSTRING)
            {
                const char *s = lua_tostring(S, idx);
                for (int i = 0; i < p->enumCount; i++) if (strcmp(p->enumNames[i], s) == 0) { *(int *)v = i; return; }
                luaL_error(S, "'%s' is not a choice for %s", s, p->key);
            }
            else
            {
                lua_Integer e = luaL_checkinteger(S, idx);
                if (e < 0 || e >= p->enumCount) luaL_error(S, "%s must be 0 to %d", p->key, p->enumCount - 1);
                *(int *)v = (int)e;
            } break;
        case PT_STRING: case PT_FILE: snprintf((char *)v, OBJ_NAME, "%s", luaL_checkstring(S, idx)); break;
    }
}

static int NodeIndex(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    const char *key = luaL_checkstring(S, 2);
    lua_pushvalue(S, 2);                              // methods first (upvalue 1)
    if (lua_rawget(S, lua_upvalueindex(1)) != LUA_TNIL) return 1;
    lua_pop(S, 1);
    if (strcmp(key, "id") == 0) { lua_pushinteger(S, o->id); return 1; }
    if (strcmp(key, "class") == 0) { lua_pushstring(S, Scene_Class(o->cls)->name); return 1; }
    if (strcmp(key, "parent") == 0) { Script_PushNode(S, o->parent); return 1; }
    if (strcmp(key, "prefab") == 0)                   // the instance's .prefab file, or nil
    {
        int r = Prefab_InstanceRoot(o->id);
        if (r == o->id) lua_pushstring(S, o->prefab); else lua_pushnil(S);
        return 1;
    }
    const PropDesc *p = NULL;
    void *v = Obj_FindProp(o, key, &p);
    if (!v) { lua_pushnil(S); return 1; }
    PushProp(S, p, v);
    return 1;
}

static int NodeNewIndex(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    const char *key = luaL_checkstring(S, 2);
    if (strcmp(key, "parent") == 0)
    {
        int p = Script_ToNode(S, 3);
        if (p == o->id || Scene_IsAncestor(o->id, p)) luaL_error(S, "a node cannot be its own ancestor");
        o->parent = p;
        return 0;
    }
    const PropDesc *p = NULL;
    void *v = Obj_FindProp(o, key, &p);
    if (!v) luaL_error(S, "'%s' (%s) has no property '%s'", o->name, Scene_Class(o->cls)->name, key);
    WriteProp(S, p, v, 3);
    return 0;
}

static int NodeEq(lua_State *S)
{
    NodeRef *a = (NodeRef *)luaL_testudata(S, 1, NODE_MT), *b = (NodeRef *)luaL_testudata(S, 2, NODE_MT);
    lua_pushboolean(S, a && b && a->id == b->id);
    return 1;
}

static int NodeToString(lua_State *S)
{
    NodeRef *r = (NodeRef *)luaL_checkudata(S, 1, NODE_MT);
    const Object *o = Scene_Get(r->id);
    if (o) lua_pushfstring(S, "node %d '%s' (%s)", r->id, o->name, Scene_Class(o->cls)->name);
    else lua_pushfstring(S, "node %d (deleted)", r->id);
    return 1;
}

static int CompArg(lua_State *S, int idx)
{
    const char *n = luaL_checkstring(S, idx);
    int t = Comp_ByName(n);
    if (t < 0) luaL_error(S, "no component type named '%s'", n);
    return t;
}

static int NodeHas(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_Comp(o, CompArg(S, 2)) != NULL); return 1; }
static int NodeAdd(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_AddComp(o, CompArg(S, 2)) != NULL); return 1; }
static int NodeRemove(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushboolean(S, Obj_RemoveComp(o, CompArg(S, 2))); return 1; }
static int NodeExists(lua_State *S) { NodeRef *r = (NodeRef *)luaL_checkudata(S, 1, NODE_MT); lua_pushboolean(S, Scene_Get(r->id) != NULL); return 1; }
static int NodeWorldPos(lua_State *S) { Object *o = CheckNode(S, 1); Script_PushVec3(S, Scene_WorldPos(o->id)); return 1; }
static int NodeSetWorldPos(lua_State *S) { Object *o = CheckNode(S, 1); Scene_SetWorldPos(o->id, Script_ToVec3(S, 2)); return 0; }

static int NodeChildren(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    static int ids[MAX_OBJECTS];
    int n = Scene_Children(o->id, ids, MAX_OBJECTS);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushNode(S, ids[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int NodeFind(lua_State *S)            // a descendant by name
{
    Object *o = CheckNode(S, 1);
    const char *name = luaL_checkstring(S, 2);
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *c = Scene_Get(i);
        if (c && strcmp(c->name, name) == 0 && Scene_IsAncestor(o->id, i)) { Script_PushNode(S, i); return 1; }
    }
    lua_pushnil(S);
    return 1;
}

static int NodeDestroy(lua_State *S)         // the node and everything below it
{
    Object *o = CheckNode(S, 1);
    int id = o->id;
    for (int i = 0; i < Scene_Capacity(); i++)
        if (Scene_Get(i) && i != id && Scene_IsAncestor(id, i)) Scene_Get(i)->alive = false;
    o->alive = false;
    return 0;
}

// ----------------------------------------------------------------------------
// Lua API: scene, input, time, log
// ----------------------------------------------------------------------------
static int SceneFind(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    for (int i = 0; i < Scene_Capacity(); i++) { Object *o = Scene_Get(i); if (o && strcmp(o->name, name) == 0) { Script_PushNode(S, i); return 1; } }
    lua_pushnil(S);
    return 1;
}

// scene.all(name): nodes of a class (or a class derived from it), or with a component of that name
static int SceneAll(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    int cls = Scene_ClassByName(name), comp = cls < 0 ? Comp_ByName(name) : -1;
    if (cls < 0 && comp < 0) luaL_error(S, "no class or component named '%s'", name);
    lua_newtable(S);
    int n = 0;
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        if (!o || (cls >= 0 ? !Scene_IsA(o->cls, cls) : !Obj_Comp(o, comp))) continue;
        Script_PushNode(S, i);
        lua_rawseti(S, -2, ++n);
    }
    return 1;
}

static int SceneCreate(lua_State *S)
{
    const char *name = luaL_checkstring(S, 1);
    int cls = Scene_ClassByName(name);
    if (cls < 0) luaL_error(S, "no class named '%s'", name);
    int parent = lua_isnoneornil(S, 2) ? Scene_Root() : Script_ToNode(S, 2);
    int id = Scene_Create(cls, parent);
    if (id >= 0 && lua_isstring(S, 3)) snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", lua_tostring(S, 3));
    if (id < 0) luaL_error(S, "the scene is full (%d nodes)", MAX_OBJECTS);
    Scene_UniqueName(id);
    Script_PushNode(S, id);
    return 1;
}

static int SceneInstantiate(lua_State *S)
{
    const char *path = luaL_checkstring(S, 1);
    int parent = lua_isnoneornil(S, 2) ? Scene_Root() : Script_ToNode(S, 2);
    if (!Prefab_Loaded(path)) luaL_error(S, "could not load prefab '%s'", path);
    int id = Prefab_Instantiate(path, parent);
    if (id >= 0 && lua_isstring(S, 3)) snprintf(Scene_Get(id)->name, OBJ_NAME, "%s", lua_tostring(S, 3));
    if (id < 0) luaL_error(S, "the scene is full (%d nodes)", MAX_OBJECTS);
    Scene_UniqueName(id);
    Script_PushNode(S, id);
    return 1;
}

static int SceneRoot(lua_State *S) { Script_PushNode(S, Scene_Root()); return 1; }
static int SceneGround(lua_State *S) { lua_pushnumber(S, Scene_GroundHeight((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int SceneGroundNormal(lua_State *S) { Script_PushVec3(S, Scene_GroundNormal((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int SceneSync(lua_State *S) { (void)S; Scene_Sync(); return 0; }

// scene.nearest_path(pos): the closest visible Path node and the horizontal distance to it, or nil
static int SceneNearestPath(lua_State *S)
{
    float d;
    int id = Path_Nearest(Script_ToVec3(S, 1), &d);
    if (id < 0) { lua_pushnil(S); return 1; }
    Script_PushNode(S, id);
    lua_pushnumber(S, d);
    return 2;
}

// node:path_length(), node:path_point(s) -> position, direction, node:path_closest(pos) -> distance, point, s
static int NodePathLength(lua_State *S) { Object *o = CheckNode(S, 1); lua_pushnumber(S, Path_Length(o->id)); return 1; }
static int NodePathPoint(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    float s = (float)luaL_checknumber(S, 2);
    Vector3 p, t;
    if (!Path_PointAt(o->id, s, &p, &t)) { lua_pushnil(S); return 1; }
    Script_PushVec3(S, p);
    Script_PushVec3(S, t);
    return 2;
}
static int NodePathClosest(lua_State *S)
{
    Object *o = CheckNode(S, 1);
    Vector3 q;
    float s, d = Path_Closest(o->id, Script_ToVec3(S, 2), &q, &s);
    if (d < 0) { lua_pushnil(S); return 1; }
    lua_pushnumber(S, d);
    Script_PushVec3(S, q);
    lua_pushnumber(S, s);
    return 3;
}

// noise(x, z) and fbm(x, z[, octaves]): Noise_Value and Noise_Fbm (5 octaves by default)
static int LuaNoise(lua_State *S) { lua_pushnumber(S, Noise_Value((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2))); return 1; }
static int LuaFbm(lua_State *S)
{
    lua_pushnumber(S, Noise_Fbm((float)luaL_checknumber(S, 1), (float)luaL_checknumber(S, 2), (int)luaL_optinteger(S, 3, 5)));
    return 1;
}

// ----------------------------------------------------------------------------
// Lua API: collision (collision.c). Options table: { ignore = node, layers = mask }
// ----------------------------------------------------------------------------
static unsigned LayerBit(lua_State *S, const char *name)
{
    int l = Project_LayerIndex(name);
    if (l < 0) luaL_error(S, "no collision layer named '%s' (see [layers] in project.ini)", name);
    return 1u << l;
}

static unsigned LayerNames(lua_State *S, const char *text)
{
    unsigned mask = 0;
    char w[64];
    for (const char *p = text; *p; )
    {
        while (*p == ' ' || *p == ',') p++;
        int n = 0;
        while (*p && *p != ' ' && *p != ',') { if (n < 63) w[n++] = *p; p++; }
        w[n] = 0;
        if (n) mask |= LayerBit(S, w);
    }
    return mask;
}

unsigned Script_CheckLayers(lua_State *S, int idx)
{
    if (lua_type(S, idx) == LUA_TNUMBER) return (unsigned)luaL_checkinteger(S, idx);
    if (lua_type(S, idx) == LUA_TSTRING) return LayerNames(S, lua_tostring(S, idx));
    luaL_checktype(S, idx, LUA_TTABLE);
    unsigned mask = 0;
    int n = (int)luaL_len(S, idx);
    for (int i = 1; i <= n; i++)
    {
        int t = lua_geti(S, idx, i);
        if (t == LUA_TNUMBER) { lua_Integer l = lua_tointeger(S, -1); if (l < 0 || l > 31) luaL_error(S, "layer %d is not 0..31", (int)l); mask |= 1u << l; }
        else if (t == LUA_TSTRING) mask |= LayerNames(S, lua_tostring(S, -1));
        else luaL_error(S, "a layer list holds names and numbers");
        lua_pop(S, 1);
    }
    return mask;
}

void Script_QueryOpts(lua_State *S, int idx, unsigned *layers, int *ignore, Vector3 *rotation)
{
    *layers = 0; *ignore = -1;
    if (rotation) *rotation = (Vector3){ 0 };
    if (lua_isnoneornil(S, idx)) return;
    if (idx < 0) idx = lua_gettop(S) + idx + 1;
    luaL_checktype(S, idx, LUA_TTABLE);
    if (lua_getfield(S, idx, "layers") != LUA_TNIL) *layers = Script_CheckLayers(S, -1);
    lua_pop(S, 1);
    if (lua_getfield(S, idx, "ignore") != LUA_TNIL) *ignore = Script_ToNode(S, -1);
    lua_pop(S, 1);
    if (rotation && lua_getfield(S, idx, "rotation") != LUA_TNIL) *rotation = Script_ToVec3(S, -1);
    if (rotation) lua_pop(S, 1);
}

static void CollisionOpts(lua_State *S, int idx, unsigned *layers, int *ignore) { Script_QueryOpts(S, idx, layers, ignore, NULL); }

// Lua API: layers. layers.index(name) -> number or nil, layers.name(i) -> name or nil,
// layers.mask(...) -> the mask of the named layers (as for a query's layers option)
static int LayersIndex(lua_State *S)
{
    int l = Project_LayerIndex(luaL_checkstring(S, 1));
    if (l < 0) lua_pushnil(S); else lua_pushinteger(S, l);
    return 1;
}
static int LayersName(lua_State *S)
{
    lua_Integer i = luaL_checkinteger(S, 1);
    if (i < 0 || i > 31 || !Project_Get()->layerNames[i][0]) lua_pushnil(S); else lua_pushstring(S, Project_Get()->layerNames[i]);
    return 1;
}
static int LayersMask(lua_State *S)
{
    unsigned mask = 0;
    for (int i = 1; i <= lua_gettop(S); i++) mask |= Script_CheckLayers(S, i);
    lua_pushinteger(S, mask);
    return 1;
}
static int LayersCollides(lua_State *S)         // layers.collides(a, b): whether the two layers collide
{
    int a = lua_type(S, 1) == LUA_TNUMBER ? (int)lua_tointeger(S, 1) : Project_LayerIndex(luaL_checkstring(S, 1));
    int b = lua_type(S, 2) == LUA_TNUMBER ? (int)lua_tointeger(S, 2) : Project_LayerIndex(luaL_checkstring(S, 2));
    if (a < 0 || a > 31 || b < 0 || b > 31) return luaL_error(S, "unknown layer");
    lua_pushboolean(S, (Project_LayerMask(a) >> b & 1) && (Project_LayerMask(b) >> a & 1));
    return 1;
}

float Script_CheckPositive(lua_State *S, int idx, const char *what)
{
    float v = (float)luaL_checknumber(S, idx);
    if (!(v > 0)) luaL_error(S, "%s must be above 0", what);
    return v;
}

// collision.raycast(origin, direction, max_distance [, opts]): nil, or { node, point, normal, distance }
static int CollisionRaycast(lua_State *S)
{
    Ray r = { Script_ToVec3(S, 1), Script_ToVec3(S, 2) };
    float maxDist = Script_CheckPositive(S, 3, "max_distance");
    unsigned layers; int ignore;
    CollisionOpts(S, 4, &layers, &ignore);
    CollisionHit h;
    if (!Collision_Raycast(r, maxDist, layers, ignore, &h)) { lua_pushnil(S); return 1; }
    lua_createtable(S, 0, 4);
    Script_PushNode(S, h.id); lua_setfield(S, -2, "node");
    Script_PushVec3(S, h.point); lua_setfield(S, -2, "point");
    Script_PushVec3(S, h.normal); lua_setfield(S, -2, "normal");
    lua_pushnumber(S, h.distance); lua_setfield(S, -2, "distance");
    return 1;
}

// collision.overlap_sphere(center, radius [, opts]): a list of the nodes whose colliders touch the sphere
static int CollisionOverlap(lua_State *S)
{
    Vector3 c = Script_ToVec3(S, 1);
    float r = Script_CheckPositive(S, 2, "radius");
    unsigned layers; int ignore;
    CollisionOpts(S, 3, &layers, &ignore);
    static int ids[MAX_OBJECTS];
    int n = Collision_OverlapSphere(c, r, layers, ignore, ids, MAX_OBJECTS);
    lua_createtable(S, n, 0);
    for (int i = 0; i < n; i++) { Script_PushNode(S, ids[i]); lua_rawseti(S, -2, i + 1); }
    return 1;
}

static int PushResult(lua_State *S, Vector3 p, bool hit, Vector3 n)
{
    Script_PushVec3(S, p);
    lua_pushboolean(S, hit);
    Script_PushVec3(S, n);
    return 3;
}

// collision.push_sphere(center, radius [, opts]): the new center, whether it moved, the direction it moved
static int CollisionPushSphere(lua_State *S)
{
    Vector3 c = Script_ToVec3(S, 1);
    float r = Script_CheckPositive(S, 2, "radius");
    unsigned layers; int ignore;
    CollisionOpts(S, 3, &layers, &ignore);
    bool hit; Vector3 n;
    Vector3 p = Collision_PushSphere(c, r, layers, ignore, &hit, &n);
    return PushResult(S, p, hit, n);
}

// collision.push_capsule(feet, radius, height [, opts]): the same for an upright capsule
static int CollisionPushCapsule(lua_State *S)
{
    Vector3 f = Script_ToVec3(S, 1);
    float r = Script_CheckPositive(S, 2, "radius"), h = Script_CheckPositive(S, 3, "height");
    unsigned layers; int ignore;
    CollisionOpts(S, 4, &layers, &ignore);
    bool hit; Vector3 n;
    Vector3 p = Collision_PushCapsule(f, r, h, layers, ignore, &hit, &n);
    return PushResult(S, p, hit, n);
}

// ----------------------------------------------------------------------------
// Lua API: log, hash
// ----------------------------------------------------------------------------
static int LogText(lua_State *S, int level)
{
    int n = lua_gettop(S);                            // before luaL_buffinit, which may use a stack slot
    luaL_Buffer b;
    luaL_buffinit(S, &b);
    for (int i = 1; i <= n; i++) { if (i > 1) luaL_addchar(&b, ' '); luaL_tolstring(S, i, NULL); luaL_addvalue(&b); }
    luaL_pushresult(&b);
    lua_Debug ar;                                     // prefix with the calling script and line
    char where[128] = "";
    if (lua_getstack(S, 1, &ar) && lua_getinfo(S, "Sl", &ar) && ar.currentline > 0) snprintf(where, sizeof(where), "%s:%d: ", ar.short_src, ar.currentline);
    Script_Say(level, "%s%s", where, lua_tostring(S, -1));
    return 0;
}
static int LogInfo(lua_State *S) { return LogText(S, LOG_INFO); }
static int LogWarn(lua_State *S) { return LogText(S, LOG_WARNING); }

static int LuaHash(lua_State *S)          // hash(x, y): a number 0..1 that depends only on two integers
{
    double x = floor(luaL_checknumber(S, 1)), y = floor(luaL_checknumber(S, 2));
    lua_pushnumber(S, Hash2((int)(long long)fmod(x, 2147483647.0), (int)(long long)fmod(y, 2147483647.0)));
    return 1;
}

// ----------------------------------------------------------------------------
// Opening the API
// ----------------------------------------------------------------------------
static int NodeNewIndexBuild(lua_State *S)
{
    return luaL_error(S, "build scripts cannot change nodes (tried to set '%s')", luaL_checkstring(S, 2));
}

void Script_OpenNodeApi(lua_State *S, bool build)
{
    // vec3 / color / random
    if (luaL_loadbuffer(S, prelude, strlen(prelude), "=prelude") != LUA_OK) TraceLog(LOG_FATAL, "SCRIPT: %s", lua_tostring(S, -1));
    luaL_newmetatable(S, VEC3_MT);
    luaL_newmetatable(S, SCRIPT_COLOR_MT);
    lua_call(S, 2, 0);
    // nodes
    luaL_newmetatable(S, NODE_MT);
    static const luaL_Reg methods[] = {
        { "has", NodeHas }, { "add", NodeAdd }, { "remove", NodeRemove }, { "children", NodeChildren }, { "find", NodeFind },
        { "destroy", NodeDestroy }, { "exists", NodeExists }, { "world_position", NodeWorldPos },
        { "set_world_position", NodeSetWorldPos }, { "path_length", NodePathLength }, { "path_point", NodePathPoint },
        { "path_closest", NodePathClosest }, { NULL, NULL } };
    static const luaL_Reg readMethods[] = { { "has", NodeHas }, { "children", NodeChildren }, { "find", NodeFind }, { "exists", NodeExists },
        { "path_length", NodePathLength }, { "path_point", NodePathPoint }, { "path_closest", NodePathClosest }, { NULL, NULL } };
    if (build) luaL_newlib(S, readMethods); else luaL_newlib(S, methods);
    lua_pushcclosure(S, NodeIndex, 1);
    lua_setfield(S, -2, "__index");
    lua_pushcfunction(S, build ? NodeNewIndexBuild : NodeNewIndex); lua_setfield(S, -2, "__newindex");
    lua_pushcfunction(S, NodeEq); lua_setfield(S, -2, "__eq");
    lua_pushcfunction(S, NodeToString); lua_setfield(S, -2, "__tostring");
    lua_pop(S, 1);
    lua_register(S, "log", LogInfo);
    lua_register(S, "print", LogInfo);
    lua_register(S, "warn", LogWarn);
    lua_register(S, "hash", LuaHash);
    lua_register(S, "noise", LuaNoise);
    lua_register(S, "fbm", LuaFbm);
}

static int SceneSetLodBias(lua_State *S) { Scene_SetLodBias((float)luaL_checknumber(S, 1)); return 0; }
static int SceneLodBias(lua_State *S) { lua_pushnumber(S, Scene_LodBias()); return 1; }
static int SceneInstanceStats(lua_State *S)
{
    int g, n, d;
    Scene_InstanceStats(&g, &n, &d);
    lua_pushinteger(S, g); lua_pushinteger(S, n); lua_pushinteger(S, d);
    return 3;
}

void Script_OpenSceneApi(lua_State *S)
{
    static const luaL_Reg sceneFns[] = { { "find", SceneFind }, { "all", SceneAll }, { "create", SceneCreate }, { "instantiate", SceneInstantiate }, { "root", SceneRoot }, { "ground_height", SceneGround },
        { "ground_normal", SceneGroundNormal }, { "nearest_path", SceneNearestPath }, { "sync", SceneSync },
        { "set_lod_bias", SceneSetLodBias }, { "lod_bias", SceneLodBias }, { "instance_stats", SceneInstanceStats }, { NULL, NULL } };
    static const luaL_Reg collisionFns[] = { { "raycast", CollisionRaycast }, { "overlap_sphere", CollisionOverlap },
        { "push_sphere", CollisionPushSphere }, { "push_capsule", CollisionPushCapsule }, { NULL, NULL } };
    Script_SetFuncs(S, "scene", sceneFns);
    static const luaL_Reg layersFns[] = { { "index", LayersIndex }, { "name", LayersName }, { "mask", LayersMask }, { "collides", LayersCollides }, { NULL, NULL } };
    Script_SetFuncs(S, "collision", collisionFns);
    Script_SetFuncs(S, "layers", layersFns);
}
