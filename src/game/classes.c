// Game components and classes, the default prefabs and the default world.
// The game registers only what the engine cannot express: the world singletons (environment,
// terrain, road) and a few components (Prop, Character, Car). Scenery, the player and the car are
// prefabs made of the engine's basic nodes (Node3D, Model, Shape, Light, ProceduralMesh); rocks and
// flowers are ProceduralMesh nodes whose geometry comes from scripts/rock.lua and scripts/flowers.lua.
#include "game.h"

// ----------------------------------------------------------------------------
// Properties
// ----------------------------------------------------------------------------
#define PF(T, k, l, f, mn, mx, st) { k, l, PT_FLOAT, PROP_OFFSET(T, f), mn, mx, st, NULL, 0, 0 }
#define PI_(T, k, l, f, mn, mx)    { k, l, PT_INT, PROP_OFFSET(T, f), mn, mx, 1, NULL, 0, 0 }
#define PB(T, k, l, f)             { k, l, PT_BOOL, PROP_OFFSET(T, f), 0, 0, 0, NULL, 0, 0 }
#define PC(T, k, l, f)             { k, l, PT_COLOR, PROP_OFFSET(T, f), 0, 0, 0, NULL, 0, 0 }
// Runtime properties: set by scripts while playing; not saved, not shown in the Inspector
#define RF(T, k, f) { k, k, PT_FLOAT, PROP_OFFSET(T, f), 0, 0, 0, NULL, 0, PROP_RUNTIME }
#define RB(T, k, f) { k, k, PT_BOOL, PROP_OFFSET(T, f), 0, 0, 0, NULL, 0, PROP_RUNTIME }
#define CNT(a) (int)(sizeof(a)/sizeof(a[0]))

static const PropDesc propsEnv[] = {
    PF(EnvData, "start_hour", "Start Hour", startHour, 0, 24, 0.05f), PF(EnvData, "day_minutes", "Day Length (min)", dayMinutes, 0.5f, 120, 0.1f),
    PB(EnvData, "time_flows", "Time Flows", timeFlows), PF(EnvData, "fog_density", "Fog Density", fogDensity, 0, 0.02f, 0.0001f),
    PF(EnvData, "sun_intensity", "Sun Intensity", sunIntensity, 0, 3, 0.01f), PF(EnvData, "ambient_intensity", "Ambient Intensity", ambientIntensity, 0, 3, 0.01f)
};
static const PropDesc propsProp[] = {
    PB(PropData, "snap_to_ground", "Snap To Ground", snap), PB(PropData, "cast_shadow", "Cast Shadow", castShadow),
};
static const PropDesc propsCharacter[] = {
    PF(CharacterData, "walk_speed", "Walk Speed", walkSpeed, 1, 20, 0.05f), PF(CharacterData, "run_speed", "Run Speed", runSpeed, 1, 40, 0.05f),
    PF(CharacterData, "jump_velocity", "Jump Velocity", jumpVel, 0, 30, 0.05f),
    PC(CharacterData, "skin", "Skin", skin), PC(CharacterData, "hair", "Hair", hair), PC(CharacterData, "shirt", "Shirt", shirt),
    PC(CharacterData, "shirt_stripe", "Shirt Stripe", shirtStripe), PC(CharacterData, "pants", "Pants", pants), PC(CharacterData, "shoes", "Shoes", shoes),
    RB(CharacterData, "airborne", airborne)
};
static const PropDesc propsCar[] = {
    PC(CarData, "paint", "Paint", paint), PF(CarData, "top_speed", "Top Speed (m/s)", topSpeed, 5, 120, 0.1f),
    PF(CarData, "acceleration", "Acceleration", accel, 1, 60, 0.1f), PF(CarData, "grip", "Tire Grip", grip, 0.5f, 30, 0.05f),
    PB(CarData, "headlights", "Headlights On", headlights),
    RF(CarData, "steer", steer), RF(CarData, "wheel_spin", wheelSpin), RF(CarData, "body_pitch", bodyPitch), RF(CarData, "body_roll", bodyRoll),
    RF(CarData, "susp_y", suspY), RF(CarData, "speed", speed), RB(CarData, "braking", braking), RB(CarData, "airborne", airborne),
    RB(CarData, "driven", driven)
};

// ----------------------------------------------------------------------------
// Component defaults (the data starts zeroed)
// ----------------------------------------------------------------------------
static void EnvDefaults(void *d)
{
    *(EnvData *)d = (EnvData){ .startHour = 16.3f, .dayMinutes = 12, .fogDensity = 0.0021f, .sunIntensity = 1, .ambientIntensity = 1, .timeFlows = true };
}
static void PropDefaults(void *d) { *(PropData *)d = (PropData){ .snap = true, .castShadow = true }; }
static void CharacterDefaults(void *d)
{
    *(CharacterData *)d = (CharacterData){
        .skin = { 226, 178, 142, 255 }, .shirt = { 240, 100, 60, 255 }, .shirtStripe = { 255, 210, 80, 255 },
        .pants = { 50, 70, 130, 255 }, .shoes = { 245, 245, 245, 255 }, .hair = { 70, 45, 30, 255 },
        .walkSpeed = 4.5f, .runSpeed = 9.0f, .jumpVel = 7.5f };
}
static void CarDefaults(void *d) { *(CarData *)d = (CarData){ .paint = { 190, 18, 28, 255 }, .topSpeed = 50, .accel = 12.5f, .grip = 9, .headlights = true }; }

