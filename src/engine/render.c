// Rendering: the PBR lit shader with cascaded sun shadows, point/spot lights, image-based sky light and fog;
// the shadow pass, the HDR view and its post pass (SSAO, bloom, tone curve)
#include "internal.h"

#define SHADOW_RES     4096       // the shadow atlas: one map, or SHADOW_CASCADES maps in a 2x2 grid
#define SHADOW_EXTENT  150.0f     // world units covered by the single map (Render_ShadowBegin)
#define SHADOW_NEAR    1.0
#define SHADOW_FAR     1200.0
#define SHADOW_BACK    500.0f     // the light camera sits this far back from a map's center
#define SHADOW_DISTANCE 250.0f    // cascades cover the view out to this distance
#define SHADOW_LAMBDA  0.8f       // cascade splits: 0 even, 1 logarithmic
#define MAIN_NEAR      0.2
#define MAIN_FAR       2500.0

Prims prim;

// ----------------------------------------------------------------------------
// Shaders: the GLSL files of src/engine/shaders, compiled in (shaders_embed.c). A project can replace
// any of them with a file of the same name in its shaders/ folder; Render_PollShaders reloads those
// when they change, and a file that does not compile leaves the shader as it was.
// ----------------------------------------------------------------------------
extern const char *const Shader_BuiltinFiles[][2];

// PR_LIT_INST / PR_DEPTH_INST: lit and depth compiled with INSTANCED defined (GPU instancing); after the others
enum { PR_LIT, PR_DEPTH, PR_POST, PR_UNLIT, PR_BRDF, PR_SKY, PR_SSAO, PR_AOBLUR, PR_BLOOMDOWN, PR_BLOOMUP, PR_LIT_INST, PR_DEPTH_INST, PR_COUNT };
typedef struct Program {
    const char *vs, *fs;                // file names; vs NULL: raylib's default vertex shader
    const char *define;                 // a line put after the vertex shader's #version line (NULL: none)
    Shader sh;
    long vsTime, fsTime;                // the project's override files (0: none)
} Program;
static Program progs[PR_COUNT] = {
    { .vs = "lit.vs", .fs = "lit.fs" }, { .vs = "depth.vs", .fs = "depth.fs" }, { .fs = "post.fs" }, { .fs = "unlit.fs" },
    { .fs = "brdf.fs" }, { .fs = "skyspec.fs" }, { .fs = "ssao.fs" }, { .fs = "ao_blur.fs" },
    { .fs = "bloom_down.fs" }, { .fs = "bloom_up.fs" },
    { .vs = "lit.vs", .fs = "lit.fs", .define = "#define INSTANCED" }, { .vs = "depth.vs", .fs = "depth.fs", .define = "#define INSTANCED" },
};
#define litShader   (progs[PR_LIT].sh)
#define depthShader (progs[PR_DEPTH].sh)
#define litInstShader   (progs[PR_LIT_INST].sh)
#define depthInstShader (progs[PR_DEPTH_INST].sh)
#define postShader  (progs[PR_POST].sh)
#define unlitShader (progs[PR_UNLIT].sh)

static const char *BuiltinSource(const char *name)
{
    for (int i = 0; Shader_BuiltinFiles[i][0]; i++) if (strcmp(Shader_BuiltinFiles[i][0], name) == 0) return Shader_BuiltinFiles[i][1];
    return NULL;
}

static const char *OverridePath(const char *name) { return name ? Data_Path(TextFormat("shaders/%s", name)) : NULL; }
static long OverrideTime(const char *name)
{
    const char *f = OverridePath(name);
    return (f && Data_FileExists(f)) ? GetFileModTime(f) : 0;
}

// A shader file's text: the project's override, else the built-in one (free with FreeSource)
static char *Source(const char *name, bool builtinOnly)
{
    if (!name) return NULL;
    const char *f = OverridePath(name);
    if (!builtinOnly && Data_FileExists(f)) return LoadFileText(f);
    const char *b = BuiltinSource(name);
    if (!b) return NULL;
    char *copy = (char *)MemAlloc((unsigned int)strlen(b) + 1);
    strcpy(copy, b);
    return copy;
}

static void FetchLocations(int i);

// The instanced lit program's location of each lit uniform (by the lit program's location), from their names
#define MAX_LIT_LOCS 1024
static int instLoc[MAX_LIT_LOCS];
static char litNames[160][40];
static int litNameLoc[160], litNameCount;

// GetShaderLocation on the lit program, remembering the name for the instanced program's map
static int RecordLit(Shader sh, const char *name)
{
    int loc = GetShaderLocation(sh, name);
    if (litNameCount < 160) { snprintf(litNames[litNameCount], 40, "%s", name); litNameLoc[litNameCount++] = loc; }
    return loc;
}

// The instanced lit program's locations for the lit program's (after either is loaded)
static void MapInstLocs(void)
{
    for (int k = 0; k < MAX_LIT_LOCS; k++) instLoc[k] = -1;
    if (!litInstShader.id || litInstShader.id == rlGetShaderIdDefault()) return;
    for (int n = 0; n < litNameCount; n++)
        if (litNameLoc[n] >= 0 && litNameLoc[n] < MAX_LIT_LOCS) instLoc[litNameLoc[n]] = GetShaderLocation(litInstShader, litNames[n]);
}
static int InstLoc(int litLoc) { return litLoc >= 0 && litLoc < MAX_LIT_LOCS ? instLoc[litLoc] : -1; }

// A lit uniform the whole pass uses: set on both lit programs
static void SetLit(int loc, const void *v, int type)
{
    SetShaderValue(progs[PR_LIT].sh, loc, v, type);
    if (InstLoc(loc) >= 0) SetShaderValue(progs[PR_LIT_INST].sh, InstLoc(loc), v, type);
}
static void SetLitV(int loc, const void *v, int type, int count)
{
    SetShaderValueV(progs[PR_LIT].sh, loc, v, type, count);
    if (InstLoc(loc) >= 0) SetShaderValueV(progs[PR_LIT_INST].sh, InstLoc(loc), v, type, count);
}
static void SetLitMatrix(int loc, Matrix m)
{
    SetShaderValueMatrix(progs[PR_LIT].sh, loc, m);
    if (InstLoc(loc) >= 0) SetShaderValueMatrix(progs[PR_LIT_INST].sh, InstLoc(loc), m);
}

// (Re)loads program i; false (keeping the old one) if it does not compile
static bool LoadProgram(int i, bool builtinOnly)
{
    Program *pr = &progs[i];
    char *vs = Source(pr->vs, builtinOnly), *fs = Source(pr->fs, builtinOnly);
    if (vs && pr->define)               // after the #version line, which must stay first
    {
        char *ver = strstr(vs, "#version");
        char *nl = strchr(ver ? ver : vs, '\n');
        size_t head = nl ? (size_t)(nl - vs) + 1 : strlen(vs);
        char *with = (char *)MemAlloc((unsigned int)(strlen(vs) + strlen(pr->define) + 3));
        memcpy(with, vs, head);
        sprintf(with + head, "%s\n%s", pr->define, vs + head);
        MemFree(vs);
        vs = with;
    }
    Shader sh = LoadShaderFromMemory(vs, fs);
    if (vs) MemFree(vs);
    if (fs) MemFree(fs);
    if (!IsShaderValid(sh) || sh.id == rlGetShaderIdDefault())
    {
        TraceLog(LOG_WARNING, "SHADER: %s / %s did not compile: kept the previous one", pr->vs ? pr->vs : "default", pr->fs);
        return false;
    }
    if (pr->sh.id && pr->sh.id != rlGetShaderIdDefault()) UnloadShader(pr->sh);
    pr->sh = sh;
    FetchLocations(i);
    if (i == PR_LIT || i == PR_LIT_INST) MapInstLocs();
    return true;
}

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
static Material litMat, depthMat;
static RenderTexture2D shadowRT;
static bool inShadow = false;
static bool vpSet = false;
static Rectangle vpRect;
// The sun's shadow maps: per map its light view-projection, its rectangle in the atlas (x, y, w, h
// in 0..1) and its world units per texel
// reach: how far along the sun's direction past the center a shadow can fall (a cascade's sphere
// radius; the single map: no limit); zfar: the light camera's far plane, just past it
typedef struct ShadowMap { Matrix vp; Vector4 rect; float texelW; Vector3 center, rx, ry, d; float extent, reach, zfar; } ShadowMap;
static ShadowMap shadowMaps[SHADOW_CASCADES];
static int shadowCount = 0;
static int shadowCur = -1;              // the map being drawn (in the shadow pass)
// Render_BoxVisible: the main pass's view frustum planes (a, b, c, d: inside where ax + by + cz + d >= 0)
static Vector4 frustum[6];
static bool frustumSet = false;

static int locViewPos, locSunDir, locSunColor, locAmbSky, locAmbGround;
static int locFogColor, locFogDensity, locShadowMap, locShadowTexel, locShadowCount;
static int locLightVP[SHADOW_CASCADES], locShadowRect[SHADOW_CASCADES], locShadowBias[SHADOW_CASCADES];
static int locIsWater, locTime, locOutputLinear, locPhysicalFalloff;
static int locLightCount, locLPos, locLCol, locLDir, locLCone, locLRange;
// material uniforms, set per draw (lit; depth: alphaMode and alphaCutoff)
static int locMetallic, locRoughness, locSpecular, locNormalScale, locOcclusion, locEmissive, locAlphaMode, locAlphaCutoff, locDrawSide, locUvScale;
static int locDepthAlphaMode, locDepthAlphaCutoff, locDepthUvScale;
static int locDepthInstAlphaMode, locDepthInstAlphaCutoff, locDepthInstUvScale;
static int locExposure, locUseAo, locUseBloom, locBloomIntensity, locAoTex, locBloomTex;
static int locSsaoTexel, locSsaoTanHalf, locSsaoNearFar, locSsaoRadius, locSsaoIntensity, locSsaoSamples, locSsaoFade;
static int locBlurTexel, locBlurNearFar, locBlurDepth;
static int locDownTexel, locDownFirst, locDownExposure, locDownThreshold, locUpTexel, locUpSpread, locUpCurrent;
static int locBrdfSize, locSkySize, locSkyTop, locSkyHorizon;
static int locProbeCount, locProbeTex[MAX_PROBE_VOLUMES], locProbeOrigin, locProbeStep, locProbeDims, locProbeScale, locProbeBias;
static int locReflCount, locReflAtlas, locReflLevel, locReflCell, locReflMin, locReflMax, locReflCenter, locReflParams;
// SetMat: the surface of DrawPart and of material 0 (the look builders and shapes have had all along)
static float shimRoughness = 0.58f, shimSpecular = 0.67f;
static Vector3 shimEmissive;
// 1x1 default maps, and the image-based light tables
static Texture2D flatNormal;
static Texture2D brdfTex, skyTex;
static unsigned int brdfFbo, skyFbo;
static Vector3 skyTopMade = { -1, -1, -1 }, skyHorizonMade;
#define SHADOW_SLOT 11                  // a texture unit no material map uses (DrawMesh binds map i to unit i)
#define PROBE_SLOT  12                  // light probe volumes: units 12..15
#define REFL_SLOT   9                   // the reflection probe atlas (raylib's prefilter map slot, which no material uses)
static RenderProbe probes[MAX_PROBE_VOLUMES];
static int probeCount = 0;
static RenderReflection refls[MAX_REFLECTION_PROBES];
static int reflCount = 0;
static unsigned int reflAtlas = 0;
static bool captureActive = false;      // Render_CaptureBegin: linear output into the whole target
static float baseFogDensity = 0.003f;
static bool in3D = false;           // inside a 3D pass: back faces are culled
static bool doubleSided = false;    // Render_SetDoubleSided

// The host's offscreen target (Render_BeginTarget), and the framebuffer the passes draw into: the
// host's target, or the HDR view's target inside Render_ViewBegin / End. Passes that bind framebuffers
// of their own (the shadow map) bind it again when they end, and the main pass sizes its viewport from it.
static RenderTexture2D target, bound;
static bool targetSet = false, boundSet = false;

void Render_BeginTarget(RenderTexture2D rt)
{
    BeginTextureMode(rt);
    target = bound = rt;
    targetSet = boundSet = true;
}

void Render_EndTarget(void)
{
    if (!targetSet) return;
    EndTextureMode();
    targetSet = boundSet = false;
}

bool Render_TargetActive(void) { return targetSet; }

// ----------------------------------------------------------------------------
// HDR view: a float target (multisampled when the window would be), resolved and tone mapped into
// the view's rectangle by one post pass
// ----------------------------------------------------------------------------
// rlgl has no multisampled renderbuffers: raylib's GL loader (glad, inside libraylib) has the calls
#ifdef _WIN32
#define GLAPI_CC __stdcall
#else
#define GLAPI_CC
#endif
extern void (GLAPI_CC *glad_glGenRenderbuffers)(int n, unsigned int *ids);
extern void (GLAPI_CC *glad_glDeleteRenderbuffers)(int n, const unsigned int *ids);
extern void (GLAPI_CC *glad_glBindRenderbuffer)(unsigned int target, unsigned int id);
extern void (GLAPI_CC *glad_glRenderbufferStorageMultisample)(unsigned int target, int samples, unsigned int format, int w, int h);
#define GL_RENDERBUFFER_         0x8D41
#define GL_R11F_G11F_B10F_       0x8C3A   // HDR color without alpha: 4 bytes a pixel, half of RGBA16F
#define GL_DEPTH_COMPONENT24_    0x81A6
#define GL_FRAMEBUFFER_          0x8D40
#define GL_COLOR_BUFFER_BIT_     0x4000
#define GL_DEPTH_BUFFER_BIT_     0x0100
static unsigned int LoadViewDepth(int w, int h);
static unsigned int LoadHdrColor(int w, int h);

