// Render test: frames drawn into the hidden window and into an offscreen target (Render_BeginTarget)
// match, and the shadow pass works in both (it binds its own framebuffer, then must return to the
// target), and a textured glTF draws its texture in its own batch. The Environment's post effects:
// SSAO darkens the ground at a box's foot, bloom spreads the bright sky, and both turn off cleanly. The start of the reference-image checks
// the PBR work will grow. Cascaded shadows reach far from the point the lights center on.
#include "test.h"
#include "scene_internal.h"

#define W 320
#define H 240

static Env env;
static Camera3D cam;

// A frame of the scene; offscreen: into rt (read back the right way up), else the window
static Image Frame(bool offscreen, RenderTexture2D rt)
{
    Image img;
    BeginDrawing();
    ClearBackground(BLACK);
    if (offscreen)
    {
        Render_BeginTarget(rt);
        ClearBackground(BLACK);
        Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.target);
        Render_EndTarget();
        img = LoadImageFromTexture(rt.texture);
        ImageFlipVertical(&img);           // GL textures start at the bottom row
    }
    else
    {
        Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.target);
        img = LoadImageFromScreen();
    }
    EndDrawing();
    return img;
}

static float Lum(Color c) { return 0.299f*c.r + 0.587f*c.g + 0.114f*c.b; }

// Average brightness of a 5x5 block around (x, y)
static float LumAt(Image img, int x, int y)
{
    float s = 0; int n = 0;
    for (int dy = -2; dy <= 2; dy++)
        for (int dx = -2; dx <= 2; dx++)
        {
            int px = x + dx, py = y + dy;
            if (px < 0 || py < 0 || px >= img.width || py >= img.height) continue;
            s += Lum(GetImageColor(img, px, py)); n++;
        }
    return n ? s/n : 0;
}

// Pixels (out of all) that differ by more than tol in any channel
static int Differ(Image a, Image b, int tol)
{
    if (a.width != b.width || a.height != b.height) return a.width*a.height;
    int n = 0;
    for (int y = 0; y < a.height; y++)
        for (int x = 0; x < a.width; x++)
        {
            Color p = GetImageColor(a, x, y), q = GetImageColor(b, x, y);
            if (abs(p.r - q.r) > tol || abs(p.g - q.g) > tol || abs(p.b - q.b) > tol) n++;
        }
    return n;
}



// The frame drawn the way it was before the HDR view: straight to the window, tone mapped by the
// lit shader (the path Render_MainBegin still takes outside Render_ViewBegin / End)
static Color FromV3(Vector3 v) { return (Color){ (unsigned char)Clamp(v.x*255, 0, 255), (unsigned char)Clamp(v.y*255, 0, 255), (unsigned char)Clamp(v.z*255, 0, 255), 255 }; }
static Image FrameDirect(void)
{
    BeginDrawing();
    ClearBackground(BLACK);
    Render_ShadowBegin(cam.target, env.sunDir);
    Scene_Draw(cam.position, 0);
    Render_ShadowEnd();
    DrawRectangle(0, 0, W, H, FromV3(env.skyHorizon));
    DrawRectangleGradientV(0, 0, W, (int)(H*0.55f), FromV3(env.skyTop), FromV3(env.skyHorizon));
    Render_SetViewport((Rectangle){ 0, 0, W, H });
    Render_MainBegin(cam, &env);
    Scene_Draw(cam.position, 0);
    Render_MainEnd();
    Render_ClearViewport();
    Image img = LoadImageFromScreen();
    EndDrawing();
    return img;
}

