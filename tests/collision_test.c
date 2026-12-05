// Collision test: the Collider component and the queries. Raycasts against boxes, spheres and
// cylinders (distance, point, normal), rays that start inside, triggers, disabled and hidden
// colliders, layers, ignore (a node and its children), scale and rotation, sphere overlap,
// pushing a sphere and a capsule out, wireframes, Fit to Geometry, save/load, the Lua
// collision table, and the colliders of the default world.
#include "test.h"

static char logText[4096];
static void LogCb(int level, const char *t)
{
    printf("  [%s] %s\n", level == LOG_ERROR ? "ERR" : level == LOG_WARNING ? "WRN" : "inf", t);
    size_t n = strlen(logText);
    snprintf(logText + n, sizeof(logText) - n, "%s\n", t);
}

static int Find(const char *name) { for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && strcmp(Scene_Get(i)->name, name) == 0) return i; return -1; }

static bool Near(float a, float b) { return fabsf(a - b) < 0.01f; }
static bool NearV(Vector3 a, Vector3 b) { return Near(a.x, b.x) && Near(a.y, b.y) && Near(a.z, b.z); }

// A node with a collider: kind, local center and size
static int Make(const char *name, int parent, Vector3 pos, int kind, Vector3 center, Vector3 size)
{
    int id = Scene_Create(CLS_NODE3D, parent);
    Object *o = Scene_Get(id);
    snprintf(o->name, OBJ_NAME, "%s", name);
    o->pos = pos;
    ColliderData *c = (ColliderData *)Obj_AddComp(o, COMP_COLLIDER);
    c->kind = kind;
    c->center = center;
    c->size = size;
    return id;
}

static bool Cast(Vector3 from, Vector3 dir, float max, unsigned layers, int ignore, CollisionHit *h)
{
    *h = (CollisionHit){ .id = -1 };
    return Collision_Raycast((Ray){ from, dir }, max, layers, ignore, h);
}

// The number after `key ` in the script log
static double LogNum(const char *key)
{
    const char *p = strstr(logText, key);
    return p ? strtod(p + strlen(key), NULL) : -999;
}

static const char *probe =
    "function on_start(self)\n"
    "    local h = collision.raycast(vec3(0, 5, 0), vec3(0, -1, 0), 100)\n"
    "    log('ray', h and h.node.name or 'none', h and h.distance or -1)\n"
    "    log('normal_y', h and h.normal.y or 0, 'point_y', h and h.point.y or -1)\n"
    "    local skip = collision.raycast(vec3(140, 0, -10), vec3(0, 0, 1), 100, { ignore = scene.find('Parent') })\n"
    "    log('ignored', skip == nil)\n"
    "    local masked = collision.raycast(vec3(100, 0, -10), vec3(0, 0, 1), 100, { layers = 1 << 5 })\n"
    "    log('masked', masked and masked.node.name or 'none')\n"
    "    log('overlap', #collision.overlap_sphere(vec3(60, 0, 0), 0.5))\n"
    "    local p, hit, n = collision.push_sphere(vec3(0, 0.3, 0), 0.5)\n"
    "    log('sphere_y', p.y, hit)\n"
    "    local f, chit, cn = collision.push_capsule(vec3(0, -0.2, 0), 0.35, 1.8, { ignore = self.node })\n"
    "    log('capsule_y', f.y, 'cn_y', cn.y, chit)\n"
    "    local ok, err = pcall(collision.overlap_sphere, vec3(), 0)\n"
    "    log('bad_radius', ok, err)\n"
    "end\n";