static bool PropSnaps(const void *d) { return ((const PropData *)d)->snap; }
static bool PropCastsShadow(const void *d) { return ((const PropData *)d)->castShadow; }
static bool AlwaysSnaps(const void *d) { (void)d; return true; }

static void TerrainDescribe(const Object *o, char *buf, int size)
{
    (void)o;
    snprintf(buf, size, "Size: %.0f x %.0f m, water at %.1f m\nGenerated procedurally (read-only).", WORLD_HALF*2, WORLD_HALF*2, WATER_LEVEL);
}
static void RoadDescribe(const Object *o, char *buf, int size)
{
    (void)o;
    snprintf(buf, size, "Length: %.0f m, width %.0f m\nGenerated procedurally (read-only).", World_RoadArc(World_RoadSamples() - 1), ROAD_HALF_WIDTH*2);
}

// ----------------------------------------------------------------------------
// Component table (registered in COMP_* order)
// ----------------------------------------------------------------------------
#define DATA(T, p) .size = sizeof(T), .props = p, .propCount = CNT(p)
static const ComponentInfo gameComponents[] = {
    { .name = "Environment", DATA(EnvData, propsEnv), .defaults = EnvDefaults,
      .desc = "Time of day, fog and lighting settings of the world." },
    { .name = "Prop", DATA(PropData, propsProp), .addable = true, .defaults = PropDefaults,
      .snapsToGround = PropSnaps, .castsShadow = PropCastsShadow,
      .desc = "Scenery: snaps to the ground and casts a shadow. Put it on the root of a scenery prefab, with a Collider if it should block movement." },
    { .name = "Character", DATA(CharacterData, propsCharacter), .addable = true, .defaults = CharacterDefaults, .snapsToGround = AlwaysSnaps,
      .draw = Character_Draw, .icon = "person", .usePickBox = true, .pickBox = { { -0.35f, 0, -0.3f }, { 0.35f, 1.9f, 0.3f } },
      .desc = "An animated person: looks and movement settings. A script moves the node (see scripts/player.lua)." },
    { .name = "Car", DATA(CarData, propsCar), .addable = true, .defaults = CarDefaults, .snapsToGround = AlwaysSnaps,
      .draw = Car_Draw, .icon = "car", .usePickBox = true, .pickBox = { { -1.0f, 0, -2.4f }, { 1.0f, 1.45f, 2.4f } },
      .desc = "A car: paint and handling. A script drives the node and sets its runtime state (see scripts/car.lua)." },
};
#undef DATA

// ----------------------------------------------------------------------------
// Class table: only the world's singletons. Not creatable: the default world has one of each.
// ----------------------------------------------------------------------------
static const int compsEnv[] = { COMP_ENVIRONMENT };
#define COMPS(a) .components = a, .componentCount = CNT(a)

static const ClassInfo gameClasses[] = {
    { .name = "WorldEnvironment", .icon = "sun", .parent = CLS_NODE, COMPS(compsEnv), .singleton = true,
      .desc = "Time of day, fog and lighting settings of the world." },
    { .name = "Terrain", .icon = "terrain", .parent = CLS_NODE, .singleton = true,
      .desc = "Procedurally generated heightmap terrain (read-only).", .describe = TerrainDescribe },
    { .name = "Road", .icon = "road", .parent = CLS_NODE, .singleton = true,
      .desc = "Procedurally generated looping road (read-only).", .describe = RoadDescribe },
};
#undef COMPS

const EnvData *Game_Environment(void)
{
    return ENV_DATA(Scene_Get(Scene_FindComp(COMP_ENVIRONMENT)));
}

void Classes_Register(void)
{
    if (Scene_ClassCount() > CLS_ENGINE_COUNT) return;     // already registered
    for (int i = 0; i < CNT(gameComponents); i++)
    {
        int id = Comp_Register(&gameComponents[i]);
        if (id != COMP_ENGINE_COUNT + i) TraceLog(LOG_FATAL, "GAME: component '%s' registered as %d", gameComponents[i].name, id);
    }
    for (int i = 0; i < CNT(gameClasses); i++)
    {
        int id = Scene_RegisterClass(&gameClasses[i]);
        if (id != CLS_ENGINE_COUNT + i) TraceLog(LOG_FATAL, "GAME: class '%s' registered as %d", gameClasses[i].name, id);
    }
    Scene_SetGroundFunc(World_Height);
    Scene_SetExtent(WORLD_HALF);
}

// ----------------------------------------------------------------------------
// Default prefabs (game_files/prefabs), written when missing. Each is built from basic nodes
// and saved with Prefab_Save. Edit them in the editor (or a text editor) to restyle the world.
// ----------------------------------------------------------------------------
#define PREFAB_PLAYER    "prefabs/player.prefab"
#define PREFAB_CAR       "prefabs/car.prefab"
#define PREFAB_WINDMILL  "prefabs/windmill.prefab"
#define PREFAB_CRATE     "prefabs/crate.prefab"
#define PREFAB_PINE      "prefabs/pine_tree.prefab"
#define PREFAB_BROADLEAF "prefabs/broadleaf_tree.prefab"
#define PREFAB_BUSH      "prefabs/bush.prefab"
#define PREFAB_ROCK      "prefabs/rock.prefab"
#define PREFAB_FLOWERS   "prefabs/flowers.prefab"
#define PREFAB_HOUSE     "prefabs/house.prefab"
#define PREFAB_LAMP      "prefabs/street_lamp.prefab"