typedef struct HdrTarget {
    int w, h, samples;
    unsigned int msaaFbo, msaaColor;    // samples > 0: drawn into, then resolved into fbo
    unsigned int fbo;                   // color: the float texture the post pass reads
    Texture2D color;
    Texture2D depth;                    // fbo's depth (resolved from msaaFbo when SSAO needs it)
} HdrTarget;

// Post effects: their settings, and the targets they draw into (sized with the HDR view)
#define BLOOM_LEVELS 6
typedef struct PostTargets {
    int w, h;                           // the HDR view's size they were made for
    Texture2D aoRaw, ao;                // SSAO at half size, then blurred and upsampled to full size (one channel)
    unsigned int aoRawFbo, aoFbo;
    int levels;                         // bloom: down[0] is half size, each next half again
    Texture2D down[BLOOM_LEVELS], up[BLOOM_LEVELS];
    unsigned int downFbo[BLOOM_LEVELS], upFbo[BLOOM_LEVELS];
} PostTargets;
static PostTargets post;
static PostFx postFx;                   // all off
static Vector2 viewTanHalf;             // the main pass's projection (Render_MainBegin), for SSAO
static bool viewProjSet = false;

static HdrTarget hdr;
static bool hdrActive = false;
static Rectangle hdrView;               // where Render_ViewEnd draws it, in the host's 2D units
static int hdrSamples = 0;              // Render_Init: 4, or 0 where the window has no MSAA either
static float exposure = 1.0f;

static unsigned int MsaaBuffer(int samples, unsigned int format, int w, int h)
{
    unsigned int id = 0;
    glad_glGenRenderbuffers(1, &id);
    glad_glBindRenderbuffer(GL_RENDERBUFFER_, id);
    glad_glRenderbufferStorageMultisample(GL_RENDERBUFFER_, samples, format, w, h);
    glad_glBindRenderbuffer(GL_RENDERBUFFER_, 0);
    return id;
}

static void FreeHdr(void)
{
    if (hdr.msaaFbo) rlUnloadFramebuffer(hdr.msaaFbo);      // frees its depth buffer too
    if (hdr.msaaColor) glad_glDeleteRenderbuffers(1, &hdr.msaaColor);
    if (hdr.fbo) rlUnloadFramebuffer(hdr.fbo);
    if (hdr.color.id) rlUnloadTexture(hdr.color.id);
    hdr = (HdrTarget){ 0 };             // hdr.depth went with fbo
}

