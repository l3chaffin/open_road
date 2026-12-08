// Character test: collision layers from project.ini, physics shape casts and overlaps, the
// CharacterController (walls, steps, slopes, falling, ceilings, platforms, pushing), camera rigs
// (fixed, follow, blends, shake, lock-on) and their Lua tables.
#include "test.h"

static char logText[16384];
static int errors;
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    if (level >= LOG_ERROR) errors++;
    size_t n = strlen(logText);
    snprintf(logText + n, sizeof(logText) - n, "%s\n", t);
}

static bool Near(float a, float b, float e) { return fabsf(a - b) < e; }

static double LogNum(const char *key)
{
    const char *p = strstr(logText, key);
    return p ? strtod(p + strlen(key), NULL) : -999;
}

static int Box(const char *name, Vector3 pos, Vector3 size, int layer)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    ColliderData *c = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
    c->kind = COLLIDER_BOX;
    c->size = size;
    c->layer = layer;
    return id;
}

static int Character(const char *name, Vector3 pos)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    Obj_AddComp(o, COMP_CHARACTER);
    return id;
}

static void Run(int n) { for (int i = 0; i < n; i++) { Script_Update(1.0f/60, false); Scene_Sync(); } }

static void Fresh(void)
{
    Script_End();
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
}

static void Start(void) { Scene_Sync(); Script_Begin(); Run(2); }       // bodies exist after the first update

// Walks the character by step per frame for n frames (gravity included), returns where it ended
static Vector3 Walk(int id, Vector3 step, int n)
{
    for (int i = 0; i < n; i++) { Character_Move(id, step); Scene_Sync(); Script_Update(1.0f/60, false); Scene_Sync(); }
    return Scene_WorldPos(id);
}

