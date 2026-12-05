// World: procedural terrain, a looping road, water and clouds.
// Editable objects (trees, houses, ...) are prefab instances in the scene (see classes.c).
#include "game.h"

#define GRID        241                 // vertices per side
#define CELL        (2*WORLD_HALF/(GRID - 1))
#define ROAD_N      1100                // road centerline samples

static float H[GRID][GRID];
static Vector2 roadP[ROAD_N];
static float roadH[ROAD_N];
static float roadS[ROAD_N];

static Mesh terrainMesh, roadMesh, cloudMesh, waterMesh;

// ----------------------------------------------------------------------------
// Noise
// ----------------------------------------------------------------------------
static float VNoise(float x, float z)
{
    int ix = (int)floorf(x), iz = (int)floorf(z);
    float fx = x - ix, fz = z - iz;
    float a = Hash2(ix, iz), b = Hash2(ix + 1, iz), c = Hash2(ix, iz + 1), d = Hash2(ix + 1, iz + 1);
    float ux = fx*fx*(3 - 2*fx), uz = fz*fz*(3 - 2*fz);
    return (Lerp(Lerp(a, b, ux), Lerp(c, d, ux), uz))*2.0f - 1.0f;
}

float World_Fbm(float x, float z)
{
    float sum = 0, amp = 1, f = 1;
    for (int i = 0; i < 5; i++) { sum += amp*VNoise(x*f + i*17.3f, z*f - i*9.1f); amp *= 0.5f; f *= 2.03f; }
    return sum/1.94f;
}
#define Fbm World_Fbm

static float BaseHeight(float x, float z)
{
    float h = Fbm(x*0.007f, z*0.007f)*24.0f;
    h += 7.0f*sinf(x*0.013f + 1.3f)*cosf(z*0.011f - 0.7f);
    h += Fbm(x*0.04f + 40, z*0.04f)*2.0f;
    float r = sqrtf(x*x + z*z);
    float edge = fmaxf(r, fmaxf(fabsf(x), fabsf(z))*0.98f);
    h += SmoothStep01(225.0f, 300.0f, edge)*(55.0f + 25.0f*Fbm(x*0.02f, z*0.02f));
    return h;
}

// ----------------------------------------------------------------------------
// Road
// ----------------------------------------------------------------------------
static void BuildRoadPath(void)
{
    for (int i = 0; i < ROAD_N; i++)
    {
        float t = 2*PI*i/ROAD_N;
        float r = 160.0f + 30.0f*sinf(2*t + 0.5f) + 18.0f*sinf(3*t + 1.7f) + 7.0f*sinf(5*t + 0.3f);
        roadP[i] = (Vector2){ r*cosf(t), r*sinf(t) };
        roadH[i] = BaseHeight(roadP[i].x, roadP[i].y);
    }
    static float tmp[ROAD_N];
    for (int pass = 0; pass < 6; pass++)
    {
        int w = 18;
        for (int i = 0; i < ROAD_N; i++)
        {
            float s = 0;
            for (int k = -w; k <= w; k++) s += roadH[(i + k + ROAD_N) % ROAD_N];
            tmp[i] = s/(2*w + 1);
        }
        memcpy(roadH, tmp, sizeof(tmp));
    }
    for (int i = 0; i < ROAD_N; i++) roadH[i] = fmaxf(roadH[i], WATER_LEVEL + 2.5f);
    roadS[0] = 0;
    for (int i = 1; i < ROAD_N; i++) roadS[i] = roadS[i - 1] + Vector2Distance(roadP[i], roadP[i - 1]);
}

static float RoadQuery(float x, float z, float *hOut)
{
    float best = 1e9f, bh = 0;
    Vector2 p = { x, z };
    for (int i = 0; i < ROAD_N; i++)
    {
        Vector2 a = roadP[i], b = roadP[(i + 1) % ROAD_N];
        float dx = p.x - a.x, dz = p.y - a.y;
        if (dx*dx + dz*dz > (best + 3.0f)*(best + 3.0f)) continue;
        Vector2 ab = Vector2Subtract(b, a);
        float t = Clamp(Vector2DotProduct(Vector2Subtract(p, a), ab)/Vector2DotProduct(ab, ab), 0.0f, 1.0f);
        Vector2 q = Vector2Add(a, Vector2Scale(ab, t));
        float d = Vector2Distance(p, q);
        if (d < best) { best = d; bh = Lerp(roadH[i], roadH[(i + 1) % ROAD_N], t); }
    }
    if (hOut) *hOut = bh;
    return best;
}

float World_RoadDistance(float x, float z) { return RoadQuery(x, z, NULL); }
int World_RoadSamples(void) { return ROAD_N; }
float World_RoadArc(int i) { return roadS[((i % ROAD_N) + ROAD_N) % ROAD_N]; }

