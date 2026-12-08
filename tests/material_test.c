// Material file test: .mat files written and read back (comments, unknown keys), loaded into the
// registry (factors, textures, a packed ORM map split by channel, shared textures), missing files,
// hot reload and Mat_ApplyFile (the version goes up only for changes geometry depends on), Shapes with
// a material (box-projected UVs and tangents), a Model's material override (batched, instanced),
// and a frame drawn with a textured shape.
#include "test.h"
#include "scene_internal.h"

static void WriteImage(const char *rel, int w, int h, Color c)
{
    Image img = GenImageColor(w, h, c);
    MakeDirectory(GetDirectoryPath(Data_Path(rel)));
    ExportImage(img, Data_Path(rel));
    UnloadImage(img);
}

static void WriteText(const char *rel, const char *text)
{
    MakeDirectory(GetDirectoryPath(Data_Path(rel)));
    SaveFileText(Data_Path(rel), (char *)text);
}

static int RedOf(Texture2D t)          // the red value of the texture's first texel
{
    Image img = LoadImageFromTexture(t);
    int r = img.data ? GetImageColor(img, 0, 0).r : -1;
    UnloadImage(img);
    return r;
}

static void Fresh(void)
{
    Scene_Clear();
    Scene_Create(CLS_NODE, -1);
    Scene_SetGroundFunc(NULL);
}

static Color Frame(Camera3D cam)
{
    Env env = Play_SkyEnv(12);
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, 320, 240 }, &env, cam.target);
    Image img = LoadImageFromScreen();
    EndDrawing();
    Color c = GetImageColor(img, img.width/2, img.height/2);
    UnloadImage(img);
    return c;
}

