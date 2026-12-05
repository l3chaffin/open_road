// Rendering: lit shader with sun shadows, point/spot lights, fog, fake sky reflections
#include "internal.h"

#define SHADOW_RES     4096
#define SHADOW_EXTENT  150.0f     // world units covered by the shadow map
#define SHADOW_NEAR    1.0
#define SHADOW_FAR     1200.0
#define MAIN_NEAR      0.2
#define MAIN_FAR       2500.0

Prims prim;

// ----------------------------------------------------------------------------
// Shaders
// ----------------------------------------------------------------------------
static const char *litVS =
"#version 330\n"
"in vec3 vertexPosition; in vec2 vertexTexCoord; in vec3 vertexNormal; in vec4 vertexColor;\n"
"uniform mat4 mvp; uniform mat4 matModel; uniform mat4 matNormal;\n"
"out vec3 fragPosition; out vec2 fragTexCoord; out vec4 fragColor; out vec3 fragNormal;\n"
"void main() {\n"
"  fragPosition = vec3(matModel*vec4(vertexPosition, 1.0));\n"
"  fragTexCoord = vertexTexCoord; fragColor = vertexColor;\n"
"  fragNormal = normalize(vec3(matNormal*vec4(vertexNormal, 0.0)));\n"
"  gl_Position = mvp*vec4(vertexPosition, 1.0);\n"
"}\n";