Vector3 World_RoadPoint(int i, Vector2 *tangent)
{
    i = ((i % ROAD_N) + ROAD_N) % ROAD_N;
    if (tangent) *tangent = Vector2Normalize(Vector2Subtract(roadP[(i + 1) % ROAD_N], roadP[(i - 1 + ROAD_N) % ROAD_N]));
    return (Vector3){ roadP[i].x, World_Height(roadP[i].x, roadP[i].y), roadP[i].y };
}

Vector3 World_RoadStart(float *heading)
{
    int i = 40;
    Vector2 t = Vector2Normalize(Vector2Subtract(roadP[i + 1], roadP[i - 1]));
    if (heading) *heading = atan2f(t.x, t.y);
    Vector2 right = { -t.y, t.x };
    Vector2 p = Vector2Add(roadP[i], Vector2Scale(right, -2.2f));
    return (Vector3){ p.x, World_Height(p.x, p.y), p.y };
}

// ----------------------------------------------------------------------------
// Terrain queries (match the mesh triangulation exactly)
// ----------------------------------------------------------------------------
float World_Height(float x, float z)
{
    float gx = (x + WORLD_HALF)/CELL, gz = (z + WORLD_HALF)/CELL;
    gx = Clamp(gx, 0.0f, GRID - 1.001f); gz = Clamp(gz, 0.0f, GRID - 1.001f);
    int ix = (int)gx, iz = (int)gz;
    float fx = gx - ix, fz = gz - iz;
    float h00 = H[iz][ix], h10 = H[iz][ix + 1], h01 = H[iz + 1][ix], h11 = H[iz + 1][ix + 1];
    if (fx >= fz) return h00 + fx*(h10 - h00) + fz*(h11 - h10);
    return h00 + fz*(h01 - h00) + fx*(h11 - h01);
}

Vector3 World_Normal(float x, float z)
{
    float e = 0.75f;
    float hl = World_Height(x - e, z), hr = World_Height(x + e, z);
    float hd = World_Height(x, z - e), hu = World_Height(x, z + e);
    return Vector3Normalize((Vector3){ hl - hr, 2*e, hd - hu });
}

bool World_FreeSpot(float x, float z, float minRoad, float minH, float minNy)
{
    if (fabsf(x) > WORLD_HALF - 15 || fabsf(z) > WORLD_HALF - 15) return false;
    if (World_Height(x, z) < minH) return false;
    if (World_Normal(x, z).y < minNy) return false;
    if (World_RoadDistance(x, z) < minRoad) return false;
    return true;
}

static Vector3 GridNormal(int ix, int iz)
{
    int x0 = ix > 0 ? ix - 1 : ix, x1 = ix < GRID - 1 ? ix + 1 : ix;
    int z0 = iz > 0 ? iz - 1 : iz, z1 = iz < GRID - 1 ? iz + 1 : iz;
    float dx = (H[iz][x1] - H[iz][x0])/((x1 - x0)*CELL);
    float dz = (H[z1][ix] - H[z0][ix])/((z1 - z0)*CELL);
    return Vector3Normalize((Vector3){ -dx, 1, -dz });
}

// ----------------------------------------------------------------------------
// Terrain mesh
// ----------------------------------------------------------------------------
static float roadDistGrid[GRID][GRID];

static Color TerrainColor(float x, float z, float h, Vector3 n, float d)
{
    Color grass1 = { 72, 158, 48, 255 }, grass2 = { 132, 188, 52, 255 }, grass3 = { 40, 124, 74, 255 };
    float n1 = Fbm(x*0.03f + 50, z*0.03f), n2 = Fbm(x*0.05f - 20, z*0.05f + 70);
    Color c = LerpColor(grass1, grass2, n1*0.5f + 0.5f);
    c = LerpColor(c, grass3, Clamp(n2*1.5f, 0, 1));

    float m = Fbm(x*0.018f + 300, z*0.018f - 100);
    if (m > 0.25f)
    {
        float sel = Fbm(x*0.006f - 77, z*0.006f + 33);
        Color mc = sel < -0.15f ? (Color){ 165, 120, 215, 255 } : (sel < 0.15f ? (Color){ 238, 200, 60, 255 } : (Color){ 240, 140, 185, 255 });
        c = LerpColor(c, mc, Clamp((m - 0.25f)*3.0f, 0, 1)*0.75f);
    }
    if (h < WATER_LEVEL + 1.6f) c = LerpColor((Color){ 232, 210, 160, 255 }, c, (h - (WATER_LEVEL + 0.3f))/1.3f);
    if (h < WATER_LEVEL) c = LerpColor((Color){ 200, 185, 140, 255 }, (Color){ 70, 140, 140, 255 }, (WATER_LEVEL - h)/4.0f);
    float slope = 1.0f - n.y;
    if (slope > 0.26f)
    {
        float rn = Fbm(x*0.05f + 11, z*0.05f - 5)*0.5f + 0.5f;
        Color rock = LerpColor((Color){ 118, 108, 100, 255 }, (Color){ 176, 92, 58, 255 }, rn);
        c = LerpColor(c, rock, (slope - 0.26f)*3.5f);
    }
    if (h > 40.0f) c = LerpColor(c, (Color){ 245, 248, 255, 255 }, (h - 40.0f)/8.0f);
    if (d < ROAD_HALF_WIDTH + 3.5f) c = LerpColor((Color){ 150, 128, 96, 255 }, c, (d - (ROAD_HALF_WIDTH + 1.0f))/2.5f);

    float j = (Hash2((int)(x*3.1f), (int)(z*2.7f)) - 0.5f)*16.0f;
    c.r = (unsigned char)Clamp(c.r + j, 0, 255); c.g = (unsigned char)Clamp(c.g + j, 0, 255); c.b = (unsigned char)Clamp(c.b + j*0.5f, 0, 255);
    return c;
}

