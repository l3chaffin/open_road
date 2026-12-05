// Cars: a lofted sedan body and detailed wheels drawn at a Car node. The car's script
// (game_files/scripts/car.lua) moves the node and sets the Car component's runtime
// properties (steering, wheel spin, body sway), which this file draws.
#include "game.h"

#define WHEELBASE   2.70f
#define HALF_WB     1.35f
#define TRACK_HALF  0.79f
#define WHEEL_R     0.34f
#define Z_REAR     -2.32f
#define Z_FRONT     2.32f

static bool meshesReady = false;
static float zHead, zTail, zTailBar, zGrille, zIntake;   // surface positions for lamps/grille
static Mesh mPaint, mTrim, mGlass, mHead, mTail, mChrome;
static Mesh mTire, mRimLip;


// ----------------------------------------------------------------------------
// Body shape functions (car local: +Z forward, +X left, Y up from ground)
// ----------------------------------------------------------------------------
static float BeltTop(float z)
{
    if (z > 0.85f) return Lerp(0.99f, 0.86f, (z - 0.85f)/(Z_FRONT - 0.85f));    // hood slopes down
    if (z > -1.35f) return Lerp(1.03f, 0.99f, (z + 1.35f)/2.2f);                // beltline rises to rear
    return Lerp(1.03f, 1.05f, (-1.35f - z)/(-1.35f - Z_REAR));                   // trunk deck
}

static float BodyBottom(float z)
{
    float b = 0.30f;
    if (z > 1.9f) b = Lerp(0.30f, 0.42f, (z - 1.9f)/(Z_FRONT - 1.9f));
    if (z < -1.9f) b = Lerp(0.30f, 0.46f, (-1.9f - z)/(-1.9f - Z_REAR));
    const float ar = 0.45f;
    for (int w = -1; w <= 1; w += 2)
    {
        float dz = z - w*HALF_WB;
        if (fabsf(dz) < ar) b = fmaxf(b, WHEEL_R + sqrtf(ar*ar - dz*dz));
    }
    return b;
}

// Section of the lower body at z: center height, half height, half width
static void Section(float z, float *mid, float *hh, float *hw)
{
    float top = BeltTop(z), bot = BodyBottom(z);
    // plan-view rounding of the nose and tail
    float uf = Clamp((z - 1.62f)/(Z_FRONT - 1.62f), 0, 1);
    float ur = Clamp((-1.80f - z)/(-1.80f - Z_REAR), 0, 1);
    float u = fmaxf(uf, ur);
    *hw = 0.92f*powf(fmaxf(1.0f - powf(u, 5.0f), 0.0f), 0.2f);
    // side-view rounding at the very ends
    float vf = Clamp((z - 2.10f)/(Z_FRONT - 2.10f), 0, 1);
    float vr = Clamp((-2.06f - z)/(-2.06f - Z_REAR), 0, 1);
    float v = fmaxf(vf, vr);
    float k = sqrtf(fmaxf(1.0f - v*v, 0.0f));
    float m = (top + bot)*0.5f;
    *mid = m;
    *hh = (top - bot)*0.5f*fmaxf(k, 0.0f);
}

#define BODY_N 4.6f
static Vector3 LowerPoint(float z, float t)
{
    float mid, hh, hw;
    Section(z, &mid, &hh, &hw);
    float c = cosf(t), s = sinf(t);
    float xs = copysignf(powf(fabsf(c), 2.0f/BODY_N), c);
    float ys = copysignf(powf(fabsf(s), 2.0f/BODY_N), s);
    // slight tumblehome: narrower near the top
    float w = hw*(1.0f - 0.05f*fmaxf(ys, 0.0f));
    return (Vector3){ w*xs, mid + hh*ys, z };
}

// Half-width of the lower body surface at (z, y)
static float SurfaceX(float z, float y)
{
    float mid, hh, hw;
    Section(z, &mid, &hh, &hw);
    if (hh <= 0.0001f) return 0;
    float ys = Clamp((y - mid)/hh, -1, 1);
    float xs = powf(fmaxf(1.0f - powf(fabsf(ys), BODY_N), 0.0f), 1.0f/BODY_N);
    return hw*xs*(1.0f - 0.05f*fmaxf(ys, 0.0f));
}

