// Particles: the ParticleEmitter component and class, the emitters' simulation (play sessions and
// the editor's previews), billboard drawing with raylib, and the "particles" Lua table.
#include "internal.h"
#include "rlgl.h"
#include "lua.h"
#include "lauxlib.h"

const char *const Particles_TextureExtensions[2] = { ".png", ".jpg" };
static const char *const blendNames[PARTICLE_BLEND_COUNT] = { "Additive (glow)", "Alpha (smoke)" };
static const char *const shapeNames[PARTICLE_SHAPE_COUNT] = { "Point", "Sphere", "Box" };

// ----------------------------------------------------------------------------
// Textures: one soft round dot made at first use, and files loaded once
// ----------------------------------------------------------------------------
#define MAX_PARTICLE_TEX 32
typedef struct TexRes { char path[OBJ_NAME]; bool ok; Texture2D tex; } TexRes;
static TexRes texs[MAX_PARTICLE_TEX];
static int texCount = 0;
static Texture2D dotTex;

static Texture2D DotTexture(void)
{
    if (!dotTex.id)
    {
        Image img = GenImageGradientRadial(64, 64, 0.0f, WHITE, (Color){ 255, 255, 255, 0 });
        dotTex = LoadTextureFromImage(img);
        UnloadImage(img);
        SetTextureFilter(dotTex, TEXTURE_FILTER_BILINEAR);
    }
    return dotTex;
}

static Texture2D ParticleTexture(const char *path)
{
    if (!path || !path[0]) return DotTexture();
    for (int i = 0; i < texCount; i++) if (strcmp(texs[i].path, path) == 0) return texs[i].ok ? texs[i].tex : DotTexture();
    if (texCount >= MAX_PARTICLE_TEX) return DotTexture();
    TexRes *r = &texs[texCount++];
    *r = (TexRes){ 0 };
    snprintf(r->path, OBJ_NAME, "%s", path);
    const char *full = Data_Path(path);
    if (Data_FileExists(full))
    {
        r->tex = LoadTexture(full);
        r->ok = IsTextureValid(r->tex);
        if (r->ok) { GenTextureMipmaps(&r->tex); SetTextureFilter(r->tex, TEXTURE_FILTER_TRILINEAR); }
    }
    if (!r->ok) TraceLog(LOG_WARNING, "PARTICLES: could not load %s", full);
    return r->ok ? r->tex : DotTexture();
}

void Particles_FreeTextures(void)
{
    for (int i = 0; i < texCount; i++) if (texs[i].ok) UnloadTexture(texs[i].tex);
    texCount = 0;
    if (dotTex.id) UnloadTexture(dotTex);
    dotTex = (Texture2D){ 0 };
}

// ----------------------------------------------------------------------------
// Emitters: the running state of each ParticleEmitter node (not saved, not part of the component data)
// ----------------------------------------------------------------------------
typedef struct Particle {
    Vector3 pos, vel;           // world space, or the node's space if the emitter is in local space
    float age, life;
    float rot, spin;            // degrees, degrees per second
} Particle;

#define MAX_EMITTERS 512
typedef struct Emitter {
    bool used;
    int node, gen;              // the node and the Scene_Generation it was made in
    bool playing;               // emitting (particles already out live on after it stops)
    float time;                 // seconds into the current cycle
    float acc;                  // particles owed by the rate, fractions carried to the next frame
    float idle;                 // previews: seconds since a one-shot emitter ran out
    Rng rng;
    int count, cap;
    Particle *p;
} Emitter;

static Emitter emitters[MAX_EMITTERS];
static short slotOf[MAX_OBJECTS];      // emitter index + 1 of each node id, 0: none
static bool session = false;

static void FreeEmitter(Emitter *e)
{
    if (!e->used) return;
    if (e->node >= 0 && e->node < MAX_OBJECTS) slotOf[e->node] = 0;
    free(e->p);
    *e = (Emitter){ 0 };
}

static void FreeAll(void)
{
    for (int i = 0; i < MAX_EMITTERS; i++) FreeEmitter(&emitters[i]);
    memset(slotOf, 0, sizeof(slotOf));
}

static const ParticleData *DataOf(int id)
{
    const Object *o = Scene_Get(id);
    return o ? PARTICLE_DATA(o) : NULL;
}

