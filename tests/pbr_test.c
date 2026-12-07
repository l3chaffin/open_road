// PBR test: the lit shader's materials (metallic, roughness, normal maps, alpha mask and blend),
// the sky's image-based light (a mirror shows the sky as it is drawn), blended parts in the scene,
// and the project's shader overrides (reloaded when they change, kept when they do not compile).
// Physical units: exposure by day and night, compensation, lamps in candela.
#include "test.h"

#define W 320
#define H 240

static Env env;
static Camera3D cam;
static Mesh quad;                       // 2 x 2 on y = 0 facing up, UVs along x and z, tangent +x

static Color FromV3(Vector3 v) { return (Color){ (unsigned char)Clamp(v.x*255, 0, 255), (unsigned char)Clamp(v.y*255, 0, 255), (unsigned char)Clamp(v.z*255, 0, 255), 255 }; }
static float Lum(Color c) { return 0.299f*c.r + 0.587f*c.g + 0.114f*c.b; }

static Mesh Quad(void)
{
    Vector3 p[4] = { { -1, 0, -1 }, { 1, 0, -1 }, { 1, 0, 1 }, { -1, 0, 1 } };
    int idx[6] = { 0, 2, 1, 0, 3, 2 };                  // counter-clockwise seen from above
    MeshBuilder b; MB_Init(&b);
    for (int k = 0; k < 6; k++)
    {
        Vector3 v = p[idx[k]];
        MB_VertexEx(&b, v, (Vector3){ 0, 1, 0 }, (Vector2){ (v.x + 1)/2, (v.z + 1)/2 }, (Vector4){ 1, 0, 0, -1 }, WHITE);
    }
    return MB_Build(&b);
}

// One frame through the HDR view: the sky backdrop, then the quad with material mat at xf (mat < 0: none)
static Image Shot(int mat, Matrix xf)
{
    BeginDrawing();
    ClearBackground(BLACK);
    Rectangle tv = Render_ViewBegin((Rectangle){ 0, 0, W, H });
    DrawRectangleRec(tv, FromV3(env.skyHorizon));
    DrawRectangleGradientV(0, 0, (int)tv.width, (int)(tv.height*0.55f), FromV3(env.skyTop), FromV3(env.skyHorizon));
    Render_MainBegin(cam, &env);
    if (mat >= 0) DrawPartMat(quad, xf, WHITE, mat);
    Render_MainEnd();
    Render_ViewEnd();
    Image img = LoadImageFromScreen();
    EndDrawing();
    return img;
}

static Color Center(int mat, Matrix xf)
{
    Image img = Shot(mat, xf);
    Color c = GetImageColor(img, W/2, H/2);
    UnloadImage(img);
    return c;
}

static int MakeMat(const char *name, Color base, float metallic, float roughness)
{
    MaterialRes m = Mat_DefaultValues();
    m.baseColor = base;
    m.metallic = metallic;
    m.roughness = roughness;
    return Mat_Define(name, &m);
}

static Texture2D Tex1(Color c)
{
    Image img = GenImageColor(1, 1, c);
    Texture2D t = LoadTextureFromImage(img);
    UnloadImage(img);
    return t;
}

// A quad .gltf with one material: base color factor rgba, alpha mode BLEND
static void WriteBlendModel(const char *rel)
{
    float pos[12] = { -1,0,-1,  1,0,-1,  1,0,1,  -1,0,1 };
    float nrm[12] = { 0,1,0, 0,1,0, 0,1,0, 0,1,0 };
    unsigned short idx[6] = { 0,2,1, 0,3,2 };
    unsigned char buf[108];
    memcpy(buf, pos, 48); memcpy(buf + 48, nrm, 48); memcpy(buf + 96, idx, 12);
    int n;
    char *b64 = EncodeDataBase64(buf, sizeof buf, &n);
    const char *json = TextFormat(
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2,\"material\":0}]}],"
        "\"materials\":[{\"name\":\"glass\",\"alphaMode\":\"BLEND\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,0.1,0.1,0.5],\"metallicFactor\":0}}],"
        "\"buffers\":[{\"byteLength\":108,\"uri\":\"data:application/octet-stream;base64,%s\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":96},{\"buffer\":0,\"byteOffset\":96,\"byteLength\":12}],"
        "\"accessors\":["
        "{\"bufferView\":0,\"byteOffset\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[-1,0,-1],\"max\":[1,0,1]},"
        "{\"bufferView\":0,\"byteOffset\":48,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"byteOffset\":0,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}]}", b64);
    SaveFileText(Data_Path(rel), (char *)json);
    MemFree(b64);
}