// z of the front/rear surface where the body reaches half-width x at height y
static float FrontZ(float x, float y)
{
    for (float z = Z_FRONT; z > 1.0f; z -= 0.004f) if (SurfaceX(z, y) >= x) return z;
    return 1.0f;
}
static float RearZ(float x, float y)
{
    for (float z = Z_REAR; z < -1.0f; z += 0.004f) if (SurfaceX(z, y) >= x) return z;
    return -1.0f;
}

static float RoofHeight(float z)
{
    float s;
    if (z >= -0.05f) s = 1.0f - SmoothStep01(-0.05f, 0.88f, z);
    else if (z <= -0.80f) s = SmoothStep01(-1.42f, -0.80f, z);
    else s = 1.0f;
    float crown = 0.012f*sinf(Clamp((z + 1.42f)/2.3f, 0, 1)*PI);
    return 0.42f*s + crown*s;
}

#define CABIN_N 3.0f
static Vector3 CabinPoint(float z, float t, float *ysOut)
{
    float mid, hh, hw;
    Section(z, &mid, &hh, &hw);
    float belt = BeltTop(z);
    float h = RoofHeight(z);
    float y0 = belt - 0.12f, top = belt + h - 0.012f;
    float c = cosf(t), s = sinf(t);
    float xs = copysignf(powf(fabsf(c), 2.0f/CABIN_N), c);
    float ys = powf(fabsf(s), 2.0f/CABIN_N);
    float wb = hw*0.86f, wt = 0.64f*(0.92f + 0.08f*Clamp((z + 1.4f)/1.0f, 0, 1));
    float w = Lerp(wb, wt, ys);
    if (ysOut) *ysOut = ys;
    return (Vector3){ w*xs, Lerp(y0, top, ys), z };
}

// ----------------------------------------------------------------------------
// Lofting
// ----------------------------------------------------------------------------
enum { M_PAINT, M_TRIM, M_GLASS, M_HEAD, M_TAIL, M_CHROME, M_COUNT };

static void EmitQuad(MeshBuilder *b, Vector3 p[4], Vector3 n[4])
{
    MB_Tri(b, p[0], p[1], p[2], n[0], n[1], n[2], WHITE, WHITE, WHITE);
    MB_Tri(b, p[0], p[2], p[3], n[0], n[2], n[3], WHITE, WHITE, WHITE);
}

static int ClassifyLower(Vector3 c, Vector3 n, float z0, float z1)
{
    if (n.y < -0.55f) return M_TRIM;                                        // underbody / wheel arches
    // door seams
    static const float seams[] = { 0.86f, -0.30f, -0.93f };
    if (fabsf(n.x) > 0.5f && c.y > 0.40f && c.y < BeltTop(c.z) - 0.05f)
        for (int i = 0; i < 3; i++) if (seams[i] >= z0 && seams[i] < z1) return M_TRIM;
    return M_PAINT;
}

static int ClassifyCabin(Vector3 c, float t, float belt)
{
    bool side = (t < 0.62f) || (t > PI - 0.62f);
    bool top = (t > 0.78f) && (t < PI - 0.78f);
    if (c.y < belt + 0.035f) return M_PAINT;
    if (side)
    {
        if (fabsf(c.z + 0.30f) < 0.05f) return M_TRIM;                       // B-pillar
        if (c.z > -1.10f && c.z < 0.72f) return M_GLASS;                     // side windows
        return M_PAINT;                                                      // C-pillar
    }
    if (top)
    {
        if (c.z > -0.03f && c.z < 0.86f) return M_GLASS;                     // windshield
        if (c.z < -0.82f && c.z > -1.38f) return M_GLASS;                    // rear window
    }
    return M_PAINT;                                                          // roof and pillars
}