static const char *const defaultPrefabs[] = {
    PREFAB_PLAYER, PREFAB_CAR, PREFAB_WINDMILL, PREFAB_CRATE, PREFAB_PINE, PREFAB_BROADLEAF,
    PREFAB_BUSH, PREFAB_ROCK, PREFAB_FLOWERS, PREFAB_HOUSE, PREFAB_LAMP
};

static Object *MakeNamed(int cls, int parent, const char *name)
{
    Object *o = Scene_Get(Scene_Create(cls, parent));
    if (o) snprintf(o->name, OBJ_NAME, "%s", name);
    return o;
}

static void SetScript(Object *o, const char *path)
{
    ScriptData *s = (ScriptData *)Obj_AddComp(o, COMP_SCRIPT);
    if (s) snprintf(s->path, OBJ_NAME, "%s", path);
}

static Object *MakeModelNode(int parent, const char *name, const char *file)
{
    Object *o = MakeNamed(CLS_MODEL, parent, name);
    snprintf(MODEL_DATA(o)->path, OBJ_NAME, "%s", file);
    return o;
}

// A prefab root: a group with a Prop component (ground snap, shadow)
static Object *MakePropRoot(const char *name)
{
    Object *o = MakeNamed(CLS_NODE3D, -1, name);
    Obj_AddComp(o, COMP_PROP);
    return o;
}

// A procedural prefab root: a ProceduralMesh node whose build script makes the geometry, with a
// Prop component. The script's parameters (color, seed...) get its defaults; instances override them.
static Object *MakeProcRoot(const char *name, const char *script)
{
    Object *o = MakeNamed(CLS_PROC_MESH, -1, name);
    snprintf(PROC_MESH_DATA(o)->path, OBJ_NAME, "%s", script);
    Obj_AddComp(o, COMP_PROP);
    return o;
}

// An engine Collider on o: what blocks the player and the cars
static void AddCollider(Object *o, int kind, Vector3 center, Vector3 size)
{
    ColliderData *c = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
    if (c) { c->kind = kind; c->center = center; c->size = size; }
}

// A box collider around a model file's mesh
static void AddModelCollider(Object *o, const char *file)
{
    BoundingBox b = Res_Model(file)->bounds;
    AddCollider(o, COLLIDER_BOX, Vector3Scale(Vector3Add(b.min, b.max), 0.5f), Vector3Subtract(b.max, b.min));
}

// A Shape child: kind, center, size and color (rotation in degrees around Y)
static Object *MakeShape(Object *parent, const char *name, int kind, Vector3 pos, Vector3 size, Color c)
{
    Object *o = MakeNamed(CLS_SHAPE, parent->id, name);
    o->pos = pos;
    ShapeData *s = SHAPE_DATA(o);
    s->kind = kind; s->size = size; s->color = c;
    return o;
}