// The emitter of node id, if it has one that is still valid (same scene, still a ParticleEmitter)
static Emitter *FindEmitter(int id)
{
    if (id < 0 || id >= MAX_OBJECTS || !slotOf[id]) return NULL;
    Emitter *e = &emitters[slotOf[id] - 1];
    if (e->gen != Scene_Generation() || !DataOf(id)) { FreeEmitter(e); return NULL; }
    return e;
}

static Emitter *GetEmitter(int id)
{
    Emitter *e = FindEmitter(id);
    if (e || !DataOf(id) || id >= MAX_OBJECTS) return e;
    for (int i = 0; i < MAX_EMITTERS; i++)
        if (!emitters[i].used)
        {
            e = &emitters[i];
            *e = (Emitter){ .used = true, .node = id, .gen = Scene_Generation(), .rng = { (unsigned int)id*2654435761u + 977u } };
            slotOf[id] = (short)(i + 1);
            return e;
        }
    TraceLog(LOG_WARNING, "PARTICLES: more than %d emitters", MAX_EMITTERS);
    return NULL;
}

static int Capacity(const ParticleData *d) { return d->maxParticles < 1 ? 1 : (d->maxParticles > PARTICLES_MAX ? PARTICLES_MAX : d->maxParticles); }

// Makes room for the emitter's Max Particles (keeps the particles that still fit)
static bool Reserve(Emitter *e, const ParticleData *d)
{
    int cap = Capacity(d);
    if (cap == e->cap) return true;
    Particle *p = (Particle *)realloc(e->p, sizeof(Particle)*cap);
    if (!p) return false;
    e->p = p;
    e->cap = cap;
    if (e->count > cap) e->count = cap;
    return true;
}

// Direction of a matrix's axes applied to v, without translation
static Vector3 TransformDir(Matrix m, Vector3 v)
{
    return (Vector3){ m.m0*v.x + m.m4*v.y + m.m8*v.z, m.m1*v.x + m.m5*v.y + m.m9*v.z, m.m2*v.x + m.m6*v.y + m.m10*v.z };
}

static void Emit(Emitter *e, const ParticleData *d, Matrix world, int n)
{
    if (!Reserve(e, d)) return;
    Rng *r = &e->rng;
    for (int k = 0; k < n && e->count < e->cap; k++)
    {
        Vector3 at = { 0 };
        if (d->shape == PARTICLE_SHAPE_SPHERE)
        {
            Vector3 v;
            do v = (Vector3){ RngF(r, -1, 1), RngF(r, -1, 1), RngF(r, -1, 1) }; while (Vector3LengthSqr(v) > 1.0f);
            at = Vector3Multiply(v, d->extent);
        }
        else if (d->shape == PARTICLE_SHAPE_BOX)
            at = (Vector3){ RngF(r, -d->extent.x, d->extent.x), RngF(r, -d->extent.y, d->extent.y), RngF(r, -d->extent.z, d->extent.z) };
        // A direction within Spread degrees of the node's +Y axis
        float cosMax = cosf(Clamp(d->spread, 0.0f, 180.0f)*DEG2RAD);
        float c = RngF(r, cosMax, 1.0f), s = sqrtf(fmaxf(0.0f, 1.0f - c*c)), phi = RngF(r, 0, 2*PI);
        Vector3 dir = { s*cosf(phi), c, s*sinf(phi) };
        float speed = fmaxf(0.0f, d->speed + RngF(r, -d->speedVar, d->speedVar));
        Particle *p = &e->p[e->count++];
        if (d->localSpace) { p->pos = at; p->vel = Vector3Scale(dir, speed); }
        else
        {
            p->pos = Vector3Transform(at, world);
            p->vel = Vector3Scale(Vector3Normalize(TransformDir(world, dir)), speed);
        }
        p->age = 0;
        p->life = fmaxf(0.01f, d->lifetime + RngF(r, -d->lifetimeVar, d->lifetimeVar));
        p->rot = d->randomRotation ? RngF(r, 0, 360) : 0;
        p->spin = d->spin + RngF(r, -d->spinVar, d->spinVar);
    }
}