static void BuildBody(void)
{
    MeshBuilder mb[M_COUNT];
    for (int i = 0; i < M_COUNT; i++) MB_Init(&mb[i]);

    // ---- lower body ----
    const int NS = 190, K = 56;
    Vector3 *P = (Vector3 *)malloc(sizeof(Vector3)*NS*(K + 1));
    Vector3 *N = (Vector3 *)malloc(sizeof(Vector3)*NS*(K + 1));
    for (int i = 0; i < NS; i++)
    {
        float z = Lerp(Z_REAR, Z_FRONT, (float)i/(NS - 1));
        for (int k = 0; k <= K; k++) P[i*(K + 1) + k] = LowerPoint(z, 2*PI*k/K);
    }
    for (int i = 0; i < NS; i++)
        for (int k = 0; k <= K; k++)
        {
            int ip = i < NS - 1 ? i + 1 : i, im = i > 0 ? i - 1 : i;
            int kp = (k + 1) % K, km = (k - 1 + K) % K;
            Vector3 du = Vector3Subtract(P[ip*(K + 1) + k], P[im*(K + 1) + k]);
            Vector3 dv = Vector3Subtract(P[i*(K + 1) + kp], P[i*(K + 1) + km]);
            Vector3 n = Vector3Normalize(Vector3CrossProduct(du, dv));
            float mid, hh, hw; Section(P[i*(K + 1)].z, &mid, &hh, &hw);
            Vector3 radial = Vector3Subtract(P[i*(K + 1) + k], (Vector3){ 0, mid, P[i*(K + 1) + k].z });
            if (i == 0) radial.z -= 0.2f;
            if (i == NS - 1) radial.z += 0.2f;
            if (Vector3DotProduct(n, radial) < 0) n = Vector3Negate(n);
            if (Vector3Length(n) < 0.5f) n = Vector3Normalize(radial);
            N[i*(K + 1) + k] = n;
        }
    for (int i = 0; i < NS - 1; i++)
        for (int k = 0; k < K; k++)
        {
            int a = i*(K + 1) + k, b = (i + 1)*(K + 1) + k;
            Vector3 q[4] = { P[a], P[b], P[b + 1], P[a + 1] };
            Vector3 qn[4] = { N[a], N[b], N[b + 1], N[a + 1] };
            Vector3 c = Vector3Scale(Vector3Add(Vector3Add(q[0], q[1]), Vector3Add(q[2], q[3])), 0.25f);
            Vector3 cn = Vector3Normalize(Vector3Add(Vector3Add(qn[0], qn[1]), Vector3Add(qn[2], qn[3])));
            EmitQuad(&mb[ClassifyLower(c, cn, q[0].z, q[1].z)], q, qn);
        }
    free(P); free(N);

    // ---- cabin / greenhouse ----
    const int NC = 150, KC = 40;
    const float zc0 = -1.42f, zc1 = 0.88f;
    P = (Vector3 *)malloc(sizeof(Vector3)*NC*(KC + 1));
    N = (Vector3 *)malloc(sizeof(Vector3)*NC*(KC + 1));
    for (int i = 0; i < NC; i++)
    {
        float z = Lerp(zc0, zc1, (float)i/(NC - 1));
        for (int k = 0; k <= KC; k++) P[i*(KC + 1) + k] = CabinPoint(z, PI*k/KC, NULL);
    }
    for (int i = 0; i < NC; i++)
        for (int k = 0; k <= KC; k++)
        {
            int ip = i < NC - 1 ? i + 1 : i, im = i > 0 ? i - 1 : i;
            int kp = k < KC ? k + 1 : k, km = k > 0 ? k - 1 : k;
            Vector3 du = Vector3Subtract(P[ip*(KC + 1) + k], P[im*(KC + 1) + k]);
            Vector3 dv = Vector3Subtract(P[i*(KC + 1) + kp], P[i*(KC + 1) + km]);
            Vector3 n = Vector3Normalize(Vector3CrossProduct(du, dv));
            float z = P[i*(KC + 1)].z;
            Vector3 radial = Vector3Subtract(P[i*(KC + 1) + k], (Vector3){ 0, BeltTop(z) - 0.2f, z });
            if (Vector3DotProduct(n, radial) < 0) n = Vector3Negate(n);
            if (Vector3Length(n) < 0.5f) n = (Vector3){ 0, 1, 0 };
            N[i*(KC + 1) + k] = n;
        }
    for (int i = 0; i < NC - 1; i++)
        for (int k = 0; k < KC; k++)
        {
            int a = i*(KC + 1) + k, b = (i + 1)*(KC + 1) + k;
            Vector3 q[4] = { P[a], P[b], P[b + 1], P[a + 1] };
            Vector3 qn[4] = { N[a], N[b], N[b + 1], N[a + 1] };
            Vector3 c = Vector3Scale(Vector3Add(Vector3Add(q[0], q[1]), Vector3Add(q[2], q[3])), 0.25f);
            float t = PI*(k + 0.5f)/KC;
            EmitQuad(&mb[ClassifyCabin(c, t, BeltTop(c.z))], q, qn);
        }
    free(P); free(N);

    mPaint = MB_Build(&mb[M_PAINT]);
    mTrim = MB_Build(&mb[M_TRIM]);
    mGlass = MB_Build(&mb[M_GLASS]);
    mHead = MB_Build(&mb[M_HEAD]);
    mTail = MB_Build(&mb[M_TAIL]);
    mChrome = MB_Build(&mb[M_CHROME]);
}


