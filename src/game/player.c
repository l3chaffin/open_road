// Characters: a procedurally animated humanoid drawn at a Character node. Scripts move the
// node (game_files/scripts/player.lua); the walk cycle follows from how fast it moves.
#include "game.h"

#define SKIN   (p->skin)
#define SHIRT  (p->shirt)
#define SHIRT2 (p->shirtStripe)
#define PANTS  (p->pants)
#define SHOES  (p->shoes)
#define HAIR   (p->hair)

static bool meshesReady = false;
static Mesh mThigh, mShin, mUpperArm, mForeArm, mTorso, mNeck;
static const Color SOLE = { 60, 60, 70, 255 };

static void EnsureMeshes(void)
{
    if (meshesReady) return;
    mThigh    = GenCapsule(0.085f, 0.50f, 14, 5);
    mShin     = GenCapsule(0.065f, 0.47f, 14, 5);
    mUpperArm = GenCapsule(0.058f, 0.31f, 12, 4);
    mForeArm  = GenCapsule(0.047f, 0.29f, 12, 4);
    mTorso    = GenCapsule(0.16f, 0.58f, 20, 6);
    mNeck     = GenCapsule(0.052f, 0.16f, 10, 3);
    meshesReady = true;
}

// ----------------------------------------------------------------------------
// Walk cycle: driven by each Character node's horizontal speed since the last frame
// ----------------------------------------------------------------------------
static Vector3 prevPos[MAX_OBJECTS];
static bool prevValid[MAX_OBJECTS];

void Character_ResetAnimation(void) { memset(prevValid, 0, sizeof(prevValid)); }

void Character_Animate(float dt)
{
    for (int i = 0; i < Scene_Capacity(); i++)
    {
        Object *o = Scene_Get(i);
        CharacterData *d = o ? CHARACTER_DATA(o) : NULL;
        if (!d) { prevValid[i] = false; continue; }
        Vector3 p = Scene_WorldPos(i);
        float hs = 0;
        if (prevValid[i] && dt > 0) hs = Vector2Length((Vector2){ p.x - prevPos[i].x, p.z - prevPos[i].z })/dt;
        if (hs > 40.0f) hs = 0;                 // teleported (e.g. got out of a car)
        prevPos[i] = p;
        prevValid[i] = true;
        d->animSpeed += (hs - d->animSpeed)*(1.0f - expf(-10.0f*dt));
        if (!d->airborne) d->animPhase += dt*d->animSpeed*1.75f;
    }
}
// Joint helper: child local rotation about X, then offset, then parent
static Matrix Joint(Matrix parent, Vector3 offset, float rx, float ry, float rz)
{
    Matrix local = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixRotateZ(rz), MatrixRotateX(rx)), MatrixRotateY(ry)), MatrixTranslate(offset.x, offset.y, offset.z));
    return MatrixMultiply(local, parent);
}

static void Part(Mesh m, Matrix parent, Vector3 off, Vector3 scale, Color c)
{
    DrawPart(m, MatrixMultiply(MatrixMultiply(MatrixScale(scale.x, scale.y, scale.z), MatrixTranslate(off.x, off.y, off.z)), parent), c);
}