static void StartCycle(Emitter *e, const ParticleData *d, Matrix world)
{
    e->playing = true;
    e->time = 0;
    e->acc = 0;
    e->idle = 0;
    if (d->burst > 0) Emit(e, d, world, d->burst);
}

static void UpdateEmitter(Emitter *e, const ParticleData *d, float dt)
{
    if (!Reserve(e, d)) return;
    int id = e->node;
    Matrix world = Scene_World(id);
    bool visible = Scene_EffectiveVisible(id);
    // Emit (hidden emitters keep their place in the cycle but emit nothing)
    if (e->playing)
    {
        float duration = fmaxf(d->duration, 0.01f);
        e->time += dt;
        if (e->time >= duration && !d->loop) e->playing = false;
        else
        {
            if (e->time >= duration) { e->time = fmodf(e->time, duration); if (visible && d->burst > 0) Emit(e, d, world, d->burst); }
            e->acc += fmaxf(d->rate, 0.0f)*dt;
            int n = (int)e->acc;
            e->acc -= (float)n;
            if (visible && n > 0) Emit(e, d, world, n);
        }
    }
    else if (!session && e->count == 0)     // previews show a one-shot again after a short pause
    {
        e->idle += dt;
        if (e->idle > 0.6f) StartCycle(e, d, world);
    }
    // Move
    Vector3 accel = d->gravity;
    if (d->localSpace)              // the gravity setting is in world space
    {
        Matrix inv = MatrixInvert(world);
        accel = TransformDir(inv, accel);
    }
    float keep = 1.0f/(1.0f + fmaxf(d->drag, 0.0f)*dt);
    for (int i = 0; i < e->count; )
    {
        Particle *p = &e->p[i];
        p->age += dt;
        if (p->age >= p->life) { e->p[i] = e->p[--e->count]; continue; }
        p->vel = Vector3Scale(Vector3Add(p->vel, Vector3Scale(accel, dt)), keep);
        p->pos = Vector3Add(p->pos, Vector3Scale(p->vel, dt));
        p->rot += p->spin*dt;
        i++;
    }
}

void Particles_Begin(void)
{
    FreeAll();
    session = true;
}

void Particles_End(void)
{
    FreeAll();
    session = false;
}

bool Particles_SessionRunning(void) { return session; }

void Particles_Update(float dt)
{
    if (dt < 0) dt = 0;
    if (dt > 0.1f) dt = 0.1f;       // a long frame (loading, a breakpoint) does not throw everything at once
    // Emitters of deleted nodes, other scenes, or nodes whose component was removed
    for (int i = 0; i < MAX_EMITTERS; i++)
        if (emitters[i].used && (emitters[i].gen != Scene_Generation() || !DataOf(emitters[i].node))) FreeEmitter(&emitters[i]);
    // New emitters: in a session they start if Play On Start is on; previews always run
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        const ParticleData *d = DataOf(id);
        if (!d) continue;
        Emitter *e = FindEmitter(id);
        if (!e)
        {
            e = GetEmitter(id);
            if (!e) continue;
            if (d->autoplay || !session) StartCycle(e, d, Scene_World(id));
        }
        UpdateEmitter(e, d, dt*Time_NodeScale(id));     // the node's own time (slow motion, frozen nodes)
    }
}

// ----------------------------------------------------------------------------
// Drawing: camera-facing quads (raylib billboards), drawn after the opaque scene
// ----------------------------------------------------------------------------
static Vector3 sortCam;
static Matrix sortWorld;
static bool sortLocal;

static int FartherFirst(const void *a, const void *b)
{
    Vector3 pa = ((const Particle *)a)->pos, pb = ((const Particle *)b)->pos;
    if (sortLocal) { pa = Vector3Transform(pa, sortWorld); pb = Vector3Transform(pb, sortWorld); }
    float da = Vector3DistanceSqr(pa, sortCam), db = Vector3DistanceSqr(pb, sortCam);
    return da < db ? 1 : (da > db ? -1 : 0);
}

static unsigned char Lerp8(unsigned char a, unsigned char b, float t) { return (unsigned char)Clamp(a + (b - a)*t + 0.5f, 0, 255); }