static void EnsureMeshes(void)
{
    if (meshesReady) return;
    BuildBody();
    mTire = GenTorusMesh(0.245f, 0.095f, 40, 16);
    mRimLip = GenTorusMesh(0.205f, 0.016f, 40, 8);
    zHead = FrontZ(0.585f, 0.755f);
    zGrille = FrontZ(0.30f, 0.62f);
    zIntake = FrontZ(0.45f, 0.43f);
    zTail = RearZ(0.62f, 0.875f);
    zTailBar = RearZ(0.37f, 0.875f);
    meshesReady = true;
}

// Rotation (degrees, engine YXZ order) and height above the center that make a car parked at
// (x, z) rest on its four wheels
Vector3 Car_RestRotation(float x, float z, float yaw, float *lift)
{
    Vector2 f = { sinf(yaw), cosf(yaw) }, l = { cosf(yaw), -sinf(yaw) };
    float hFL = World_Height(x + f.x*HALF_WB + l.x*TRACK_HALF, z + f.y*HALF_WB + l.y*TRACK_HALF);
    float hFR = World_Height(x + f.x*HALF_WB - l.x*TRACK_HALF, z + f.y*HALF_WB - l.y*TRACK_HALF);
    float hRL = World_Height(x - f.x*HALF_WB + l.x*TRACK_HALF, z - f.y*HALF_WB + l.y*TRACK_HALF);
    float hRR = World_Height(x - f.x*HALF_WB - l.x*TRACK_HALF, z - f.y*HALF_WB - l.y*TRACK_HALF);
    if (lift) *lift = (hFL + hFR + hRL + hRR)*0.25f - World_Height(x, z);
    float pitch = atan2f((hFL + hFR)*0.5f - (hRL + hRR)*0.5f, WHEELBASE);
    float roll = atan2f((hFL + hRL)*0.5f - (hFR + hRR)*0.5f, 2*TRACK_HALF);
    return (Vector3){ -pitch*RAD2DEG, yaw*RAD2DEG, roll*RAD2DEG };
}

static Matrix BodyMatrix(const CarData *c, Matrix world)
{
    Matrix sway = MatrixMultiply(MatrixMultiply(MatrixTranslate(0, -0.55f, 0), MatrixMultiply(MatrixRotateZ(c->bodyRoll), MatrixRotateX(-c->bodyPitch))),
                                 MatrixTranslate(0, 0.55f + c->suspY, 0));
    return MatrixMultiply(sway, world);
}
static void P(Mesh m, Matrix local, Matrix frame, Color col)
{
    DrawPart(m, MatrixMultiply(local, frame), col);
}

static Matrix SRT(Vector3 s, Matrix r, Vector3 t)
{
    return MatrixMultiply(MatrixMultiply(MatrixScale(s.x, s.y, s.z), r), MatrixTranslate(t.x, t.y, t.z));
}