static bool MakeHdr(int w, int h, int samples)
{
    FreeHdr();
    hdr.w = w; hdr.h = h; hdr.samples = samples;
    hdr.color = (Texture2D){ LoadHdrColor(w, h), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16 };     // format: closest raylib has
    hdr.fbo = rlLoadFramebuffer();
    rlFramebufferAttach(hdr.fbo, hdr.color.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    hdr.depth = (Texture2D){ LoadViewDepth(w, h), w, h, 1, 19 };
    rlFramebufferAttach(hdr.fbo, hdr.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
    bool ok = hdr.color.id && hdr.depth.id && rlFramebufferComplete(hdr.fbo);
    if (samples > 0)
    {
        hdr.msaaFbo = rlLoadFramebuffer();
        hdr.msaaColor = MsaaBuffer(samples, GL_R11F_G11F_B10F_, w, h);    // resolving needs the same format
        rlFramebufferAttach(hdr.msaaFbo, hdr.msaaColor, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_RENDERBUFFER, 0);
        rlFramebufferAttach(hdr.msaaFbo, MsaaBuffer(samples, GL_DEPTH_COMPONENT24_, w, h), RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_RENDERBUFFER, 0);
        ok = ok && rlFramebufferComplete(hdr.msaaFbo);
    }
    rlBindFramebuffer(GL_FRAMEBUFFER_, 0);
    if (!ok) { TraceLog(LOG_WARNING, "HDR view target %dx%d (%d samples) incomplete", w, h, samples); FreeHdr(); }
    return ok;
}

static void FreePost(void)
{
    if (post.aoRawFbo) rlUnloadFramebuffer(post.aoRawFbo);     // frees the attached textures too
    if (post.aoFbo) rlUnloadFramebuffer(post.aoFbo);
    for (int i = 0; i < BLOOM_LEVELS; i++)
    {
        if (post.downFbo[i]) rlUnloadFramebuffer(post.downFbo[i]);
        if (post.upFbo[i]) rlUnloadFramebuffer(post.upFbo[i]);
    }
    post = (PostTargets){ 0 };
}

// A color target the passes draw into, filtered linearly and clamped at the edges.
// format POST_HDR: HDR color like the view's (LoadHdrColor)
#define POST_HDR (-1)
static Texture2D PostTarget(int w, int h, int format, unsigned int *fbo)
{
    Texture2D t = { format == POST_HDR ? LoadHdrColor(w, h) : rlLoadTexture(NULL, w, h, format, 1), w, h, 1,
                    format == POST_HDR ? PIXELFORMAT_UNCOMPRESSED_R16G16B16A16 : format };
    rlTextureParameters(t.id, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(t.id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(t.id, RL_TEXTURE_WRAP_S, RL_TEXTURE_WRAP_CLAMP);
    rlTextureParameters(t.id, RL_TEXTURE_WRAP_T, RL_TEXTURE_WRAP_CLAMP);
    *fbo = rlLoadFramebuffer();
    rlFramebufferAttach(*fbo, t.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    if (!rlFramebufferComplete(*fbo)) TraceLog(LOG_WARNING, "post target %dx%d incomplete", w, h);
    rlBindFramebuffer(GL_FRAMEBUFFER_, 0);
    return t;
}

// The post targets for the HDR view's size, made when first needed
static void EnsurePost(bool ao, bool bloom)
{
    if (post.w != hdr.w || post.h != hdr.h) { FreePost(); post.w = hdr.w; post.h = hdr.h; }
    if (ao && !post.aoFbo)
    {
        // SSAO is the costliest pass (many scattered depth reads per pixel): it runs on a quarter of the
        // pixels, and the depth-aware blur brings it back to full size without bleeding across edges
        post.aoRaw = PostTarget((hdr.w + 1)/2, (hdr.h + 1)/2, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE, &post.aoRawFbo);
        post.ao = PostTarget(hdr.w, hdr.h, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE, &post.aoFbo);
    }
    if (bloom && !post.levels)
    {
        int w = hdr.w/2, h = hdr.h/2;
        while (post.levels < BLOOM_LEVELS && w >= 4 && h >= 4)
        {
            int i = post.levels++;
            post.down[i] = PostTarget(w, h, POST_HDR, &post.downFbo[i]);
            post.up[i] = PostTarget(w, h, POST_HDR, &post.upFbo[i]);
            w /= 2; h /= 2;
        }
    }
}

// One full-target pass: src drawn through sh over all of the target, replacing what was there
// (extra: a second texture at sampler location extraLoc). Texture coordinates follow OpenGL's (v up)
// in the source and the target alike.
static void PostPass(unsigned int fbo, Texture2D dst, Shader sh, Texture2D src, int extraLoc, Texture2D extra)
{
    BeginTextureMode((RenderTexture2D){ fbo, dst, { 0 } });
    rlSetBlendFactors(1, 0, 0x8006);    // replace: glBlendFunc(ONE, ZERO)
    BeginBlendMode(BLEND_CUSTOM);
    BeginShaderMode(sh);
    if (extraLoc >= 0 && extra.id) SetShaderValueTexture(sh, extraLoc, extra);
    DrawTexturePro(src, (Rectangle){ 0, 0, (float)src.width, (float)-src.height }, (Rectangle){ 0, 0, (float)dst.width, (float)dst.height }, (Vector2){ 0, 0 }, 0, WHITE);
    EndShaderMode();
    EndBlendMode();
    EndTextureMode();
}

// SSAO into post.ao from the view's depth; false if it is off
static bool RunSsao(void)
{
    if (!postFx.ssao || !viewProjSet || !hdr.depth.id || postFx.ssaoIntensity <= 0) return false;
    EnsurePost(true, false);
    if (!post.aoFbo) return false;
    Shader sh = progs[PR_SSAO].sh, bl = progs[PR_AOBLUR].sh;
    Vector2 depthTexel = { 1.0f/hdr.w, 1.0f/hdr.h }, aoTexel = { 1.0f/post.aoRaw.width, 1.0f/post.aoRaw.height };
    Vector2 nf = { (float)MAIN_NEAR, (float)MAIN_FAR };
    SetShaderValue(sh, locSsaoTexel, &depthTexel, SHADER_UNIFORM_VEC2);     // normals from neighboring depth texels
    SetShaderValue(sh, locSsaoTanHalf, &viewTanHalf, SHADER_UNIFORM_VEC2);
    SetShaderValue(sh, locSsaoNearFar, &nf, SHADER_UNIFORM_VEC2);
    SetShaderValue(sh, locSsaoRadius, &postFx.ssaoRadius, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, locSsaoIntensity, &postFx.ssaoIntensity, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, locSsaoSamples, &postFx.ssaoSamples, SHADER_UNIFORM_INT);
    SetShaderValue(sh, locSsaoFade, &postFx.ssaoDistance, SHADER_UNIFORM_FLOAT);
    PostPass(post.aoRawFbo, post.aoRaw, sh, hdr.depth, -1, (Texture2D){ 0 });
    SetShaderValue(bl, locBlurTexel, &aoTexel, SHADER_UNIFORM_VEC2);        // steps of one half-size AO texel
    SetShaderValue(bl, locBlurNearFar, &nf, SHADER_UNIFORM_VEC2);
    PostPass(post.aoFbo, post.ao, bl, post.aoRaw, locBlurDepth, hdr.depth);
    return true;
}

// Bloom into post.up[0] (half size, exposed); false if it is off
static bool RunBloom(void)
{
    if (!postFx.bloom || postFx.bloomIntensity <= 0) return false;
    EnsurePost(false, true);
    if (post.levels < 2) return false;
    Shader dn = progs[PR_BLOOMDOWN].sh, up = progs[PR_BLOOMUP].sh;
    SetShaderValue(dn, locDownExposure, &exposure, SHADER_UNIFORM_FLOAT);
    SetShaderValue(dn, locDownThreshold, &postFx.bloomThreshold, SHADER_UNIFORM_FLOAT);
    for (int i = 0; i < post.levels; i++)
    {
        Texture2D src = i == 0 ? hdr.color : post.down[i - 1];
        Vector2 texel = { 1.0f/src.width, 1.0f/src.height };
        int first = i == 0 ? 1 : 0;
        SetShaderValue(dn, locDownTexel, &texel, SHADER_UNIFORM_VEC2);
        SetShaderValue(dn, locDownFirst, &first, SHADER_UNIFORM_INT);
        PostPass(post.downFbo[i], post.down[i], dn, src, -1, (Texture2D){ 0 });
    }
    SetShaderValue(up, locUpSpread, &postFx.bloomSpread, SHADER_UNIFORM_FLOAT);
    for (int i = post.levels - 2; i >= 0; i--)
    {
        Texture2D src = i == post.levels - 2 ? post.down[i + 1] : post.up[i + 1];
        Vector2 texel = { 1.0f/src.width, 1.0f/src.height };
        SetShaderValue(up, locUpTexel, &texel, SHADER_UNIFORM_VEC2);
        PostPass(post.upFbo[i], post.up[i], up, src, locUpCurrent, post.down[i]);
    }
    return true;
}

Rectangle Render_ViewBegin(Rectangle view)
{
    // the view in pixels of the framebuffer it ends up in
    float sx = targetSet ? 1.0f : (float)GetRenderWidth()/GetScreenWidth(), sy = targetSet ? 1.0f : (float)GetRenderHeight()/GetScreenHeight();
    int w = (int)fmaxf(1, roundf(view.width*sx)), h = (int)fmaxf(1, roundf(view.height*sy));
    if (hdrActive) Render_ViewEnd();
    rlDrawRenderBatchActive();
    if (w != hdr.w || h != hdr.h || hdrSamples != hdr.samples || !hdr.fbo)
        if (!MakeHdr(w, h, hdrSamples) && (hdrSamples == 0 || !MakeHdr(w, h, 0)))
        {
            // no float target: draw straight into the view, tone mapped by the lit shader
            Render_SetViewport(view);
            return view;
        }
    hdrView = view;
    hdrActive = true;
    viewProjSet = false;
    bound = (RenderTexture2D){ hdr.samples ? hdr.msaaFbo : hdr.fbo, { 0, w, h, 1, 0 }, { 0 } };
    boundSet = true;
    BeginTextureMode(bound);
    ClearBackground(BLACK);
    BeginShaderMode(unlitShader);
    return (Rectangle){ 0, 0, (float)w, (float)h };
}

void Render_ViewEnd(void)
{
    if (!hdrActive) { Render_ClearViewport(); return; }
    EndShaderMode();
    EndTextureMode();
    if (hdr.samples)
    {
        rlBindFramebuffer(RL_READ_FRAMEBUFFER, hdr.msaaFbo);
        rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, hdr.fbo);
        bool ssao = postFx.ssao && viewProjSet;     // depth only when SSAO reads it
        rlBlitFramebuffer(0, 0, hdr.w, hdr.h, 0, 0, hdr.w, hdr.h, GL_COLOR_BUFFER_BIT_ | (ssao ? GL_DEPTH_BUFFER_BIT_ : 0));
        rlBindFramebuffer(GL_FRAMEBUFFER_, 0);
    }
    hdrActive = false;
    int useAo = RunSsao() ? 1 : 0, useBloom = RunBloom() ? 1 : 0;
    viewProjSet = false;
    bound = target;
    boundSet = targetSet;
    if (targetSet) BeginTextureMode(target);
    SetShaderValue(postShader, locExposure, &exposure, SHADER_UNIFORM_FLOAT);
    SetShaderValue(postShader, locUseAo, &useAo, SHADER_UNIFORM_INT);
    SetShaderValue(postShader, locUseBloom, &useBloom, SHADER_UNIFORM_INT);
    SetShaderValue(postShader, locBloomIntensity, &postFx.bloomIntensity, SHADER_UNIFORM_FLOAT);
    BeginShaderMode(postShader);
    if (useAo) SetShaderValueTexture(postShader, locAoTex, post.ao);
    if (useBloom) SetShaderValueTexture(postShader, locBloomTex, post.up[0]);
    DrawTexturePro(hdr.color, (Rectangle){ 0, 0, (float)hdr.w, (float)-hdr.h }, hdrView, (Vector2){ 0, 0 }, 0, WHITE);
    EndShaderMode();
}

void Render_SetPostFx(const PostFx *fx)
{
    postFx = fx ? *fx : (PostFx){ 0 };
    postFx.bloomIntensity = fmaxf(postFx.bloomIntensity, 0.0f);
    postFx.bloomThreshold = fmaxf(postFx.bloomThreshold, 0.0f);
    postFx.bloomSpread = Clamp(postFx.bloomSpread, 0.0f, 1.0f);
    postFx.ssaoRadius = fmaxf(postFx.ssaoRadius, 0.01f);
    postFx.ssaoIntensity = fmaxf(postFx.ssaoIntensity, 0.0f);
    postFx.ssaoSamples = postFx.ssaoSamples < 4 ? 4 : (postFx.ssaoSamples > 64 ? 64 : postFx.ssaoSamples);
    if (postFx.ssaoDistance <= 0) postFx.ssaoDistance = 200;
}

PostFx Render_PostFx(void) { return postFx; }

bool Render_ViewActive(void) { return hdrActive; }
void Render_SetExposure(float e) { exposure = fmaxf(e, 0.0f); }
float Render_Exposure(void) { return exposure; }

// Back-face culling on for a 3D pass (until its end); 2D drawing outside the passes is never culled
static void Cull3D(bool on)
{
    in3D = on;
    doubleSided = false;
    rlSetCullFace(RL_CULL_FACE_BACK);
    if (on) rlEnableBackfaceCulling(); else rlDisableBackfaceCulling();
}

// ----------------------------------------------------------------------------
// Mesh builder
// ----------------------------------------------------------------------------
void MB_Init(MeshBuilder *b) { memset(b, 0, sizeof(*b)); }

void MB_Free(MeshBuilder *b)
{
    free(b->pos); free(b->nrm); free(b->uv); free(b->tan); free(b->col); free(b->mat);
    MB_Init(b);
}

void MB_SetMaterial(MeshBuilder *b, int mat) { b->curMat = mat < 0 ? 0 : (mat > 65535 ? 65535 : mat); }

int MB_TriMaterial(const MeshBuilder *b, int tri) { return (b->mat && tri >= 0 && tri < b->count/3) ? b->mat[tri] : 0; }

// Resizes the arrays to hold cap vertices. Running out of memory ends the program with a message
// (LOG_FATAL exits) instead of a crash on the next write. A builder whose tangents were dropped
// (MB_DropTangents) stays without them.
static void MB_Resize(MeshBuilder *b, int cap)
{
    bool noTan = b->count > 0 && !b->tan;
    float *pos = (float *)realloc(b->pos, cap*3*sizeof(float));
    if (pos) b->pos = pos;
    float *nrm = (float *)realloc(b->nrm, cap*3*sizeof(float));
    if (nrm) b->nrm = nrm;
    float *uv = (float *)realloc(b->uv, cap*2*sizeof(float));
    if (uv) b->uv = uv;
    float *tan = noTan ? NULL : (float *)realloc(b->tan, cap*4*sizeof(float));
    if (tan) b->tan = tan;
    unsigned char *col = (unsigned char *)realloc(b->col, cap*4);
    if (col) b->col = col;
    unsigned short *mat = (unsigned short *)realloc(b->mat, (cap/3 + 1)*sizeof(unsigned short));
    if (mat) b->mat = mat;
    if (!pos || !nrm || !uv || (!tan && !noTan) || !col || !mat)
        TraceLog(LOG_FATAL, "MESH: out of memory (%d vertices, %.0f MB). Close other programs and try again.", cap, cap*53.0/1048576);
    b->cap = cap;
}

// Starts small: the scene keeps a builder for every node with geometry, most of them small
static void MB_Grow(MeshBuilder *b, int need)
{
    if (b->count + need <= b->cap) return;
    int nc = b->cap ? b->cap*2 : 64;
    while (nc < b->count + need) nc *= 2;
    MB_Resize(b, nc);
}

void MB_DropTangents(MeshBuilder *b)
{
    if (b->count == 0) return;          // an empty builder makes them again as it grows
    free(b->tan);
    b->tan = NULL;
}

void MB_Fit(MeshBuilder *b)
{
    if (b->count == b->cap) return;
    if (b->count == 0) { MB_Free(b); return; }
    MB_Resize(b, b->count);
}

void MB_VertexEx(MeshBuilder *b, Vector3 p, Vector3 n, Vector2 uv, Vector4 tan, Color c)
{
    MB_Grow(b, 1);
    int i = b->count++;
    b->pos[i*3] = p.x; b->pos[i*3 + 1] = p.y; b->pos[i*3 + 2] = p.z;
    b->nrm[i*3] = n.x; b->nrm[i*3 + 1] = n.y; b->nrm[i*3 + 2] = n.z;
    b->uv[i*2] = uv.x; b->uv[i*2 + 1] = uv.y;
    if (b->tan) { b->tan[i*4] = tan.x; b->tan[i*4 + 1] = tan.y; b->tan[i*4 + 2] = tan.z; b->tan[i*4 + 3] = tan.w; }
    b->col[i*4] = c.r; b->col[i*4 + 1] = c.g; b->col[i*4 + 2] = c.b; b->col[i*4 + 3] = c.a;
    if (b->count % 3 == 0) b->mat[b->count/3 - 1] = (unsigned short)b->curMat;     // a triangle is complete
}

void MB_Vertex(MeshBuilder *b, Vector3 p, Vector3 n, Color c) { MB_VertexEx(b, p, n, (Vector2){ 0, 0 }, (Vector4){ 0, 0, 0, 0 }, c); }

void MB_Tri(MeshBuilder *b, Vector3 a, Vector3 bb, Vector3 c, Vector3 na, Vector3 nb, Vector3 nc, Color ca, Color cb, Color cc)
{
    MB_Vertex(b, a, na, ca); MB_Vertex(b, bb, nb, cb); MB_Vertex(b, c, nc, cc);
}

// Corner k of an unindexed triangle list with each triangle's last two corners swapped
static int FlipCorner(int k) { int r = k % 3; return r == 0 ? k : k - r + 3 - r; }

// A tangent through xf: its direction turns with the matrix (not the normal matrix), and a mirroring
// matrix flips its handedness so the bitangent (cross(normal, tangent)*w) still follows the UVs
Vector4 MB_TransformTangent(Vector4 t, Matrix xf, bool mirror)
{
    if (t.x == 0 && t.y == 0 && t.z == 0) return t;
    Vector3 d = Vector3Normalize((Vector3){ xf.m0*t.x + xf.m4*t.y + xf.m8*t.z, xf.m1*t.x + xf.m5*t.y + xf.m9*t.z, xf.m2*t.x + xf.m6*t.y + xf.m10*t.z });
    return (Vector4){ d.x, d.y, d.z, mirror ? -t.w : t.w };
}

void MB_Append(MeshBuilder *b, Mesh src, Matrix xf, Color c)
{
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    int n = src.indices ? src.triangleCount*3 : src.vertexCount;
    bool mirror = Mat_Mirrors(xf);
    bool flip = mirror && n % 3 == 0;         // keep triangles counter-clockwise
    MB_Grow(b, n);
    for (int k = 0; k < n; k++)
    {
        int kk = flip ? FlipCorner(k) : k;
        int i = src.indices ? src.indices[kk] : kk;
        Vector3 p = { src.vertices[i*3], src.vertices[i*3 + 1], src.vertices[i*3 + 2] };
        Vector3 nn = src.normals ? (Vector3){ src.normals[i*3], src.normals[i*3 + 1], src.normals[i*3 + 2] } : (Vector3){ 0, 1, 0 };
        Vector3 tp = Vector3Transform(p, xf);
        Vector3 tn = { nn.x*nm.m0 + nn.y*nm.m4 + nn.z*nm.m8, nn.x*nm.m1 + nn.y*nm.m5 + nn.z*nm.m9, nn.x*nm.m2 + nn.y*nm.m6 + nn.z*nm.m10 };
        tn = Vector3Normalize(tn);
        Color vc = c;
        if (src.colors)
        {
            vc.r = (unsigned char)(c.r*src.colors[i*4]/255);
            vc.g = (unsigned char)(c.g*src.colors[i*4 + 1]/255);
            vc.b = (unsigned char)(c.b*src.colors[i*4 + 2]/255);
        }
        Vector2 uv = src.texcoords ? (Vector2){ src.texcoords[i*2], src.texcoords[i*2 + 1] } : (Vector2){ 0, 0 };
        Vector4 tg = src.tangents ? MB_TransformTangent((Vector4){ src.tangents[i*4], src.tangents[i*4 + 1], src.tangents[i*4 + 2], src.tangents[i*4 + 3] }, xf, mirror)
                                  : (Vector4){ 0, 0, 0, 0 };
        MB_VertexEx(b, tp, tn, uv, tg, vc);
    }
}

// src's triangles (all of them if mat < 0) through xf, each keeping its material
static int AppendBuilder(MeshBuilder *b, const MeshBuilder *src, Matrix xf, int mat)
{
    if (src->count < 3) return 0;
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    bool mirror = Mat_Mirrors(xf);
    int tris = src->count/3, added = 0;
    MB_Grow(b, mat < 0 ? tris*3 : 0);
    for (int t = 0; t < tris; t++)
    {
        int m = src->mat ? src->mat[t] : 0;
        if (mat >= 0 && m != mat) continue;
        MB_Grow(b, 3);
        for (int c = 0; c < 3; c++)
        {
            int i = t*3 + (mirror ? (3 - c) % 3 : c);       // a mirroring matrix: corners 0, 2, 1 to stay counter-clockwise
            float x = src->pos[i*3], y = src->pos[i*3 + 1], z = src->pos[i*3 + 2];
            float nx = src->nrm[i*3], ny = src->nrm[i*3 + 1], nz = src->nrm[i*3 + 2];
            int k = b->count++;
            b->pos[k*3]     = xf.m0*x + xf.m4*y + xf.m8*z + xf.m12;
            b->pos[k*3 + 1] = xf.m1*x + xf.m5*y + xf.m9*z + xf.m13;
            b->pos[k*3 + 2] = xf.m2*x + xf.m6*y + xf.m10*z + xf.m14;
            float tx = nx*nm.m0 + ny*nm.m4 + nz*nm.m8, ty = nx*nm.m1 + ny*nm.m5 + nz*nm.m9, tz = nx*nm.m2 + ny*nm.m6 + nz*nm.m10;
            float l = sqrtf(tx*tx + ty*ty + tz*tz); if (l > 0) { tx /= l; ty /= l; tz /= l; }
            b->nrm[k*3] = tx; b->nrm[k*3 + 1] = ty; b->nrm[k*3 + 2] = tz;
            b->uv[k*2] = src->uv[i*2]; b->uv[k*2 + 1] = src->uv[i*2 + 1];
            // A source without tangents (MB_DropTangents) gives raylib's default one
            Vector4 tg = src->tan ? MB_TransformTangent((Vector4){ src->tan[i*4], src->tan[i*4 + 1], src->tan[i*4 + 2], src->tan[i*4 + 3] }, xf, mirror)
                                  : (Vector4){ 1, 0, 0, 1 };
            if (b->tan) { b->tan[k*4] = tg.x; b->tan[k*4 + 1] = tg.y; b->tan[k*4 + 2] = tg.z; b->tan[k*4 + 3] = tg.w; }
            memcpy(&b->col[k*4], &src->col[i*4], 4);
        }
        b->mat[b->count/3 - 1] = (unsigned short)m;
        added++;
    }
    return added;
}

void MB_AppendBuilder(MeshBuilder *b, const MeshBuilder *src, Matrix xf) { AppendBuilder(b, src, xf, -1); }
int MB_AppendBuilderMat(MeshBuilder *b, const MeshBuilder *src, Matrix xf, int mat) { return AppendBuilder(b, src, xf, mat < 0 ? 0 : mat); }

int MB_Materials(const MeshBuilder *b, int *out, int max)
{
    int n = 0, tris = b->count/3, last = -1;
    for (int t = 0; t < tris; t++)
    {
        int m = b->mat ? b->mat[t] : 0;
        if (m == last) continue;            // runs of one material are the common case
        last = m;
        bool seen = false;
        for (int k = 0; k < n; k++) if (out[k] == m) { seen = true; break; }
        if (!seen && n < max) out[n++] = m;
    }
    return n;
}

// The arrays become the Mesh's (UnloadMesh frees them); the materials are dropped
static Mesh MeshOf(MeshBuilder *b)
{
    Mesh m = { 0 };
    m.vertexCount = b->count;
    m.triangleCount = b->count/3;
    m.vertices = b->pos; m.normals = b->nrm; m.texcoords = b->uv; m.tangents = b->tan; m.colors = b->col;
    free(b->mat);
    MB_Init(b);
    return m;
}

Mesh MB_Build(MeshBuilder *b)
{
    MB_Fit(b);                          // the mesh keeps the arrays: no unused room
    Mesh m = MeshOf(b);
    if (m.vertexCount > 0) UploadMesh(&m, false);
    return m;
}

// GPU-only meshes keep normals and tangents as GL_INT_2_10_10_10_REV: 4 bytes a vertex instead of 12
// (16 for a tangent). x, y, z are 10-bit signed normalized; w, a tangent's handedness, is 2-bit and
// stored as 1 or -2, which read as +1 and -1 under both of OpenGL's signed-normalized rules.
#define GL_INT_2_10_10_10_REV_  0x8D9F
#define GL_ARRAY_BUFFER_        0x8892
extern void (GLAPI_CC *glad_glGetBufferSubData)(unsigned int target, intptr_t offset, intptr_t size, void *data);

static unsigned int PackSnorm(float x, float y, float z, float w)
{
    float v[3] = { x, y, z };
    unsigned int out = (w < 0 ? 2u : 1u) << 30;
    for (int i = 0; i < 3; i++)
    {
        float f = v[i] < -1 ? -1 : (v[i] > 1 ? 1 : v[i]);
        out |= ((unsigned int)lroundf(f*511.0f) & 0x3FFu) << (10*i);
    }
    return out;
}

static Vector4 UnpackSnorm(unsigned int p)
{
    float v[3];
    for (int i = 0; i < 3; i++)
    {
        int c = (int)((p >> (10*i)) & 0x3FFu);
        if (c >= 512) c -= 1024;
        v[i] = fmaxf(c/511.0f, -1.0f);
    }
    return (Vector4){ v[0], v[1], v[2], ((p >> 30) & 2u) ? -1.0f : 1.0f };
}

// n vectors of comps floats (3: normals, 4: tangents with w) packed; NULL if out of memory
static unsigned int *PackVectors(const float *src, int comps, int n)
{
    unsigned int *out = (unsigned int *)malloc(sizeof(unsigned int)*(size_t)n);
    if (!out) return NULL;
    for (int i = 0; i < n; i++)
    {
        const float *s = &src[i*comps];
        out[i] = PackSnorm(s[0], s[1], s[2], comps == 4 ? s[3] : 1.0f);
    }
    return out;
}

static void AttachPacked(Mesh *m, int loc, const unsigned int *data)
{
    m->vboId[loc] = rlLoadVertexBuffer(data, m->vertexCount*(int)sizeof(unsigned int), false);
    rlSetVertexAttribute(loc, 4, GL_INT_2_10_10_10_REV_, true, 0, 0);
    rlEnableVertexAttribute(loc);
}

Mesh MB_BuildGpuOnly(MeshBuilder *b)
{
    Mesh m = MeshOf(b);
    float *nrm = m.normals, *tan = m.tangents, *uv = m.texcoords;
    unsigned char *col = m.colors;
    if (m.vertexCount > 0)
    {
        int n = m.vertexCount;
        // UVs that are all 0 and colors that are all white are left out: the attribute then reads the
        // same constant (UploadMesh sets those defaults)
        bool uvZero = true, white = true;
        for (int i = 0; uvZero && i < n*2; i++) uvZero = uv[i] == 0.0f;
        for (int i = 0; white && i < n*4; i++) white = col[i] == 255;
        unsigned int *pn = PackVectors(nrm, 3, n), *pt = tan ? PackVectors(tan, 4, n) : NULL;
        bool packed = pn && (pt || !tan);           // out of memory: the float arrays are uploaded instead
        if (packed) { m.normals = NULL; m.tangents = NULL; }
        if (uvZero) m.texcoords = NULL;
        if (white) m.colors = NULL;
        UploadMesh(&m, false);
        if (packed && m.vaoId)
        {
            rlEnableVertexArray(m.vaoId);
            AttachPacked(&m, RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL, pn);
            if (pt) AttachPacked(&m, RL_DEFAULT_SHADER_ATTRIB_LOCATION_TANGENT, pt);
            rlDisableVertexArray();
        }
        free(pn); free(pt);
    }
    free(m.vertices); free(nrm); free(uv); free(tan); free(col);
    m.vertices = m.normals = m.texcoords = m.tangents = NULL;
    m.colors = NULL;
    return m;
}

// Reads a GPU-only mesh (MB_BuildGpuOnly) back into out: its positions and normals; false if it has none
bool MB_ReadBack(Mesh m, MeshBuilder *out)
{
    MB_Init(out);
    int n = m.vertexCount;
    if (n <= 0 || !m.vboId || !m.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_POSITION] || !m.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL]) return false;
    unsigned int *pn = (unsigned int *)malloc(sizeof(unsigned int)*(size_t)n);
    if (!pn) return false;
    MB_Grow(out, n);
    rlEnableVertexBuffer(m.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_POSITION]);
    glad_glGetBufferSubData(GL_ARRAY_BUFFER_, 0, (intptr_t)n*3*(intptr_t)sizeof(float), out->pos);
    rlEnableVertexBuffer(m.vboId[RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL]);
    glad_glGetBufferSubData(GL_ARRAY_BUFFER_, 0, (intptr_t)n*(intptr_t)sizeof(unsigned int), pn);
    rlDisableVertexBuffer();
    for (int i = 0; i < n; i++)
    {
        Vector4 v = UnpackSnorm(pn[i]);
        out->nrm[i*3] = v.x; out->nrm[i*3 + 1] = v.y; out->nrm[i*3 + 2] = v.z;
    }
    memset(out->uv, 0, sizeof(float)*2*(size_t)n);
    memset(out->col, 255, 4*(size_t)n);
    if (out->tan) memset(out->tan, 0, sizeof(float)*4*(size_t)n);
    if (out->mat) memset(out->mat, 0, sizeof(unsigned short)*(size_t)(n/3 + 1));
    out->count = n;
    free(pn);
    return true;
}

// ----------------------------------------------------------------------------
// Primitive generators (all unindexed, CPU data kept)
// ----------------------------------------------------------------------------
static void Quad(MeshBuilder *b, Vector3 p0, Vector3 p1, Vector3 p2, Vector3 p3, Vector3 n0, Vector3 n1, Vector3 n2, Vector3 n3)
{
    Color w = WHITE;
    MB_Tri(b, p0, p1, p2, n0, n1, n2, w, w, w);
    MB_Tri(b, p0, p2, p3, n0, n2, n3, w, w, w);
}

Mesh GenSphereMesh(int rings, int slices)
{
    MeshBuilder b; MB_Init(&b);
    for (int i = 0; i < rings; i++)
    {
        float t0 = PI*i/rings, t1 = PI*(i + 1)/rings;
        for (int j = 0; j < slices; j++)
        {
            float p0 = 2*PI*j/slices, p1 = 2*PI*(j + 1)/slices;
            Vector3 a = { sinf(t0)*cosf(p0), cosf(t0), sinf(t0)*sinf(p0) };
            Vector3 c = { sinf(t1)*cosf(p0), cosf(t1), sinf(t1)*sinf(p0) };
            Vector3 d = { sinf(t1)*cosf(p1), cosf(t1), sinf(t1)*sinf(p1) };
            Vector3 e = { sinf(t0)*cosf(p1), cosf(t0), sinf(t0)*sinf(p1) };
            Quad(&b, a, e, d, c, a, e, d, c);
        }
    }
    return MB_Build(&b);
}

Mesh GenCylMesh(int slices, bool caps)
{
    MeshBuilder b; MB_Init(&b);
    Vector3 up = { 0, 1, 0 }, dn = { 0, -1, 0 };
    for (int j = 0; j < slices; j++)
    {
        float a0 = 2*PI*j/slices, a1 = 2*PI*(j + 1)/slices;
        Vector3 n0 = { cosf(a0), 0, sinf(a0) }, n1 = { cosf(a1), 0, sinf(a1) };
        Vector3 b0 = n0, b1 = n1, t0 = { n0.x, 1, n0.z }, t1 = { n1.x, 1, n1.z };
        Quad(&b, b0, t0, t1, b1, n0, n0, n1, n1);
        if (caps)
        {
            MB_Tri(&b, (Vector3){ 0, 1, 0 }, t1, t0, up, up, up, WHITE, WHITE, WHITE);
            MB_Tri(&b, (Vector3){ 0, 0, 0 }, b0, b1, dn, dn, dn, WHITE, WHITE, WHITE);
        }
    }
    return MB_Build(&b);
}

Mesh GenConeMesh(int slices)
{
    MeshBuilder b; MB_Init(&b);
    Vector3 dn = { 0, -1, 0 };
    for (int j = 0; j < slices; j++)
    {
        float a0 = 2*PI*j/slices, a1 = 2*PI*(j + 1)/slices, am = (a0 + a1)*0.5f;
        Vector3 p0 = { cosf(a0), 0, sinf(a0) }, p1 = { cosf(a1), 0, sinf(a1) };
        Vector3 n0 = Vector3Normalize((Vector3){ cosf(a0), 1, sinf(a0) });
        Vector3 n1 = Vector3Normalize((Vector3){ cosf(a1), 1, sinf(a1) });
        Vector3 nm = Vector3Normalize((Vector3){ cosf(am), 1, sinf(am) });
        if (slices <= 6) { n0 = nm; n1 = nm; }   // faceted pyramid
        MB_Tri(&b, p0, (Vector3){ 0, 1, 0 }, p1, n0, nm, n1, WHITE, WHITE, WHITE);
        MB_Tri(&b, (Vector3){ 0, 0, 0 }, p0, p1, dn, dn, dn, WHITE, WHITE, WHITE);
    }
    return MB_Build(&b);
}

Mesh GenBoxMesh(void)
{
    MeshBuilder b; MB_Init(&b);
    for (int f = 0; f < 6; f++)
    {
        int axis = f/2; float s = (f % 2) ? -1.0f : 1.0f;
        Vector3 n = { 0 }, u = { 0 }, v = { 0 };
        if (axis == 0) { n = (Vector3){ s, 0, 0 }; u = (Vector3){ 0, 1, 0 }; v = (Vector3){ 0, 0, 1 }; }
        if (axis == 1) { n = (Vector3){ 0, s, 0 }; u = (Vector3){ 0, 0, 1 }; v = (Vector3){ 1, 0, 0 }; }
        if (axis == 2) { n = (Vector3){ 0, 0, s }; u = (Vector3){ 1, 0, 0 }; v = (Vector3){ 0, 1, 0 }; }
        v = Vector3Scale(v, s);     // u x v = n: the corners go counter-clockwise seen from outside
        Vector3 c = Vector3Scale(n, 0.5f);
        Vector3 p0 = Vector3Add(c, Vector3Add(Vector3Scale(u, -0.5f), Vector3Scale(v, -0.5f)));
        Vector3 p1 = Vector3Add(c, Vector3Add(Vector3Scale(u,  0.5f), Vector3Scale(v, -0.5f)));
        Vector3 p2 = Vector3Add(c, Vector3Add(Vector3Scale(u,  0.5f), Vector3Scale(v,  0.5f)));
        Vector3 p3 = Vector3Add(c, Vector3Add(Vector3Scale(u, -0.5f), Vector3Scale(v,  0.5f)));
        Quad(&b, p0, p1, p2, p3, n, n, n, n);
    }
    return MB_Build(&b);
}

Mesh GenCapsule(float r, float length, int slices, int rings)
{
    if (length < 2*r) length = 2*r;
    MeshBuilder b; MB_Init(&b);
    int rows = 2*(rings + 1);
    Vector3 *P = (Vector3 *)malloc(sizeof(Vector3)*rows*(slices + 1));
    Vector3 *N = (Vector3 *)malloc(sizeof(Vector3)*rows*(slices + 1));
    if (!P || !N) { free(P); free(N); return (Mesh){ 0 }; }     // out of memory: an empty mesh (nothing drawn)
    for (int row = 0; row < rows; row++)
    {
        bool top = row <= rings;
        int k = top ? row : row - (rings + 1);
        float th = top ? (PI/2)*k/rings : PI/2 + (PI/2)*k/rings;
        float cy = top ? length - r : r;
        for (int j = 0; j <= slices; j++)
        {
            float ph = 2*PI*j/slices;
            Vector3 n = { sinf(th)*cosf(ph), cosf(th), sinf(th)*sinf(ph) };
            N[row*(slices + 1) + j] = n;
            P[row*(slices + 1) + j] = (Vector3){ n.x*r, cy + n.y*r, n.z*r };
        }
    }
    for (int row = 0; row < rows - 1; row++)
        for (int j = 0; j < slices; j++)
        {
            int a = row*(slices + 1) + j, c = (row + 1)*(slices + 1) + j;
            Quad(&b, P[a], P[a + 1], P[c + 1], P[c], N[a], N[a + 1], N[c + 1], N[c]);
        }
    free(P); free(N);
    return MB_Build(&b);
}

// Torus around the Y axis (ring lies in XZ plane)
Mesh GenTorusMesh(float major, float minor, int seg, int sides)
{
    MeshBuilder b; MB_Init(&b);
    for (int i = 0; i < seg; i++)
    {
        float a0 = 2*PI*i/seg, a1 = 2*PI*(i + 1)/seg;
        for (int j = 0; j < sides; j++)
        {
            float b0 = 2*PI*j/sides, b1 = 2*PI*(j + 1)/sides;
            #define TP(a, bb) (Vector3){ (major + minor*cosf(bb))*cosf(a), minor*sinf(bb), (major + minor*cosf(bb))*sinf(a) }
            #define TN(a, bb) (Vector3){ cosf(bb)*cosf(a), sinf(bb), cosf(bb)*sinf(a) }
            Quad(&b, TP(a0, b0), TP(a0, b1), TP(a1, b1), TP(a1, b0), TN(a0, b0), TN(a0, b1), TN(a1, b1), TN(a1, b0));
            #undef TP
            #undef TN
        }
    }
    return MB_Build(&b);
}

// ----------------------------------------------------------------------------
// Init / passes
// ----------------------------------------------------------------------------
// Hardware PCF: the shadow map's depth texture compares instead of returning depth, and filters
// linearly, so one lookup blends the results of the 4 nearest texels. rlgl has no call for the
// compare mode: these are plain OpenGL 1.1 (opengl32 on Windows).
#ifdef _WIN32
#define GL11_API __declspec(dllimport) __stdcall
#else
#define GL11_API
#endif
GL11_API void glTexParameteri(unsigned int target, unsigned int pname, int param);
GL11_API void glGenTextures(int n, unsigned int *ids);
GL11_API void glTexImage2D(unsigned int target, int level, int internalFormat, int w, int h, int border, unsigned int format, unsigned int type, const void *data);
#define GL_TEXTURE_2D_ID           0x0DE1
#define GL_TEXTURE_COMPARE_MODE_ID 0x884C
#define GL_TEXTURE_COMPARE_FUNC_ID 0x884D
#define GL_COMPARE_REF_TO_TEX_ID   0x884E
#define GL_LEQUAL_ID               0x0203
#define GL_DEPTH_COMPONENT_ID      0x1902
#define GL_DEPTH_COMPONENT16_ID    0x81A5
#define GL_UNSIGNED_SHORT_ID       0x1403
#define GL_TEXTURE_WRAP_S_ID       0x2802
#define GL_TEXTURE_WRAP_T_ID       0x2803
#define GL_CLAMP_TO_EDGE_ID        0x812F

// The shadow atlas's depth: 16 bits (half of what rlLoadTextureDepth asks for). Each map's depth
// range is cut to what can cast into it (MakeShadowMap): steps of about 1.2 cm in the far cascade.
static unsigned int LoadShadowDepth(int size)
{
    unsigned int id = 0;
    glGenTextures(1, &id);
    if (!id) return 0;
    rlActiveTextureSlot(0);
    rlEnableTexture(id);
    glTexImage2D(GL_TEXTURE_2D_ID, 0, GL_DEPTH_COMPONENT16_ID, size, size, 0, GL_DEPTH_COMPONENT_ID, GL_UNSIGNED_SHORT_ID, NULL);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_WRAP_S_ID, GL_CLAMP_TO_EDGE_ID);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_WRAP_T_ID, GL_CLAMP_TO_EDGE_ID);
    rlDisableTexture();
    return id;
}

