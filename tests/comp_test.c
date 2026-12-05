// Component API test: add/remove, required components, copies, save/load, unknown types,
// the Shape and Light basic nodes, glowing shapes, component pick boxes and subtree bounds.
#include "test.h"

static int Obstacles(void) { return Collision_ColliderCount(); }
static int Lights(float night) { Env e = { 0 }; return Scene_AddLights(&e, (Vector3){ 0 }, night, 1000); }

int main(void)
{
    Test_Open("comp_test");
    Game_Init();
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int g = Scene_Create(CLS_NODE3D, root);
    Object *o = Scene_Get(g);
    CHECK(o->compCount == 0);
    Scene_Sync();
    CHECK(!Scene_HasGeometry(g) && Lights(1) == 0 && Obstacles() == 0);

    // A plain group gets a Shape (geometry) and a Collider
    ShapeData *s = SHAPE_DATA(o);
    CHECK(s == NULL);
    s = (ShapeData *)Obj_AddComp(o, COMP_SHAPE);
    CHECK(s && s->size.y == 1 && s->kind == SHAPE_BOX && Obj_AddComp(o, COMP_SHAPE) == s);
    Obj_AddComp(o, COMP_COLLIDER);
    Scene_Sync();
    CHECK(Scene_HasGeometry(g) && Obstacles() == 1);
    int v1 = Scene_VertexCount();
    s->size = (Vector3){ 2, 12, 2 };        // data change rebuilds geometry
    Scene_Sync();
    CHECK(Scene_VertexCount() == v1);
    CHECK(fabsf(Scene_LocalBounds(g).max.y - 6) < 1e-4f && fabsf(Scene_LocalBounds(g).min.y + 6) < 1e-4f);
    for (int k = 0; k < SHAPE_KIND_COUNT; k++)      // every kind is centered and has the given size
    {
        s->kind = k; s->size = (Vector3){ 2, 4, 6 };
        Scene_Sync();
        BoundingBox b = Scene_LocalBounds(g);
        CHECK(fabsf(b.max.y - 2) < 0.01f && fabsf(b.min.y + 2) < 0.01f);
        CHECK(b.max.x <= 1.001f && b.max.x > 0.9f && b.max.z <= 3.001f && b.max.z > 2.7f);   // low-poly meshes fall a little short
    }

    // A glowing shape is not batched, but still has bounds and can be picked
    s->kind = SHAPE_BOX; s->glow = 2;
    Scene_Sync();
    CHECK(!Scene_HasGeometry(g) && Scene_VertexCount() == 0 && fabsf(Scene_LocalBounds(g).max.z - 3) < 0.01f);
    int hit = -1;
    CHECK(Scene_RayPick((Ray){ { 0, 0, 20 }, { 0, 0, -1 } }, &hit, NULL) && hit == g);
    s->glow = 0;

    // Classes: Shape and Light require their components; added ones can be removed
    int t = Scene_Create(CLS_SHAPE, root);
    int L = Scene_Create(CLS_LIGHT, root);
    CHECK(Obj_CompRequired(Scene_Get(t), COMP_SHAPE) && !Obj_RemoveComp(Scene_Get(t), COMP_SHAPE));
    CHECK(Obj_CompRequired(Scene_Get(L), COMP_LIGHT) && Scene_Get(L)->compCount == 1);
    CHECK(Obj_RemoveComp(o, COMP_COLLIDER) && !Obj_RemoveComp(o, COMP_COLLIDER));
    Scene_Sync();
    CHECK(Obstacles() == 0);

    // Lights: night-only lights are skipped by day; a spot light shines along -Y
    CHECK(Lights(0) == 0 && Lights(1) == 1);
    LIGHT_DATA(Scene_Get(L))->nightOnly = false;
    CHECK(Lights(0) == 1);
    {
        Env e = { 0 };
        LIGHT_DATA(Scene_Get(L))->spotAngle = 60;
        Scene_Get(L)->rot.x = 90;           // -Y turned to point along +Z... or -Z
        Scene_Sync();
        Scene_AddLights(&e, (Vector3){ 0 }, 1, 1000);
        CHECK(e.lightCount == 1 && fabsf(e.lights[0].cosCone - 0.5f) < 1e-4f && fabsf(fabsf(e.lights[0].dir.z) - 1) < 1e-4f);
        Scene_Get(L)->rot.x = 0;
        Scene_Sync();
        e.lightCount = 0;
        Scene_AddLights(&e, (Vector3){ 0 }, 1, 1000);
        CHECK(fabsf(e.lights[0].dir.y + 1) < 1e-4f);
    }
    // Light has a pick box (no geometry)
    BoundingBox lb = Scene_LocalBounds(L);
    CHECK(lb.max.x == 0.25f);

    // Subtree bounds: the group and its shape child
    Scene_Get(t)->pos = (Vector3){ 10, 0, 0 };
    Scene_Get(t)->parent = g;
    Scene_Sync();
    BoundingBox sb = Scene_SubtreeBounds(g);
    CHECK(sb.max.x > 10.4f && sb.min.x < -0.9f);

    // Deep copies
    Object snap = { 0 };
    Obj_CopyInto(&snap, Scene_Get(t));
    CHECK(Obj_Equal(&snap, Scene_Get(t)) && snap.comps[0].data != Scene_Get(t)->comps[0].data);
    SHAPE_DATA(Scene_Get(t))->size.y = 3;
    CHECK(!Obj_Equal(&snap, Scene_Get(t)));
    Scene_SetSlot(t, &snap);                // undo
    CHECK(Obj_Equal(&snap, Scene_Get(t)) && SHAPE_DATA(Scene_Get(t))->size.y == 1.0f);
    Obj_Release(&snap);

    // Prop lookup by key
    const PropDesc *pd;
    Obj_AddComp(Scene_Get(t), COMP_COLLIDER);
    int *layer = (int *)Obj_FindProp(Scene_Get(t), "layer", &pd);
    CHECK(layer && pd->type == PT_INT && layer == &COLLIDER_DATA(Scene_Get(t))->layer);
    CHECK(Obj_FindProp(Scene_Get(t), "position", &pd) == &Scene_Get(t)->pos);
    CHECK(Obj_FindProp(Scene_Get(t), "no_such_key", &pd) == NULL);
    CHECK(Scene_FindComp(COMP_LIGHT) == L && Scene_FindComp(COMP_CAR) == -1);
    CHECK(strcmp(Scene_NodeIcon(t), "shape") == 0 && strcmp(Scene_NodeIcon(L), "light") == 0);
    Obj_AddComp(Scene_Get(root), COMP_PROC_MESH);       // a group shows the icon of its first component that has one
    CHECK(strcmp(Scene_NodeIcon(root), "procedural") == 0);
    Obj_RemoveComp(Scene_Get(root), COMP_PROC_MESH);

    // Save / load keeps added components
    SHAPE_DATA(Scene_Get(g))->size.x = 11;
    const char *p1 = DATA_DIR "/_comp_test.scene";
    CHECK(Scene_Save(p1));
    CHECK(Scene_Load(p1));
    CHECK(Scene_Get(g)->compCount == 1 && SHAPE_DATA(Scene_Get(g)) && SHAPE_DATA(Scene_Get(g))->size.x == 11);
    CHECK(Scene_Get(t)->compCount == 2 && SHAPE_DATA(Scene_Get(t)) && COLLIDER_DATA(Scene_Get(t)));

    // Unknown component types and classes are skipped with a warning; the rest still loads
    FILE *f = fopen(p1, "a");
    fprintf(f, "[node id=9 class=\"Node3D\" parent=0 order=50]\nname = \"R\"\n[component type=\"Sparkles\"]\nsize = 3\n[component type=\"Shape\"]\ncolor = 1 2 3 255\n");
    fprintf(f, "[node id=10 class=\"Tree\" parent=0 order=51]\nname = \"OldTree\"\n[component type=\"Rock\"]\ncolor = 1 2 3 255\n");
    fclose(f);
    CHECK(Scene_Load(p1));
    int r = -1, old = -1;                   // ids are renumbered on load: find them by name
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "R") == 0) r = i;
        if (Scene_Get(i) && strcmp(Scene_Get(i)->name, "OldTree") == 0) old = i;
    }
    CHECK(r >= 0 && SHAPE_DATA(Scene_Get(r))->color.g == 2 && Scene_Get(r)->compCount == 1 && old == -1);
    Scene_Sync();
    remove(p1);
    return Test_Close("comp_test");
}