static Object *BuildPrefab(const char *path)
{
    Object *o = NULL;
    if (strcmp(path, PREFAB_PLAYER) == 0)
    {
        o = MakeNamed(CLS_NODE3D, -1, "Player");
        Obj_AddComp(o, COMP_CHARACTER);
        SetScript(o, "scripts/player.lua");
    }
    else if (strcmp(path, PREFAB_CAR) == 0)
    {
        o = MakeNamed(CLS_NODE3D, -1, "Car");
        Obj_AddComp(o, COMP_CAR);
        SetScript(o, "scripts/car.lua");
        AddCollider(o, COLLIDER_BOX, (Vector3){ 0, 0.75f, 0 }, (Vector3){ 1.9f, 1.5f, 4.64f });   // the body; car.lua ignores its own
    }
    else if (strcmp(path, PREFAB_WINDMILL) == 0)
    {
        o = MakeModelNode(-1, "Windmill", "models/windmill_body.glb");
        Obj_AddComp(o, COMP_PROP);
        BoundingBox b = Res_Model("models/windmill_body.glb")->bounds;
        AddCollider(o, COLLIDER_CYLINDER, (Vector3){ 0, (b.min.y + b.max.y)*0.5f, 0 }, (Vector3){ 4.8f, b.max.y - b.min.y, 4.8f });
        // The sails turn (scripts/spin.lua) around the hub, as printed by tools/make_models.c
        Object *s = MakeModelNode(o->id, "Sails", "models/windmill_sails.glb");
        MODEL_DATA(s)->snap = false;                    // placed relative to the windmill, not the ground
        s->pos = (Vector3){ 0, 6.2f, 2.018f };
        s->rot.z = 20;
        SetScript(s, "scripts/spin.lua");
    }
    else if (strcmp(path, PREFAB_CRATE) == 0)
    {
        o = MakeModelNode(-1, "Crate", "models/crate.glb");
        Obj_AddComp(o, COMP_PROP);
        AddModelCollider(o, "models/crate.glb");       // a box: the player can stand on it
    }
    else if (strcmp(path, PREFAB_PINE) == 0)
    {
        Color trunk = { 110, 78, 50, 255 }, leaves = { 45, 122, 70, 255 };
        o = MakePropRoot("PineTree");
        AddCollider(o, COLLIDER_CYLINDER, (Vector3){ 0, 3.5f, 0 }, (Vector3){ 1.0f, 7, 1.0f });       // the trunk, up to the top
        MakeShape(o, "Trunk", SHAPE_CYLINDER, (Vector3){ 0, 0.9f, 0 }, (Vector3){ 0.56f, 2.4f, 0.56f }, trunk);
        MakeShape(o, "Leaves1", SHAPE_CONE, (Vector3){ 0, 3.2f, 0 }, (Vector3){ 4.8f, 3.2f, 4.8f }, leaves);
        MakeShape(o, "Leaves2", SHAPE_CONE, (Vector3){ 0, 4.55f, 0 }, (Vector3){ 3.6f, 2.7f, 3.6f }, LerpColor(leaves, WHITE, 0.06f));
        MakeShape(o, "Leaves3", SHAPE_CONE, (Vector3){ 0, 5.9f, 0 }, (Vector3){ 2.4f, 2.2f, 2.4f }, LerpColor(leaves, WHITE, 0.12f));
    }
    else if (strcmp(path, PREFAB_BROADLEAF) == 0)
    {
        Color trunk = { 110, 78, 50, 255 }, leaves = { 70, 155, 60, 255 };
        o = MakePropRoot("BroadleafTree");
        AddCollider(o, COLLIDER_CYLINDER, (Vector3){ 0, 3.25f, 0 }, (Vector3){ 1.1f, 6.5f, 1.1f });
        MakeShape(o, "Trunk", SHAPE_CYLINDER, (Vector3){ 0, 1.5f, 0 }, (Vector3){ 0.64f, 3.6f, 0.64f }, trunk);
        MakeShape(o, "Leaves1", SHAPE_LOW_SPHERE, (Vector3){ 0, 4.2f, 0 }, (Vector3){ 4.6f, 3.9f, 4.6f }, leaves);
        MakeShape(o, "Leaves2", SHAPE_LOW_SPHERE, (Vector3){ 1.2f, 4.6f, 0.3f }, (Vector3){ 3.4f, 2.9f, 3.4f }, LerpColor(leaves, WHITE, 0.08f));
        MakeShape(o, "Leaves3", SHAPE_LOW_SPHERE, (Vector3){ -0.8f, 4.0f, 1.0f }, (Vector3){ 3.0f, 2.55f, 3.0f }, LerpColor(leaves, BLACK, 0.08f));
        MakeShape(o, "Leaves4", SHAPE_LOW_SPHERE, (Vector3){ -0.5f, 4.8f, -1.1f }, (Vector3){ 3.2f, 2.7f, 3.2f }, LerpColor(leaves, WHITE, 0.14f));
    }
    else if (strcmp(path, PREFAB_BUSH) == 0)
    {
        Color c = { 70, 150, 60, 255 };
        o = MakePropRoot("Bush");                      // no collider: the player walks through bushes
        MakeShape(o, "Leaves1", SHAPE_LOW_SPHERE, (Vector3){ 0.3f, 0.4f, 0.2f }, (Vector3){ 1.6f, 1.28f, 1.6f }, c);
        MakeShape(o, "Leaves2", SHAPE_LOW_SPHERE, (Vector3){ -0.45f, 0.32f, 0.1f }, (Vector3){ 1.3f, 1.04f, 1.3f }, LerpColor(c, WHITE, 0.1f));
        MakeShape(o, "Leaves3", SHAPE_LOW_SPHERE, (Vector3){ 0, 0.3f, -0.5f }, (Vector3){ 1.2f, 0.96f, 1.2f }, LerpColor(c, BLACK, 0.08f));
    }
    else if (strcmp(path, PREFAB_ROCK) == 0)
    {
        o = MakeProcRoot("Rock", "scripts/rock.lua");
        AddCollider(o, COLLIDER_SPHERE, (Vector3){ 0 }, (Vector3){ 1.9f, 1.9f, 1.9f });
    }
    else if (strcmp(path, PREFAB_FLOWERS) == 0)
    {
        o = MakeProcRoot("Flowers", "scripts/flowers.lua");
        PROC_MESH_DATA(o)->castShadow = false;
    }
    else if (strcmp(path, PREFAB_HOUSE) == 0)
    {
        // 7 x 6 m with 3.6 m walls; the walls reach 2 m into the ground for slopes. Front door at +Z.
        o = MakePropRoot("House");
        AddCollider(o, COLLIDER_BOX, (Vector3){ 0, 2, 0 }, (Vector3){ 7, 8, 6 });     // walls and roof, from 2 m below ground
        MakeShape(o, "Walls", SHAPE_BOX, (Vector3){ 0, 0.8f, 0 }, (Vector3){ 7, 5.6f, 6 }, (Color){ 250, 220, 90, 255 });
        MakeShape(o, "Roof", SHAPE_PYRAMID, (Vector3){ 0, 4.75f, 0 }, (Vector3){ 7.72f, 2.4f, 6.62f }, (Color){ 190, 55, 45, 255 });
        MakeShape(o, "Door", SHAPE_BOX, (Vector3){ 0, 1.05f, 3.02f }, (Vector3){ 1.1f, 2.1f, 0.12f }, (Color){ 110, 70, 45, 255 });
        MakeShape(o, "Chimney", SHAPE_BOX, (Vector3){ 1.75f, 4.6f, -0.9f }, (Vector3){ 0.7f, 2, 0.7f }, (Color){ 150, 90, 70, 255 });
        static const Vector3 wp[4] = { { -2.1f, 1.8f, 3.03f }, { 2.1f, 1.8f, 3.03f }, { -1.75f, 1.8f, -3.03f }, { 1.75f, 1.8f, -3.03f } };
        for (int k = 0; k < 4; k++)
        {
            Object *w = MakeShape(o, TextFormat("Window%d", k + 1), SHAPE_BOX, wp[k], (Vector3){ 1.2f, 1.0f, 0.08f }, (Color){ 120, 170, 210, 255 });
            SHAPE_DATA(w)->glow = 1.6f;                        // lit at night
            SHAPE_DATA(w)->glowColor = (Color){ 255, 184, 80, 255 };
        }
    }
    else if (strcmp(path, PREFAB_LAMP) == 0)
    {
        // A 7 m pole with a 2.6 m arm along +Z, and a spot light under the lamp head
        Color pole = { 70, 75, 85, 255 };
        o = MakePropRoot("StreetLamp");
        AddCollider(o, COLLIDER_CYLINDER, (Vector3){ 0, 3.5f, 0 }, (Vector3){ 0.6f, 7, 0.6f });       // the pole
        MakeShape(o, "Pole", SHAPE_CYLINDER, (Vector3){ 0, 3.3f, 0 }, (Vector3){ 0.26f, 7, 0.26f }, pole);
        MakeShape(o, "Base", SHAPE_CYLINDER, (Vector3){ 0, 0.1f, 0 }, (Vector3){ 0.5f, 0.6f, 0.5f }, pole);
        MakeShape(o, "Arm", SHAPE_BOX, (Vector3){ 0, 6.75f, 1.3f }, (Vector3){ 0.12f, 0.12f, 2.6f }, pole);
        MakeShape(o, "Head", SHAPE_BOX, (Vector3){ 0, 6.75f, 2.6f }, (Vector3){ 0.5f, 0.18f, 0.9f }, pole);
        Object *lens = MakeShape(o, "Lens", SHAPE_BOX, (Vector3){ 0, 6.64f, 2.6f }, (Vector3){ 0.45f, 0.08f, 0.45f }, (Color){ 255, 240, 200, 255 });
        SHAPE_DATA(lens)->glow = 4;
        SHAPE_DATA(lens)->glowColor = (Color){ 255, 180, 90, 255 };
        SHAPE_DATA(lens)->castShadow = false;
        Object *l = MakeNamed(CLS_LIGHT, o->id, "Light");
        l->pos = (Vector3){ 0, 6.55f, 2.6f };
        *LIGHT_DATA(l) = (LightData){ .color = { 255, 180, 90, 255 }, .intensity = 3, .range = 24, .spotAngle = 70, .nightOnly = true };
    }
    return o;
}