// The HDR view's depth: 24 bits like its multisampled buffer (a depth blit needs matching formats),
// read by SSAO with nearest filtering
#define GL_DEPTH_COMPONENT24_ID    0x81A6
#define GL_UNSIGNED_INT_ID         0x1405
static unsigned int LoadViewDepth(int w, int h)
{
    unsigned int id = 0;
    glGenTextures(1, &id);
    if (!id) return 0;
    rlActiveTextureSlot(0);
    rlEnableTexture(id);
    glTexImage2D(GL_TEXTURE_2D_ID, 0, GL_DEPTH_COMPONENT24_ID, w, h, 0, GL_DEPTH_COMPONENT_ID, GL_UNSIGNED_INT_ID, NULL);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_WRAP_S_ID, GL_CLAMP_TO_EDGE_ID);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_WRAP_T_ID, GL_CLAMP_TO_EDGE_ID);
    rlDisableTexture();
    rlTextureParameters(id, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_NEAREST);
    rlTextureParameters(id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_NEAREST);
    return id;
}

// HDR color: R11F_G11F_B10F, half the memory of RGBA16F. Every pass reads only rgb (alpha blending
// uses the source's alpha), and colors are never negative. Sampled as rlLoadTexture leaves a texture:
// nearest, repeating.
#define GL_RGB_ID                  0x1907
#define GL_FLOAT_ID                0x1406
static unsigned int LoadHdrColor(int w, int h)
{
    unsigned int id = 0;
    glGenTextures(1, &id);
    if (!id) return 0;
    rlActiveTextureSlot(0);
    rlEnableTexture(id);
    glTexImage2D(GL_TEXTURE_2D_ID, 0, GL_R11F_G11F_B10F_, w, h, 0, GL_RGB_ID, GL_FLOAT_ID, NULL);
    rlDisableTexture();
    rlTextureParameters(id, RL_TEXTURE_WRAP_S, RL_TEXTURE_WRAP_REPEAT);
    rlTextureParameters(id, RL_TEXTURE_WRAP_T, RL_TEXTURE_WRAP_REPEAT);
    rlTextureParameters(id, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_NEAREST);
    rlTextureParameters(id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_NEAREST);
    return id;
}