static const char *litFS =
"#version 330\n"
"in vec3 fragPosition; in vec2 fragTexCoord; in vec4 fragColor; in vec3 fragNormal;\n"
"uniform sampler2D texture0; uniform vec4 colDiffuse;\n"
"uniform vec3 viewPos;\n"
"uniform vec3 sunDir; uniform vec3 sunColor; uniform vec3 ambSky; uniform vec3 ambGround;\n"
"uniform vec3 skyTop; uniform vec3 skyHorizon; uniform vec3 fogColor; uniform float fogDensity;\n"
"uniform mat4 lightVP; uniform sampler2D shadowMap; uniform float shadowTexel; uniform float shadowBias;\n"
"uniform float matSpec; uniform float matShine; uniform float matRefl; uniform vec3 matEmissive;\n"
"uniform int isWater; uniform float time;\n"
"#define MAXL 12\n"
"uniform int lightCount; uniform vec3 lPos[MAXL]; uniform vec3 lCol[MAXL]; uniform vec3 lDir[MAXL];\n"
"uniform float lCone[MAXL]; uniform float lRange[MAXL];\n"
"out vec4 finalColor;\n"
"vec3 toLin(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }\n"
"float ShadowFactor(vec3 N, float ndl) {\n"
"  vec3 p = fragPosition + N*(0.03 + 0.10*(1.0 - ndl));\n"
"  vec4 ls = lightVP*vec4(p, 1.0);\n"
"  vec3 c = ls.xyz/ls.w*0.5 + 0.5;\n"
"  if (c.x <= 0.0 || c.x >= 1.0 || c.y <= 0.0 || c.y >= 1.0 || c.z >= 1.0) return 1.0;\n"
"  float sum = 0.0;\n"
"  for (int x = -1; x <= 1; x++) for (int y = -1; y <= 1; y++) {\n"
"    float d = texture(shadowMap, c.xy + vec2(x, y)*shadowTexel*1.4).r;\n"
"    sum += (c.z - shadowBias > d) ? 0.0 : 1.0;\n"
"  }\n"
"  vec2 e = min(c.xy, 1.0 - c.xy);\n"
"  float edge = clamp(min(e.x, e.y)*25.0, 0.0, 1.0);\n"
"  return mix(1.0, sum/9.0, edge);\n"
"}\n"
"vec3 SkyColor(vec3 d) {\n"
"  vec3 s = mix(skyHorizon, skyTop, pow(clamp(d.y, 0.0, 1.0), 0.6));\n"
"  if (d.y < 0.0) s = mix(skyHorizon, skyHorizon*0.35, clamp(-d.y*3.0, 0.0, 1.0));\n"
"  return toLin(s);\n"
"}\n"
"vec3 ACES(vec3 x) { return clamp((x*(2.51*x + 0.03))/(x*(2.43*x + 0.59) + 0.14), 0.0, 1.0); }\n"
"void main() {\n"
"  vec4 base = texture(texture0, fragTexCoord)*colDiffuse*fragColor;\n"
"  vec3 albedo = toLin(base.rgb);\n"
"  vec3 N = normalize(fragNormal);\n"
"  vec3 V = normalize(viewPos - fragPosition);\n"
"  if (isWater == 1) {\n"
"    vec2 q = fragPosition.xz;\n"
"    N = normalize(vec3(0.05*sin(q.x*0.9 + time*1.3) + 0.03*sin(q.y*1.7 + q.x*0.4 + time*2.1), 1.0,\n"
"                       0.05*cos(q.y*0.8 + time*1.1) + 0.03*cos(q.x*1.9 - time*1.7)));\n"
"  }\n"
"  vec3 L = -normalize(sunDir);\n"
"  float ndl = max(dot(N, L), 0.0);\n"
"  float sh = (ndl > 0.0) ? ShadowFactor(N, ndl) : 0.0;\n"
"  vec3 hemi = mix(ambGround, ambSky, N.y*0.5 + 0.5);\n"
"  vec3 diffuse = hemi + sunColor*ndl*sh;\n"
"  vec3 H = normalize(L + V);\n"
"  float shine = max(matShine, 1.0);\n"
"  float norm = (shine + 8.0)/25.0;\n"
"  vec3 spec = sunColor*pow(max(dot(N, H), 0.0), shine)*matSpec*norm*sh*ndl;\n"
"  for (int i = 0; i < MAXL; i++) {\n"
"    if (i >= lightCount) break;\n"
"    vec3 toL = lPos[i] - fragPosition;\n"
"    float d = length(toL);\n"
"    vec3 Ld = toL/max(d, 0.001);\n"
"    float att = clamp(1.0 - d/lRange[i], 0.0, 1.0); att *= att;\n"
"    if (lCone[i] > -1.5) att *= smoothstep(lCone[i], lCone[i] + 0.06, dot(-Ld, lDir[i]));\n"
"    float nl = max(dot(N, Ld), 0.0);\n"
"    diffuse += lCol[i]*nl*att;\n"
"    spec += lCol[i]*pow(max(dot(N, normalize(Ld + V)), 0.0), shine)*matSpec*norm*att*nl;\n"
"  }\n"
"  vec3 col = albedo*diffuse + spec;\n"
"  if (matRefl > 0.0) {\n"
"    float ndv = max(dot(N, V), 0.0);\n"
"    float fr = clamp(matRefl*(0.08 + 0.92*pow(1.0 - ndv, 5.0)), 0.0, 1.0);\n"
"    vec3 env = SkyColor(reflect(-V, N))*(0.45 + 0.55*max(sh, 0.3));\n"
"    col = mix(col, env + spec, fr);\n"
"  }\n"
"  col += matEmissive;\n"
"  float dist = length(viewPos - fragPosition);\n"
"  float f = 1.0 - exp(-pow(dist*fogDensity, 2.0));\n"
"  col = mix(col, toLin(fogColor), clamp(f, 0.0, 1.0));\n"
"  col = ACES(col*1.05);\n"
"  finalColor = vec4(pow(col, vec3(1.0/2.2)), base.a);\n"
"}\n";

static const char *depthVS =
"#version 330\n"
"in vec3 vertexPosition; uniform mat4 mvp;\n"
"void main() { gl_Position = mvp*vec4(vertexPosition, 1.0); }\n";
static const char *depthFS =
"#version 330\n"
"out vec4 finalColor;\n"
"void main() { finalColor = vec4(1.0); }\n";

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
static Shader litShader, depthShader;
static Material litMat, depthMat;
static RenderTexture2D shadowRT;
static bool inShadow = false;
static bool vpSet = false;
static Rectangle vpRect;
static Matrix lightVP;