static void DrawWheel(const CarData *c, Matrix world, int side, int front)
{
    float steer = front ? c->steer : 0;
    Vector3 wp = { side*TRACK_HALF, WHEEL_R, front ? HALF_WB : -HALF_WB };
    Matrix hub = MatrixMultiply(MatrixMultiply(MatrixRotateY(steer), MatrixTranslate(wp.x, wp.y, wp.z)), world);
    Matrix spin = MatrixMultiply(MatrixRotateX(c->wheelSpin), hub);
    Matrix axleX = MatrixRotateZ(PI/2);   // maps local +Y onto -X (cylinder/torus axis -> axle)

    // Tire
    SetMat(0.15f, 18.0f, 0.0f, (Vector3){ 0 });
    P(mTire, MatrixMultiply(MatrixScale(1.0f, 1.18f, 1.0f), axleX), spin, (Color){ 30, 30, 33, 255 });
    // Inner barrel (dark)
    P(prim.cylHi, MatrixMultiply(MatrixMultiply(MatrixTranslate(0, -0.5f, 0), MatrixScale(0.215f, 0.16f, 0.215f)), MatrixMultiply(axleX, MatrixTranslate(side*0.0f, 0, 0))), spin, (Color){ 45, 45, 50, 255 });
    // Brake disc and caliper (caliper does not spin)
    SetMat(0.8f, 60.0f, 0.2f, (Vector3){ 0 });
    P(prim.cylHi, MatrixMultiply(MatrixMultiply(MatrixTranslate(0, -0.5f, 0), MatrixScale(0.17f, 0.03f, 0.17f)), MatrixMultiply(axleX, MatrixTranslate(side*0.05f, 0, 0))), spin, (Color){ 130, 130, 135, 255 });
    SetMat(0.6f, 40.0f, 0.1f, (Vector3){ 0 });
    P(prim.cube, SRT((Vector3){ 0.05f, 0.1f, 0.15f }, MatrixIdentity(), (Vector3){ side*0.07f, 0.11f, -0.06f }), hub, (Color){ 210, 30, 30, 255 });
    // Spokes, hub and rim lip (chrome)
    SetMat(1.4f, 140.0f, 0.75f, (Vector3){ 0 });
    for (int k = 0; k < 5; k++)
    {
        Matrix sp = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixScale(0.03f, 0.2f, 0.055f), MatrixTranslate(0, 0.105f, 0)), MatrixRotateX(k*2*PI/5)), MatrixTranslate(side*0.098f, 0, 0));
        P(prim.cube, sp, spin, (Color){ 205, 205, 212, 255 });
    }
    P(prim.cylHi, MatrixMultiply(MatrixMultiply(MatrixTranslate(0, -0.5f, 0), MatrixScale(0.065f, 0.04f, 0.065f)), MatrixMultiply(axleX, MatrixTranslate(side*0.1f, 0, 0))), spin, (Color){ 215, 215, 220, 255 });
    P(mRimLip, MatrixMultiply(axleX, MatrixTranslate(side*0.098f, 0, 0)), spin, (Color){ 215, 215, 222, 255 });
}