static void BuildTerrain(void)
{
    for (int iz = 0; iz < GRID; iz++)
        for (int ix = 0; ix < GRID; ix++)
        {
            float x = -WORLD_HALF + ix*CELL, z = -WORLD_HALF + iz*CELL;
            float base = BaseHeight(x, z), rh;
            float d = RoadQuery(x, z, &rh);
            float w = 1.0f - SmoothStep01(ROAD_HALF_WIDTH + 1.5f, ROAD_HALF_WIDTH + 20.0f, d);
            H[iz][ix] = Lerp(base, rh, w);
            roadDistGrid[iz][ix] = d;
        }

    static Vector3 N[GRID][GRID];
    static Color C[GRID][GRID];
    for (int iz = 0; iz < GRID; iz++)
        for (int ix = 0; ix < GRID; ix++)
        {
            float x = -WORLD_HALF + ix*CELL, z = -WORLD_HALF + iz*CELL;
            N[iz][ix] = GridNormal(ix, iz);
            C[iz][ix] = TerrainColor(x, z, H[iz][ix], N[iz][ix], roadDistGrid[iz][ix]);
        }

    MeshBuilder b; MB_Init(&b);
    for (int iz = 0; iz < GRID - 1; iz++)
        for (int ix = 0; ix < GRID - 1; ix++)
        {
            #define P(i, k) (Vector3){ -WORLD_HALF + (i)*CELL, H[k][i], -WORLD_HALF + (k)*CELL }
            Vector3 p00 = P(ix, iz), p10 = P(ix + 1, iz), p01 = P(ix, iz + 1), p11 = P(ix + 1, iz + 1);
            #undef P
            MB_Tri(&b, p00, p11, p10, N[iz][ix], N[iz + 1][ix + 1], N[iz][ix + 1], C[iz][ix], C[iz + 1][ix + 1], C[iz][ix + 1]);
            MB_Tri(&b, p00, p01, p11, N[iz][ix], N[iz + 1][ix], N[iz + 1][ix + 1], C[iz][ix], C[iz + 1][ix], C[iz + 1][ix + 1]);
        }
    terrainMesh = MB_Build(&b);
}