int main(void)
{
    Test_Open("collision_test");
    Game_Init();
    Script_SetLogFunc(LogCb);
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);

    // Floor: top face at y = 0, x and z from -5 to 5
    int floor = Make("Floor", root, (Vector3){ 0, 0, 0 }, COLLIDER_BOX, (Vector3){ 0, -0.5f, 0 }, (Vector3){ 10, 1, 10 });
    int ball = Make("Ball", root, (Vector3){ 20, 2, 0 }, COLLIDER_SPHERE, (Vector3){ 0 }, (Vector3){ 2, 2, 2 });
    int post = Make("Post", root, (Vector3){ 40, 0, 0 }, COLLIDER_CYLINDER, (Vector3){ 0, 1.5f, 0 }, (Vector3){ 1, 3, 1 });
    int zone = Make("Zone", root, (Vector3){ 60, 0, 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 4, 4, 4 });
    COLLIDER_DATA(Scene_Get(zone))->trigger = true;
    int off = Make("Off", root, (Vector3){ 80, 0, 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 2, 2, 2 });
    COLLIDER_DATA(Scene_Get(off))->enabled = false;
    int l5 = Make("Layer5", root, (Vector3){ 100, 0, 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 2, 2, 2 });
    COLLIDER_DATA(Scene_Get(l5))->layer = 5;
    int scaled = Make("Scaled", root, (Vector3){ 120, 0, 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 1, 1, 1 });
    Scene_Get(scaled)->scale = (Vector3){ 2, 2, 2 };
    Scene_Get(scaled)->rot = (Vector3){ 0, 45, 0 };
    int parent = Scene_Create(CLS_NODE3D, root);
    snprintf(Scene_Get(parent)->name, OBJ_NAME, "Parent");
    Scene_Get(parent)->pos = (Vector3){ 140, 0, 0 };
    int kid = Make("Kid", parent, (Vector3){ 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 2, 2, 2 });
    int hidden = Make("Hidden", root, (Vector3){ 160, 0, 0 }, COLLIDER_BOX, (Vector3){ 0 }, (Vector3){ 2, 2, 2 });
    Scene_Get(hidden)->visible = false;
    Scene_Sync();

    // ---- the component ----
    CHECK(Collision_ColliderCount() == 7, "7 colliders (not the disabled or the hidden one), got %d", Collision_ColliderCount());
    char desc[256] = "";
    const ComponentInfo *ci = Comp_Info(COMP_COLLIDER);
    CHECK(ci && ci->addable && strcmp(ci->name, "Collider") == 0, "Collider is an addable engine component");
    if (ci) ci->describe(Scene_Get(zone), COLLIDER_DATA(Scene_Get(zone)), desc, sizeof(desc));
    CHECK(strstr(desc, "Trigger") != NULL, "describe: %s", desc);

    // ---- raycasts ----
    CollisionHit h;
    CHECK(Cast((Vector3){ 0, 5, 0 }, (Vector3){ 0, -1, 0 }, 100, 0, -1, &h) && h.id == floor, "ray hits the floor");
    CHECK(Near(h.distance, 5) && NearV(h.normal, (Vector3){ 0, 1, 0 }) && NearV(h.point, (Vector3){ 0, 0, 0 }),
          "floor: distance %.3f normal %.2f %.2f %.2f", h.distance, h.normal.x, h.normal.y, h.normal.z);
    CHECK(Cast((Vector3){ 0, 5, 0 }, (Vector3){ 0, -3, 0 }, 100, 0, -1, &h) && Near(h.distance, 5), "the direction need not be unit length");
    CHECK(!Cast((Vector3){ 0, 5, 0 }, (Vector3){ 0, -1, 0 }, 4, 0, -1, &h), "max distance");
    CHECK(!Cast((Vector3){ 0, -0.5f, 0 }, (Vector3){ 0, -1, 0 }, 100, 0, -1, &h), "a ray starting inside does not hit");
    CHECK(Cast((Vector3){ 20, 2, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h) && h.id == ball && Near(h.distance, 9) && NearV(h.normal, (Vector3){ 0, 0, -1 }),
          "sphere: distance %.3f", h.distance);
    CHECK(Cast((Vector3){ 40, 1, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h) && h.id == post && Near(h.distance, 9.5f) && NearV(h.normal, (Vector3){ 0, 0, -1 }),
          "cylinder side: distance %.3f", h.distance);
    CHECK(Cast((Vector3){ 40, 10, 0.2f }, (Vector3){ 0, -1, 0 }, 100, 0, -1, &h) && h.id == post && Near(h.distance, 7) && NearV(h.normal, (Vector3){ 0, 1, 0 }),
          "cylinder top: distance %.3f", h.distance);
    CHECK(!Cast((Vector3){ 40, 3.5f, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h), "a ray over the cylinder misses");
    CHECK(!Cast((Vector3){ 60, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h), "rays pass through triggers");
    CHECK(!Cast((Vector3){ 80, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h), "rays pass through disabled colliders");
    CHECK(!Cast((Vector3){ 160, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h), "rays pass through hidden nodes");

    // ---- layers and ignore ----
    CHECK(Cast((Vector3){ 100, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h) && h.id == l5, "layers 0 = every layer");
    CHECK(Cast((Vector3){ 100, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 1u << 5, -1, &h) && h.id == l5, "layer 5 in the mask");
    CHECK(!Cast((Vector3){ 100, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 1u << 0, -1, &h), "layer 5 not in the mask");
    CHECK(!Cast((Vector3){ 0, 5, 0 }, (Vector3){ 0, -1, 0 }, 100, 1u << 5, -1, &h), "the floor is on layer 0");
    CHECK(Cast((Vector3){ 140, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, -1, &h) && h.id == kid, "the child's collider");
    CHECK(!Cast((Vector3){ 140, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, parent, &h), "ignoring a node ignores its children");
    CHECK(!Cast((Vector3){ 140, 0, -10 }, (Vector3){ 0, 0, 1 }, 100, 0, kid, &h), "ignoring the node itself");

    // ---- scale and rotation: a 1 m box scaled 2x and turned 45 degrees ----
    CHECK(Cast((Vector3){ 120, 10, 0 }, (Vector3){ 0, -1, 0 }, 100, 0, -1, &h) && h.id == scaled && Near(h.distance, 9), "scaled top: %.3f", h.distance);
    CHECK(Cast((Vector3){ 110, 0, 0 }, (Vector3){ 1, 0, 0 }, 100, 0, -1, &h) && h.id == scaled && Near(h.distance, 10 - sqrtf(2)), "rotated corner: %.3f", h.distance);
    CHECK(Cast((Vector3){ 110, 0, 0.5f }, (Vector3){ 1, 0, 0 }, 100, 0, -1, &h) && fabsf(h.normal.x + 0.7071f) < 0.01f && fabsf(fabsf(h.normal.z) - 0.7071f) < 0.01f,
          "rotated face normal %.2f %.2f %.2f", h.normal.x, h.normal.y, h.normal.z);

    // ---- overlap ----
    int found[16];
    int n = Collision_OverlapSphere((Vector3){ 60, 0, 0 }, 0.5f, 0, -1, found, 16);
    CHECK(n == 1 && found[0] == zone, "overlap finds triggers (%d)", n);
    n = Collision_OverlapSphere((Vector3){ 20, 0.5f, 0 }, 0.6f, 0, -1, found, 16);
    CHECK(n == 1 && found[0] == ball, "overlap touches the sphere's surface (%d)", n);
    n = Collision_OverlapSphere((Vector3){ 20, 0.3f, 0 }, 0.6f, 0, -1, found, 16);
    CHECK(n == 0, "and misses it just below (%d)", n);
    n = Collision_OverlapSphere((Vector3){ 140, 0, 0 }, 1, 0, parent, found, 16);
    CHECK(n == 0, "overlap ignores too");

    // ---- push out ----
    bool hit = false; Vector3 nrm = { 0 };
    Vector3 p = Collision_PushSphere((Vector3){ 0, 0.3f, 0 }, 0.5f, 0, -1, &hit, &nrm);
    CHECK(hit && NearV(p, (Vector3){ 0, 0.5f, 0 }) && NearV(nrm, (Vector3){ 0, 1, 0 }), "sphere pushed up onto the floor: y %.3f", p.y);
    p = Collision_PushSphere((Vector3){ 0, 2, 0 }, 0.5f, 0, -1, &hit, &nrm);
    CHECK(!hit && NearV(p, (Vector3){ 0, 2, 0 }), "a free sphere stays put");
    p = Collision_PushSphere((Vector3){ 60, 0, 0 }, 0.5f, 0, -1, &hit, NULL);
    CHECK(!hit, "triggers do not push");
    p = Collision_PushSphere((Vector3){ 20, 2, -1.5f }, 1, 0, -1, &hit, &nrm);
    CHECK(hit && Near(p.z, -2) && NearV(nrm, (Vector3){ 0, 0, -1 }), "pushed out of the sphere: z %.3f", p.z);
    p = Collision_PushCapsule((Vector3){ 0, -0.2f, 0 }, 0.35f, 1.8f, 0, -1, &hit, &nrm);
    CHECK(hit && Near(p.y, 0) && nrm.y > 0.7f, "capsule standing on the floor: y %.3f normal y %.2f", p.y, nrm.y);
    p = Collision_PushCapsule((Vector3){ 40.6f, 0, 0 }, 0.35f, 1.8f, 0, -1, &hit, &nrm);
    CHECK(hit && Near(p.x, 40.85f) && Near(p.y, 0) && nrm.x > 0.99f, "capsule against the post: x %.3f", p.x);
    p = Collision_PushCapsule((Vector3){ 40, 2.9f, 0 }, 0.35f, 1.8f, 0, -1, &hit, &nrm);
    CHECK(hit && Near(p.y, 3) && nrm.y > 0.7f, "capsule standing on the post: y %.3f", p.y);
    p = Collision_PushCapsule((Vector3){ 140, 0, 0 }, 0.35f, 1.8f, 0, kid, &hit, NULL);
    CHECK(!hit, "the capsule ignores its own node");

    // ---- wireframes ----
    Vector3 pts[256];
    CHECK(Collision_Wireframe(floor, pts, 256) == 24, "box: 12 edges");
    CHECK(Collision_Wireframe(ball, pts, 256) == 144, "sphere: 3 circles");
    CHECK(Collision_Wireframe(post, pts, 256) == 104, "cylinder: 2 circles and 4 lines");
    CHECK(Collision_Wireframe(off, pts, 256) == 24, "disabled colliders still draw");
    CHECK(Collision_Wireframe(parent, pts, 256) == 0, "no collider, no lines");
    CHECK(Collision_Wireframe(ball, pts, 10) <= 10, "the max is kept");
    Collision_Wireframe(scaled, pts, 256);
    float top = -1e9f;
    for (int i = 0; i < 24; i++) top = fmaxf(top, pts[i].y);
    CHECK(Near(top, 1), "wireframe has the node's scale: top %.3f", top);

    // ---- fit to geometry ----
    int shape = Scene_Create(CLS_SHAPE, root);
    Scene_Get(shape)->pos = (Vector3){ 0, 0, 30 };
    ColliderData *sc = (ColliderData *)Obj_AddComp(Scene_Get(shape), COMP_COLLIDER);
    sc->size = (Vector3){ 9, 9, 9 };
    Scene_Sync();
    BoundingBox sb = Scene_SubtreeBounds(shape);
    CHECK(Collision_FitToGeometry(shape), "fit a shape");
    CHECK(NearV(sc->size, Vector3Subtract(sb.max, sb.min)) && NearV(sc->center, Vector3Scale(Vector3Add(sb.min, sb.max), 0.5f)),
          "fitted size %.2f %.2f %.2f", sc->size.x, sc->size.y, sc->size.z);
    sc->kind = COLLIDER_CYLINDER;
    Collision_FitToGeometry(shape);
    CHECK(Near(sc->size.x, sc->size.z) && Near(sc->size.y, sb.max.y - sb.min.y), "fitted cylinder");
    CHECK(!Collision_FitToGeometry(floor), "no geometry: nothing to fit");
    CHECK(!Collision_FitToGeometry(parent), "no collider: nothing to fit");
    Scene_Get(shape)->visible = false;          // hidden nodes have no collision
    Scene_Sync();

    // ---- save and load ----
    const char *path = DATA_DIR "/_collision.scene";
    CHECK(Scene_Save(path) && Scene_Load(path), "save and load");
    Scene_Sync();
    CHECK(Collision_ColliderCount() == 7, "still 7 colliders, got %d", Collision_ColliderCount());
    const ColliderData *c5 = Find("Layer5") >= 0 ? COLLIDER_DATA(Scene_Get(Find("Layer5"))) : NULL;
    const ColliderData *cz = Find("Zone") >= 0 ? COLLIDER_DATA(Scene_Get(Find("Zone"))) : NULL;
    const ColliderData *co = Find("Off") >= 0 ? COLLIDER_DATA(Scene_Get(Find("Off"))) : NULL;
    const ColliderData *cb = Find("Ball") >= 0 ? COLLIDER_DATA(Scene_Get(Find("Ball"))) : NULL;
    const ColliderData *cf = Find("Floor") >= 0 ? COLLIDER_DATA(Scene_Get(Find("Floor"))) : NULL;
    CHECK(c5 && c5->layer == 5, "layer saved");
    CHECK(cz && cz->trigger && co && !co->enabled, "trigger and enabled saved");
    CHECK(cb && cb->kind == COLLIDER_SPHERE && Near(cb->size.x, 2), "shape and size saved");
    CHECK(cf && NearV(cf->center, (Vector3){ 0, -0.5f, 0 }), "center saved");

    // ---- the Lua collision table ----
    SaveFileText(DATA_DIR "/scripts/_probe.lua", (char *)probe);
    int probeNode = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(probeNode), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_probe.lua");
    Scene_Sync();
    logText[0] = 0;
    Script_Begin();
    Script_Update(1.0f/60, false);
    Script_End();
    CHECK(strstr(logText, "ray Floor") && Near((float)LogNum("ray Floor"), 5), "Lua raycast");
    CHECK(Near((float)LogNum("normal_y"), 1) && Near((float)LogNum("point_y"), 0), "Lua hit normal and point");
    CHECK(strstr(logText, "ignored true") != NULL, "Lua ignore");
    CHECK(strstr(logText, "masked Layer5") != NULL, "Lua layers");
    CHECK(Near((float)LogNum("overlap"), 1), "Lua overlap_sphere");
    CHECK(Near((float)LogNum("sphere_y"), 0.5f) && strstr(logText, "true"), "Lua push_sphere");
    CHECK(Near((float)LogNum("capsule_y"), 0) && LogNum("cn_y") > 0.7, "Lua push_capsule");
    CHECK(strstr(logText, "bad_radius false") && strstr(logText, "above 0"), "Lua argument check");

    // ---- the default world ----
    Scene_Clear();
    Classes_GenerateDefault();
    Scene_Sync();
    CHECK(Collision_ColliderCount() > 100, "the default world has colliders (%d)", Collision_ColliderCount());
    const char *edges[4] = { "EdgeNorth", "EdgeSouth", "EdgeEast", "EdgeWest" };
    for (int i = 0; i < 4; i++)
    {
        int e = Find(edges[i]);
        CHECK(e >= 0 && COLLIDER_DATA(Scene_Get(e)), "%s has a collider", edges[i]);
        if (e < 0) continue;
        Vector3 ep = Scene_WorldPos(e);
        Vector3 out = Vector3Normalize((Vector3){ ep.x, 0, ep.z });           // from the world's middle to the wall
        Vector3 from = Vector3Subtract(ep, Vector3Scale(out, 8));
        from.y = Scene_GroundHeight(from.x, from.z) + 1;
        CHECK(Cast(from, out, 20, 0, -1, &h) && h.id == e && Near(h.distance, 3), "%s blocks (%d, %.2f)", edges[i], h.id, h.distance);
    }
    int c1 = Find("Crate1"), c3 = Find("Crate3");
    CHECK(c1 >= 0 && COLLIDER_DATA(Scene_Get(c1)) && COLLIDER_DATA(Scene_Get(c1))->enabled, "Crate1 is solid");
    CHECK(c3 >= 0 && COLLIDER_DATA(Scene_Get(c3)) && !COLLIDER_DATA(Scene_Get(c3))->enabled, "Crate3 is not");
    if (c1 >= 0)
    {
        Vector3 cp = Scene_WorldPos(c1);
        CHECK(Cast(Vector3Add(cp, (Vector3){ 0, 20, 0 }), (Vector3){ 0, -1, 0 }, 40, 0, -1, &h) && h.normal.y > 0.99f, "a crate top below Crate1's sky");
        Vector3 f = Collision_PushCapsule(Vector3Subtract(h.point, (Vector3){ 0, 0.1f, 0 }), 0.35f, 1.8f, 0, -1, &hit, &nrm);
        CHECK(hit && nrm.y > 0.7f && Near(f.y, h.point.y), "the player can stand on the crates (%.2f)", f.y - h.point.y);
    }
    int car = Find("Car");
    if (car >= 0)
    {
        Vector3 cp = Scene_WorldPos(car);
        n = Collision_OverlapSphere(Vector3Add(cp, (Vector3){ 0, 0.8f, 0 }), 0.5f, 0, -1, found, 16);
        bool self = false;
        for (int i = 0; i < n; i++) self |= found[i] == car;
        CHECK(self, "the car has a collider");
        n = Collision_OverlapSphere(Vector3Add(cp, (Vector3){ 0, 0.8f, 0 }), 0.5f, 0, car, found, 16);
        CHECK(n == 0, "and ignore = the car skips it (%d)", n);
    }

    remove(DATA_DIR "/scripts/_probe.lua");
    remove(path);
    return Test_Close("collision_test");
}