int main(void)
{
    Test_Open("material_test");
    Play_Init();
    WriteImage("textures/_red.png", 4, 4, RED);
    WriteImage("textures/_blue.png", 4, 4, BLUE);
    WriteImage("textures/_orm.png", 4, 4, (Color){ 50, 150, 250, 255 });
    WriteImage("textures/_normal.png", 4, 4, (Color){ 128, 128, 255, 255 });

    // ---- write and read back ----
    MaterialFile f, g;
    Mat_FileDefaults(&f);
    CHECK(f.baseColor.r == 255 && f.roughness > 0.5f && f.tiling == 1 && !f.baseMap[0], "defaults");
    f.baseColor = (Color){ 200, 180, 160, 255 };
    snprintf(f.baseMap, OBJ_NAME, "textures/_red.png");
    snprintf(f.ormMap, OBJ_NAME, "textures/_orm.png");
    f.metallic = 1; f.roughness = 0.8f; f.tiling = 3; f.alphaMode = MAT_MASK; f.alphaCutoff = 0.3f; f.doubleSided = true;
    f.emissiveColor = (Color){ 255, 0, 0, 255 }; f.emissiveStrength = 2;
    CHECK(Mat_WriteFile("materials/_a.mat", &f), "writes a material file");
    CHECK(Mat_ReadFile("materials/_a.mat", &g), "reads it");
    CHECK(g.baseColor.g == 180 && strcmp(g.baseMap, f.baseMap) == 0 && strcmp(g.ormMap, f.ormMap) == 0 && g.metallic == 1 &&
          fabsf(g.roughness - 0.8f) < 1e-4f && g.tiling == 3 && g.alphaMode == MAT_MASK && fabsf(g.alphaCutoff - 0.3f) < 1e-4f &&
          g.doubleSided && g.emissiveStrength == 2, "values survive the round trip");
    CHECK(!Mat_ReadFile("materials/_none.mat", &g) && g.tiling == 1, "a missing file reads as the defaults");
    WriteText("materials/_hand.mat", "# made by hand\n\n  roughness=0.25  \nbase_map = textures/_blue.png\n; old comment\nsparkle = 9\nalpha_mode = 2  # blend\n");
    CHECK(Mat_ReadFile("materials/_hand.mat", &g) && g.roughness == 0.25f && strcmp(g.baseMap, "textures/_blue.png") == 0 && g.alphaMode == MAT_BLEND,
          "hand-written: spaces, comments, unquoted paths, unknown keys ignored (%.2f '%s' %d)", g.roughness, g.baseMap, g.alphaMode);

    // ---- loaded into the registry ----
    int a = Mat_Load("materials/_a.mat");
    const MaterialRes *m = Mat_Get(a);
    CHECK(a > 0 && strcmp(m->name, "materials/_a.mat") == 0, "registered under its path (%d '%s')", a, m->name);
    CHECK(Mat_Load("materials/_a.mat") == a && Mat_Load("") == 0, "loaded once; \"\" is the default material");
    CHECK(m->metallic == 1 && fabsf(m->roughness - 0.8f) < 1e-4f && m->uvScale.x == 3 && m->uvScale.y == 3 && m->alphaMode == MAT_MASK && m->doubleSided,
          "factors, tiling and alpha (%.2f %.2f %.1f)", m->metallic, m->roughness, m->uvScale.x);
    CHECK(fabsf(m->emissive.x - 2) < 0.01f && m->emissive.y == 0, "emissive is color times strength (%.2f)", m->emissive.x);
    CHECK(m->baseTex.id && RedOf(m->baseTex) == RED.r, "base map loaded (red %d)", RedOf(m->baseTex));
    CHECK(m->occlusionTex.id && m->roughnessTex.id && m->metallicTex.id && m->occlusionTex.id != m->roughnessTex.id && m->roughnessTex.id != m->metallicTex.id,
          "the packed map gives three textures");
    CHECK(abs(RedOf(m->occlusionTex) - 50) <= 1 && abs(RedOf(m->roughnessTex) - 150) <= 1 && abs(RedOf(m->metallicTex) - 250) <= 1,
          "split by channel: occlusion red, roughness green, metallic blue (%d %d %d)", RedOf(m->occlusionTex), RedOf(m->roughnessTex), RedOf(m->metallicTex));
    Mat_FileDefaults(&f);
    snprintf(f.baseMap, OBJ_NAME, "textures/_red.png");
    Mat_WriteFile("materials/_b.mat", &f);
    int b = Mat_Load("materials/_b.mat");
    CHECK(b != a && Mat_Get(b)->baseTex.id == Mat_Get(a)->baseTex.id, "two materials with one image share its texture");

    // ---- JPG maps (raylib must be built with SUPPORT_FILEFORMAT_JPG), and maps that do not load ----
    Mat_FileDefaults(&f);
    snprintf(f.baseMap, OBJ_NAME, "models/marble_bust/textures/marble_bust_01_diff_1k.jpg");
    Mat_WriteFile("materials/_jpg.mat", &f);
    int jpg = Mat_Load("materials/_jpg.mat");
    CHECK(Mat_Get(jpg)->baseTex.id && Mat_Get(jpg)->baseTex.width == 1024 && !Mat_FileProblem("materials/_jpg.mat"),
          "a JPG map loads (%dx%d; rebuild raylib with SUPPORT_FILEFORMAT_JPG if not)", Mat_Get(jpg)->baseTex.width, Mat_Get(jpg)->baseTex.height);
    const ModelRes *bust = Res_Model("models/marble_bust/marble_bust_01_1k.gltf");
    bool bustTex = false;
    for (int t = 0; bust->ok && t < bust->mesh.count/3 && !bustTex; t++) bustTex = Mat_Get(MB_TriMaterial(&bust->mesh, t))->baseTex.id != 0;
    CHECK(bust->ok && bustTex, "the marble bust's JPG textures load through its glTF");
    WriteText("textures/_broken.jpg", "not an image");
    snprintf(f.baseMap, OBJ_NAME, "textures/_broken.jpg");
    Mat_ApplyFile("materials/_jpg.mat", &f);
    const char *why = Mat_FileProblem("materials/_jpg.mat");
    CHECK(why && strstr(why, "textures/_broken.jpg") && strstr(why, "cannot read"), "an unreadable map is reported ('%s')", why ? why : "(none)");
    snprintf(f.baseMap, OBJ_NAME, "textures/_gone.png");
    Mat_ApplyFile("materials/_jpg.mat", &f);
    why = Mat_FileProblem("materials/_jpg.mat");
    CHECK(why && strstr(why, "missing"), "a missing map is reported ('%s')", why ? why : "(none)");
    f.baseMap[0] = 0;
    Mat_ApplyFile("materials/_jpg.mat", &f);
    CHECK(!Mat_FileProblem("materials/_jpg.mat"), "no map, no problem");

    // ---- missing files, hot reload, apply ----
    int c = Mat_Load("materials/_later.mat");
    CHECK(c > 0 && !Mat_Get(c)->baseTex.id && Mat_Get(c)->roughness > 0.5f, "a missing file gives a default material");
    int v0 = Mat_FileVersion("materials/_later.mat");
    WriteText("materials/_later.mat", "base_map = \"textures/_blue.png\"\nnormal_map = \"textures/_normal.png\"\n");
    CHECK(Mat_PollChanges() >= 1 && Mat_Load("materials/_later.mat") == c && Mat_Get(c)->baseTex.id && Mat_Get(c)->normalTex.id,
          "it fills in when the file appears, keeping its id");
    CHECK(Mat_FileVersion("materials/_later.mat") > v0, "a new normal map changes the version (geometry keeps tangents)");
    CHECK(Mat_PollChanges() == 0, "nothing changed: nothing reloads");
    WaitTime(1.1);
    WriteText("materials/_later.mat", "base_map = \"textures/_blue.png\"\nnormal_map = \"textures/_normal.png\"\nroughness = 0.1\n");
    int v1 = Mat_FileVersion("materials/_later.mat");
    unsigned int blueTex = Mat_Get(c)->baseTex.id;
    CHECK(Mat_PollChanges() >= 1 && fabsf(Mat_Get(c)->roughness - 0.1f) < 1e-4f, "an edited file reloads (roughness %.2f)", Mat_Get(c)->roughness);
    CHECK(Mat_FileVersion("materials/_later.mat") == v1 && Mat_Get(c)->baseTex.id == blueTex, "a factor change keeps the version and the textures");
    WaitTime(1.1);
    WriteImage("textures/_blue.png", 4, 4, GREEN);
    CHECK(Mat_PollChanges() >= 1 && RedOf(Mat_Get(c)->baseTex) == 0 && Mat_Get(c)->baseTex.id, "a changed texture image reloads the material");
    Mat_ReadFile("materials/_later.mat", &g);
    g.alphaMode = MAT_BLEND;
    CHECK(Mat_ApplyFile("materials/_later.mat", &g) == c && Mat_Get(c)->alphaMode == MAT_BLEND && Mat_FileVersion("materials/_later.mat") > v1,
          "applied without the file; a new alpha mode changes the version");
    CHECK(Mat_PollChanges() == 0, "applying is not a change on disk");

    // ---- Shapes ----
    Fresh();
    int sid = Scene_Create(CLS_SHAPE, Scene_Root());
    ShapeData *sd = SHAPE_DATA(Scene_Get(sid));
    sd->size = (Vector3){ 2, 2, 2 };
    sd->color = WHITE;
    snprintf(sd->material, OBJ_NAME, "materials/_b.mat");
    Scene_Sync();
    const MeshBuilder *geo = Scene_Geometry(sid);
    bool allMat = geo && geo->count > 0, tanOk = geo && geo->tan == NULL;   // _b has no normal map: tangents dropped
    float uMin = 1e9f, uMax = -1e9f;
    for (int t = 0; geo && t < geo->count/3; t++) if (MB_TriMaterial(geo, t) != b) allMat = false;
    for (int i = 0; geo && i < geo->count; i++) { uMin = fminf(uMin, geo->uv[i*2]); uMax = fmaxf(uMax, geo->uv[i*2]); }
    CHECK(allMat, "a shape's triangles take its material");
    CHECK(fabsf(uMax - uMin - 2) < 0.01f, "box UVs in meters: a 2 m box spans 2 (%.2f..%.2f)", uMin, uMax);
    CHECK(tanOk, "no normal map: no tangents kept");
    snprintf(sd->material, OBJ_NAME, "materials/_later.mat");          // has a normal map
    Scene_Sync();
    geo = Scene_Geometry(sid);
    bool top = false, unit = geo && geo->tan;
    for (int i = 0; geo && geo->tan && i < geo->count; i++)
    {
        Vector3 n = { geo->nrm[i*3], geo->nrm[i*3 + 1], geo->nrm[i*3 + 2] }, t = { geo->tan[i*4], geo->tan[i*4 + 1], geo->tan[i*4 + 2] };
        if (fabsf(Vector3Length(t) - 1) > 0.01f || fabsf(Vector3DotProduct(n, t)) > 0.01f) unit = false;
        if (n.y > 0.99f) top = fabsf(t.x - 1) < 0.01f && geo->tan[i*4 + 3] == -1;
    }
    CHECK(unit, "tangents are unit length and lie on the surface");
    CHECK(top, "the top face's tangent is +x with the bitangent along +z (growing v), as the lit shader expects");
    sd->glow = 1;
    Scene_Sync();
    CHECK(Scene_Geometry(sid)->count == 0, "a glowing shape is drawn as its glow part, without the material");
    sd->glow = 0;

    // A material change that geometry depends on rebuilds it; a factor change does not
    Mat_ReadFile("materials/_later.mat", &g);         // back to the file's values (opaque, normal map)
    Mat_ApplyFile("materials/_later.mat", &g);
    Scene_Sync();
    int rebuilds = Scene_ChunkRebuilds();
    g.roughness = 0.5f;
    Mat_ApplyFile("materials/_later.mat", &g);
    Scene_Sync();
    CHECK(Scene_ChunkRebuilds() == rebuilds, "a factor change rebuilds nothing");
    g.normalMap[0] = 0;
    Mat_ApplyFile("materials/_later.mat", &g);
    Scene_Sync();
    CHECK(Scene_ChunkRebuilds() > rebuilds && Scene_Geometry(sid)->tan == NULL, "dropping the normal map rebuilds the shape without tangents");

    // ---- a Model's material override ----
    Fresh();
    int mid = Scene_Create(CLS_MODEL, Scene_Root());
    ModelData *md = MODEL_DATA(Scene_Get(mid));
    snprintf(md->path, OBJ_NAME, "models/windmill.glb");
    snprintf(md->material, OBJ_NAME, "materials/_a.mat");
    md->snap = false;
    Scene_Sync();
    geo = Scene_Geometry(mid);
    allMat = geo && geo->count > 0;
    for (int t = 0; geo && t < geo->count/3; t++) if (MB_TriMaterial(geo, t) != a) allMat = false;
    const ModelRes *wr = Res_Model("models/windmill.glb");
    bool fileKept = false;
    for (int t = 0; t < wr->mesh.count/3; t++) if (MB_TriMaterial(&wr->mesh, t) != a) fileKept = true;
    CHECK(allMat, "every triangle of the model takes the override");
    CHECK(fileKept, "the cached model keeps its own materials");
    // Per slot: one row each, two different materials at once
    CHECK(wr->slotCount >= 2, "the windmill has material slots (%d)", wr->slotCount);
    bool unique = true;
    for (int i = 0; i < wr->slotCount; i++)
        for (int j = i + 1; j < wr->slotCount; j++) if (strcmp(wr->slotName[i], wr->slotName[j]) == 0) unique = false;
    CHECK(unique && wr->slotName[0][0], "slot names are set and unique ('%s', '%s')", wr->slotName[0], wr->slotName[wr->slotCount > 1]);
    md->material[0] = 0;
    PropDesc rows[MAX_PROPS];
    int nrow = Comp_Props(COMP_MODEL, md, rows, MAX_PROPS), slotRows = 0;
    for (int i = 0; i < nrow; i++)
        if ((rows[i].flags & PROP_PARAM) && rows[i].type == PT_FILE && strncmp(rows[i].key, "material.", 9) == 0 && !strchr(rows[i].key, ' ')) slotRows++;
    CHECK(slotRows == wr->slotCount && md->slotOverrideCount == wr->slotCount, "one row per slot, keys without spaces (%d rows, %d slots)", slotRows, wr->slotCount);
    CHECK(strcmp(md->slotOverrides[1].slot, wr->slotName[1]) == 0, "rows are labelled with their slot ('%s')", md->slotOverrides[1].slot);
    snprintf(md->slotOverrides[0].path, OBJ_NAME, "materials/_a.mat");
    snprintf(md->slotOverrides[1].path, OBJ_NAME, "materials/_b.mat");
    Scene_Sync();
    geo = Scene_Geometry(mid);
    int toA = 0, toB = 0, wrong = 0;
    for (int t = 0; geo && t < geo->count/3; t++)
    {
        int was = MB_TriMaterial(&wr->mesh, t), now = MB_TriMaterial(geo, t);
        if (was == wr->slotMat[0]) { if (now == a) toA++; else wrong++; }
        else if (was == wr->slotMat[1]) { if (now == b) toB++; else wrong++; }
        else if (now != was) wrong++;
    }
    CHECK(toA > 0 && toB > 0 && wrong == 0, "two slots, two materials (%d to _a, %d to _b, %d wrong)", toA, toB, wrong);
    // A slot's own material wins over the one for all slots; an empty slot row takes the one for all
    snprintf(md->material, OBJ_NAME, "materials/_later.mat");
    md->slotOverrides[1].path[0] = 0;
    CHECK(Model_MaterialFor(md, wr, wr->slotMat[0]) == a && Model_MaterialFor(md, wr, wr->slotMat[1]) == c,
          "per-slot wins, the rest take the all-slots material");
    md->material[0] = 0;
    CHECK(Model_MaterialFor(md, wr, wr->slotMat[1]) == wr->slotMat[1], "no override: the file's own material");
    snprintf(md->slotOverrides[1].path, OBJ_NAME, "materials/_b.mat");

    // Saved and loaded back by slot
    char scenePath[DATA_PATH_MAX];
    snprintf(scenePath, sizeof(scenePath), "%s", Data_Path("_slots.scene"));
    CHECK(Scene_Save(scenePath), "the scene saves");
    char *text = LoadFileText(scenePath);
    char key0[SLOT_KEY];
    snprintf(key0, sizeof(key0), "%s", md->slotOverrides[0].key);
    CHECK(text && strstr(text, key0) && strstr(text, "materials/_b.mat"), "per-slot materials are in the file under '%s'", key0);
    UnloadFileText(text);
    CHECK(Scene_Load(scenePath), "the scene loads");
    mid = Scene_FindComp(COMP_MODEL);
    md = mid >= 0 ? MODEL_DATA(Scene_Get(mid)) : NULL;
    CHECK(md && md->slotOverrideCount == wr->slotCount && strcmp(md->slotOverrides[0].path, "materials/_a.mat") == 0 &&
          strcmp(md->slotOverrides[1].path, "materials/_b.mat") == 0, "each slot gets its material back");
    // Another model: rows follow its slots, keeping the files of slots with the same name
    if (md)
    {
        SlotOverride kept0 = md->slotOverrides[0];
        snprintf(md->path, OBJ_NAME, "models/crate.glb");
        Comp_Props(COMP_MODEL, md, rows, MAX_PROPS);
        const ModelRes *cr = Res_Model("models/crate.glb");
        CHECK(md->slotOverrideCount == (cr->slotCount > 1 ? cr->slotCount : 0), "rows follow the new model's slots (%d)", md->slotOverrideCount);
        snprintf(md->path, OBJ_NAME, "models/missing.glb");
        int before = md->slotOverrideCount;
        Comp_Props(COMP_MODEL, md, rows, MAX_PROPS);
        CHECK(md->slotOverrideCount == before, "a file that does not load leaves the rows alone");
        snprintf(md->path, OBJ_NAME, "models/windmill.glb");
        Comp_Props(COMP_MODEL, md, rows, MAX_PROPS);
        CHECK(strcmp(md->slotOverrides[0].slot, kept0.slot) == 0, "back to the windmill: its slots again");
    }

    // Instanced: crates with and without an override are separate groups
    Fresh();
    for (int i = 0; i < 6; i++)
    {
        int id = Scene_Create(CLS_MODEL, Scene_Root());
        Object *o = Scene_Get(id);
        o->pos = (Vector3){ i*2.0f, 0, 0 };
        ModelData *cm = MODEL_DATA(o);
        snprintf(cm->path, OBJ_NAME, "models/crate.glb");
        if (i % 2) snprintf(cm->material, OBJ_NAME, "materials/_a.mat");
        cm->snap = false;
    }
    Scene_Sync();
    int groups, inst, drawn;
    Scene_InstanceStats(&groups, &inst, &drawn);
    CHECK(groups == 2 && inst == 6, "an override is its own instance group (%d groups, %d members)", groups, inst);
    // Windmills with different per-slot materials are different groups; the same ones share one
    Fresh();
    for (int i = 0; i < 6; i++)
    {
        int id = Scene_Create(CLS_MODEL, Scene_Root());
        Object *o = Scene_Get(id);
        o->pos = (Vector3){ i*8.0f, 0, 0 };
        ModelData *cm = MODEL_DATA(o);
        snprintf(cm->path, OBJ_NAME, "models/windmill.glb");
        cm->snap = false;
        Comp_Props(COMP_MODEL, cm, rows, MAX_PROPS);       // the rows, as the Inspector makes them
        snprintf(cm->slotOverrides[i % 2].path, OBJ_NAME, "materials/_a.mat");
    }
    Scene_Sync();
    Scene_InstanceStats(&groups, &inst, &drawn);
    CHECK(groups == 2 && inst == 6, "each set of per-slot materials is its own instance group (%d groups, %d members)", groups, inst);

    // ---- drawn: the base map colors the shape, and an edit shows without a rebuild ----
    Fresh();
    sid = Scene_Create(CLS_SHAPE, Scene_Root());
    sd = SHAPE_DATA(Scene_Get(sid));
    sd->size = (Vector3){ 4, 4, 4 };
    sd->color = WHITE;
    Object *so = Scene_Get(sid);
    so->pos = (Vector3){ 0, 2, 0 };
    Mat_FileDefaults(&f);
    snprintf(f.baseMap, OBJ_NAME, "textures/_red.png");
    Mat_WriteFile("materials/_draw.mat", &f);
    snprintf(sd->material, OBJ_NAME, "materials/_draw.mat");
    Scene_Sync();
    Camera3D cam = { { 0, 2, 7 }, { 0, 2, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    Color red = Frame(cam);
    CHECK(red.r > red.g + 40 && red.r > red.b + 40, "a red base map draws red (%d %d %d)", red.r, red.g, red.b);
    snprintf(f.baseMap, OBJ_NAME, "textures/_red.png");
    f.baseColor = (Color){ 0, 0, 0, 255 };
    rebuilds = Scene_ChunkRebuilds();
    Mat_ApplyFile("materials/_draw.mat", &f);
    Scene_Sync();
    Color dark = Frame(cam);
    CHECK(dark.r + 20 < red.r && Scene_ChunkRebuilds() == rebuilds, "a black base color darkens it at once (%d -> %d)", red.r, dark.r);

    // The editor's order: a new material without maps on a shape, then a map chosen for it
    Fresh();
    sid = Scene_Create(CLS_SHAPE, Scene_Root());
    sd = SHAPE_DATA(Scene_Get(sid));
    sd->size = (Vector3){ 4, 4, 4 };
    sd->color = WHITE;
    Scene_Get(sid)->pos = (Vector3){ 0, 2, 0 };
    Mat_FileDefaults(&f);
    Mat_WriteFile("materials/_fresh.mat", &f);
    snprintf(sd->material, OBJ_NAME, "materials/_fresh.mat");
    Scene_Sync();
    Color plain = Frame(cam);
    snprintf(f.baseMap, OBJ_NAME, "textures/_red.png");
    Mat_ApplyFile("materials/_fresh.mat", &f);
    Scene_Sync();
    Color mapped = Frame(cam);
    CHECK(mapped.r > mapped.g + 40 && abs(plain.r - plain.g) < 20, "a map chosen after the shape was built shows (%d %d %d -> %d %d %d)",
          plain.r, plain.g, plain.b, mapped.r, mapped.g, mapped.b);
    Mat_WriteFile("materials/_fresh.mat", &f);          // and saved, as the editor does when the mouse is let go
    Mat_ApplyFile("materials/_fresh.mat", &f);
    Scene_Sync();
    mapped = Frame(cam);
    CHECK(mapped.r > mapped.g + 40, "still shows after saving (%d %d %d)", mapped.r, mapped.g, mapped.b);

    Scene_Clear();
    return Test_Close("material_test");
}