static int locViewPos, locSunDir, locSunColor, locAmbSky, locAmbGround, locSkyTop, locSkyHorizon;
static int locFogColor, locFogDensity, locLightVP, locShadowMap, locShadowTexel, locShadowBias;
static int locSpec, locShine, locRefl, locEmissive, locIsWater, locTime;
static int locLightCount, locLPos, locLCol, locLDir, locLCone, locLRange;
static float baseFogDensity = 0.003f;

// ----------------------------------------------------------------------------
// Mesh builder
// ----------------------------------------------------------------------------
void MB_Init(MeshBuilder *b) { memset(b, 0, sizeof(*b)); }

void MB_Free(MeshBuilder *b)
{
    free(b->pos); free(b->nrm); free(b->uv); free(b->col);
    MB_Init(b);
}

// Resizes the arrays to hold cap vertices. Running out of memory ends the program with a message
// (LOG_FATAL exits) instead of a crash on the next write.
static void MB_Resize(MeshBuilder *b, int cap)
{
    float *pos = (float *)realloc(b->pos, cap*3*sizeof(float));
    if (pos) b->pos = pos;
    float *nrm = (float *)realloc(b->nrm, cap*3*sizeof(float));
    if (nrm) b->nrm = nrm;
    float *uv = (float *)realloc(b->uv, cap*2*sizeof(float));
    if (uv) b->uv = uv;
    unsigned char *col = (unsigned char *)realloc(b->col, cap*4);
    if (col) b->col = col;
    if (!pos || !nrm || !uv || !col)
        TraceLog(LOG_FATAL, "MESH: out of memory (%d vertices, %.0f MB). Close other programs and try again.", cap, cap*36.0/1048576);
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

void MB_Fit(MeshBuilder *b)
{
    if (b->count == b->cap) return;
    if (b->count == 0) { MB_Free(b); return; }
    MB_Resize(b, b->count);
}

void MB_Vertex(MeshBuilder *b, Vector3 p, Vector3 n, Color c)
{
    MB_Grow(b, 1);
    int i = b->count++;
    b->pos[i*3] = p.x; b->pos[i*3 + 1] = p.y; b->pos[i*3 + 2] = p.z;
    b->nrm[i*3] = n.x; b->nrm[i*3 + 1] = n.y; b->nrm[i*3 + 2] = n.z;
    b->uv[i*2] = 0; b->uv[i*2 + 1] = 0;
    b->col[i*4] = c.r; b->col[i*4 + 1] = c.g; b->col[i*4 + 2] = c.b; b->col[i*4 + 3] = c.a;
}

void MB_Tri(MeshBuilder *b, Vector3 a, Vector3 bb, Vector3 c, Vector3 na, Vector3 nb, Vector3 nc, Color ca, Color cb, Color cc)
{
    MB_Vertex(b, a, na, ca); MB_Vertex(b, bb, nb, cb); MB_Vertex(b, c, nc, cc);
}

void MB_Append(MeshBuilder *b, Mesh src, Matrix xf, Color c)
{
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    int n = src.indices ? src.triangleCount*3 : src.vertexCount;
    MB_Grow(b, n);
    for (int k = 0; k < n; k++)
    {
        int i = src.indices ? src.indices[k] : k;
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
        MB_Vertex(b, tp, tn, vc);
    }
}

void MB_AppendBuilder(MeshBuilder *b, const MeshBuilder *src, Matrix xf)
{
    Matrix nm = MatrixTranspose(MatrixInvert(xf));
    MB_Grow(b, src->count);
    for (int i = 0; i < src->count; i++)
    {
        float x = src->pos[i*3], y = src->pos[i*3 + 1], z = src->pos[i*3 + 2];
        float nx = src->nrm[i*3], ny = src->nrm[i*3 + 1], nz = src->nrm[i*3 + 2];
        int k = b->count++;
        b->pos[k*3]     = xf.m0*x + xf.m4*y + xf.m8*z + xf.m12;
        b->pos[k*3 + 1] = xf.m1*x + xf.m5*y + xf.m9*z + xf.m13;
        b->pos[k*3 + 2] = xf.m2*x + xf.m6*y + xf.m10*z + xf.m14;
        float tx = nx*nm.m0 + ny*nm.m4 + nz*nm.m8, ty = nx*nm.m1 + ny*nm.m5 + nz*nm.m9, tz = nx*nm.m2 + ny*nm.m6 + nz*nm.m10;
        float l = sqrtf(tx*tx + ty*ty + tz*tz); if (l > 0) { tx /= l; ty /= l; tz /= l; }
        b->nrm[k*3] = tx; b->nrm[k*3 + 1] = ty; b->nrm[k*3 + 2] = tz;
        b->uv[k*2] = 0; b->uv[k*2 + 1] = 0;
        memcpy(&b->col[k*4], &src->col[i*4], 4);
    }
}

Mesh MB_Build(MeshBuilder *b)
{
    Mesh m = { 0 };
    m.vertexCount = b->count;
    m.triangleCount = b->count/3;
    MB_Fit(b);                          // the mesh keeps the arrays: no unused room
    m.vertices = b->pos; m.normals = b->nrm; m.texcoords = b->uv; m.colors = b->col;
    if (m.vertexCount > 0) UploadMesh(&m, false);
    MB_Init(b);
    return m;
}

Mesh MB_BuildGpuOnly(MeshBuilder *b)
{
    Mesh m = { 0 };
    m.vertexCount = b->count;
    m.triangleCount = b->count/3;
    m.vertices = b->pos; m.normals = b->nrm; m.texcoords = b->uv; m.colors = b->col;
    if (m.vertexCount > 0) UploadMesh(&m, false);
    MB_Free(b);
    m.vertices = m.normals = m.texcoords = NULL;
    m.colors = NULL;
    return m;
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
        MB_Tri(&b, (Vector3){ 0, 0, 0 }, p1, p0, dn, dn, dn, WHITE, WHITE, WHITE);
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
            Quad(&b, TP(a0, b0), TP(a1, b0), TP(a1, b1), TP(a0, b1), TN(a0, b0), TN(a1, b0), TN(a1, b1), TN(a0, b1));
            #undef TP
            #undef TN
        }
    }
    return MB_Build(&b);
}