// The Character component's draw hook: the body at the node's world transform
void Character_Draw(const Object *o, const void *data, Matrix world)
{
    (void)o;
    const CharacterData *p = (const CharacterData *)data;
    EnsureMeshes();
    float walk = fmaxf(p->walkSpeed, 0.1f), run = fmaxf(p->runSpeed, walk + 0.1f);
    float t = (float)GetTime();
    float spd = p->animSpeed;
    float A = Clamp(spd/walk, 0, 1)*0.55f + Clamp((spd - walk)/(run - walk), 0, 1)*0.35f;
    float ph = p->animPhase;
    float s = sinf(ph), c = cosf(ph);

    float hipL = s*A, hipR = -s*A;
    float kneeL = 0.08f + fmaxf(0, c)*A*1.5f, kneeR = 0.08f + fmaxf(0, -c)*A*1.5f;
    float armL = -s*A*0.9f, armR = s*A*0.9f;
    float elbow = 0.25f + A*0.9f;
    float lean = A*0.18f;
    float bob = -fabsf(s)*0.05f*A + (1 - Clamp(spd, 0, 1))*sinf(t*2.0f)*0.006f;
    float idleArm = (1 - Clamp(spd, 0, 1))*sinf(t*1.6f)*0.04f;

    if (p->airborne)
    {
        hipL = 0.55f; hipR = -0.15f; kneeL = 0.9f; kneeR = 0.5f;
        armL = 0.5f; armR = -0.3f; elbow = 0.8f; lean = 0.1f; bob = 0;
    }

    SetMat(0.15f, 20.0f, 0.0f, (Vector3){ 0 });
    Matrix root = MatrixMultiply(MatrixTranslate(0, bob, 0), world);
    const float hipY = 0.99f;

    // Legs
    for (int side = -1; side <= 1; side += 2)
    {
        float hip = side < 0 ? hipR : hipL, knee = side < 0 ? kneeR : kneeL;
        Matrix thigh = Joint(root, (Vector3){ side*0.1f, hipY, 0 }, PI - hip, 0, side*0.03f);
        DrawPart(mThigh, thigh, PANTS);
        Matrix shin = Joint(thigh, (Vector3){ 0, 0.44f, 0 }, knee, 0, 0);
        DrawPart(mShin, shin, PANTS);
        // foot stays roughly level: counter-rotate
        Matrix foot = Joint(shin, (Vector3){ 0, 0.45f, 0 }, hip - PI - knee*0.6f, 0, 0);
        Part(prim.cube, foot, (Vector3){ 0, -0.03f, 0.06f }, (Vector3){ 0.12f, 0.09f, 0.27f }, SHOES);
        Part(prim.cube, foot, (Vector3){ 0, -0.075f, 0.06f }, (Vector3){ 0.125f, 0.025f, 0.28f }, SOLE);
    }

    // Spine
    Matrix spine = Joint(root, (Vector3){ 0, hipY - 0.05f, 0 }, lean, 0, 0);
    Part(prim.sphere, spine, (Vector3){ 0, 0.03f, 0 }, (Vector3){ 0.18f, 0.13f, 0.13f }, PANTS);
    DrawPart(mTorso, MatrixMultiply(MatrixScale(1.2f, 1.0f, 0.75f), spine), SHIRT);
    // chest stripe for some color
    Part(prim.sphere, spine, (Vector3){ 0, 0.36f, 0.0f }, (Vector3){ 0.195f, 0.06f, 0.125f }, SHIRT2);
    Part(prim.sphere, spine, (Vector3){ 0, 0.05f, 0 }, (Vector3){ 0.185f, 0.035f, 0.125f }, (Color){ 40, 30, 25, 255 }); // belt

    // Shoulders and arms
    for (int side = -1; side <= 1; side += 2)
    {
        float arm = (side < 0 ? armR : armL) + idleArm*side;
        Part(prim.sphere, spine, (Vector3){ side*0.21f, 0.47f, 0 }, (Vector3){ 0.08f, 0.075f, 0.08f }, SHIRT);
        Matrix upper = Joint(spine, (Vector3){ side*0.23f, 0.47f, 0 }, PI - arm, 0, -side*0.1f);
        DrawPart(mUpperArm, upper, SHIRT);
        Matrix fore = Joint(upper, (Vector3){ 0, 0.29f, 0 }, -elbow, 0, 0);
        DrawPart(mForeArm, fore, SKIN);
        Part(prim.sphere, fore, (Vector3){ 0, 0.31f, 0.01f }, (Vector3){ 0.05f, 0.065f, 0.04f }, SKIN);
    }

    // Neck and head
    DrawPart(mNeck, MatrixMultiply(MatrixTranslate(0, 0.53f, 0), spine), SKIN);
    Matrix head = Joint(spine, (Vector3){ 0, 0.77f, 0.01f }, -lean*0.6f, 0, 0);
    Part(prim.sphere, head, (Vector3){ 0 }, (Vector3){ 0.105f, 0.125f, 0.115f }, SKIN);
    Part(prim.sphere, head, (Vector3){ 0, -0.07f, 0.03f }, (Vector3){ 0.08f, 0.06f, 0.08f }, SKIN);              // jaw
    Part(prim.sphere, head, (Vector3){ 0, 0.035f, -0.012f }, (Vector3){ 0.113f, 0.11f, 0.12f }, HAIR);           // hair
    Part(prim.sphere, head, (Vector3){ 0, -0.01f, -0.05f }, (Vector3){ 0.1f, 0.1f, 0.08f }, HAIR);               // back of hair
    for (int side = -1; side <= 1; side += 2)
    {
        Part(prim.sphere, head, (Vector3){ side*0.038f, 0.005f, 0.1f }, (Vector3){ 0.021f, 0.017f, 0.012f }, WHITE);
        Part(prim.sphere, head, (Vector3){ side*0.038f, 0.005f, 0.109f }, (Vector3){ 0.01f, 0.012f, 0.006f }, (Color){ 50, 90, 60, 255 });
        Part(prim.sphere, head, (Vector3){ side*0.105f, -0.005f, 0 }, (Vector3){ 0.018f, 0.033f, 0.024f }, SKIN); // ears
        Part(prim.cube, head, (Vector3){ side*0.038f, 0.035f, 0.108f }, (Vector3){ 0.04f, 0.008f, 0.01f }, HAIR);    // brows
    }
    Part(prim.sphere, head, (Vector3){ 0, -0.025f, 0.118f }, (Vector3){ 0.016f, 0.024f, 0.02f }, SKIN);        // nose
    Part(prim.cube, head, (Vector3){ 0, -0.068f, 0.098f }, (Vector3){ 0.035f, 0.007f, 0.01f }, (Color){ 160, 80, 75, 255 }); // mouth
    SetMatDefault();
}