// The Car component's draw hook: body (with suspension sway) and wheels at the node's world transform
void Car_Draw(const Object *o, const void *data, Matrix world)
{
    (void)o;
    const CarData *c = (const CarData *)data;
    EnsureMeshes();
    Matrix body = BodyMatrix(c, world);
    Color paint = c->paint;
    bool lightsOn = c->headlights;

    // Body paint (clear coat)
    SetMat(1.3f, 110.0f, 0.42f, (Vector3){ 0 });
    DrawPart(mPaint, body, paint);
    // Mirrors (paint)
    for (int s = -1; s <= 1; s += 2)
    {
        float y = 1.07f, z = 0.62f;
        float x = SurfaceX(z, BeltTop(z) - 0.02f);
        P(prim.sphere, SRT((Vector3){ 0.07f, 0.065f, 0.11f }, MatrixRotateY(s*0.25f), (Vector3){ s*(x + 0.17f), y + 0.02f, z - 0.02f }), body, paint);
        P(prim.cube, SRT((Vector3){ 0.16f, 0.04f, 0.06f }, MatrixIdentity(), (Vector3){ s*(x + 0.07f), y - 0.02f, z }), body, paint);
    }

    // Glass
    SetMat(2.2f, 320.0f, 0.9f, (Vector3){ 0 });
    DrawPart(mGlass, body, (Color){ 22, 28, 38, 255 });

    // Black trim
    SetMat(0.3f, 30.0f, 0.05f, (Vector3){ 0 });
    DrawPart(mTrim, body, (Color){ 26, 26, 30, 255 });
    for (int s = -1; s <= 1; s += 2)
    {
        float z = 0.62f;
        float x = SurfaceX(z, BeltTop(z) - 0.02f);
        P(prim.cube, SRT((Vector3){ 0.01f, 0.08f, 0.14f }, MatrixRotateY(s*0.25f), (Vector3){ s*(x + 0.2f), 1.09f, z + 0.07f }), body, (Color){ 40, 50, 60, 255 });
    }

    // Chrome
    SetMat(1.6f, 160.0f, 0.85f, (Vector3){ 0 });
    DrawPart(mChrome, body, (Color){ 210, 210, 218, 255 });
    for (int s = -1; s <= 1; s += 2)
    {
        float y = 0.88f;
        float zs[2] = { 0.35f, -0.62f };
        for (int k = 0; k < 2; k++)
        {
            float x = SurfaceX(zs[k], y);
            P(prim.cube, SRT((Vector3){ 0.03f, 0.03f, 0.16f }, MatrixIdentity(), (Vector3){ s*(x + 0.005f), y, zs[k] }), body, (Color){ 210, 210, 218, 255 });
        }
    }
    // Exhaust tips
    for (int s = -1; s <= 1; s += 2)
        P(prim.cylHi, SRT((Vector3){ 0.045f, 0.3f, 0.045f }, MatrixRotateX(PI/2), (Vector3){ s*0.5f, 0.38f, RearZ(0.5f, 0.46f) - 0.06f }), body, (Color){ 190, 190, 195, 255 });

    // Rear license plate
    SetMat(0.3f, 30.0f, 0.1f, (Vector3){ 0 });
    {
        float zp = Z_REAR;
        for (float z = Z_REAR; z < -1.5f; z += 0.005f) { if (SurfaceX(z, 0.66f) > 0.25f) { zp = z; break; } }
        P(prim.cube, SRT((Vector3){ 0.52f, 0.13f, 0.02f }, MatrixRotateX(-0.12f), (Vector3){ 0, 0.66f, zp - 0.02f }), body, (Color){ 240, 240, 235, 255 });
        P(prim.cube, SRT((Vector3){ 0.40f, 0.05f, 0.022f }, MatrixRotateX(-0.12f), (Vector3){ 0, 0.66f, zp - 0.021f }), body, (Color){ 30, 40, 90, 255 });
    }

    // Grille, intake (dark) with chrome slats
    SetMat(0.4f, 40.0f, 0.1f, (Vector3){ 0 });
    P(prim.sphere, SRT((Vector3){ 0.36f, 0.085f, 0.09f }, MatrixIdentity(), (Vector3){ 0, 0.62f, zGrille - 0.035f }), body, (Color){ 18, 18, 20, 255 });
    P(prim.sphere, SRT((Vector3){ 0.55f, 0.055f, 0.09f }, MatrixIdentity(), (Vector3){ 0, 0.43f, zIntake - 0.04f }), body, (Color){ 18, 18, 20, 255 });
    SetMat(1.6f, 160.0f, 0.85f, (Vector3){ 0 });
    for (int k = 0; k < 3; k++)
        P(prim.cube, SRT((Vector3){ 0.62f - k*0.06f, 0.012f, 0.02f }, MatrixIdentity(), (Vector3){ 0, 0.585f + k*0.035f, zGrille + 0.035f }), body, (Color){ 210, 210, 218, 255 });

    // Headlights (lens + chrome reflector) and taillights
    float hl = lightsOn ? 1.0f : 0.0f;
    for (int s = -1; s <= 1; s += 2)
    {
        SetMat(1.6f, 160.0f, 0.85f, (Vector3){ 0 });
        P(prim.sphere, SRT((Vector3){ 0.215f, 0.068f, 0.11f }, MatrixRotateY(s*0.55f), (Vector3){ s*0.585f, 0.755f, zHead - 0.05f }), body, (Color){ 190, 190, 200, 255 });
        SetMat(2.0f, 250.0f, 0.6f, (Vector3){ 3.0f*hl + 0.04f, 2.9f*hl + 0.04f, 2.6f*hl + 0.05f });
        P(prim.sphere, SRT((Vector3){ 0.07f, 0.045f, 0.06f }, MatrixRotateY(s*0.55f), (Vector3){ s*0.64f, 0.755f, zHead - 0.005f }), body, (Color){ 235, 240, 245, 255 });
        P(prim.sphere, SRT((Vector3){ 0.07f, 0.045f, 0.06f }, MatrixRotateY(s*0.55f), (Vector3){ s*0.50f, 0.755f, zHead + 0.045f }), body, (Color){ 235, 240, 245, 255 });
    }
    float tl = c->braking ? 2.8f : (lightsOn ? 0.9f : 0.04f);
    SetMat(1.5f, 200.0f, 0.5f, (Vector3){ tl, tl*0.05f, tl*0.05f });
    for (int s = -1; s <= 1; s += 2)
        P(prim.sphere, SRT((Vector3){ 0.22f, 0.06f, 0.1f }, MatrixRotateY(-s*0.55f), (Vector3){ s*0.62f, 0.875f, zTail + 0.045f }), body, (Color){ 170, 15, 20, 255 });
    P(prim.cube, SRT((Vector3){ 0.75f, 0.025f, 0.03f }, MatrixIdentity(), (Vector3){ 0, 0.875f, zTailBar + 0.005f }), body, (Color){ 170, 15, 20, 255 });

    // Wheels
    for (int s = -1; s <= 1; s += 2)
        for (int fr = 0; fr <= 1; fr++) DrawWheel(c, world, s, fr);

    SetMatDefault();
}