// ----------------------------------------------------------------------------
// Init / passes
// ----------------------------------------------------------------------------
static RenderTexture2D LoadShadowRT(int size)
{
    RenderTexture2D t = { 0 };
    t.id = rlLoadFramebuffer();
    t.texture.width = size; t.texture.height = size;
    if (t.id > 0)
    {
        rlEnableFramebuffer(t.id);
        t.depth.id = rlLoadTextureDepth(size, size, false);
        t.depth.width = size; t.depth.height = size; t.depth.format = 19; t.depth.mipmaps = 1;
        rlFramebufferAttach(t.id, t.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        if (!rlFramebufferComplete(t.id)) TraceLog(LOG_WARNING, "Shadow framebuffer incomplete");
        rlDisableFramebuffer();
    }
    return t;
}

void Render_Init(void)
{
    litShader = LoadShaderFromMemory(litVS, litFS);
    depthShader = LoadShaderFromMemory(depthVS, depthFS);

    litMat = LoadMaterialDefault();   litMat.shader = litShader;
    depthMat = LoadMaterialDefault(); depthMat.shader = depthShader;

    #define L(name) GetShaderLocation(litShader, name)
    locViewPos = L("viewPos"); locSunDir = L("sunDir"); locSunColor = L("sunColor");
    locAmbSky = L("ambSky"); locAmbGround = L("ambGround"); locSkyTop = L("skyTop"); locSkyHorizon = L("skyHorizon");
    locFogColor = L("fogColor"); locFogDensity = L("fogDensity"); locLightVP = L("lightVP");
    locShadowMap = L("shadowMap"); locShadowTexel = L("shadowTexel"); locShadowBias = L("shadowBias");
    locSpec = L("matSpec"); locShine = L("matShine"); locRefl = L("matRefl"); locEmissive = L("matEmissive");
    locIsWater = L("isWater"); locTime = L("time");
    locLightCount = L("lightCount"); locLPos = L("lPos"); locLCol = L("lCol"); locLDir = L("lDir");
    locLCone = L("lCone"); locLRange = L("lRange");
    #undef L

    float texel = 1.0f/SHADOW_RES;
    float bias = 0.00006f;
    SetShaderValue(litShader, locShadowTexel, &texel, SHADER_UNIFORM_FLOAT);
    SetShaderValue(litShader, locShadowBias, &bias, SHADER_UNIFORM_FLOAT);
    SetMatDefault();
    SetWater(false);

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

    rlDisableBackfaceCulling();
}

void Render_Shutdown(void)
{
    if (shadowRT.id > 0) rlUnloadFramebuffer(shadowRT.id);
    UnloadShader(litShader);
    UnloadShader(depthShader);
}

bool Render_InShadowPass(void) { return inShadow; }

void Render_ShadowBegin(Vector3 center, Vector3 sunDir)
{
    // Snap the center to shadow texels (in light space) to reduce shimmering
    Vector3 d = Vector3Normalize(sunDir);
    Vector3 up = (fabsf(d.y) > 0.95f) ? (Vector3){ 0, 0, 1 } : (Vector3){ 0, 1, 0 };
    Vector3 rx = Vector3Normalize(Vector3CrossProduct(up, d));
    Vector3 ry = Vector3CrossProduct(d, rx);
    float texelW = SHADOW_EXTENT/SHADOW_RES;
    float cx = floorf(Vector3DotProduct(center, rx)/texelW)*texelW;
    float cy = floorf(Vector3DotProduct(center, ry)/texelW)*texelW;
    float cz = Vector3DotProduct(center, d);
    Vector3 c = Vector3Add(Vector3Add(Vector3Scale(rx, cx), Vector3Scale(ry, cy)), Vector3Scale(d, cz));

    Camera3D lc = { 0 };
    lc.target = c;
    lc.position = Vector3Subtract(c, Vector3Scale(d, 500.0f));
    lc.up = up;
    lc.fovy = SHADOW_EXTENT;
    lc.projection = CAMERA_ORTHOGRAPHIC;

    BeginTextureMode(shadowRT);
    ClearBackground(WHITE);
    rlSetClipPlanes(SHADOW_NEAR, SHADOW_FAR);
    BeginMode3D(lc);
    lightVP = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
    inShadow = true;
}

void Render_ShadowEnd(void)
{
    EndMode3D();
    EndTextureMode();
    rlSetClipPlanes(MAIN_NEAR, MAIN_FAR);
    inShadow = false;
}

static Vector3 V3(Vector3 v) { return v; }

void Render_MainBegin(Camera3D cam, const Env *env)
{
    rlSetClipPlanes(MAIN_NEAR, MAIN_FAR);
    SetShaderValue(litShader, locViewPos, &cam.position, SHADER_UNIFORM_VEC3);
    Vector3 sd = V3(env->sunDir);
    SetShaderValue(litShader, locSunDir, &sd, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locSunColor, &env->sunColor, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locAmbSky, &env->ambSky, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locAmbGround, &env->ambGround, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locSkyTop, &env->skyTop, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locSkyHorizon, &env->skyHorizon, SHADER_UNIFORM_VEC3);
    SetShaderValue(litShader, locFogColor, &env->fogColor, SHADER_UNIFORM_VEC3);
    baseFogDensity = env->fogDensity;
    SetShaderValue(litShader, locFogDensity, &baseFogDensity, SHADER_UNIFORM_FLOAT);
    SetShaderValue(litShader, locTime, &env->time, SHADER_UNIFORM_FLOAT);
    SetShaderValueMatrix(litShader, locLightVP, lightVP);

    Vector3 pos[MAX_LIGHTS] = { 0 }, col[MAX_LIGHTS] = { 0 }, dir[MAX_LIGHTS] = { 0 };
    float cone[MAX_LIGHTS] = { 0 }, range[MAX_LIGHTS] = { 0 };
    int n = env->lightCount > MAX_LIGHTS ? MAX_LIGHTS : env->lightCount;
    for (int i = 0; i < MAX_LIGHTS; i++)
    {
        if (i < n) { pos[i] = env->lights[i].pos; col[i] = env->lights[i].color; dir[i] = env->lights[i].dir; cone[i] = env->lights[i].cosCone; range[i] = env->lights[i].range; }
        else { cone[i] = -2.0f; range[i] = 1.0f; }
    }
    SetShaderValue(litShader, locLightCount, &n, SHADER_UNIFORM_INT);
    SetShaderValueV(litShader, locLPos, pos, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetShaderValueV(litShader, locLCol, col, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetShaderValueV(litShader, locLDir, dir, SHADER_UNIFORM_VEC3, MAX_LIGHTS);
    SetShaderValueV(litShader, locLCone, cone, SHADER_UNIFORM_FLOAT, MAX_LIGHTS);
    SetShaderValueV(litShader, locLRange, range, SHADER_UNIFORM_FLOAT, MAX_LIGHTS);

    rlEnableShader(litShader.id);
    int slot = 10;
    rlActiveTextureSlot(slot);
    rlEnableTexture(shadowRT.depth.id);
    rlSetUniform(locShadowMap, &slot, SHADER_UNIFORM_INT, 1);
    rlActiveTextureSlot(0);

    // Equivalent of BeginMode3D, but rendering into an arbitrary screen rectangle
    rlDrawRenderBatchActive();
    Rectangle r = vpSet ? vpRect : (Rectangle){ 0, 0, (float)GetScreenWidth(), (float)GetScreenHeight() };
    float sx = (float)GetRenderWidth()/GetScreenWidth(), sy = (float)GetRenderHeight()/GetScreenHeight();
    rlViewport((int)(r.x*sx), (int)(GetRenderHeight() - (r.y + r.height)*sy), (int)(r.width*sx), (int)(r.height*sy));
    rlMatrixMode(RL_PROJECTION);
    rlPushMatrix();
    rlLoadIdentity();
    double aspect = r.width/(double)fmaxf(r.height, 1.0f);
    double top = MAIN_NEAR*tan(cam.fovy*0.5*DEG2RAD), right = top*aspect;
    rlFrustum(-right, right, -top, top, MAIN_NEAR, MAIN_FAR);
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
    Matrix view = MatrixLookAt(cam.position, cam.target, cam.up);
    rlMultMatrixf(MatrixToFloat(view));
    rlEnableDepthTest();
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
    EndMode3D();
    rlViewport(0, 0, GetRenderWidth(), GetRenderHeight());
    rlActiveTextureSlot(10);
    rlDisableTexture();
    rlActiveTextureSlot(0);
}

void SetMat(float spec, float shine, float refl, Vector3 emissive)
{
    SetShaderValue(litShader, locSpec, &spec, SHADER_UNIFORM_FLOAT);
    SetShaderValue(litShader, locShine, &shine, SHADER_UNIFORM_FLOAT);
    SetShaderValue(litShader, locRefl, &refl, SHADER_UNIFORM_FLOAT);
    SetShaderValue(litShader, locEmissive, &emissive, SHADER_UNIFORM_VEC3);
}

void SetMatDefault(void) { SetMat(0.08f, 16.0f, 0.0f, (Vector3){ 0, 0, 0 }); }

void SetWater(bool on)
{
    int v = on ? 1 : 0;
    SetShaderValue(litShader, locIsWater, &v, SHADER_UNIFORM_INT);
}

void SetFogScale(float s)
{
    float d = baseFogDensity*s;
    SetShaderValue(litShader, locFogDensity, &d, SHADER_UNIFORM_FLOAT);
}

void DrawPart(Mesh m, Matrix xf, Color c)
{
    if (m.vertexCount == 0) return;
    Material mat = inShadow ? depthMat : litMat;
    mat.maps[MATERIAL_MAP_DIFFUSE].color = c;
    DrawMesh(m, mat, xf);
}