// Default prefabs written by older versions are renamed to .old and written again: those with the
// Prop component's removed collision_radius (collision is now an engine Collider), and rock and
// flowers prefabs from before they became ProceduralMesh nodes.
static bool IsOutdatedPrefab(const char *path, const char *full)
{
    char *text = LoadFileText(full);
    bool proc = strcmp(path, PREFAB_ROCK) == 0 || strcmp(path, PREFAB_FLOWERS) == 0;
    bool old = text && (strstr(text, "collision_radius") || (proc && !strstr(text, "ProceduralMesh")));
    UnloadFileText(text);
    if (old)
    {
        char backup[300];
        snprintf(backup, sizeof(backup), "%s.old", full);
        remove(backup);
        rename(full, backup);
        TraceLog(LOG_WARNING, "GAME: %s was written by an older version: kept as %s.old and written again", path, path);
    }
    return old;
}

void Classes_WriteDefaultPrefabs(void)
{
    bool cleared = false;
    for (int k = 0; k < CNT(defaultPrefabs); k++)
    {
        const char *full = TextFormat("%s/%s", DATA_DIR, defaultPrefabs[k]);
        if (FileExists(full) && !IsOutdatedPrefab(defaultPrefabs[k], full)) continue;
        Scene_Clear();                  // runs before a scene is loaded
        cleared = true;
        Object *o = BuildPrefab(defaultPrefabs[k]);
        if (o && Prefab_Save(o->id, defaultPrefabs[k])) TraceLog(LOG_INFO, "GAME: wrote %s/%s", DATA_DIR, defaultPrefabs[k]);
    }
    if (cleared) Scene_Clear();
}

// ----------------------------------------------------------------------------
// Default world: prefab instances. Each instance changes only what makes it different (its
// transform, a color, a seed); those values are saved in the scene as overrides.
// ----------------------------------------------------------------------------
static Object *Place(const char *prefab, int parent, const char *name)
{
    Object *o = Scene_Get(Prefab_Instantiate(prefab, parent));
    if (o && name) snprintf(o->name, OBJ_NAME, "%s", name);
    return o;
}

// The child of an instance with this name (a part from the prefab), or NULL
static Object *Part(const Object *root, const char *name)
{
    int kids[32], n = Scene_Children(root->id, kids, 32);
    for (int k = 0; k < n; k++) if (strcmp(Scene_Get(kids[k])->name, name) == 0) return Scene_Get(kids[k]);
    return NULL;
}

// Sets a property by key, such as a build script's parameter; false if the node has no such property of that type
static bool SetColorProp(Object *o, const char *key, Color c)
{
    const PropDesc *p = NULL;
    Color *v = (Color *)Obj_FindProp(o, key, &p);
    if (!v || p->type != PT_COLOR) return false;
    *v = c;
    return true;
}

static bool SetIntProp(Object *o, const char *key, int value)
{
    const PropDesc *p = NULL;
    int *v = (int *)Obj_FindProp(o, key, &p);
    if (!v || p->type != PT_INT) return false;
    *v = value;
    return true;
}