static void AddCarLights(const CarData *c, Matrix world, Env *env)
{
    if (!c->headlights) return;
    EnsureMeshes();                         // zHead
    Matrix body = BodyMatrix(c, world);
    Vector3 fwd = Vector3Normalize(Vector3Subtract(Vector3Transform((Vector3){ 0, 0, 1 }, body), Vector3Transform((Vector3){ 0, 0, 0 }, body)));
    Vector3 dir = Vector3Normalize(Vector3Add(fwd, (Vector3){ 0, -0.12f, 0 }));
    for (int s = -1; s <= 1 && env->lightCount < MAX_LIGHTS; s += 2)
    {
        PointLight L = { 0 };
        L.pos = Vector3Transform((Vector3){ s*0.585f, 0.755f, zHead + 0.1f }, body);
        L.dir = dir;
        L.cosCone = cosf(24*DEG2RAD);
        L.range = 55.0f;
        L.color = (Vector3){ 3.2f, 3.0f, 2.6f };
        env->lights[env->lightCount++] = L;
    }
    if (env->lightCount < MAX_LIGHTS)
    {
        PointLight L = { 0 };
        L.pos = Vector3Transform((Vector3){ 0, 0.85f, Z_REAR - 0.5f }, body);
        L.cosCone = -2.0f;
        L.range = 7.0f;
        float k = c->braking ? 1.6f : 0.5f;
        L.color = (Vector3){ 1.0f*k, 0.02f*k, 0.02f*k };
        env->lights[env->lightCount++] = L;
    }
}

void Car_AddLights(Env *env)
{
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        const Object *o = Scene_Get(i);
        const CarData *c = o ? CAR_DATA(o) : NULL;
        if (c && Scene_EffectiveVisible(i)) AddCarLights(c, Scene_World(i), env);
    }
}