// A 2 x 2 quad on y = 0 facing up, textured with a red and blue checker (8 x 8 texels, nearest
// filtering), written as an embedded .gltf to the data folder
static void WriteCheckerModel(const char *rel)
{
    float pos[12] = { -1,0,-1,  1,0,-1,  1,0,1,  -1,0,1 };
    float nrm[12] = { 0,1,0, 0,1,0, 0,1,0, 0,1,0 };
    float uv[8] = { 0,0, 1,0, 1,1, 0,1 };
    unsigned short idx[6] = { 0,2,1, 0,3,2 };           // counter-clockwise seen from above
    unsigned char buf[140];
    memcpy(buf, pos, 48); memcpy(buf + 48, nrm, 48); memcpy(buf + 96, uv, 32); memcpy(buf + 128, idx, 12);
    int n;
    char *b64 = EncodeDataBase64(buf, sizeof buf, &n);
    Image img = GenImageChecked(8, 8, 1, 1, (Color){ 220, 40, 40, 255 }, (Color){ 40, 40, 220, 255 });
    int pngSize;
    unsigned char *png = ExportImageToMemory(img, ".png", &pngSize);
    char *png64 = EncodeDataBase64(png, pngSize, &n);
    UnloadImage(img);
    MemFree(png);
    int cap = 4096 + (int)strlen(b64) + (int)strlen(png64);
    char *json = malloc(cap);
    snprintf(json, cap,
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
        "\"materials\":[{\"name\":\"checker\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},\"metallicFactor\":0}}],"
        "\"textures\":[{\"source\":0,\"sampler\":0}],\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],"
        "\"images\":[{\"uri\":\"data:image/png;base64,%s\"}],"
        "\"buffers\":[{\"byteLength\":140,\"uri\":\"data:application/octet-stream;base64,%s\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":128},{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
        "\"accessors\":["
        "{\"bufferView\":0,\"byteOffset\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[-1,0,-1],\"max\":[1,0,1]},"
        "{\"bufferView\":0,\"byteOffset\":48,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
        "{\"bufferView\":0,\"byteOffset\":96,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
        "{\"bufferView\":1,\"byteOffset\":0,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}]}",
        png64, b64);
    SaveFileText(Data_Path(rel), json);
    free(json);
    MemFree(b64);
    MemFree(png64);
}