static void SetPartColor(const Object *root, const char *name, Color c)
{
    Object *p = Part(root, name);
    if (p && SHAPE_DATA(p)) SHAPE_DATA(p)->color = c;
}

// The parts named base1, base2... get color c, each a little lighter or darker
static void SetLeaves(const Object *root, Color c, int count, float vary, Rng *r)
{
    for (int k = 0; k < count; k++)
    {
        Color v = LerpColor(c, (Color){ 255, 255, 220, 255 }, RngF(r, 0, vary));
        SetPartColor(root, TextFormat("Leaves%d", k + 1), LerpColor(v, BLACK, RngF(r, 0, vary*0.6f)));
    }
}

static Vector2 RandomSpot(void)
{
    return (Vector2){ RandF(-WORLD_HALF + 20, WORLD_HALF - 20), RandF(-WORLD_HALF + 20, WORLD_HALF - 20) };
}

static void SpawnVehicleAndPlayer(int root)
{
    float yaw = 0;
    Vector3 start = World_RoadStart(&yaw);
    Object *car = Place(PREFAB_CAR, root, "Car");
    if (car)
    {
        float lift = 0;
        car->rot = Car_RestRotation(start.x, start.z, yaw, &lift);     // resting on its four wheels
        car->pos = (Vector3){ start.x, lift, start.z };
    }
    Vector3 fwd = { sinf(yaw), 0, cosf(yaw) }, left = { cosf(yaw), 0, -sinf(yaw) };
    Vector3 pp = Vector3Add(start, Vector3Add(Vector3Scale(left, 4.0f), Vector3Scale(fwd, -3.0f)));
    Object *pl = Place(PREFAB_PLAYER, root, "Player");
    if (pl)
    {
        pl->pos = (Vector3){ pp.x, 0, pp.z };
        pl->rot.y = yaw*RAD2DEG;
    }
}

static void ScatterTrees(int group)
{
    static const Color palette[] = {
        { 70, 155, 60, 255 }, { 130, 195, 60, 255 }, { 235, 135, 40, 255 }, { 210, 60, 50, 255 },
        { 245, 160, 200, 255 }, { 245, 205, 60, 255 }, { 160, 100, 185, 255 }, { 80, 170, 70, 255 }
    };
    Rng r = { 77 };
    int n = 0;
    for (int tries = 0; n < 520 && tries < 20000; tries++)
    {
        Vector2 p = RandomSpot();
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 6.0f, WATER_LEVEL + 0.8f, 0.82f)) continue;
        if (World_Fbm(p.x*0.012f + 9, p.y*0.012f + 4) < -0.15f && RandF(0, 1) < 0.8f) continue;
        bool pine = World_Height(p.x, p.y) > 16.0f || RandF(0, 1) < 0.35f;
        Object *o = Place(pine ? PREFAB_PINE : PREFAB_BROADLEAF, group, TextFormat("Tree%d", ++n));
        if (!o) break;
        float h = RandF(0.8f, 1.4f);
        o->pos = (Vector3){ p.x, 0, p.y };
        o->rot.y = RandF(0, 360);
        o->scale = (Vector3){ h, h, h };
        if (pine) SetLeaves(o, LerpColor((Color){ 30, 105, 60, 255 }, (Color){ 60, 140, 80, 255 }, RandF(0, 1)), 3, 0.12f, &r);
        else SetLeaves(o, palette[rand() % 8], 4, 0.18f, &r);
    }
}

static void ScatterRocks(int group)
{
    int n = 0;
    for (int tries = 0; n < 160 && tries < 5000; tries++)
    {
        Vector2 p = RandomSpot();
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 4.0f, WATER_LEVEL - 2.0f, 0.5f)) continue;
        float s = RandF(0.6f, 2.4f);
        Object *o = Place(PREFAB_ROCK, group, TextFormat("Rock%d", ++n));
        if (!o) break;
        o->pos = (Vector3){ p.x, 0.15f*s, p.y };
        o->rot = (Vector3){ RandF(-15, 15), RandF(0, 360), RandF(-15, 15) };
        o->scale = (Vector3){ s*RandF(0.9f, 1.3f), s*RandF(0.7f, 1.0f), s*RandF(0.9f, 1.2f) };
        SetColorProp(o, "color", LerpColor((Color){ 120, 116, 112, 255 }, (Color){ 165, 105, 75, 255 }, RandF(0, 1)));
        SetIntProp(o, "seed", rand() % 100000);         // a different boulder shape (parameters of scripts/rock.lua)
        if (s <= 1.0f) COLLIDER_DATA(o)->enabled = false;  // small rocks do not block (an override of the prefab)
    }
}