static void BuildRoadMesh(void)
{
    MeshBuilder b; MB_Init(&b);
    const int K = 8;
    const float hw = ROAD_HALF_WIDTH, shoulder = 1.3f;
    for (int i = 0; i < ROAD_N; i++)
    {
        int i1 = (i + 1) % ROAD_N;
        Vector2 pA = roadP[i], pB = roadP[i1];
        Vector2 tA = Vector2Normalize(Vector2Subtract(roadP[i1], roadP[(i - 1 + ROAD_N) % ROAD_N]));
        Vector2 tB = Vector2Normalize(Vector2Subtract(roadP[(i + 2) % ROAD_N], roadP[i]));
        Vector2 rA = { -tA.y, tA.x }, rB = { -tB.y, tB.x };

        #define STRIP(o0, o1, lift, col) do { \
            for (int k = 0; k < K; k++) { \
                float a0 = Lerp(o0, o1, (float)k/K), a1 = Lerp(o0, o1, (float)(k + 1)/K); \
                Vector2 q00 = Vector2Add(pA, Vector2Scale(rA, a0)), q01 = Vector2Add(pA, Vector2Scale(rA, a1)); \
                Vector2 q10 = Vector2Add(pB, Vector2Scale(rB, a0)), q11 = Vector2Add(pB, Vector2Scale(rB, a1)); \
                Vector3 v00 = { q00.x, World_Height(q00.x, q00.y) + (lift), q00.y }; \
                Vector3 v01 = { q01.x, World_Height(q01.x, q01.y) + (lift), q01.y }; \
                Vector3 v10 = { q10.x, World_Height(q10.x, q10.y) + (lift), q10.y }; \
                Vector3 v11 = { q11.x, World_Height(q11.x, q11.y) + (lift), q11.y }; \
                Vector3 n0 = World_Normal(q00.x, q00.y), n1 = World_Normal(q11.x, q11.y); \
                MB_Tri(&b, v00, v11, v01, n0, n1, n0, col, col, col); \
                MB_Tri(&b, v00, v10, v11, n0, n1, n1, col, col, col); \
            } } while (0)

        float j = (Hash2(i, 7) - 0.5f)*6.0f;
        Color asphalt = { (unsigned char)(62 + j), (unsigned char)(63 + j), (unsigned char)(70 + j), 255 };
        Color gravel = { 120, 112, 100, 255 };
        STRIP(-hw, hw, 0.10f, asphalt);
        STRIP(-hw - shoulder, -hw, 0.06f, gravel);
        STRIP(hw, hw + shoulder, 0.06f, gravel);
        Color white = { 235, 235, 235, 255 }, yellow = { 245, 190, 30, 255 };
        STRIP(-hw + 0.25f, -hw + 0.45f, 0.13f, white);
        STRIP(hw - 0.45f, hw - 0.25f, 0.13f, white);
        if (fmodf(roadS[i], 7.0f) < 3.5f) STRIP(-0.1f, 0.1f, 0.13f, yellow);
        #undef STRIP
    }
    roadMesh = MB_Build(&b);
}

static void BuildSkyAndWater(void)
{
    MeshBuilder b; MB_Init(&b);
    srand(777);
    for (int c = 0; c < 40; c++)
    {
        float a = RandF(0, 2*PI), r = RandF(50, 700);
        Vector3 cc = { cosf(a)*r, RandF(130, 190), sinf(a)*r };
        int n = 5 + rand() % 5;
        for (int k = 0; k < n; k++)
        {
            float s = RandF(10, 22);
            Vector3 p = { cc.x + RandF(-28, 28), cc.y + RandF(-3, 5), cc.z + RandF(-14, 14) };
            MB_Append(&b, prim.sphereLo, TRS(p, (Vector3){ 0, RandF(0, 6), 0 }, (Vector3){ s*1.4f, s*0.55f, s }), WHITE);
        }
    }
    cloudMesh = MB_Build(&b);

    Vector3 up = { 0, 1, 0 };
    Color wc = WHITE;
    float e = WORLD_HALF;
    MB_Tri(&b, (Vector3){ -e, WATER_LEVEL, -e }, (Vector3){ e, WATER_LEVEL, e }, (Vector3){ e, WATER_LEVEL, -e }, up, up, up, wc, wc, wc);
    MB_Tri(&b, (Vector3){ -e, WATER_LEVEL, -e }, (Vector3){ -e, WATER_LEVEL, e }, (Vector3){ e, WATER_LEVEL, e }, up, up, up, wc, wc, wc);
    waterMesh = MB_Build(&b);
}

// ----------------------------------------------------------------------------
void World_Init(void)
{
    BuildRoadPath();
    BuildTerrain();
    BuildRoadMesh();
    BuildSkyAndWater();
}

void World_Shutdown(void)
{
    UnloadMesh(terrainMesh); UnloadMesh(roadMesh); UnloadMesh(cloudMesh); UnloadMesh(waterMesh);
}

void World_DrawOpaque(void)
{
    Matrix I = MatrixIdentity();
    SetMat(0.05f, 12.0f, 0.0f, (Vector3){ 0 });
    DrawPart(terrainMesh, I, WHITE);
    if (!Render_InShadowPass())
    {
        SetMat(0.35f, 40.0f, 0.04f, (Vector3){ 0 });
        DrawPart(roadMesh, I, WHITE);
    }
    SetMatDefault();
}

void World_DrawTransparent(float night)
{
    if (Render_InShadowPass()) return;
    SetMat(0.0f, 1.0f, 0.0f, (Vector3){ 0.12f*(1 - night), 0.12f*(1 - night), 0.13f*(1 - night) });
    SetFogScale(0.12f);
    DrawPart(cloudMesh, MatrixRotateY((float)GetTime()*0.004f), WHITE);
    SetFogScale(1.0f);

    SetWater(true);
    SetMat(2.0f, 300.0f, 0.85f, (Vector3){ 0 });
    DrawPart(waterMesh, MatrixIdentity(), (Color){ 40, 120, 170, 200 });
    SetWater(false);
    SetMatDefault();
}