int main(void)
{
    Test_Open("render_test");
    Play_Init();
    RenderTexture2D rt = LoadRenderTexture(W, H);
    CHECK(IsRenderTextureValid(rt), "offscreen target");

    // A tall post on a pale ground plane, sun from the sky preset at 10:00
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int ground = Scene_Create(CLS_SHAPE, root);
    Scene_Get(ground)->pos = (Vector3){ 0, -0.05f, 0 };
    SHAPE_DATA(Scene_Get(ground))->size = (Vector3){ 60, 0.1f, 60 };
    SHAPE_DATA(Scene_Get(ground))->color = (Color){ 230, 230, 230, 255 };
    int post = Scene_Create(CLS_SHAPE, root);
    Scene_Get(post)->pos = (Vector3){ 0, 4, 0 };
    SHAPE_DATA(Scene_Get(post))->size = (Vector3){ 1, 8, 1 };
    Scene_Sync();
    env = Play_SkyEnv(10);
    CHECK(env.sunDir.y < -0.2f, "the sun is up (%.2f)", env.sunDir.y);
    // Geometry without a normal map keeps no tangents (memory); appending it still works
    CHECK(Scene_Geometry(post)->count > 0 && !Scene_Geometry(post)->tan, "the post's kept mesh has no tangents");
    MeshBuilder copy; MB_Init(&copy);
    MB_AppendBuilder(&copy, Scene_Geometry(post), MatrixIdentity());
    CHECK(copy.count == Scene_Geometry(post)->count && copy.tan && copy.tan[0] == 1.0f && copy.tan[3] == 1.0f, "appended, it gets the default tangent");
    MB_Free(&copy);

    // A ground point inside the post's shadow, and the camera looking at it from the side away from the post
    Vector3 top = { 0, 6, 0 };
    Vector3 q = Vector3Add(top, Vector3Scale(env.sunDir, (top.y - 0.01f)/-env.sunDir.y));
    q.y = 0;
    Vector3 away = Vector3Normalize((Vector3){ q.x, 0, q.z });
    CHECK(Vector3Length((Vector3){ q.x, 0, q.z }) > 1.0f, "the shadow falls beside the post (%.2f)", Vector3Length(q));
    cam = (Camera3D){ Vector3Add(q, Vector3Add(Vector3Scale(away, 8), (Vector3){ 0, 6, 0 })), q, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    Vector2 sp = GetWorldToScreenEx(q, cam, W, H);
    Vector3 lit = Vector3Add(q, Vector3Scale((Vector3){ -away.z, 0, away.x }, 3));     // beside the shadow, in the sun
    Vector2 lp = GetWorldToScreenEx(lit, cam, W, H);
    CHECK(sp.x > 10 && sp.x < W - 10 && sp.y > 10 && sp.y < H - 10 && lp.x > 10 && lp.x < W - 10, "points in view");

    for (int k = 0; k < 2; k++)
    {
        bool off = k == 1;
        const char *where = off ? "offscreen" : "onscreen";
        Image a = Frame(off, rt);
        float shadow = LumAt(a, (int)sp.x, (int)sp.y), sun = LumAt(a, (int)lp.x, (int)lp.y);
        CHECK(shadow < sun*0.8f, "%s: the post casts a shadow (shadow %.0f, sun %.0f)", where, shadow, sun);
        UnloadImage(a);
    }

    // The same frame onscreen and offscreen
    Image on = Frame(false, rt), off = Frame(true, rt);
    int diff = Differ(on, off, 6);
    CHECK(diff < W*H/100, "offscreen matches onscreen (%d pixels differ)", diff);
    UnloadImage(on); UnloadImage(off);

    // The window is drawn to again after the target ends
    CHECK(!Render_TargetActive());
    Image again = Frame(false, rt);
    CHECK(LumAt(again, W/2, H/2) > 5, "drawing to the window after a target");
    UnloadImage(again);

    // The HDR view keeps the old tone curve: the frame matches the one drawn straight to the window
    // (the sky backdrop goes through the unlit shader's inverse curve, the scene through the post pass)
    Image hdrImg = Frame(false, rt), direct = FrameDirect();
    int hdrDiff = Differ(hdrImg, direct, 8);
    CHECK(hdrDiff < W*H/50, "the HDR view matches the old tone mapping (%d pixels differ)", hdrDiff);
    CHECK(!Render_ViewActive(), "the HDR view ends with the frame");
    // Exposure scales the image before the curve: half of it darkens the lit ground (less than half:
    // it is bright, in the curve's compressed top)
    Render_SetExposure(0.5f);
    Image dim = Frame(false, rt);
    Render_SetExposure(1.0f);
    float litOn = LumAt(hdrImg, (int)lp.x, (int)lp.y), litDim = LumAt(dim, (int)lp.x, (int)lp.y);
    CHECK(litDim < litOn - 8 && litDim > litOn*0.4f, "half the exposure darkens the image (%.0f -> %.0f)", litOn, litDim);
    UnloadImage(hdrImg); UnloadImage(direct); UnloadImage(dim);

    // A textured glTF: its material keeps the texture, tangents are made from the UVs, the scene
    // batches it apart from the untextured shapes, and both checker colors reach the screen
    WriteCheckerModel("models/checker.gltf");
    const ModelRes *ck = Res_Model("models/checker.gltf");
    int ckMat = ck->ok && ck->mesh.count ? MB_TriMaterial(&ck->mesh, 0) : 0;
    CHECK(ck->ok && ckMat > 0 && Mat_Get(ckMat)->baseTex.id, "checker.gltf loads with its texture (material %d)", ckMat);
    CHECK(ck->mesh.tan && fabsf(ck->mesh.tan[0]) > 0.9f && fabsf(ck->mesh.tan[3]) > 0.9f, "tangents follow the U direction (%.2f, w %.2f)", ck->mesh.tan ? ck->mesh.tan[0] : 0, ck->mesh.tan ? ck->mesh.tan[3] : 0);
    int batches = Scene_BatchCount();
    Vector3 spot = Vector3Scale(away, -12);             // away from the post's shadow
    int quad = Scene_Create(CLS_MODEL, root);
    Scene_Get(quad)->pos = spot;
    snprintf(MODEL_DATA(Scene_Get(quad))->path, OBJ_NAME, "models/checker.gltf");
    Scene_Sync();
    cam = (Camera3D){ Vector3Add(spot, (Vector3){ 0, 4, 0 }), spot, { 0, 0, -1 }, 50, CAMERA_PERSPECTIVE };
    Image tex = Frame(true, rt);
    CHECK(Scene_BatchCount() > batches, "the textured material gets its own batch (%d -> %d)", batches, Scene_BatchCount());
    int red = 0, blue = 0;
    for (int y = H/2 - 40; y < H/2 + 40; y++)
        for (int x = W/2 - 40; x < W/2 + 40; x++)
        {
            Color c = GetImageColor(tex, x, y);
            if (c.r > c.b*2 && c.r > 40) red++;
            if (c.b > c.r*2 && c.b > 40) blue++;
        }
    CHECK(red > 1000 && blue > 1000, "the checker texture is drawn (%d red, %d blue pixels of 6400)", red, blue);
    UnloadImage(tex);

    // Cascaded shadows: the maps follow the camera's view, not the point lights are gathered around,
    // and reach far: a wide block 140 units away shadows the ground with the light center at the
    // camera (the old single map covered 75 units around it)
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    ground = Scene_Create(CLS_SHAPE, root);
    Scene_Get(ground)->pos = (Vector3){ 0, -0.05f, 0 };
    SHAPE_DATA(Scene_Get(ground))->size = (Vector3){ 600, 0.1f, 600 };
    SHAPE_DATA(Scene_Get(ground))->color = (Color){ 230, 230, 230, 255 };
    int block = Scene_Create(CLS_SHAPE, root);
    Scene_Get(block)->pos = (Vector3){ 0, 4, 0 };
    SHAPE_DATA(Scene_Get(block))->size = (Vector3){ 8, 8, 8 };
    Scene_Sync();
    Vector3 corner = { 0, 7, 0 };
    Vector3 fq = Vector3Add(corner, Vector3Scale(env.sunDir, (corner.y - 0.01f)/-env.sunDir.y));
    fq.y = 0;
    Vector3 faway = Vector3Normalize((Vector3){ fq.x, 0, fq.z });
    cam = (Camera3D){ Vector3Add(fq, Vector3Add(Vector3Scale(faway, 135), (Vector3){ 0, 40, 0 })), fq, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    CHECK(Render_ShadowCascades(cam, (float)W/H, env.sunDir) == SHADOW_CASCADES, "%d cascades", SHADOW_CASCADES);
    Vector2 fsp = GetWorldToScreenEx(fq, cam, W, H);
    Vector3 flit = Vector3Add(fq, Vector3Scale((Vector3){ -faway.z, 0, faway.x }, 14));
    Vector2 flp = GetWorldToScreenEx(flit, cam, W, H);
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.position);
    Image far = LoadImageFromScreen();
    EndDrawing();
    float fshadow = LumAt(far, (int)fsp.x, (int)fsp.y), fsun = LumAt(far, (int)flp.x, (int)flp.y);
    CHECK(fshadow < fsun*0.8f, "a shadow 140 units away (shadow %.0f, sun %.0f)", fshadow, fsun);
    UnloadImage(far);

    // Culling: the main pass keeps boxes in the view frustum; a shadow map keeps boxes over its
    // square, as far toward the sun as they are, and drops the rest; outside the passes nothing is culled
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    BoundingBox ahead = { Vector3Add(fq, (Vector3){ -1, 0, -1 }), Vector3Add(fq, (Vector3){ 1, 2, 1 }) };
    Vector3 bp = Vector3Subtract(cam.position, Vector3Scale(fwd, 20));
    BoundingBox behind = { Vector3Subtract(bp, (Vector3){ 1, 1, 1 }), Vector3Add(bp, (Vector3){ 1, 1, 1 }) };
    BeginDrawing();
    Render_SetViewport((Rectangle){ 0, 0, W, H });
    Render_MainBegin(cam, &env);
    bool seeAhead = Render_BoxVisible(ahead), seeBehind = Render_BoxVisible(behind);
    Render_MainEnd();
    Render_ClearViewport();
    Render_ShadowCascades(cam, (float)W/H, env.sunDir);
    Render_ShadowBeginCascade(0);
    Vector3 nearPt = Vector3Add(cam.position, Vector3Scale(fwd, 3));
    Vector3 sunward = Vector3Subtract(nearPt, Vector3Scale(env.sunDir, 60));     // high up toward the sun
    Vector3 aside = Vector3Add(nearPt, Vector3Scale((Vector3){ -faway.z, 0, faway.x }, 120));
    #define BOX_AT(p) ((BoundingBox){ Vector3Subtract(p, (Vector3){ 0.5f, 0.5f, 0.5f }), Vector3Add(p, (Vector3){ 0.5f, 0.5f, 0.5f }) })
    bool castNear = Render_BoxVisible(BOX_AT(nearPt)), castSunward = Render_BoxVisible(BOX_AT(sunward)), castAside = Render_BoxVisible(BOX_AT(aside));
    float texel0 = Render_ShadowTexel();
    Render_ShadowEnd();
    Render_ShadowBeginCascade(SHADOW_CASCADES - 1);
    float texelLast = Render_ShadowTexel();
    Render_ShadowEnd();
    EndDrawing();
    CHECK(seeAhead && !seeBehind, "the view frustum keeps the box ahead (%d) and drops the one behind (%d)", seeAhead, seeBehind);
    CHECK(castNear && castSunward && !castAside, "the near map keeps casters over it (%d) and toward the sun (%d), drops one aside (%d)", castNear, castSunward, castAside);
    CHECK(texel0 > 0 && texelLast > texel0*4, "the far map's texels are coarser (%.3f -> %.3f)", texel0, texelLast);
    CHECK(Render_BoxVisible(behind) && Render_ShadowTexel() == 0, "nothing is culled outside the passes");
    #undef BOX_AT

    // A caster outside the view still shadows what is in it: looking down at the block's shadow
    // from close above, with the block out of the frame
    Vector3 inShadow = Vector3Subtract(fq, Vector3Scale(faway, 1.5f)), inSun = Vector3Add(fq, Vector3Scale(faway, 1.5f));
    cam = (Camera3D){ Vector3Add(fq, (Vector3){ faway.x*0.5f, 5, faway.z*0.5f }), fq, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    Vector2 bsp = GetWorldToScreenEx((Vector3){ 0, 4, 0 }, cam, W, H);
    CHECK(bsp.x < 0 || bsp.x > W || bsp.y < 0 || bsp.y > H, "the block is out of the frame (%.0f, %.0f)", bsp.x, bsp.y);
    Vector2 isp = GetWorldToScreenEx(inShadow, cam, W, H), usp = GetWorldToScreenEx(inSun, cam, W, H);
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.position);
    Image outOfView = LoadImageFromScreen();
    EndDrawing();
    float os = LumAt(outOfView, (int)isp.x, (int)isp.y), ou = LumAt(outOfView, (int)usp.x, (int)usp.y);
    CHECK(os < ou*0.8f, "a caster out of view still casts its shadow (shadow %.0f, sun %.0f)", os, ou);
    UnloadImage(outOfView);

    // A caster far toward the sun, past the light camera's near plane (a low sun's mountain): the cull
    // keeps it and it still shadows open ground (depth clamp). Sampled at the screen's center, the
    // camera's target, before and after adding it.
    Vector3 open = { 60, 0, 60 };
    Vector3 farPt = Vector3Subtract(open, Vector3Scale(env.sunDir, 700));
    cam = (Camera3D){ Vector3Add(open, (Vector3){ 0, 20, 20 }), open, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.position);
    Image beforeFar = LoadImageFromScreen();
    EndDrawing();
    int distant = Scene_Create(CLS_SHAPE, root);
    Scene_Get(distant)->pos = farPt;
    SHAPE_DATA(Scene_Get(distant))->size = (Vector3){ 30, 30, 30 };
    Scene_Sync();
    BeginDrawing();
    Render_ShadowCascades(cam, (float)W/H, env.sunDir);
    bool castFar = true;
    for (int i = 0; i < SHADOW_CASCADES; i++)
    {
        Render_ShadowBeginCascade(i);
        castFar = castFar && Render_BoxVisible((BoundingBox){ Vector3Subtract(farPt, (Vector3){ 15, 15, 15 }), Vector3Add(farPt, (Vector3){ 15, 15, 15 }) });
        Render_ShadowEnd();
    }
    EndDrawing();
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.position);
    Image afterFar = LoadImageFromScreen();
    EndDrawing();
    float litOpen = LumAt(beforeFar, W/2, H/2), shadedOpen = LumAt(afterFar, W/2, H/2);
    CHECK(castFar, "every map keeps a caster 700 units toward the sun");
    CHECK(shadedOpen < litOpen*0.8f, "a caster 700 units toward the sun still casts its shadow (%.0f, %.0f in sun)", shadedOpen, litOpen);
    UnloadImage(beforeFar);
    UnloadImage(afterFar);

    // A terrain that rises to its edge toward the sun (the sample's mountain ring): the sun sees only
    // its back faces, and it still shades the flat ground in front of it. Sampled at the screen's
    // center with the terrain casting and not.
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    Vector3 sunFlat = Vector3Normalize((Vector3){ -env.sunDir.x, 0, -env.sunDir.z });
    SaveFileText(Data_Path("scripts/_wall.lua"), TextFormat(
        "function height(node, x, z) local d = x * %.4f + z * %.4f - 20 return d > 0 and d * 4 or 0 end\n", sunFlat.x, sunFlat.z));
    int wall = Scene_Create(CLS_TERRAIN, root);
    TerrainData *wd = TERRAIN_DATA(Scene_Get(wall));
    snprintf(wd->path, OBJ_NAME, "scripts/_wall.lua");
    wd->size = 100; wd->resolution = 100;
    Scene_Sync();
    Vector3 foot = Vector3Scale(sunFlat, -10);                  // flat ground 30 m in front of the wall
    cam = (Camera3D){ Vector3Add(foot, Vector3Add(Vector3Scale(sunFlat, -12), (Vector3){ 0, 8, 0 })), foot, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    float wallLum[2];
    for (int k = 0; k < 2; k++)
    {
        wd->castShadow = k == 1;
        BeginDrawing();
        ClearBackground(BLACK);
        Play_RenderView(cam, (Rectangle){ 0, 0, W, H }, &env, cam.position);
        Image wi = LoadImageFromScreen();
        EndDrawing();
        wallLum[k] = LumAt(wi, W/2, H/2);
        UnloadImage(wi);
    }
    CHECK(wallLum[1] < wallLum[0]*0.8f, "a terrain seen from behind by the sun casts its shadow (%.0f, %.0f without)", wallLum[1], wallLum[0]);
    remove(Data_Path("scripts/_wall.lua"));

    // Post effects from the scene's Environment (Play_RenderView passes them to Render_SetPostFx)
    Scene_Clear();
    root = Scene_Create(CLS_NODE3D, -1);
    ground = Scene_Create(CLS_SHAPE, root);
    Scene_Get(ground)->pos = (Vector3){ 0, -0.05f, 0 };
    SHAPE_DATA(Scene_Get(ground))->size = (Vector3){ 400, 0.1f, 400 };
    SHAPE_DATA(Scene_Get(ground))->color = (Color){ 120, 120, 120, 255 };
    int box = Scene_Create(CLS_SHAPE, root);
    Scene_Get(box)->pos = (Vector3){ 0, 1, 0 };
    SHAPE_DATA(Scene_Get(box))->size = (Vector3){ 2, 2, 2 };
    int envNode = Scene_Create(CLS_ENVIRONMENT, root);
    EnvironmentData *ed = ENVIRONMENT_DATA(Scene_Get(envNode));
    ed->clouds = 0;
    Scene_Sync();
    CHECK(ed->bloom && ed->ssao, "a new Environment has bloom and SSAO on");
    cam = (Camera3D){ { 0, 2.5f, 6 }, { 0, 0.3f, 0 }, { 0, 1, 0 }, 50, CAMERA_PERSPECTIVE };
    Vector2 footP = GetWorldToScreenEx((Vector3){ 0, 0, 1.08f }, cam, W, H);       // ground just in front of the box
    Vector2 openP = GetWorldToScreenEx((Vector3){ 2.6f, 0, 0.5f }, cam, W, H);      // ground well away from it
    ed->bloom = false; ed->ssao = false;
    Image plain = Frame(false, rt);
    ed->ssao = true;
    Image ao = Frame(false, rt);
    float footOff = LumAt(plain, (int)footP.x, (int)footP.y), footOn = LumAt(ao, (int)footP.x, (int)footP.y);
    float openOff = LumAt(plain, (int)openP.x, (int)openP.y), openOn = LumAt(ao, (int)openP.x, (int)openP.y);
    // SSAO runs at half size and its blur spans 4x4 half-size texels: in this 320x240 window that
    // softens the contact band, so the foot darkens about 9% (12% at full size)
    CHECK(footOn < footOff*0.92f, "SSAO darkens the ground at the box's foot (%.0f -> %.0f)", footOff, footOn);
    CHECK(openOn > openOff*0.95f, "SSAO leaves open ground alone (%.0f -> %.0f)", openOff, openOn);
    CHECK(LumAt(ao, W/2, 6) > LumAt(plain, W/2, 6) - 1, "SSAO leaves the sky alone");
    ed->ssao = false; ed->bloom = true; ed->bloomThreshold = 0.5f; ed->bloomIntensity = 1.0f;
    Image bloom = Frame(false, rt);
    int bloomDiff = Differ(plain, bloom, 2);
    float skyOff = 0, skyOn = 0;
    for (int x = 20; x < W - 20; x += 10) { skyOff += LumAt(plain, x, 4); skyOn += LumAt(bloom, x, 4); }
    CHECK(bloomDiff > W*H/10 && skyOn > skyOff, "bloom brightens the bright sky (%d pixels change)", bloomDiff);
    ed->bloom = false;
    Image fxOff = Frame(false, rt);
    CHECK(Differ(plain, fxOff, 1) == 0, "turning the effects off restores the frame");
    PostFx fx = Render_PostFx();
    CHECK(!fx.bloom && !fx.ssao, "Render_PostFx follows the Environment");
    UnloadImage(plain); UnloadImage(ao); UnloadImage(bloom); UnloadImage(fxOff);
    Render_SetPostFx(NULL);

    UnloadRenderTexture(rt);
    return Test_Close("render_test");
}