static void ScatterFlowersAndBushes(int gFlowers, int gBushes)
{
    static const Color flowers[] = { { 240, 60, 70, 255 }, { 255, 215, 40, 255 }, { 250, 250, 250, 255 },
                                     { 170, 90, 230, 255 }, { 70, 130, 245, 255 }, { 255, 120, 190, 255 }, { 255, 150, 40, 255 } };
    Rng r = { 99 };
    int n = 0;
    for (int tries = 0; n < 700 && tries < 20000; tries++)
    {
        Vector2 p = RandomSpot();
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 2.5f, WATER_LEVEL + 1.0f, 0.85f)) continue;
        Object *o = Place(PREFAB_FLOWERS, gFlowers, TextFormat("Flowers%d", ++n));
        if (!o) break;
        o->pos = (Vector3){ p.x, 0, p.y };
        SetColorProp(o, "color", flowers[rand() % 7]);  // parameters of scripts/flowers.lua
        SetIntProp(o, "count", 4 + rand() % 6);
        SetIntProp(o, "seed", rand() % 100000);         // a different layout
    }
    n = 0;
    for (int tries = 0; n < 260 && tries < 8000; tries++)
    {
        Vector2 p = RandomSpot();
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 3.5f, WATER_LEVEL + 0.8f, 0.8f)) continue;
        Object *o = Place(PREFAB_BUSH, gBushes, TextFormat("Bush%d", ++n));
        if (!o) break;
        float s = RandF(0.8f, 1.2f);
        o->pos = (Vector3){ p.x, 0, p.y };
        o->rot.y = RandF(0, 360);
        o->scale = (Vector3){ s, s*RandF(0.85f, 1.1f), s };
        SetLeaves(o, LerpColor((Color){ 50, 130, 60, 255 }, (Color){ 110, 170, 60, 255 }, RandF(0, 1)), 3, 0.15f, &r);
    }
}

// True if something that blocks movement already stands within its collider's reach + margin of p
// (the scene is not synced while the world is generated, so this reads the nodes directly)
static bool NearLargeProp(Vector2 p, float margin)
{
    for (int k = 0; k < Scene_Capacity(); k++)
    {
        Object *o = Scene_Get(k);
        const ColliderData *c = o ? COLLIDER_DATA(o) : NULL;
        if (!c || !c->enabled || c->trigger) continue;
        float reach = 0.5f*fmaxf(c->size.x, c->kind == COLLIDER_BOX ? c->size.z : c->size.x);
        float r = reach*fmaxf(o->scale.x, o->scale.z) + margin;
        if (Vector2Distance((Vector2){ o->pos.x, o->pos.z }, p) < r) return true;
    }
    return false;
}

// Invisible walls at the edges of the terrain: four Node3D nodes with only a box Collider
static void PlaceWorldEdges(int root)
{
    int g = MakeNamed(CLS_NODE3D, root, "WorldEdges")->id;
    float lim = WORLD_HALF - 5, len = 2*WORLD_HALF + 20;
    static const char *names[4] = { "EdgeNorth", "EdgeSouth", "EdgeEast", "EdgeWest" };
    for (int k = 0; k < 4; k++)
    {
        Object *o = MakeNamed(CLS_NODE3D, g, names[k]);
        float s = (k % 2) ? -1.0f : 1.0f;
        bool alongX = k < 2;
        o->pos = alongX ? (Vector3){ 0, 0, s*(lim + 5) } : (Vector3){ s*(lim + 5), 0, 0 };
        AddCollider(o, COLLIDER_BOX, (Vector3){ 0 }, alongX ? (Vector3){ len, 400, 10 } : (Vector3){ 10, 400, len });
    }
}

static void PlaceHouses(int group)
{
    static const Color walls[] = { { 80, 200, 200, 255 }, { 250, 130, 110, 255 }, { 250, 220, 90, 255 },
                                   { 190, 160, 230, 255 }, { 140, 220, 150, 255 }, { 250, 250, 245, 255 } };
    static const Color roofs[] = { { 190, 55, 45, 255 }, { 60, 80, 150, 255 }, { 120, 70, 50, 255 }, { 40, 120, 110, 255 } };
    int n = 0, RN = World_RoadSamples();
    for (int tries = 0; n < 14 && tries < 4000; tries++)
    {
        Vector2 t; Vector3 rp = World_RoadPoint(rand() % RN, &t);
        Vector2 r = { -t.y, t.x };
        float side = (rand() % 2) ? 1.0f : -1.0f;
        float off = RandF(ROAD_HALF_WIDTH + 13, ROAD_HALF_WIDTH + 22);
        Vector2 p = { rp.x + r.x*side*off, rp.z + r.y*side*off };
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 11, WATER_LEVEL + 1.5f, 0.9f) || NearLargeProp(p, 7)) continue;
        Object *o = Place(PREFAB_HOUSE, group, TextFormat("House%d", ++n));
        if (!o) break;
        o->pos = (Vector3){ p.x, 0, p.y };
        o->rot.y = atan2f(-side*r.x, -side*r.y)*RAD2DEG;            // front door to the road
        o->scale = (Vector3){ RandF(6, 9)/7.0f, RandF(3.2f, 4.2f)/3.6f, RandF(5, 7)/6.0f };   // the prefab is 7 x 3.6 x 6 m
        SetPartColor(o, "Walls", walls[rand() % 6]);
        SetPartColor(o, "Roof", roofs[rand() % 4]);
    }
}

static void PlaceStreetLamps(int group)
{
    int n = 0, RN = World_RoadSamples(), idx = 0;
    float total = World_RoadArc(RN - 1);
    for (float s = 0; s < total && n < 64; s += 34.0f)
    {
        while (idx < RN - 1 && World_RoadArc(idx) < s) idx++;
        Vector2 t; Vector3 rp = World_RoadPoint(idx, &t);
        Vector2 r = { -t.y, t.x };
        float side = (n % 2) ? 1.0f : -1.0f;
        Vector2 base = { rp.x + r.x*side*(ROAD_HALF_WIDTH + 1.8f), rp.z + r.y*side*(ROAD_HALF_WIDTH + 1.8f) };
        Object *o = Place(PREFAB_LAMP, group, TextFormat("StreetLamp%d", ++n));
        if (!o) break;
        o->pos = (Vector3){ base.x, 0, base.y };
        o->rot.y = atan2f(-r.x*side, -r.y*side)*RAD2DEG;            // the arm reaches over the road
    }
}