// Writes the project's override of a shader file, with a modification time the poll can tell apart
static void WriteShader(const char *name, const char *text)
{
    const char *path = Data_Path(TextFormat("shaders/%s", name));
    long before = FileExists(path) ? GetFileModTime(path) : 0;
    MakeDirectory(Data_Path("shaders"));
    SaveFileText(path, (char *)text);
    while (GetFileModTime(path) == before) { WaitTime(0.25); SaveFileText(path, (char *)text); }
}

int main(void)
{
    Test_Open("pbr_test");
    Play_Init();
    Scene_Clear();
    env = Play_SkyEnv(10);
    env.lightCount = 0;
    quad = Quad();
    Matrix big = MatrixScale(4, 1, 4);

    // Image-based light: a mirror facing up, seen from straight above, shows the sky's top color
    cam = (Camera3D){ { 0, 4, 0 }, { 0, 0, 0 }, { 0, 0, -1 }, 50, CAMERA_PERSPECTIVE };
    Color sky = FromV3(env.skyTop);
    Color mirror = Center(MakeMat("test/mirror", WHITE, 1, 0), big);
    int d = abs(mirror.r - sky.r) + abs(mirror.g - sky.g) + abs(mirror.b - sky.b);
    CHECK(d < 45, "a mirror shows the sky as drawn (mirror %d %d %d, sky %d %d %d)", mirror.r, mirror.g, mirror.b, sky.r, sky.g, sky.b);

    // Metals reflect in their own color; a black metal reflects nothing
    Color red = Center(MakeMat("test/redmetal", (Color){ 255, 40, 40, 255 }, 1, 0.2f), big);
    CHECK(red.r > red.b*2, "a red metal tints its reflection (%d %d %d)", red.r, red.g, red.b);
    Color black = Center(MakeMat("test/blackmetal", BLACK, 1, 0.2f), big);
    CHECK(Lum(black) < 15, "a black metal is black (%.0f)", Lum(black));

    // Roughness: seen from the mirror direction of the sun, a smooth surface shows a bright highlight,
    // a rough one does not
    Vector3 L = Vector3Negate(Vector3Normalize(env.sunDir));
    Vector3 V = { -L.x, L.y, -L.z };
    cam = (Camera3D){ Vector3Scale(V, 6), { 0, 0, 0 }, { 0, 1, 0 }, 40, CAMERA_PERSPECTIVE };
    if (fabsf(V.y) > 0.99f) cam.up = (Vector3){ 0, 0, -1 };
    Color gray = { 40, 40, 40, 255 };
    float smooth = Lum(Center(MakeMat("test/smooth", gray, 0, 0.15f), big)), rough = Lum(Center(MakeMat("test/rough", gray, 0, 1.0f), big));
    CHECK(smooth > rough + 40, "a smooth surface shows the sun's highlight (smooth %.0f, rough %.0f)", smooth, rough);

    // Normal maps: from above, normals tilted toward the sun light the quad more than tilted away
    cam = (Camera3D){ { 0, 4, 0 }, { 0, 0, 0 }, { 0, 0, -1 }, 50, CAMERA_PERSPECTIVE };
    Vector3 hz = Vector3Normalize((Vector3){ L.x, 0, L.z });
    Matrix toSun = MatrixMultiply(MatrixRotateY(atan2f(-hz.z, hz.x)), big);     // the quad's tangent (+x) toward the sun
    MaterialRes nm = Mat_DefaultValues();
    Color mid = { 110, 110, 110, 255 };                 // mid gray: white would sit in the tone curve's flat top
    nm.baseColor = mid;
    nm.roughness = 1;
    nm.normalTex = Tex1((Color){ 200, 128, 200, 255 });
    int toward = Mat_Define("test/tilt+", &nm);
    nm.normalTex = Tex1((Color){ 56, 128, 200, 255 });
    int away = Mat_Define("test/tilt-", &nm);
    float lt = Lum(Center(toward, toSun)), la = Lum(Center(away, toSun)), lf = Lum(Center(MakeMat("test/flat", mid, 0, 1), toSun));
    CHECK(lt > lf + 5 && la < lf - 5, "a normal map tilts the lighting (toward %.0f, flat %.0f, away %.0f)", lt, lf, la);

    // Alpha mask: the cut-out half of the quad shows what is behind it
    MaterialRes mk = Mat_DefaultValues();
    Image half = GenImageColor(2, 1, WHITE);
    ImageDrawPixel(&half, 1, 0, (Color){ 255, 255, 255, 0 });
    mk.baseTex = LoadTextureFromImage(half);
    UnloadImage(half);
    mk.alphaMode = MAT_MASK;
    mk.alphaCutoff = 0.5f;
    int maskMat = Mat_Define("test/mask", &mk);
    Image empty = Shot(-1, big), masked = Shot(maskMat, big), opaque = Shot(MakeMat("test/white", WHITE, 0, 1), big);
    // u grows with x: from above (up = -z) the right of the screen is +x, the cut half
    int lx = W/2 - 30, rx = W/2 + 30;
    Color mL = GetImageColor(masked, lx, H/2), oL = GetImageColor(opaque, lx, H/2), mR = GetImageColor(masked, rx, H/2), eR = GetImageColor(empty, rx, H/2);
    CHECK(abs(mL.r - oL.r) < 6 && abs(mL.b - oL.b) < 6, "the kept half is drawn (%d vs %d)", mL.r, oL.r);
    CHECK(abs(mR.r - eR.r) < 6 && abs(mR.b - eR.b) < 6, "the cut half shows the background (%d %d %d vs %d %d %d)", mR.r, mR.g, mR.b, eR.r, eR.g, eR.b);

    // Alpha blend: half transparent white lies between the background and opaque white
    MaterialRes bl = Mat_DefaultValues();
    bl.baseColor = (Color){ 255, 255, 255, 128 };
    bl.alphaMode = MAT_BLEND;
    bl.roughness = 1;
    Image blended = Shot(Mat_Define("test/blend", &bl), big);
    float be = Lum(GetImageColor(empty, W/2, H/2)), bb = Lum(GetImageColor(blended, W/2, H/2)), bo = Lum(GetImageColor(opaque, W/2, H/2));
    CHECK(bb > fminf(be, bo) + 5 && bb < fmaxf(be, bo) - 5, "a blended surface mixes with the background (%.0f between %.0f and %.0f)", bb, be, bo);
    UnloadImage(empty); UnloadImage(masked); UnloadImage(opaque); UnloadImage(blended);

    // Blended parts in a scene: not batched with the static scene, still drawn
    WriteBlendModel("models/glass.gltf");
    const ModelRes *glass = Res_Model("models/glass.gltf");
    int glassMat = glass->ok && glass->mesh.count ? MB_TriMaterial(&glass->mesh, 0) : 0;
    CHECK(glassMat > 0 && Mat_Get(glassMat)->alphaMode == MAT_BLEND, "glass.gltf has a blend material (%d)", glassMat);
    int root = Scene_Create(CLS_NODE3D, -1);
    Scene_Sync();
    int batches = Scene_BatchCount();
    cam = (Camera3D){ { 0, 4, 0.01f }, { 0, 0, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    BeginDrawing(); ClearBackground(BLACK); Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.target);
    Image before = LoadImageFromScreen(); EndDrawing();
    int g = Scene_Create(CLS_MODEL, root);
    Scene_Get(g)->scale = (Vector3){ 3, 1, 3 };
    snprintf(MODEL_DATA(Scene_Get(g))->path, OBJ_NAME, "models/glass.gltf");
    Scene_Sync();
    CHECK(Scene_BatchCount() == batches, "blended parts are not batched (%d -> %d)", batches, Scene_BatchCount());
    BeginDrawing(); ClearBackground(BLACK); Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.target);
    Image after = LoadImageFromScreen(); EndDrawing();
    Color c0 = GetImageColor(before, W/2, H/2), c1 = GetImageColor(after, W/2, H/2);
    CHECK(c1.r > c0.r + 10 || c1.b < c0.b - 10, "the blended glass is drawn over the scene (%d %d %d -> %d %d %d)", c0.r, c0.g, c0.b, c1.r, c1.g, c1.b);
    UnloadImage(before); UnloadImage(after);

    // Shader overrides: a project's post.fs replaces the built-in one, one that does not compile is
    // ignored, and removing it brings the built-in one back
    cam = (Camera3D){ { 0, 4, 0 }, { 0, 0, 0 }, { 0, 0, -1 }, 50, CAMERA_PERSPECTIVE };
    WriteShader("post.fs", "#version 330\nout vec4 finalColor;\nvoid main() { finalColor = vec4(1.0, 0.0, 0.0, 1.0); }\n");
    CHECK(Render_PollShaders() == 1, "the override is loaded");
    Color o = Center(-1, big);
    CHECK(o.r > 250 && o.g < 5 && o.b < 5, "the override draws (%d %d %d)", o.r, o.g, o.b);
    TraceLogLevel keep = LOG_WARNING;
    SetTraceLogLevel(LOG_ERROR);        // the compile error it reports is expected
    WriteShader("post.fs", "#version 330\nthis is not glsl\n");
    CHECK(Render_PollShaders() == 0, "a broken override is not loaded");
    SetTraceLogLevel(keep);
    o = Center(-1, big);
    CHECK(o.r > 250 && o.g < 5, "the last good shader stays (%d %d %d)", o.r, o.g, o.b);
    remove(Data_Path("shaders/post.fs"));
    CHECK(Render_PollShaders() == 1, "removing the override reloads the built-in shader");
    o = Center(-1, big);
    CHECK(!(o.r > 250 && o.g < 5), "the built-in post pass is back (%d %d %d)", o.r, o.g, o.b);


    // Physical units (the Environment's toggle). Off: the engine's own scale, no exposure.
    Env plain = Play_SkyEnv(12);
    CHECK(!plain.physical && plain.preExposure == 1.0f, "without the toggle the light is not exposed");
    MaterialRes gm = Mat_DefaultValues();
    gm.baseColor = (Color){ 110, 110, 110, 255 };
    gm.roughness = 1;
    int grayMat = Mat_Define("test/gray", &gm);
    cam = (Camera3D){ { 0, 4, 0 }, { 0, 0, 0 }, { 0, 0, -1 }, 50, CAMERA_PERSPECTIVE };
    env = plain;
    float noonPlain = Lum(Center(grayMat, big));
    int envObj = Scene_Create(CLS_ENVIRONMENT, root);
    EnvironmentData *ed = ENVIRONMENT_DATA(Scene_Get(envObj));
    ed->physicalUnits = true;
    Scene_Sync();
    // Noon: about 113,000 lux of sun, exposed near EV 14, looking about as it does without the toggle
    env = Play_SkyEnv(12);
    CHECK(env.physical && env.ev100 > 12 && env.ev100 < 16, "noon is exposed for daylight (EV %.1f)", env.ev100);
    float noon = Lum(Center(grayMat, big));
    CHECK(fabsf(noon - noonPlain) < noonPlain*0.2f, "noon looks as it does without physical units (%.0f vs %.0f)", noon, noonPlain);
    // Exposure compensation: +1 EV is brighter
    ed->exposureComp = 1;
    env = Play_SkyEnv(12);
    float brighter = Lum(Center(grayMat, big));
    ed->exposureComp = 0;
    CHECK(brighter > noon + 10, "exposure compensation brightens (%.0f -> %.0f)", noon, brighter);
    // Night: about 1 lux of moonlight, exposed no further than Min EV: dark but not black
    env = Play_SkyEnv(0);
    CHECK(fabsf(env.ev100 - ed->minEv) < 0.01f, "night is exposed at Min EV (%.1f)", env.ev100);
    float night = Lum(Center(grayMat, big));
    CHECK(night < noon*0.5f && night > 3, "night is dark but not black (%.0f, noon %.0f)", night, noon);
    // Lamps: intensity in candela, falling off with the square of distance
    int lamp = Scene_Create(CLS_LIGHT, root);
    Scene_Get(lamp)->pos = (Vector3){ 0, 1.5f, 0 };
    LightData *ld = LIGHT_DATA(Scene_Get(lamp));
    ld->color = WHITE; ld->intensity = 100; ld->range = 30; ld->spotAngle = 0; ld->nightOnly = false;
    Scene_Sync();
    env = Play_SkyEnv(0);
    env.lightCount = 0;
    Scene_AddLights(&env, (Vector3){ 0, 0, 0 }, 1, 100);
    CHECK(env.lightCount == 1 && fabsf(env.lights[0].color.x - 100*env.preExposure/PI) < 1e-4f, "a lamp's candela become exposed luminance (%.4f)", env.lightCount ? env.lights[0].color.x : 0);
    Image lit = Shot(grayMat, big);
    float under = Lum(GetImageColor(lit, W/2, H/2)), far = Lum(GetImageColor(lit, W/2 + 100, H/2));
    UnloadImage(lit);
    CHECK(under > far + 30 && under > night + 30, "the lamp lights the ground under it (under %.0f, 1.5 m away %.0f, moonlight %.0f)", under, far, night);
    UnloadMesh(quad);
    return Test_Close("pbr_test");
}