void Particles_Draw(Camera3D cam)
{
    if (Render_InShadowPass()) return;
    rlDrawRenderBatchActive();
    rlDisableDepthMask();           // particles do not hide each other, but solid things still hide them
    for (int i = 0; i < MAX_EMITTERS; i++)
    {
        Emitter *e = &emitters[i];
        if (!e->used || e->count == 0 || e->gen != Scene_Generation() || !Scene_EffectiveVisible(e->node)) continue;
        const ParticleData *d = DataOf(e->node);
        if (!d) continue;
        Matrix world = Scene_World(e->node);
        if (d->blend == PARTICLE_BLEND_ALPHA)
        {
            sortCam = cam.position; sortWorld = world; sortLocal = d->localSpace;
            qsort(e->p, e->count, sizeof(Particle), FartherFirst);
        }
        Texture2D tex = ParticleTexture(d->texture);
        Rectangle src = { 0, 0, (float)tex.width, (float)tex.height };
        BeginBlendMode(d->blend == PARTICLE_BLEND_ALPHA ? BLEND_ALPHA : BLEND_ADDITIVE);
        for (int k = 0; k < e->count; k++)
        {
            const Particle *p = &e->p[k];
            float t = p->age/p->life;
            float size = fmaxf(0.0f, d->startSize + (d->endSize - d->startSize)*t);
            float alpha = Clamp(d->startAlpha + (d->endAlpha - d->startAlpha)*t, 0.0f, 1.0f);
            if (size <= 0 || alpha <= 0) continue;
            Color c = { Lerp8(d->startColor.r, d->endColor.r, t), Lerp8(d->startColor.g, d->endColor.g, t), Lerp8(d->startColor.b, d->endColor.b, t),
                        (unsigned char)(alpha*255.0f + 0.5f) };
            Vector3 pos = d->localSpace ? Vector3Transform(p->pos, world) : p->pos;
            DrawBillboardPro(cam, tex, src, pos, cam.up, (Vector2){ size, size }, (Vector2){ size*0.5f, size*0.5f }, p->rot, c);
        }
        EndBlendMode();             // draws the batch
    }
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
}

// ----------------------------------------------------------------------------
// Control (scripts, the editor)
// ----------------------------------------------------------------------------
bool Particles_Play(int id)
{
    const ParticleData *d = DataOf(id);
    Emitter *e = d ? GetEmitter(id) : NULL;
    if (!e) return false;
    StartCycle(e, d, Scene_World(id));
    return true;
}

void Particles_Stop(int id) { Emitter *e = FindEmitter(id); if (e) e->playing = false; }
void Particles_Clear(int id) { Emitter *e = FindEmitter(id); if (e) e->count = 0; }
bool Particles_IsPlaying(int id) { Emitter *e = FindEmitter(id); return e && e->playing; }
int Particles_Count(int id) { Emitter *e = FindEmitter(id); return e ? e->count : 0; }

int Particles_Burst(int id, int n)
{
    const ParticleData *d = DataOf(id);
    Emitter *e = d ? GetEmitter(id) : NULL;
    if (!e || n <= 0) return 0;
    int before = e->count;
    Emit(e, d, Scene_World(id), n);
    return e->count - before;
}