// A windmill on the highest flat spot near the road, crates by the car.
// The top crate overrides its prefab: no collision, and an added Script that makes it hop.
static void PlaceModels(int group)
{
    int RN = World_RoadSamples();
    Vector2 best = { 0 }; float bestH = -1e9f;
    for (int tries = 0, found = 0; found < 40 && tries < 4000; tries++)
    {
        Vector2 t; Vector3 rp = World_RoadPoint(rand() % RN, &t);
        float side = (rand() % 2) ? 1.0f : -1.0f, off = RandF(ROAD_HALF_WIDTH + 16, ROAD_HALF_WIDTH + 30);
        Vector2 p = { rp.x - t.y*side*off, rp.z + t.x*side*off };
        if (!World_FreeSpot(p.x, p.y, ROAD_HALF_WIDTH + 14, WATER_LEVEL + 2, 0.94f) || NearLargeProp(p, 9)) continue;
        found++;
        float h = World_Height(p.x, p.y);
        if (h > bestH) { bestH = h; best = p; }
    }
    Object *w = bestH > -1e9f ? Place(PREFAB_WINDMILL, group, "Windmill") : NULL;
    if (w)
    {
        w->pos = (Vector3){ best.x, 0, best.y };
        Vector3 rp = World_RoadPoint(0, NULL);
        float closest = 1e9f;
        for (int i = 0; i < RN; i += 4)     // sails face the nearest stretch of road
        {
            Vector3 q = World_RoadPoint(i, NULL);
            float d = Vector2Distance((Vector2){ q.x, q.z }, best);
            if (d < closest) { closest = d; rp = q; }
        }
        w->rot.y = atan2f(rp.x - best.x, rp.z - best.y)*RAD2DEG;
    }
    // Crates beside the road, a little ahead of the car
    float yaw = 0;
    Vector3 start = World_RoadStart(&yaw);
    Vector2 fwd = { sinf(yaw), cosf(yaw) }, left = { cosf(yaw), -sinf(yaw) };
    for (int attempt = 0; attempt < 6; attempt++)
    {
        float side = attempt % 2 ? -1.0f : 1.0f, ahead = 8.0f + (attempt/2)*6.0f;
        Vector2 c = { start.x + left.x*side*(ROAD_HALF_WIDTH + 3) + fwd.x*ahead, start.z + left.y*side*(ROAD_HALF_WIDTH + 3) + fwd.y*ahead };
        if (NearLargeProp(c, 2.5f) || World_Height(c.x, c.y) < WATER_LEVEL + 0.5f || World_RoadDistance(c.x, c.y) < ROAD_HALF_WIDTH + 1.5f) continue;
        static const Vector3 stack[3] = { { -0.6f, 0, 0 }, { 0.6f, 0, 0.1f }, { 0, 1, 0 } };
        for (int k = 0; k < 3; k++)
        {
            Vector2 p = { c.x + left.x*stack[k].x + fwd.x*stack[k].z, c.y + left.y*stack[k].x + fwd.y*stack[k].z };
            Object *o = Place(PREFAB_CRATE, group, TextFormat("Crate%d", k + 1));
            if (!o) break;
            o->pos = (Vector3){ p.x, stack[k].y, p.y };
            o->rot.y = yaw*RAD2DEG + (k == 2 ? 25.0f : k*6.0f);
            if (k == 2)
            {
                COLLIDER_DATA(o)->enabled = false;          // overrides: saved in the scene, not the prefab
                SetScript(o, "scripts/hop.lua");            // hops when the player comes close
            }
        }
        break;
    }
}

void Classes_GenerateDefault(void)
{
    // Load the prefabs first, so reading them cannot change the random numbers below
    Classes_WriteDefaultPrefabs();
    for (int k = 0; k < CNT(defaultPrefabs); k++) Prefab_Loaded(defaultPrefabs[k]);
    Scene_Clear();
    srand(1234);
    int root = MakeNamed(CLS_NODE3D, -1, "World")->id;
    MakeNamed(CLS_ENVIRONMENT, root, "Environment");
    MakeNamed(CLS_TERRAIN, root, "Terrain");
    MakeNamed(CLS_ROAD, root, "Road");
    SpawnVehicleAndPlayer(root);
    int gTrees = MakeNamed(CLS_NODE3D, root, "Trees")->id;
    int gRocks = MakeNamed(CLS_NODE3D, root, "Rocks")->id;
    int gFlowers = MakeNamed(CLS_NODE3D, root, "Flowers")->id;
    int gBushes = MakeNamed(CLS_NODE3D, root, "Bushes")->id;
    int gHouses = MakeNamed(CLS_NODE3D, root, "Houses")->id;
    int gLamps = MakeNamed(CLS_NODE3D, root, "StreetLamps")->id;
    int gModels = MakeNamed(CLS_NODE3D, root, "Models")->id;
    ScatterTrees(gTrees);
    ScatterRocks(gRocks);
    ScatterFlowersAndBushes(gFlowers, gBushes);
    PlaceHouses(gHouses);
    PlaceStreetLamps(gLamps);
    PlaceModels(gModels);
    PlaceWorldEdges(root);
}