int main(void)
{
    Test_Open("character_test");
    Script_SetLogFunc(LogCb);

    // ---- collision layers from project.ini ----
    char *ini = LoadFileText(Data_Path("project.ini"));
    CHECK(ini != NULL, "project.ini");
    char *orig = ini ? strdup(ini) : NULL;
    char text[16384];
    snprintf(text, sizeof(text), "%s\n[layers]\n1 = player\n2 = enemy\n3 = hitbox : enemy\n4 = debris : default\n", ini ? ini : "");
    UnloadFileText(ini);
    SaveFileText(Data_Path("project.ini"), text);
    char dir[PROJECT_DIR_MAX];
    snprintf(dir, sizeof(dir), "%s", Data_Dir());
    Project_Load(dir);
    CHECK(Project_LayerIndex("default") == 0 && Project_LayerIndex("enemy") == 2 && Project_LayerIndex("7") == 7 && Project_LayerIndex("nope") == -1, "layer names");
    CHECK(Project_LayerMask(3) == (1u << 2) && Project_LayerMask(1) == 0xFFFFFFFFu && Project_LayerMask(4) == 1u, "layer lists (%x %x)", Project_LayerMask(3), Project_LayerMask(4));

    // debris passes through the player layer, stops on the ground; a default box stops on the player box
    Fresh();
    Box("PlayerBox", (Vector3){ 0, 0.5f, 0 }, (Vector3){ 2, 1, 2 }, 1);
    Box("PlayerBox2", (Vector3){ 4, 0.5f, 0 }, (Vector3){ 2, 1, 2 }, 1);
    int debris = Box("Debris", (Vector3){ 0, 3, 0 }, (Vector3){ 0.5f, 0.5f, 0.5f }, 4);
    int crate = Box("Crate", (Vector3){ 4, 3, 0 }, (Vector3){ 0.5f, 0.5f, 0.5f }, 0);
    Obj_AddComp(Scene_Get(debris), COMP_RIGIDBODY);
    Obj_AddComp(Scene_Get(crate), COMP_RIGIDBODY);
    Start();
    Run(120);
    CHECK(Near(Scene_Get(debris)->pos.y, 0.25f, 0.06f), "debris fell through to the ground (y %.3f)", Scene_Get(debris)->pos.y);
    CHECK(Near(Scene_Get(crate)->pos.y, 1.25f, 0.06f), "crate rests on the box (y %.3f)", Scene_Get(crate)->pos.y);

    // ---- shape queries ----
    Fresh();
    int wall = Box("Wall", (Vector3){ 5, 1, 0 }, (Vector3){ 2, 2, 2 }, 2);
    int trig = Box("Trigger", (Vector3){ -5, 1, 0 }, (Vector3){ 2, 2, 2 }, 0);
    COLLIDER_DATA(Scene_Get(trig))->trigger = true;
    Start();
    CollisionHit h;
    QueryShape sphere = { .kind = QSHAPE_SPHERE, .radius = 0.5f };
    CHECK(Physics_ShapeCast(&sphere, (Vector3){ 0, 1, 0 }, (Vector3){ 10, 1, 0 }, 0, -1, &h) && h.id == wall && Near(h.distance, 3.5f, 0.03f) && Near(h.normal.x, -1, 0.01f),
          "sphere cast (id %d, %.3f)", h.id, h.distance);
    CHECK(!Physics_ShapeCast(&sphere, (Vector3){ 0, 1, 0 }, (Vector3){ 10, 1, 0 }, 1u << 1, -1, &h), "layer mask skips the wall");
    CHECK(!Physics_ShapeCast(&sphere, (Vector3){ 0, 1, 0 }, (Vector3){ 10, 1, 0 }, 0, wall, &h), "ignore skips the wall");
    QueryShape plank = { .kind = QSHAPE_BOX, .size = { 0.2f, 0.2f, 4 }, .rotation = { 0, 90, 0 } };     // 4 long along X once turned
    CHECK(Physics_ShapeCast(&plank, (Vector3){ 0, 1, 0 }, (Vector3){ 10, 1, 0 }, 0, -1, &h) && Near(h.distance, 2, 0.03f), "turned box cast (%.3f)", h.distance);
    QueryShape lying = { .kind = QSHAPE_CAPSULE, .radius = 0.2f, .height = 3, .rotation = { 0, 0, 90 } };   // along X
    CHECK(Physics_ShapeCast(&lying, (Vector3){ 0, 1, 0 }, (Vector3){ 10, 1, 0 }, 0, -1, &h) && Near(h.distance, 2.5f, 0.03f), "lying capsule cast (%.3f)", h.distance);
    int ids[16];
    QueryShape cube = { .kind = QSHAPE_BOX, .size = { 1, 1, 1 } };
    int n = Physics_Overlap(&cube, (Vector3){ 4.2f, 1, 0 }, 0, -1, ids, 16);
    CHECK(n == 1 && ids[0] == wall, "overlap box (%d)", n);
    CHECK(Physics_Overlap(&sphere, (Vector3){ 0, 1.5f, 0 }, 0, -1, ids, 16) == 0, "overlap nothing");
    n = Physics_Overlap(&sphere, (Vector3){ 0, 0.3f, 0 }, 0, -1, ids, 16);
    CHECK(n == 1 && ids[0] == -1, "overlap the ground (%d, %d)", n, n ? ids[0] : 0);
    CHECK(Physics_Overlap(&sphere, (Vector3){ -5, 1, 0 }, 0, -1, ids, 16) == 0, "triggers are not found");
    Ray ray = { { 0, 1, 0 }, { 1, 0, 0 } };
    CHECK(Physics_RaycastEx(ray, 20, 0, -1, &h) && h.id == wall && !Physics_RaycastEx(ray, 20, 0, wall, &h), "raycast ignore");

    // ---- character: walls ----
    Fresh();
    Box("Wall", (Vector3){ 5, 1, 0 }, (Vector3){ 2, 2, 4 }, 0);
    int ch = Character("Hero", (Vector3){ 0, 0, 0 });
    Start();
    CHECK(Physics_HasBody(ch), "the character is a body");
    Vector3 p = Walk(ch, (Vector3){ 0.1f, -0.1f, 0 }, 60);
    CHECK(Near(p.x, 3.65f, 0.05f) && Near(p.y, 0, 0.03f), "stops at the wall (%.3f %.3f)", p.x, p.y);
    CHECK(Character_Grounded(ch) && Near(Character_GroundNormal(ch).y, 1, 0.01f) && Character_HitWall(ch), "grounded against a wall");
    p = Walk(ch, (Vector3){ 0.1f, -0.1f, 0.1f }, 20);
    CHECK(Near(p.x, 3.65f, 0.05f) && p.z > 1.5f, "slides along it (%.3f %.3f)", p.x, p.z);
    CHECK(Physics_RaycastEx((Ray){ { p.x, 1, -5 }, { 0, 0, 1 } }, 20, 0, -1, &h) && h.id == ch, "raycasts find the capsule (id %d)", h.id);

    // ---- steps ----
    Fresh();
    Box("Step", (Vector3){ 3, 0.125f, 0 }, (Vector3){ 2, 0.25f, 4 }, 0);
    Box("Ledge", (Vector3){ 3, 0.3f, 6 }, (Vector3){ 2, 0.6f, 4 }, 0);
    int lo = Character("Low", (Vector3){ 0, 0, 0 }), hi = Character("High", (Vector3){ 0, 0, 6 });
    Start();
    p = Walk(lo, (Vector3){ 0.05f, -0.1f, 0 }, 60);
    CHECK(p.x > 2.5f && Near(p.y, 0.25f, 0.03f) && Character_Grounded(lo), "climbs a 0.25 step (%.3f %.3f)", p.x, p.y);
    p = Walk(hi, (Vector3){ 0.05f, -0.1f, 0 }, 60);
    CHECK(p.x < 1.7f && Near(p.y, 0, 0.03f), "a 0.6 ledge blocks (%.3f %.3f)", p.x, p.y);
    p = Walk(lo, (Vector3){ 0.05f, -0.1f, 0 }, 60);
    CHECK(p.x > 4.5f && Near(p.y, 0, 0.03f) && Character_Grounded(lo), "steps down off it (%.3f %.3f)", p.x, p.y);

    // ---- slopes ----
    Fresh();
    int ramp = Box("Ramp", (Vector3){ 4, 0, 0 }, (Vector3){ 6, 0.2f, 4 }, 0);
    Scene_Get(ramp)->rot.z = 20;
    int cliff = Box("Cliff", (Vector3){ 4, 0, 8 }, (Vector3){ 6, 0.2f, 4 }, 0);
    Scene_Get(cliff)->rot.z = 65;
    int up = Character("Up", (Vector3){ 0, 0, 0 }), stuck = Character("Stuck", (Vector3){ 0, 0, 8 });
    Start();
    p = Walk(up, (Vector3){ 0.06f, -0.15f, 0 }, 80);
    float surface = (p.x - 4)*tanf(20*DEG2RAD) + 0.1f/cosf(20*DEG2RAD);
    CHECK(p.x > 4 && Near(p.y, surface, 0.04f) && Character_Grounded(up) && Near(Character_GroundNormal(up).y, cosf(20*DEG2RAD), 0.01f),
          "walks up a 20 degree ramp (%.3f %.3f / %.3f n %.3f)", p.x, p.y, surface, Character_GroundNormal(up).y);
    p = Walk(stuck, (Vector3){ 0.06f, -0.15f, 0 }, 80);
    CHECK(p.y < 0.35f, "a 65 degree slope is a wall (%.3f %.3f)", p.x, p.y);
    p = Walk(up, (Vector3){ 0, -0.15f, 0 }, 30);
    Vector3 q = Scene_WorldPos(up);
    CHECK(Character_Grounded(up) && Near(q.x, p.x, 0.01f), "stands still on the ramp (%.3f)", q.x - p.x);

    // ---- falling, ceilings ----
    Fresh();
    Box("Roof", (Vector3){ 6, 2.25f, 0 }, (Vector3){ 3, 0.5f, 3 }, 0);
    int faller = Character("Faller", (Vector3){ 0, 3, 0 }), jumper = Character("Jumper", (Vector3){ 6, 0, 0 });
    Start();
    Walk(faller, (Vector3){ 0, 0, 0 }, 1);
    CHECK(!Character_Grounded(faller), "in the air");
    p = Walk(faller, (Vector3){ 0, -0.1f, 0 }, 50);
    CHECK(Near(p.y, 0, 0.03f) && Character_Grounded(faller), "lands (%.3f)", p.y);
    Walk(jumper, (Vector3){ 0, -0.1f, 0 }, 2);
    bool bumped = false;
    for (int i = 0; i < 10; i++) { Walk(jumper, (Vector3){ 0, 0.1f, 0 }, 1); bumped |= Character_HitCeiling(jumper); }
    p = Scene_WorldPos(jumper);
    CHECK(bumped && p.y < 0.21f && !Character_Grounded(jumper), "bumps its head (%.3f)", p.y);

    // ---- moving platforms, pushing ----
    Fresh();
    int lift = Box("Lift", (Vector3){ 0, 0.5f, 10 }, (Vector3){ 3, 1, 3 }, 0);
    int rider = Character("Rider", (Vector3){ 0, 1, 10 });
    int push = Box("Pushed", (Vector3){ 2, 0.5f, -10 }, (Vector3){ 1, 1, 1 }, 0);
    Obj_AddComp(Scene_Get(push), COMP_RIGIDBODY);
    int pusher = Character("Pusher", (Vector3){ 0, 0, -10 });
    Start();
    Walk(rider, (Vector3){ 0, -0.1f, 0 }, 3);
    CHECK(Character_Grounded(rider) && Character_Ground(rider) == lift, "stands on the lift (%d)", Character_Ground(rider));
    for (int i = 0; i < 30; i++)
    {
        Scene_Get(lift)->pos.x += 0.05f;
        Scene_Get(lift)->pos.y += 0.02f;
        Scene_Sync();
        Walk(rider, (Vector3){ 0, -0.1f, 0 }, 1);
    }
    p = Scene_WorldPos(rider);
    CHECK(p.x > 1.3f && p.y > 1.4f && Character_Grounded(rider), "rides it (%.3f %.3f)", p.x, p.y);
    Walk(pusher, (Vector3){ 0.06f, -0.1f, 0 }, 60);
    CHECK(Scene_Get(push)->pos.x > 2.5f, "shoves a dynamic box (x %.3f)", Scene_Get(push)->pos.x);

    // ---- camera rigs ----
    Fresh();
    int camA = Scene_Create(CLS_CAMERA, Scene_Root()), camB = Scene_Create(CLS_CAMERA, Scene_Root());
    CHECK(CAMERA_RIG_DATA(Scene_Get(camA)) && CAMERA_RIG_DATA(Scene_Get(camA))->fov == 60, "Camera class");
    Scene_Get(camA)->pos = (Vector3){ 0, 5, -10 };
    Scene_Get(camB)->pos = (Vector3){ 10, 5, -10 };
    CAMERA_RIG_DATA(Scene_Get(camB))->startActive = true;
    CAMERA_RIG_DATA(Scene_Get(camB))->fov = 40;
    int hero = Character("Hero", (Vector3){ 0, 0, 0 });
    Start();
    Camera3D host = { .position = { 0, 10, 0 }, .target = { 0, 0, 1 }, .up = { 0, 1, 0 }, .fovy = 70 };
    Camera3D c = host;
    Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(Camera_Active() == camB && Near(c.position.x, 10, 0.001f) && Near(c.fovy, 40, 0.01f) && Near(c.target.z, -9, 0.01f), "start active (%.2f %.2f)", c.position.x, c.target.z);
    Camera_Activate(camA, 1.0f, NULL);
    for (int i = 0; i < 30; i++) { c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c); }
    CHECK(Camera_Blending() && c.position.x > 2 && c.position.x < 8, "blending (%.2f)", c.position.x);
    for (int i = 0; i < 40; i++) { c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c); }
    CHECK(!Camera_Blending() && Near(c.position.x, 0, 0.001f) && Near(c.fovy, 60, 0.01f), "blended (%.3f)", c.position.x);
    Camera_Activate(-1, 0, NULL);
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(Camera_Active() == -1 && Vector3Equals(c.position, host.position), "back to the host camera");
    // follow: behind the target in its frame, turning with it
    CameraRigData *fd = CAMERA_RIG_DATA(Scene_Get(camA));
    fd->mode = CAMRIG_FOLLOW; fd->offset = (Vector3){ 1, 2, -5 }; fd->lag = 0; fd->collide = false;
    snprintf(fd->target, OBJ_NAME, "Hero");
    Camera_Activate(camA, 0, NULL);
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(Vector3Distance(c.position, (Vector3){ -1, 2, -5 }) < 0.01f && Near(c.target.y, 1.5f, 0.01f), "follow (%.2f %.2f %.2f)", c.position.x, c.position.y, c.position.z);
    Scene_Get(hero)->rot.y = 90;
    Scene_Sync();
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(Vector3Distance(c.position, (Vector3){ -5, 2, 1 }) < 0.01f, "follow turns (%.2f %.2f %.2f)", c.position.x, c.position.y, c.position.z);
    // lock-on: behind the hero facing the locked node, looking between them
    int foe = Box("Foe", (Vector3){ 0, 0, 10 }, (Vector3){ 1, 1, 1 }, 0);
    Scene_Sync();
    Camera_LockOn(foe);
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(Camera_LockTarget() == foe && Vector3Distance(c.position, (Vector3){ -1, 2, -5 }) < 0.01f && c.target.z > 2, "lock-on (%.2f %.2f / %.2f)", c.position.x, c.position.z, c.target.z);
    Camera_LockOn(-1);
    // collide: a wall between the camera and the hero pulls it in
    Scene_Get(hero)->rot.y = 0;
    Box("Screen", (Vector3){ 0, 1.5f, -3 }, (Vector3){ 6, 4, 0.5f }, 0);
    fd->collide = true;
    Scene_Sync();
    Run(2);
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    CHECK(c.position.z > -2.8f, "kept in front of the wall (z %.2f)", c.position.z);
    // shake: the view wobbles, then settles
    fd->collide = false;
    c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c);
    Vector3 calm = c.target;
    Camera_Shake(6, 0.5f, 15);
    float most = 0;
    for (int i = 0; i < 20; i++) { c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c); most = fmaxf(most, Vector3Distance(c.target, calm)); }
    CHECK(most > 0.05f, "shakes (%.3f)", most);
    for (int i = 0; i < 20; i++) { c = host; Camera_Update(1.0f/60, (Vector2){ 0 }, &c); }
    CHECK(Vector3Distance(c.target, calm) < 0.001f && Near(c.up.y, 1, 0.0001f), "settles");

    // ---- Lua: character, layers, physics queries, camera ----
    Fresh();
    Box("Wall", (Vector3){ 5, 1, 0 }, (Vector3){ 2, 2, 2 }, 2);
    int luaCam = Scene_Create(CLS_CAMERA, Scene_Root());
    snprintf(Scene_Get(luaCam)->name, OBJ_NAME, "Cam");
    SaveFileText(Data_Path("scripts/char_t.lua"),
        "function on_start(self) self.n = 0 end\n"
        "function on_update(self, dt)\n"
        "  character.move(self.node, vec3(0.05, -0.1, 0))\n"
        "  self.n = self.n + 1\n"
        "  if self.n == 30 then\n"
        "    log('CHAR grounded=' .. tostring(character.grounded(self.node)) .. ' x=' .. self.node.position.x)\n"
        "    log('LAYER enemy=' .. layers.index('enemy') .. ' mask=' .. layers.mask('enemy', 'player') .. ' hits=' .. tostring(layers.collides('hitbox', 'player')))\n"
        "    local hits = physics.overlap_box(vec3(5, 1, 0), vec3(1, 1, 1), { layers = 'enemy' })\n"
        "    log('OVERLAP n=' .. #hits)\n"
        "    local h = physics.sphere_cast(vec3(0, 1, 0), vec3(10, 1, 0), 0.5, { layers = { 'enemy' } })\n"
        "    log('CAST d=' .. (h and h.distance or -1))\n"
        "    local m = physics.capsule_cast(vec3(0, 1, 0), vec3(10, 1, 0), 0.3, 1.5, { ignore = self.node })\n"
        "    log('CAPSULE d=' .. (m and m.distance or -1))\n"
        "    camera.activate(scene.find('Cam'), 0.5, 'smooth')\n"
        "    camera.shake(2)\n"
        "    log('CAM ok=' .. tostring(camera.active() == scene.find('Cam')) .. ' blend=' .. tostring(camera.blending()))\n"
        "  end\n"
        "end\n");
    int luaHero = Character("LuaHero", (Vector3){ 0, 0, 0 });
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(luaHero), COMP_SCRIPT))->path, OBJ_NAME, "scripts/char_t.lua");
    logText[0] = 0;
    Start();
    Run(40);
    CHECK(strstr(logText, "CHAR grounded=true") != NULL && Near((float)LogNum(" x="), 1.4f, 0.15f), "lua character (%.3f)", LogNum(" x="));
    CHECK(LogNum("LAYER enemy=") == 2 && LogNum(" mask=") == 6 && strstr(logText, "hits=false") != NULL, "lua layers");
    CHECK(LogNum("OVERLAP n=") == 1 && Near((float)LogNum("CAST d="), 3.5f, 0.05f), "lua queries (%.3f)", LogNum("CAST d="));
    CHECK(Near((float)LogNum("CAPSULE d="), 3.7f, 0.2f), "lua capsule cast (%.3f)", LogNum("CAPSULE d="));
    CHECK(strstr(logText, "CAM ok=true") != NULL, "lua camera");
    Script_End();
    CHECK(Camera_Active() == -1, "the session's end resets the camera");
    remove(Data_Path("scripts/char_t.lua"));

    if (orig) { SaveFileText(Data_Path("project.ini"), orig); free(orig); }
    Project_Load(dir);
    CHECK(errors == 0, "no errors logged (%d)", errors);
    return Test_Close("character_test");
}