BoundingBox Particles_Bounds(int id)
{
    Emitter *e = FindEmitter(id);
    const ParticleData *d = DataOf(id);
    if (!e || !d || e->count == 0) return (BoundingBox){ 0 };
    Matrix world = Scene_World(id);
    BoundingBox b = { { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
    for (int k = 0; k < e->count; k++)
    {
        Vector3 p = d->localSpace ? Vector3Transform(e->p[k].pos, world) : e->p[k].pos;
        b.min = Vector3Min(b.min, p);
        b.max = Vector3Max(b.max, p);
    }
    return b;
}

int Particles_Total(void)
{
    int n = 0;
    for (int i = 0; i < MAX_EMITTERS; i++) if (emitters[i].used) n += emitters[i].count;
    return n;
}

// ----------------------------------------------------------------------------
// The ParticleEmitter component and class
// ----------------------------------------------------------------------------
static const PropDesc propsParticles[] = {
    { "autoplay", "Play On Start", PT_BOOL, PROP_OFFSET(ParticleData, autoplay), 0, 0, 0, NULL, 0, 0 },
    { "loop", "Loop", PT_BOOL, PROP_OFFSET(ParticleData, loop), 0, 0, 0, NULL, 0, 0 },
    { "duration", "Duration (s)", PT_FLOAT, PROP_OFFSET(ParticleData, duration), 0.01f, 600, 0.05f, NULL, 0, 0 },
    { "rate", "Rate (per s)", PT_FLOAT, PROP_OFFSET(ParticleData, rate), 0, 5000, 1, NULL, 0, 0 },
    { "burst", "Burst", PT_INT, PROP_OFFSET(ParticleData, burst), 0, PARTICLES_MAX, 1, NULL, 0, 0 },
    { "max_particles", "Max Particles", PT_INT, PROP_OFFSET(ParticleData, maxParticles), 1, PARTICLES_MAX, 1, NULL, 0, 0 },
    { "lifetime", "Lifetime (s)", PT_FLOAT, PROP_OFFSET(ParticleData, lifetime), 0.01f, 60, 0.05f, NULL, 0, 0 },
    { "lifetime_var", "Lifetime Random", PT_FLOAT, PROP_OFFSET(ParticleData, lifetimeVar), 0, 60, 0.05f, NULL, 0, 0 },
    { "emit_shape", "Emit From", PT_ENUM, PROP_OFFSET(ParticleData, shape), 0, 0, 0, shapeNames, PARTICLE_SHAPE_COUNT, 0 },
    { "extent", "Shape Size", PT_VEC3, PROP_OFFSET(ParticleData, extent), 0, 1000, 0.05f, NULL, 0, 0 },
    { "speed", "Speed", PT_FLOAT, PROP_OFFSET(ParticleData, speed), 0, 1000, 0.1f, NULL, 0, 0 },
    { "speed_var", "Speed Random", PT_FLOAT, PROP_OFFSET(ParticleData, speedVar), 0, 1000, 0.1f, NULL, 0, 0 },
    { "spread", "Spread (deg)", PT_FLOAT, PROP_OFFSET(ParticleData, spread), 0, 180, 1, NULL, 0, 0 },
    { "gravity", "Gravity", PT_VEC3, PROP_OFFSET(ParticleData, gravity), -1000, 1000, 0.1f, NULL, 0, 0 },
    { "drag", "Drag", PT_FLOAT, PROP_OFFSET(ParticleData, drag), 0, 100, 0.05f, NULL, 0, 0 },
    { "start_size", "Start Size", PT_FLOAT, PROP_OFFSET(ParticleData, startSize), 0, 100, 0.01f, NULL, 0, 0 },
    { "end_size", "End Size", PT_FLOAT, PROP_OFFSET(ParticleData, endSize), 0, 100, 0.01f, NULL, 0, 0 },
    { "start_color", "Start Color", PT_COLOR, PROP_OFFSET(ParticleData, startColor), 0, 0, 0, NULL, 0, 0 },
    { "end_color", "End Color", PT_COLOR, PROP_OFFSET(ParticleData, endColor), 0, 0, 0, NULL, 0, 0 },
    { "start_alpha", "Start Opacity", PT_FLOAT, PROP_OFFSET(ParticleData, startAlpha), 0, 1, 0.01f, NULL, 0, 0 },
    { "end_alpha", "End Opacity", PT_FLOAT, PROP_OFFSET(ParticleData, endAlpha), 0, 1, 0.01f, NULL, 0, 0 },
    { "random_rotation", "Random Rotation", PT_BOOL, PROP_OFFSET(ParticleData, randomRotation), 0, 0, 0, NULL, 0, 0 },
    { "spin", "Spin (deg/s)", PT_FLOAT, PROP_OFFSET(ParticleData, spin), -3600, 3600, 1, NULL, 0, 0 },
    { "spin_var", "Spin Random", PT_FLOAT, PROP_OFFSET(ParticleData, spinVar), 0, 3600, 1, NULL, 0, 0 },
    { "blend", "Blend", PT_ENUM, PROP_OFFSET(ParticleData, blend), 0, 0, 0, blendNames, PARTICLE_BLEND_COUNT, 0 },
    { "texture", "Texture", PT_FILE, PROP_OFFSET(ParticleData, texture), 0, 0, 0, Particles_TextureExtensions, 2, 0 },
    { "local_space", "Local Space", PT_BOOL, PROP_OFFSET(ParticleData, localSpace), 0, 0, 0, NULL, 0, 0 },
};

void Particles_Defaults(ParticleData *d)
{
    *d = (ParticleData){
        .autoplay = true, .loop = true, .duration = 2, .rate = 20, .burst = 0, .maxParticles = 200,
        .lifetime = 1.5f, .lifetimeVar = 0.3f, .shape = PARTICLE_SHAPE_POINT, .extent = { 0.5f, 0.5f, 0.5f },
        .speed = 2, .speedVar = 0.5f, .spread = 20, .gravity = { 0, 0, 0 }, .drag = 0,
        .startSize = 0.3f, .endSize = 0.1f, .startColor = { 255, 200, 90, 255 }, .endColor = { 255, 60, 20, 255 },
        .startAlpha = 1, .endAlpha = 0, .randomRotation = true, .spin = 0, .spinVar = 0,
        .blend = PARTICLE_BLEND_ADDITIVE, .localSpace = false,
    };
}

static void ParticlesDefaults(void *d) { Particles_Defaults((ParticleData *)d); }

static void ParticlesDescribe(const Object *o, const void *data, char *buf, int size)
{
    const ParticleData *d = (const ParticleData *)data;
    int n = o ? Particles_Count(o->id) : 0;
    if (d->texture[0] && !Data_FileExists(Data_Path(d->texture))) { snprintf(buf, size, "Texture not found:\n%s\nUsing a soft dot instead.", d->texture); return; }
    snprintf(buf, size, "%s%s.\n%d particle%s alive now.", d->autoplay ? "Starts when play starts" : "Starts when a script calls particles.play(node)",
             d->loop ? ", loops" : ", runs once", n, n == 1 ? "" : "s");
}

const ComponentInfo Engine_ParticleComponent = {
    .name = "ParticleEmitter", .desc = "Emits camera-facing particles: fire, smoke, sparks, dust, magic. They move on their own after leaving the node.",
    .size = sizeof(ParticleData), .props = propsParticles, .propCount = sizeof(propsParticles)/sizeof(propsParticles[0]), .addable = true,
    .defaults = ParticlesDefaults, .describe = ParticlesDescribe, .icon = "particles",
    .usePickBox = true, .pickBox = { { -0.3f, -0.3f, -0.3f }, { 0.3f, 0.3f, 0.3f } },
};

static const int particleClassComps[] = { COMP_PARTICLES };
const ClassInfo Engine_ParticlesClass = {
    .name = "Particles", .icon = "particles", .parent = CLS_NODE3D, .components = particleClassComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A particle emitter: fire, smoke, sparks and other effects. Particles leave along the node's +Y axis."
};

// ----------------------------------------------------------------------------
// Lua: the "particles" table
// ----------------------------------------------------------------------------
static int LPlay(lua_State *S) { lua_pushboolean(S, Particles_Play(Script_ToNode(S, 1))); return 1; }
static int LStop(lua_State *S) { Particles_Stop(Script_ToNode(S, 1)); return 0; }
static int LClear(lua_State *S) { Particles_Clear(Script_ToNode(S, 1)); return 0; }
static int LIsPlaying(lua_State *S) { lua_pushboolean(S, Particles_IsPlaying(Script_ToNode(S, 1))); return 1; }
static int LCount(lua_State *S) { lua_pushinteger(S, Particles_Count(Script_ToNode(S, 1))); return 1; }
static int LBurst(lua_State *S)             // particles.burst(node [, n]): n defaults to the emitter's Burst
{
    int id = Script_ToNode(S, 1);
    const ParticleData *d = DataOf(id);
    int n = (int)luaL_optinteger(S, 2, d ? d->burst : 0);
    lua_pushinteger(S, Particles_Burst(id, n));
    return 1;
}

void Particles_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "play", LPlay }, { "stop", LStop }, { "clear", LClear }, { "burst", LBurst },
        { "is_playing", LIsPlaying }, { "count", LCount }, { NULL, NULL } };
    luaL_newlib(S, fns);
    lua_setglobal(S, "particles");
}