static void ShadowCompareMode(unsigned int depthTex)
{
    rlActiveTextureSlot(0);
    rlEnableTexture(depthTex);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_COMPARE_MODE_ID, GL_COMPARE_REF_TO_TEX_ID);
    glTexParameteri(GL_TEXTURE_2D_ID, GL_TEXTURE_COMPARE_FUNC_ID, GL_LEQUAL_ID);
    rlDisableTexture();
    rlTextureParameters(depthTex, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(depthTex, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_LINEAR);
}

static RenderTexture2D LoadShadowRT(int size)
{
    RenderTexture2D t = { 0 };
    t.id = rlLoadFramebuffer();
    t.texture.width = size; t.texture.height = size;
    if (t.id > 0)
    {
        rlEnableFramebuffer(t.id);
        t.depth.id = LoadShadowDepth(size);
        t.depth.width = size; t.depth.height = size; t.depth.format = 19; t.depth.mipmaps = 1;
        rlFramebufferAttach(t.id, t.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        if (!rlFramebufferComplete(t.id)) TraceLog(LOG_WARNING, "Shadow framebuffer incomplete");
        rlDisableFramebuffer();
        ShadowCompareMode(t.depth.id);
    }
    return t;
}

static void FetchLocations(int i)
{
    Shader sh = progs[i].sh;
    #define L(name) (i == PR_LIT ? RecordLit(sh, name) : GetShaderLocation(sh, name))
    if (i == PR_LIT) litNameCount = 0;
    switch (i)
    {
    case PR_LIT_INST:
        progs[i].sh.locs[SHADER_LOC_MAP_METALNESS] = L("metallicMap");
        progs[i].sh.locs[SHADER_LOC_MAP_NORMAL] = L("normalMap");
        progs[i].sh.locs[SHADER_LOC_MAP_ROUGHNESS] = L("roughnessMap");
        progs[i].sh.locs[SHADER_LOC_MAP_OCCLUSION] = L("occlusionMap");
        progs[i].sh.locs[SHADER_LOC_MAP_EMISSION] = L("emissiveMap");
        progs[i].sh.locs[SHADER_LOC_MAP_HEIGHT] = L("skySpec");
        progs[i].sh.locs[SHADER_LOC_MAP_BRDF] = L("brdfLut");
        break;
    case PR_DEPTH_INST: locDepthInstAlphaMode = L("alphaMode"); locDepthInstAlphaCutoff = L("alphaCutoff"); locDepthInstUvScale = L("uvScale"); break;
    case PR_LIT:
        locViewPos = L("viewPos"); locSunDir = L("sunDir"); locSunColor = L("sunColor");
        locAmbSky = L("ambSky"); locAmbGround = L("ambGround");
        locFogColor = L("fogColor"); locFogDensity = L("fogDensity"); locShadowCount = L("shadowCount");
        locShadowMap = L("shadowMap"); locShadowTexel = L("shadowTexel");
        for (int c = 0; c < SHADOW_CASCADES; c++)
        {
            locLightVP[c] = L(TextFormat("lightVP[%d]", c));
            locShadowRect[c] = L(TextFormat("shadowRect[%d]", c));
            locShadowBias[c] = L(TextFormat("shadowBias[%d]", c));
        }
        locIsWater = L("isWater"); locTime = L("time"); locOutputLinear = L("outputLinear");
        locPhysicalFalloff = L("physicalFalloff");
        locLightCount = L("lightCount"); locLPos = L("lPos"); locLCol = L("lCol"); locLDir = L("lDir");
        locLCone = L("lCone"); locLRange = L("lRange");
        locMetallic = L("metallic"); locRoughness = L("roughness"); locSpecular = L("specular");
        locNormalScale = L("normalScale"); locOcclusion = L("occlusionStrength"); locEmissive = L("emissive");
        locAlphaMode = L("alphaMode"); locAlphaCutoff = L("alphaCutoff"); locDrawSide = L("drawSide"); locUvScale = L("uvScale");
        // raylib's DrawMesh binds material map k to texture unit k where the shader has a location for it
        // (not the cubemap slots): base color, metallic, normal, roughness, occlusion, emissive, and the
        // sky (the height slot) and BRDF tables
        progs[i].sh.locs[SHADER_LOC_MAP_METALNESS] = L("metallicMap");
        progs[i].sh.locs[SHADER_LOC_MAP_NORMAL] = L("normalMap");
        progs[i].sh.locs[SHADER_LOC_MAP_ROUGHNESS] = L("roughnessMap");
        progs[i].sh.locs[SHADER_LOC_MAP_OCCLUSION] = L("occlusionMap");
        progs[i].sh.locs[SHADER_LOC_MAP_EMISSION] = L("emissiveMap");
        progs[i].sh.locs[SHADER_LOC_MAP_HEIGHT] = L("skySpec");
        progs[i].sh.locs[SHADER_LOC_MAP_BRDF] = L("brdfLut");
        locProbeCount = L("probeCount");
        for (int k = 0; k < MAX_PROBE_VOLUMES; k++) locProbeTex[k] = L(TextFormat("probeTex%d", k));
        locProbeOrigin = L("probeOrigin"); locProbeStep = L("probeStep"); locProbeDims = L("probeDims");
        locProbeScale = L("probeScale"); locProbeBias = L("probeBias");
        locReflCount = L("reflCount"); locReflAtlas = L("reflAtlas"); locReflLevel = L("reflLevel"); locReflCell = L("reflCell");
        locReflMin = L("reflMin"); locReflMax = L("reflMax"); locReflCenter = L("reflCenter"); locReflParams = L("reflParams");
        break;
    case PR_DEPTH: locDepthAlphaMode = L("alphaMode"); locDepthAlphaCutoff = L("alphaCutoff"); locDepthUvScale = L("uvScale"); break;
    case PR_POST:
        locExposure = L("exposure"); locUseAo = L("useAo"); locUseBloom = L("useBloom");
        locBloomIntensity = L("bloomIntensity"); locAoTex = L("aoTex"); locBloomTex = L("bloomTex");
        break;
    case PR_SSAO:
        locSsaoTexel = L("texel"); locSsaoTanHalf = L("tanHalf"); locSsaoNearFar = L("nearFar"); locSsaoRadius = L("radius");
        locSsaoIntensity = L("intensity"); locSsaoSamples = L("samples"); locSsaoFade = L("fadeDistance");
        break;
    case PR_AOBLUR: locBlurTexel = L("texel"); locBlurNearFar = L("nearFar"); locBlurDepth = L("depthTex"); break;
    case PR_BLOOMDOWN: locDownTexel = L("texel"); locDownFirst = L("firstLevel"); locDownExposure = L("exposure"); locDownThreshold = L("threshold"); break;
    case PR_BLOOMUP: locUpTexel = L("texel"); locUpSpread = L("spread"); locUpCurrent = L("current"); break;
    case PR_BRDF: locBrdfSize = L("size"); break;
    case PR_SKY: locSkySize = L("size"); locSkyTop = L("skyTop"); locSkyHorizon = L("skyHorizon"); skyTopMade = (Vector3){ -1, -1, -1 }; break;
    }
    #undef L
}

// A float table drawn by program prog over its whole area
static Texture2D MakeTable(int w, int h, unsigned int *fbo)
{
    Texture2D t = { rlLoadTexture(NULL, w, h, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16, 1), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16 };
    SetTextureFilter(t, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(t, TEXTURE_WRAP_CLAMP);
    *fbo = rlLoadFramebuffer();
    rlFramebufferAttach(*fbo, t.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    if (!rlFramebufferComplete(*fbo)) TraceLog(LOG_WARNING, "SHADER: table %dx%d incomplete", w, h);
    rlBindFramebuffer(0x8D40, 0);
    return t;
}

// Fills a table with its program, then returns to the framebuffer and drawing state the passes use
static void FillTable(Texture2D t, unsigned int fbo, int prog, int locSize)
{
    rlDrawRenderBatchActive();
    Vector2 size = { (float)t.width, (float)t.height };
    SetShaderValue(progs[prog].sh, locSize, &size, SHADER_UNIFORM_VEC2);
    BeginTextureMode((RenderTexture2D){ fbo, t, { 0 } });
    rlSetBlendFactors(1, 0, 0x8006);    // replace: glBlendFunc(ONE, ZERO), set before the mode takes them
    BeginBlendMode(BLEND_CUSTOM);
    BeginShaderMode(progs[prog].sh);
    DrawRectangle(0, 0, t.width, t.height, WHITE);
    EndShaderMode();
    EndBlendMode();
    EndTextureMode();
    if (boundSet) BeginTextureMode(bound);
    if (hdrActive) BeginShaderMode(unlitShader);
}

// The image-based light tables: the BRDF table once, the sky's prefiltered reflection when the sky's
// colors change
static bool brdfMade = false;
static void UpdateSkyTable(const Env *env)
{
    if (!brdfMade) { FillTable(brdfTex, brdfFbo, PR_BRDF, locBrdfSize); brdfMade = true; }
    if (Vector3Equals(env->skyTop, skyTopMade) && Vector3Equals(env->skyHorizon, skyHorizonMade)) return;
    SetShaderValue(progs[PR_SKY].sh, locSkyTop, &env->skyTop, SHADER_UNIFORM_VEC3);
    SetShaderValue(progs[PR_SKY].sh, locSkyHorizon, &env->skyHorizon, SHADER_UNIFORM_VEC3);
    FillTable(skyTex, skyFbo, PR_SKY, locSkySize);
    skyTopMade = env->skyTop;
    skyHorizonMade = env->skyHorizon;
}

int Render_PollShaders(void)
{
    int n = 0;
    for (int i = 0; i < PR_COUNT; i++)
    {
        Program *pr = &progs[i];
        long vt = OverrideTime(pr->vs), ft = OverrideTime(pr->fs);
        if (vt == pr->vsTime && ft == pr->fsTime) continue;
        pr->vsTime = vt; pr->fsTime = ft;
        if (LoadProgram(i, false))
        {
            n++;
            TraceLog(LOG_INFO, "SHADER: reloaded %s", pr->fs);
            if (i == PR_BRDF) brdfMade = false;
        }
    }
    return n;
}

void Render_Init(void)
{
    for (int i = 0; i < PR_COUNT; i++)
    {
        progs[i].vsTime = OverrideTime(progs[i].vs);
        progs[i].fsTime = OverrideTime(progs[i].fs);
        if (!LoadProgram(i, false) && !LoadProgram(i, true)) TraceLog(LOG_ERROR, "SHADER: built-in %s did not compile", progs[i].fs);
    }
    hdrSamples = Window_MsaaFlag() ? 4 : 0;     // the same rule as the window's MSAA

    litMat = LoadMaterialDefault();
    depthMat = LoadMaterialDefault();
    Image fn = GenImageColor(1, 1, (Color){ 128, 128, 255, 255 });
    flatNormal = LoadTextureFromImage(fn);
    UnloadImage(fn);
    brdfTex = MakeTable(64, 64, &brdfFbo);
    skyTex = MakeTable(64, 16, &skyFbo);
    brdfMade = false;
    SetMatDefault();

    shadowRT = LoadShadowRT(SHADOW_RES);

    prim.cube = GenBoxMesh();
    prim.sphere = GenSphereMesh(16, 24);
    prim.sphereLo = GenSphereMesh(7, 10);
    prim.cyl = GenCylMesh(10, true);
    prim.cylHi = GenCylMesh(32, true);
    prim.cone = GenConeMesh(10);
    prim.cone4 = GenConeMesh(4);
    prim.torus = GenTorusMesh(1.0f, 0.3f, 32, 12);
    prim.sphereTiny = GenSphereMesh(3, 6);
    prim.cylTiny = GenCylMesh(3, false);

    // OpenGL conventions: counter-clockwise triangles face the viewer. Back faces are culled only in
    // the 3D passes (Render_ShadowBegin / MainBegin): 2D drawing (UI, icons) is never culled.
    rlDisableBackfaceCulling();
}

void Render_Shutdown(void)
{
    if (shadowRT.id > 0) rlUnloadFramebuffer(shadowRT.id);
    FreeHdr();
    FreePost();
    for (int i = 0; i < PR_COUNT; i++) { if (progs[i].sh.id && progs[i].sh.id != rlGetShaderIdDefault()) UnloadShader(progs[i].sh); progs[i].sh = (Shader){ 0 }; }
    if (brdfFbo) rlUnloadFramebuffer(brdfFbo);
    if (skyFbo) rlUnloadFramebuffer(skyFbo);
    rlUnloadTexture(brdfTex.id); rlUnloadTexture(skyTex.id); UnloadTexture(flatNormal);
    brdfFbo = skyFbo = 0;
    Particles_FreeTextures();
    Probes_FreeAll();
    Reflections_FreeAll();
    Mat_Shutdown();
}

bool Render_InShadowPass(void) { return inShadow; }

// Depth clamp (GL 3.2) in the shadow passes: a caster nearer the sun than the light camera's near
// plane is flattened onto it instead of clipped, so it still shadows everything behind it. A low sun
// throws mountain shadows hundreds of units long, from casters far behind any fixed near plane.
#define GL_DEPTH_CLAMP 0x864F
static void DepthClamp(bool on)
{
    typedef void (*GlCap)(unsigned int);
    static GlCap enable, disable;
    if (!enable) { enable = (GlCap)rlGetProcAddress("glEnable"); disable = (GlCap)rlGetProcAddress("glDisable"); }
    rlDrawRenderBatchActive();
    if (on && enable) enable(GL_DEPTH_CLAMP);
    else if (!on && disable) disable(GL_DEPTH_CLAMP);
}

// A map of extent world units across around center, the sun shining along d; snapped to its texels
// (in light space) so it does not shimmer as the center moves
static ShadowMap MakeShadowMap(Vector3 center, Vector3 sunDir, float extent, Vector4 rect, float reach)
{
    // The depth range covers only what can matter: from SHADOW_BACK toward the sun to reach past the
    // center, so the 16-bit depth keeps its precision
    ShadowMap m = { .rect = rect, .extent = extent, .reach = reach };
    m.zfar = fminf(SHADOW_BACK + reach + 1.0f, (float)SHADOW_FAR);
    m.d = Vector3Normalize(sunDir);
    Vector3 up = (fabsf(m.d.y) > 0.95f) ? (Vector3){ 0, 0, 1 } : (Vector3){ 0, 1, 0 };
    m.rx = Vector3Normalize(Vector3CrossProduct(up, m.d));
    m.ry = Vector3CrossProduct(m.d, m.rx);
    m.texelW = extent/(SHADOW_RES*rect.z);
    float cx = floorf(Vector3DotProduct(center, m.rx)/m.texelW)*m.texelW;
    float cy = floorf(Vector3DotProduct(center, m.ry)/m.texelW)*m.texelW;
    float cz = Vector3DotProduct(center, m.d);
    m.center = Vector3Add(Vector3Add(Vector3Scale(m.rx, cx), Vector3Scale(m.ry, cy)), Vector3Scale(m.d, cz));
    Matrix view = MatrixLookAt(Vector3Subtract(m.center, Vector3Scale(m.d, SHADOW_BACK)), m.center, up);
    float h = extent*0.5f;
    Matrix proj = MatrixOrtho(-h, h, -h, h, SHADOW_NEAR, m.zfar);
    m.vp = MatrixMultiply(view, proj);
    return m;
}

int Render_ShadowCascades(Camera3D cam, float aspect, Vector3 sunDir)
{
    // Split the view out to SHADOW_DISTANCE (between even and logarithmic splits), and fit each
    // slice of the view frustum in a sphere: its size does not change as the camera turns, so the
    // map's texels stay put
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    float t = tanf(cam.fovy*0.5f*DEG2RAD);
    float k = t*t*(1.0f + aspect*aspect);          // squared sideways reach of a slice corner per unit of depth
    float n = (float)MAIN_NEAR;
    for (int i = 0; i < SHADOW_CASCADES; i++)
    {
        float p = (float)(i + 1)/SHADOW_CASCADES;
        float f = SHADOW_LAMBDA*(float)MAIN_NEAR*powf(SHADOW_DISTANCE/(float)MAIN_NEAR, p) + (1.0f - SHADOW_LAMBDA)*SHADOW_DISTANCE*p;
        float z = 0.5f*(n + f)*(1.0f + k), r;
        if (z >= f) { z = f; r = f*sqrtf(k); }
        else r = sqrtf((f - z)*(f - z) + f*f*k);
        r = ceilf(r*4.0f)/4.0f;                         // steadier against float noise
        Vector4 rect = { (float)(i % 2)*0.5f, (float)(i/2)*0.5f, 0.5f, 0.5f };
        shadowMaps[i] = MakeShadowMap(Vector3Add(cam.position, Vector3Scale(fwd, z)), sunDir, 2.0f*r, rect, r);
        n = f;
    }
    shadowCount = SHADOW_CASCADES;
    return shadowCount;
}

void Render_ShadowBeginCascade(int i)
{
    if (i < 0 || i >= shadowCount) return;
    const ShadowMap *m = &shadowMaps[i];
    BeginTextureMode(shadowRT);
    if (i == 0) ClearBackground(WHITE);                 // the whole atlas
    rlDrawRenderBatchActive();
    rlViewport((int)(m->rect.x*SHADOW_RES), (int)(m->rect.y*SHADOW_RES), (int)(m->rect.z*SHADOW_RES), (int)(m->rect.w*SHADOW_RES));
    rlSetClipPlanes(SHADOW_NEAR, m->zfar);
    // BeginMode3D with the map's own matrices
    rlMatrixMode(RL_PROJECTION);
    rlPushMatrix();
    rlLoadIdentity();
    float h = m->extent*0.5f;
    rlOrtho(-h, h, -h, h, SHADOW_NEAR, m->zfar);
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
    Vector3 up = (fabsf(m->d.y) > 0.95f) ? (Vector3){ 0, 0, 1 } : (Vector3){ 0, 1, 0 };
    Matrix view = MatrixLookAt(Vector3Subtract(m->center, Vector3Scale(m->d, SHADOW_BACK)), m->center, up);
    rlMultMatrixf(MatrixToFloat(view));
    rlEnableDepthTest();
    Cull3D(true);
    DepthClamp(true);
    inShadow = true;
    shadowCur = i;
}

void Render_ShadowBegin(Vector3 center, Vector3 sunDir)
{
    shadowMaps[0] = MakeShadowMap(center, sunDir, SHADOW_EXTENT, (Vector4){ 0, 0, 1, 1 }, 1e9f);
    shadowCount = 1;
    Render_ShadowBeginCascade(0);
}

void Render_ShadowEnd(void)
{
    EndMode3D();
    Cull3D(false);
    DepthClamp(false);
    EndTextureMode();                   // rebinds the screen...
    if (boundSet) BeginTextureMode(bound);      // ...so go back to the target the passes draw into
    rlSetClipPlanes(MAIN_NEAR, MAIN_FAR);
    inShadow = false;
    shadowCur = -1;
}

// ----------------------------------------------------------------------------
// Light probe volumes: 3D textures of spherical harmonics (probes.c bakes and loads them). raylib
// has no 3D textures, so the few GL calls they need are fetched here.
// ----------------------------------------------------------------------------
#ifdef _WIN32
#define GLCALL __stdcall
#else
#define GLCALL
#endif
#define GL_TEXTURE_3D_ 0x806F
typedef void (GLCALL *GlBindTexture)(unsigned int, unsigned int);
typedef void (GLCALL *GlGenTextures)(int, unsigned int *);
typedef void (GLCALL *GlDeleteTextures)(int, const unsigned int *);
typedef void (GLCALL *GlTexParameteri)(unsigned int, unsigned int, int);
typedef void (GLCALL *GlTexImage3D)(unsigned int, int, int, int, int, int, int, unsigned int, unsigned int, const void *);
typedef void (GLCALL *GlPixelStorei)(unsigned int, int);
static struct { GlBindTexture bind; GlGenTextures gen; GlDeleteTextures del; GlTexParameteri param; GlTexImage3D image; GlPixelStorei store; } gl3d;

static bool Gl3dReady(void)
{
    if (!gl3d.bind)
    {
        gl3d.bind = (GlBindTexture)rlGetProcAddress("glBindTexture");
        gl3d.gen = (GlGenTextures)rlGetProcAddress("glGenTextures");
        gl3d.del = (GlDeleteTextures)rlGetProcAddress("glDeleteTextures");
        gl3d.param = (GlTexParameteri)rlGetProcAddress("glTexParameteri");
        gl3d.image = (GlTexImage3D)rlGetProcAddress("glTexImage3D");
        gl3d.store = (GlPixelStorei)rlGetProcAddress("glPixelStorei");
    }
    return gl3d.bind && gl3d.gen && gl3d.del && gl3d.param && gl3d.image && gl3d.store;
}

unsigned int Render_LoadTexture3D(const float *rgb, int w, int h, int d)
{
    if (!Gl3dReady() || w <= 0 || h <= 0 || d <= 0) return 0;
    rlDrawRenderBatchActive();
    unsigned int id = 0;
    gl3d.gen(1, &id);
    if (!id) return 0;
    rlActiveTextureSlot(PROBE_SLOT);
    gl3d.bind(GL_TEXTURE_3D_, id);
    gl3d.store(0x0CF5, 4);                          // GL_UNPACK_ALIGNMENT: rows of 3 floats per texel are 4-byte aligned
    gl3d.image(GL_TEXTURE_3D_, 0, 0x881B, w, h, d, 0, 0x1907, 0x1406, rgb);    // RGB16F from RGB floats
    gl3d.param(GL_TEXTURE_3D_, 0x2801, 0x2601);     // min filter: linear
    gl3d.param(GL_TEXTURE_3D_, 0x2800, 0x2601);     // mag filter: linear
    gl3d.param(GL_TEXTURE_3D_, 0x2802, 0x812F);     // wrap s, t, r: clamp to edge
    gl3d.param(GL_TEXTURE_3D_, 0x2803, 0x812F);
    gl3d.param(GL_TEXTURE_3D_, 0x8072, 0x812F);
    gl3d.bind(GL_TEXTURE_3D_, 0);
    rlActiveTextureSlot(0);
    return id;
}

void Render_UnloadTexture3D(unsigned int id)
{
    if (!id || !Gl3dReady()) return;
    for (int i = 0; i < probeCount; i++) if (probes[i].tex == id) probes[i].tex = 0;
    gl3d.del(1, &id);
}

void Render_SetProbes(const RenderProbe *p, int n)
{
    probeCount = (p && n > 0) ? (n > MAX_PROBE_VOLUMES ? MAX_PROBE_VOLUMES : n) : 0;
    for (int i = 0; i < probeCount; i++) probes[i] = p[i];
}

int Render_ProbeCount(void) { return probeCount; }

// The lit shader's probe uniforms and textures (the shader is enabled). The samplers always point
// at their own units, even with no volumes: a sampler3D on a unit a sampler2D also uses is an error.
static bool bindInst = false;          // BindProbes: the instanced lit program is the enabled one
static int UL(int litLoc) { return bindInst ? InstLoc(litLoc) : litLoc; }

static void BindProbes(void)
{
    int n = 0;
    Vector3 origin[MAX_PROBE_VOLUMES] = { 0 }, step[MAX_PROBE_VOLUMES] = { 0 }, dims[MAX_PROBE_VOLUMES] = { 0 };
    float scale[MAX_PROBE_VOLUMES] = { 0 }, bias[MAX_PROBE_VOLUMES] = { 0 };
    bool gl = Gl3dReady();
    for (int i = 0; i < MAX_PROBE_VOLUMES; i++)
    {
        int unit = PROBE_SLOT + i;
        rlSetUniform(UL(locProbeTex[i]), &unit, SHADER_UNIFORM_INT, 1);
        if (i < probeCount && probes[i].tex && gl)
        {
            rlActiveTextureSlot(unit);
            gl3d.bind(GL_TEXTURE_3D_, probes[i].tex);
            origin[n] = probes[i].origin; step[n] = probes[i].step;
            dims[n] = (Vector3){ (float)probes[i].dims[0], (float)probes[i].dims[1], (float)probes[i].dims[2] };
            scale[n] = probes[i].scale; bias[n] = probes[i].bias;
            n++;
        }
    }
    // the volumes are packed to the front: a volume whose texture is missing leaves no gap
    rlSetUniform(UL(locProbeCount), &n, SHADER_UNIFORM_INT, 1);
    rlSetUniform(UL(locProbeOrigin), origin, SHADER_UNIFORM_VEC3, MAX_PROBE_VOLUMES);
    rlSetUniform(UL(locProbeStep), step, SHADER_UNIFORM_VEC3, MAX_PROBE_VOLUMES);
    rlSetUniform(UL(locProbeDims), dims, SHADER_UNIFORM_VEC3, MAX_PROBE_VOLUMES);
    rlSetUniform(UL(locProbeScale), scale, SHADER_UNIFORM_FLOAT, MAX_PROBE_VOLUMES);
    rlSetUniform(UL(locProbeBias), bias, SHADER_UNIFORM_FLOAT, MAX_PROBE_VOLUMES);
}

void Render_SetReflections(unsigned int atlasTex, const RenderReflection *r, int n)
{
    reflAtlas = atlasTex;
    reflCount = (atlasTex && r && n > 0) ? (n > MAX_REFLECTION_PROBES ? MAX_REFLECTION_PROBES : n) : 0;
    for (int i = 0; i < reflCount; i++) refls[i] = r[i];
}

int Render_ReflectionCount(void) { return reflCount; }

// The lit shader's reflection probe uniforms and atlas (the shader is enabled); the sampler always
// points at its own unit
static void BindReflections(void)
{
    int unit = REFL_SLOT, n = reflCount;
    rlSetUniform(UL(locReflAtlas), &unit, SHADER_UNIFORM_INT, 1);
    rlSetUniform(UL(locReflCount), &n, SHADER_UNIFORM_INT, 1);
    Vector3 level[REFL_LEVELS];
    for (int l = 0; l < REFL_LEVELS; l++) level[l] = (Vector3){ (float)Refl_Level[l][0], (float)Refl_Level[l][1], (float)Refl_Level[l][2] };
    rlSetUniform(UL(locReflLevel), level, SHADER_UNIFORM_VEC3, REFL_LEVELS);
    if (!n) return;
    Vector2 cell[MAX_REFLECTION_PROBES] = { 0 };
    Vector3 lo[MAX_REFLECTION_PROBES] = { 0 }, hi[MAX_REFLECTION_PROBES] = { 0 }, center[MAX_REFLECTION_PROBES] = { 0 }, params[MAX_REFLECTION_PROBES] = { 0 };
    for (int i = 0; i < n; i++)
    {
        cell[i] = refls[i].cell; lo[i] = refls[i].boxMin; hi[i] = refls[i].boxMax; center[i] = refls[i].center;
        params[i] = (Vector3){ refls[i].blend, refls[i].scale, refls[i].boxProjection ? 1.0f : 0.0f };
    }
    rlSetUniform(UL(locReflCell), cell, SHADER_UNIFORM_VEC2, MAX_REFLECTION_PROBES);
    rlSetUniform(UL(locReflMin), lo, SHADER_UNIFORM_VEC3, MAX_REFLECTION_PROBES);
    rlSetUniform(UL(locReflMax), hi, SHADER_UNIFORM_VEC3, MAX_REFLECTION_PROBES);
    rlSetUniform(UL(locReflCenter), center, SHADER_UNIFORM_VEC3, MAX_REFLECTION_PROBES);
    rlSetUniform(UL(locReflParams), params, SHADER_UNIFORM_VEC3, MAX_REFLECTION_PROBES);
    rlActiveTextureSlot(REFL_SLOT);
    rlEnableTexture(reflAtlas);
}

static void UnbindProbes(void)
{
    if (reflCount)
    {
        rlActiveTextureSlot(REFL_SLOT);
        rlDisableTexture();
    }
    if (!Gl3dReady()) return;
    for (int i = 0; i < probeCount; i++)
    {
        rlActiveTextureSlot(PROBE_SLOT + i);
        gl3d.bind(GL_TEXTURE_3D_, 0);
    }
}

void Render_CaptureBegin(RenderTexture2D rt)
{
    Render_BeginTarget(rt);
    captureActive = true;
}

void Render_CaptureEnd(void)
{
    captureActive = false;
    Render_EndTarget();
}

void Render_MainBegin(Camera3D cam, const Env *env)
{
    UpdateSkyTable(env);
    rlSetClipPlanes(MAIN_NEAR, MAIN_FAR);
    float texel = 1.0f/SHADOW_RES;
    SetLit(locShadowTexel, &texel, SHADER_UNIFORM_FLOAT);
    SetLit(locShadowCount, &shadowCount, SHADER_UNIFORM_INT);
    for (int i = 0; i < shadowCount; i++)
    {
        // x: normal offset per texel in world units, y: depth bias (the map's depth runs 0..1 over zfar - SHADOW_NEAR)
        const ShadowMap *m = &shadowMaps[i];
        Vector2 bias = { fmaxf(m->texelW, 0.012f), fmaxf(1.8f*m->texelW, 0.05f)/(m->zfar - (float)SHADOW_NEAR) };
        SetLitMatrix(locLightVP[i], m->vp);
        SetLit(locShadowRect[i], &m->rect, SHADER_UNIFORM_VEC4);
        SetLit(locShadowBias[i], &bias, SHADER_UNIFORM_VEC2);
    }
    SetLit(locViewPos, &cam.position, SHADER_UNIFORM_VEC3);
    Vector3 sd = env->sunDir;
    SetLit(locSunDir, &sd, SHADER_UNIFORM_VEC3);
    SetLit(locSunColor, &env->sunColor, SHADER_UNIFORM_VEC3);
    SetLit(locAmbSky, &env->ambSky, SHADER_UNIFORM_VEC3);
    SetLit(locAmbGround, &env->ambGround, SHADER_UNIFORM_VEC3);
    SetLit(locFogColor, &env->fogColor, SHADER_UNIFORM_VEC3);
    baseFogDensity = env->fogDensity;
    SetLit(locFogDensity, &baseFogDensity, SHADER_UNIFORM_FLOAT);
    SetLit(locTime, &env->time, SHADER_UNIFORM_FLOAT);
    int linear = (hdrActive || captureActive) ? 1 : 0;
    SetLit(locOutputLinear, &linear, SHADER_UNIFORM_INT);
    int falloff = env->physical ? 1 : 0;
    SetLit(locPhysicalFalloff, &falloff, SHADER_UNIFORM_INT);

    Vector3 pos[MAX_LIGHTS] = { 0 }, col[MAX_LIGHTS] = { 0 }, dir[MAX_LIGHTS] = { 0 };
    float cone[MAX_LIGHTS] = { 0 }, range[MAX_LIGHTS] = { 0 };
    int n = env->lightCount > MAX_LIGHTS ? MAX_LIGHTS : env->lightCount;
    for (int i = 0; i < MAX_LIGHTS; i++)
    {
        if (i < n) { pos[i] = env->lights[i].pos; col[i] = env->lights[i].color; dir[i] = env->lights[i].dir; cone[i] = env->lights[i].cosCone; range[i] = env->lights[i].range; }
        else { cone[i] = -2.0f; range[i] = 1.0f; }
    }
    SetLit(locLightCount, &n, SHADER_UNIFORM_INT);
    SetLitV(locLPos, pos, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetLitV(locLCol, col, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetLitV(locLDir, dir, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetLitV(locLCone, cone, SHADER_UNIFORM_FLOAT, MAX_LIGHTS);
    SetLitV(locLRange, range, SHADER_UNIFORM_FLOAT, MAX_LIGHTS);

    for (int pass = 0; pass < 2; pass++)       // the lit program, then its instanced copy (same units)
    {
        if (pass && !Render_CanInstance()) break;
        bindInst = pass == 1;
        rlEnableShader(pass ? litInstShader.id : litShader.id);
        int slot = SHADOW_SLOT;
        rlActiveTextureSlot(slot);
        rlEnableTexture(shadowRT.depth.id);
        rlSetUniform(UL(locShadowMap), &slot, SHADER_UNIFORM_INT, 1);
        BindProbes();
        BindReflections();
    }
    bindInst = false;
    rlActiveTextureSlot(0);

    // Equivalent of BeginMode3D, but rendering into an arbitrary screen rectangle
    rlDrawRenderBatchActive();
    // Into the HDR view's target: all of it; the host's target (Render_BeginTarget): its own pixels;
    // else the screen, in scaled units
    float fw = boundSet ? (float)bound.texture.width : (float)GetScreenWidth(), fh = boundSet ? (float)bound.texture.height : (float)GetScreenHeight();
    Rectangle r = (vpSet && !hdrActive && !captureActive) ? vpRect : (Rectangle){ 0, 0, fw, fh };
    float sx = boundSet ? 1.0f : (float)GetRenderWidth()/GetScreenWidth(), sy = boundSet ? 1.0f : (float)GetRenderHeight()/GetScreenHeight();
    float bh = boundSet ? fh : (float)GetRenderHeight();      // the bound framebuffer's height in pixels
    rlViewport((int)(r.x*sx), (int)(bh - (r.y + r.height)*sy), (int)(r.width*sx), (int)(r.height*sy));
    rlMatrixMode(RL_PROJECTION);
    rlPushMatrix();
    rlLoadIdentity();
    double aspect = r.width/(double)fmaxf(r.height, 1.0f);
    double top = MAIN_NEAR*tan(cam.fovy*0.5*DEG2RAD), right = top*aspect;
    rlFrustum(-right, right, -top, top, MAIN_NEAR, MAIN_FAR);
    if (hdrActive) { viewTanHalf = (Vector2){ (float)(right/MAIN_NEAR), (float)(top/MAIN_NEAR) }; viewProjSet = true; }
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
    Matrix view = MatrixLookAt(cam.position, cam.target, cam.up);
    rlMultMatrixf(MatrixToFloat(view));
    rlEnableDepthTest();
    Cull3D(true);

    // The view frustum's planes, from the rows of the view-projection matrix
    Matrix vp = MatrixMultiply(view, MatrixPerspective(cam.fovy*DEG2RAD, aspect, MAIN_NEAR, MAIN_FAR));
    Vector4 r0 = { vp.m0, vp.m4, vp.m8, vp.m12 }, r1 = { vp.m1, vp.m5, vp.m9, vp.m13 };
    Vector4 r2 = { vp.m2, vp.m6, vp.m10, vp.m14 }, r3 = { vp.m3, vp.m7, vp.m11, vp.m15 };
    frustum[0] = Vector4Add(r3, r0); frustum[1] = Vector4Subtract(r3, r0);
    frustum[2] = Vector4Add(r3, r1); frustum[3] = Vector4Subtract(r3, r1);
    frustum[4] = Vector4Add(r3, r2); frustum[5] = Vector4Subtract(r3, r2);
    frustumSet = true;
}

float Render_ShadowTexel(void) { return (inShadow && shadowCur >= 0) ? shadowMaps[shadowCur].texelW : 0.0f; }

bool Render_BoxVisible(BoundingBox b)
{
    Vector3 c = Vector3Scale(Vector3Add(b.min, b.max), 0.5f), e = Vector3Scale(Vector3Subtract(b.max, b.min), 0.5f);
    if (inShadow)
    {
        // In the map's square sideways, and not past the part of the view the map covers (any distance
        // toward the sun counts: depth clamp keeps casters in front of the near plane)
        if (shadowCur < 0) return true;
        const ShadowMap *m = &shadowMaps[shadowCur];
        Vector3 rel = Vector3Subtract(c, m->center);
        #define REACH(a) (fabsf((a).x)*e.x + fabsf((a).y)*e.y + fabsf((a).z)*e.z)
        float h = m->extent*0.5f;
        if (fabsf(Vector3DotProduct(rel, m->rx)) > h + REACH(m->rx)) return false;
        if (fabsf(Vector3DotProduct(rel, m->ry)) > h + REACH(m->ry)) return false;
        float along = Vector3DotProduct(rel, m->d), rd = REACH(m->d);
        #undef REACH
        return along - rd <= m->reach;
    }
    if (!frustumSet) return true;
    for (int i = 0; i < 6; i++)
    {
        Vector4 p = frustum[i];
        float dist = p.x*c.x + p.y*c.y + p.z*c.z + p.w, rad = fabsf(p.x)*e.x + fabsf(p.y)*e.y + fabsf(p.z)*e.z;
        if (dist + rad < 0) return false;
    }
    return true;
}

void Render_SetViewport(Rectangle r) { vpSet = true; vpRect = r; }
void Render_ClearViewport(void) { vpSet = false; }

#ifdef _WIN32
__declspec(dllimport) void *__stdcall SetThreadDpiAwarenessContext(void *ctx);
__declspec(dllimport) unsigned int __stdcall GetDpiForSystem(void);
#endif

// Before InitWindow: 4x MSAA, except on displays scaled 175% or more. Those render at twice the
// window size or more (FLAG_WINDOW_HIGHDPI), which already smooths edges, and MSAA on top of that
// takes over 300 MB per window.
unsigned int Window_MsaaFlag(void)
{
#ifdef _WIN32
    // DPI-unaware threads are told 96 DPI: ask as a per-monitor aware one (GLFW makes the process so later)
    void *old = SetThreadDpiAwarenessContext((void *)(intptr_t)-4);     // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    unsigned int dpi = GetDpiForSystem();
    if (old) SetThreadDpiAwarenessContext(old);
    if (dpi >= 168) return 0;
#endif
    return FLAG_MSAA_4X_HINT;
}

bool Window_Screenshot(const char *path)
{
    Image img = LoadImageFromScreen();
    bool ok = img.data && ExportImage(img, path);
    UnloadImage(img);
    if (!ok) TraceLog(LOG_WARNING, "WINDOW: could not save the screenshot %s", path);
    return ok;
}

// The requested window size is in scaled units; shrink and center it if it would not fit the monitor
void Window_FitToMonitor(void)
{
    int mon = GetCurrentMonitor();
    Vector2 dpi = GetWindowScaleDPI();
    float mw = GetMonitorWidth(mon)/fmaxf(dpi.x, 1), mh = GetMonitorHeight(mon)/fmaxf(dpi.y, 1);
    int w = (int)fminf((float)GetScreenWidth(), mw*0.9f), h = (int)fminf((float)GetScreenHeight(), mh*0.85f);
    if (w == GetScreenWidth() && h == GetScreenHeight()) return;
    SetWindowSize((int)(w*dpi.x), (int)(h*dpi.y));     // the OS call takes physical pixels
    SetWindowPosition((int)((mw - w)*0.5f*dpi.x), (int)((mh - h)*0.5f*dpi.y));
}

void Render_MainEnd(void)
{
    frustumSet = false;
    EndMode3D();
    Cull3D(false);
    if (boundSet) rlViewport(0, 0, bound.texture.width, bound.texture.height);
    else rlViewport(0, 0, GetRenderWidth(), GetRenderHeight());
    rlActiveTextureSlot(SHADOW_SLOT);
    rlDisableTexture();
    UnbindProbes();
    rlActiveTextureSlot(0);
}

// The old Blinn-Phong settings as PBR: the shininess exponent n gives GGX alpha = sqrt(2/(n + 2))
// (roughness = sqrt(alpha)), the specular strength scales the dielectric reflectance (0.12 and up: full).
// Reflectivity is left to Fresnel.
void SetMat(float spec, float shine, float refl, Vector3 emissive)
{
    (void)refl;
    shimRoughness = powf(2.0f/(fmaxf(shine, 0.0f) + 2.0f), 0.25f);
    shimSpecular = Clamp(spec/0.12f, 0.0f, 1.0f);
    shimEmissive = emissive;
}

void SetMatDefault(void) { SetMat(0.08f, 16.0f, 0.0f, (Vector3){ 0, 0, 0 }); }

void SetWater(bool on)
{
    int v = on ? 1 : 0;
    SetLit(locIsWater, &v, SHADER_UNIFORM_INT);
}

void SetFogScale(float s)
{
    float d = baseFogDensity*s;
    SetLit(locFogDensity, &d, SHADER_UNIFORM_FLOAT);
}

void Render_SetDoubleSided(bool on)
{
    rlDrawRenderBatchActive();          // batched drawing so far keeps the state it was made with
    doubleSided = on;
    if (in3D) { if (on) rlDisableBackfaceCulling(); else rlEnableBackfaceCulling(); }
}

static Color MulColor(Color a, Color b)
{
    return (Color){ (unsigned char)(a.r*b.r/255), (unsigned char)(a.g*b.g/255), (unsigned char)(a.b*b.b/255), (unsigned char)(a.a*b.a/255) };
}

static Texture2D OrDefault(Texture2D t) { return t.id ? t : (Texture2D){ rlGetTextureIdDefault(), 1, 1, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 }; }

// Draws with the lit shader (or the depth shader in the shadow pass) and material mr's surface, its
// base color replaced by c (times the vertex colors); mr NULL: SetMat's surface. alphaMode: the
// material's (DrawPart and material 0 keep their colors' alpha, as before materials).
static long drawCount = 0;             // meshes drawn (Render_TakeDrawCount)

long Render_TakeDrawCount(void) { long n = drawCount; drawCount = 0; return n; }

// The material to draw mesh m with: the lit shader (or the depth shader in the shadow pass) with mr's
// surface, base color c; instanced tells the vertex shader where the world matrix comes from
static Material PrepareMaterial(Mesh m, Color c, const MaterialRes *mr, bool mirror, bool instanced)
{
    int alphaMode = mr ? mr->alphaMode : MAT_BLEND;
    float cutoff = mr ? mr->alphaCutoff : 0.5f;
    Vector2 uvScale = (mr && mr->uvScale.x != 0 && mr->uvScale.y != 0) ? mr->uvScale : (Vector2){ 1, 1 };
    Material mat;
    if (inShadow)
    {
        mat = depthMat;
        mat.shader = instanced ? depthInstShader : depthShader;
        SetShaderValue(mat.shader, instanced ? locDepthInstAlphaMode : locDepthAlphaMode, &alphaMode, SHADER_UNIFORM_INT);
        SetShaderValue(mat.shader, instanced ? locDepthInstAlphaCutoff : locDepthAlphaCutoff, &cutoff, SHADER_UNIFORM_FLOAT);
        SetShaderValue(mat.shader, instanced ? locDepthInstUvScale : locDepthUvScale, &uvScale, SHADER_UNIFORM_VEC2);
        mat.maps[MATERIAL_MAP_DIFFUSE].color = c;
        mat.maps[MATERIAL_MAP_DIFFUSE].texture = OrDefault(mr ? mr->baseTex : (Texture2D){ 0 });
    }
    else
    {
        mat = litMat;
        mat.shader = instanced ? litInstShader : litShader;
        #define MATSET(loc, v, t) SetShaderValue(mat.shader, instanced ? InstLoc(loc) : (loc), v, t)
        float metallic = mr ? mr->metallic : 0.0f, roughness = mr ? mr->roughness : shimRoughness, specular = mr ? 1.0f : shimSpecular;
        float normalScale = mr ? mr->normalScale : 1.0f, occlusion = mr ? mr->occlusionStrength : 0.0f;
        Vector3 emissive = mr ? mr->emissive : shimEmissive;
        Vector2 side = { doubleSided ? 1.0f : 0.0f, mirror ? -1.0f : 1.0f };
        MATSET(locMetallic, &metallic, SHADER_UNIFORM_FLOAT);
        MATSET(locRoughness, &roughness, SHADER_UNIFORM_FLOAT);
        MATSET(locSpecular, &specular, SHADER_UNIFORM_FLOAT);
        MATSET(locNormalScale, &normalScale, SHADER_UNIFORM_FLOAT);
        MATSET(locOcclusion, &occlusion, SHADER_UNIFORM_FLOAT);
        MATSET(locEmissive, &emissive, SHADER_UNIFORM_VEC3);
        MATSET(locAlphaMode, &alphaMode, SHADER_UNIFORM_INT);
        MATSET(locAlphaCutoff, &cutoff, SHADER_UNIFORM_FLOAT);
        MATSET(locDrawSide, &side, SHADER_UNIFORM_VEC2);
        MATSET(locUvScale, &uvScale, SHADER_UNIFORM_VEC2);
        #undef MATSET
        MaterialMap *mp = mat.maps;
        mp[MATERIAL_MAP_DIFFUSE].color = c;
        mp[MATERIAL_MAP_DIFFUSE].texture = OrDefault(mr ? mr->baseTex : (Texture2D){ 0 });
        mp[MATERIAL_MAP_METALNESS].texture = OrDefault(mr ? mr->metallicTex : (Texture2D){ 0 });
        mp[MATERIAL_MAP_ROUGHNESS].texture = OrDefault(mr ? mr->roughnessTex : (Texture2D){ 0 });
        mp[MATERIAL_MAP_NORMAL].texture = (mr && mr->normalTex.id) ? mr->normalTex : flatNormal;
        mp[MATERIAL_MAP_OCCLUSION].texture = OrDefault(mr ? mr->occlusionTex : (Texture2D){ 0 });
        mp[MATERIAL_MAP_EMISSION].texture = OrDefault(mr ? mr->emissiveTex : (Texture2D){ 0 });
        mp[MATERIAL_MAP_HEIGHT].texture = skyTex;
        mp[MATERIAL_MAP_BRDF].texture = brdfTex;
    }
    (void)m;
    return mat;
}

// Meshes without tangents or UVs: the attribute is left off (it reads its constant default) instead of
// pointing at a buffer that is not there. Returns what to put back with RestoreAttribs.
typedef struct KeptLocs { int tan, uv; } KeptLocs;
static KeptLocs SkipMissingAttribs(Mesh m, Material *mat)
{
    int *locs = mat->shader.locs;
    KeptLocs k = { locs[SHADER_LOC_VERTEX_TANGENT], locs[SHADER_LOC_VERTEX_TEXCOORD01] };
    if (!m.vboId[SHADER_LOC_VERTEX_TANGENT]) locs[SHADER_LOC_VERTEX_TANGENT] = -1;
    if (!m.vboId[SHADER_LOC_VERTEX_TEXCOORD01]) locs[SHADER_LOC_VERTEX_TEXCOORD01] = -1;
    return k;
}
static void RestoreAttribs(Material *mat, KeptLocs k)
{
    mat->shader.locs[SHADER_LOC_VERTEX_TANGENT] = k.tan;
    mat->shader.locs[SHADER_LOC_VERTEX_TEXCOORD01] = k.uv;
}

static void DrawWith(Mesh m, Matrix xf, Color c, const MaterialRes *mr)
{
    if (m.vertexCount == 0) return;
    drawCount++;
    bool mirror = Mat_Mirrors(xf);
    Material mat = PrepareMaterial(m, c, mr, mirror, false);
    KeptLocs k = SkipMissingAttribs(m, &mat);
    bool cullFront = in3D && !doubleSided && mirror;     // its triangles reach the screen clockwise
    if (cullFront) rlSetCullFace(RL_CULL_FACE_FRONT);
    DrawMesh(m, mat, xf);
    if (cullFront) rlSetCullFace(RL_CULL_FACE_BACK);
    RestoreAttribs(&mat, k);
}

void DrawPart(Mesh m, Matrix xf, Color c) { DrawWith(m, xf, c, NULL); }

bool Render_CanInstance(void)
{
    Shader sh = inShadow ? depthInstShader : litInstShader;
    return sh.id && sh.id != rlGetShaderIdDefault() && sh.locs && sh.locs[SHADER_LOC_VERTEX_INSTANCETRANSFORM] >= 0;
}

void DrawPartMatInstanced(Mesh m, const Matrix *xf, int count, bool mirror, int matId)
{
    if (m.vertexCount == 0 || count <= 0) return;
    if (!Render_CanInstance())              // a project's shader without instancing: one draw each
    {
        for (int i = 0; i < count; i++) DrawPartMat(m, xf[i], WHITE, matId);
        return;
    }
    const MaterialRes *mr = Mat_Get(matId);
    bool two = mr->doubleSided && !doubleSided;
    if (two) Render_SetDoubleSided(true);
    drawCount++;
    Material mat = PrepareMaterial(m, mr->baseColor, matId > 0 ? mr : NULL, mirror, true);
    KeptLocs k = SkipMissingAttribs(m, &mat);
    bool cullFront = in3D && !doubleSided && mirror;
    if (cullFront) rlSetCullFace(RL_CULL_FACE_FRONT);
    DrawMeshInstanced(m, mat, xf, count);
    if (cullFront) rlSetCullFace(RL_CULL_FACE_BACK);
    RestoreAttribs(&mat, k);
    if (two) Render_SetDoubleSided(false);
}

void DrawPartMat(Mesh m, Matrix xf, Color tint, int matId)
{
    const MaterialRes *mr = Mat_Get(matId);
    bool two = mr->doubleSided && !doubleSided;
    if (two) Render_SetDoubleSided(true);
    // material 0 (no textures): SetMat's surface, as DrawPart
    DrawWith(m, xf, MulColor(tint, mr->baseColor), matId > 0 ? mr : NULL);
    if (two) Render_SetDoubleSided(false);
}
