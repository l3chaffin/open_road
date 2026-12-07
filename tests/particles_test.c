// Particles test: the Particles class and ParticleEmitter component, emission (rate, burst, one-shot
// cycles, Max Particles, hidden emitters), motion (gravity, local space), previews outside a
// session, save/load, the "particles" Lua table and drawing.
#include "test.h"

static int errors = 0;
static void LogCb(int level, const char *t)
{
    printf("  [%d] %s\n", level, t);
    if (level >= LOG_ERROR) errors++;
}

static void Step(float seconds) { for (float t = 0; t < seconds - 1e-4f; t += 0.05f) Particles_Update(0.05f); }

static void DrawFrame(void)
{
    Env env = Play_SkyEnv(12);
    Camera3D cam = { { 6, 3, 6 }, { 0, 1, 0 }, { 0, 1, 0 }, 60, CAMERA_PERSPECTIVE };
    BeginDrawing();
    ClearBackground(BLACK);
    Play_RenderView(cam, (Rectangle){ 0, 0, 320, 240 }, &env, (Vector3){ 0 });
    EndDrawing();
}

int main(void)
{
    Test_Open("particles_test");
    Play_Init();
    Script_SetLogFunc(LogCb);

    // The class and its component
    Scene_Clear();
    int root = Scene_Create(CLS_NODE3D, -1);
    int p = Scene_Create(CLS_PARTICLES, root);
    ParticleData *d = PARTICLE_DATA(Scene_Get(p));
    CHECK(d && Obj_CompRequired(Scene_Get(p), COMP_PARTICLES), "a Particles node has a ParticleEmitter");
    CHECK(Comp_ByName("ParticleEmitter") == COMP_PARTICLES && Scene_ClassByName("Particles") == CLS_PARTICLES);
    CHECK(d->autoplay && d->loop && d->rate > 0 && d->maxParticles > 0, "defaults");
    Scene_Sync();
    int hit = -1;
    CHECK(Scene_RayPick((Ray){ { 0, 0, 10 }, { 0, 0, -1 } }, &hit, NULL) && hit == p, "picked by its box");

    // Previews (no session): every emitter runs, a steady rate
    d->rate = 10; d->burst = 0; d->lifetime = 100; d->lifetimeVar = 0; d->maxParticles = 1000;
    Step(1.0f);
    CHECK(Particles_Count(p) >= 9 && Particles_Count(p) <= 11, "10 per second (%d)", Particles_Count(p));
    CHECK(Particles_IsPlaying(p) && Particles_Total() == Particles_Count(p));
    DrawFrame();

    // A session: Play On Start off waits for a script; then burst, Max Particles, stop
    d->autoplay = false;
    Particles_Begin();
    CHECK(Particles_SessionRunning() && Particles_Count(p) == 0, "a session starts over");
    Step(0.5f);
    CHECK(Particles_Count(p) == 0 && !Particles_IsPlaying(p), "Play On Start off: nothing yet");
    d->burst = 30; d->rate = 0; d->maxParticles = 50;
    CHECK(Particles_Play(p) && Particles_Count(p) == 30 && Particles_IsPlaying(p), "play emits the burst (%d)", Particles_Count(p));
    CHECK(Particles_Burst(p, 40) == 20 && Particles_Count(p) == 50, "Max Particles caps a burst");
    d->maxParticles = 10;
    Step(0.05f);
    CHECK(Particles_Count(p) == 10, "lowering Max Particles drops the extra (%d)", Particles_Count(p));
    Particles_Clear(p);
    CHECK(Particles_Count(p) == 0);

    // Lifetime and one-shot cycles
    d->maxParticles = 500; d->rate = 20; d->burst = 0; d->lifetime = 0.5f; d->loop = false; d->duration = 1;
    Particles_Play(p);
    Step(0.6f);
    CHECK(Particles_IsPlaying(p) && Particles_Count(p) > 5 && Particles_Count(p) <= 11, "old particles die (%d)", Particles_Count(p));
    Step(0.6f);
    CHECK(!Particles_IsPlaying(p), "a one-shot stops after its duration");
    Step(0.6f);
    CHECK(Particles_Count(p) == 0, "then its particles die out (%d)", Particles_Count(p));
    Step(1.0f);
    CHECK(Particles_Count(p) == 0 && !Particles_IsPlaying(p), "in a session it does not start again");

    // Looping restarts the burst each cycle; a hidden emitter emits nothing
    d->loop = true; d->rate = 0; d->burst = 5; d->duration = 0.5f; d->lifetime = 100;
    Particles_Play(p);
    Step(1.05f);
    CHECK(Particles_Count(p) == 15, "a burst at each cycle (%d)", Particles_Count(p));
    Particles_Clear(p);
    Scene_Get(p)->visible = false;
    Scene_Sync();
    Step(1.0f);
    CHECK(Particles_Count(p) == 0 && Particles_IsPlaying(p), "hidden: playing but not emitting");
    Scene_Get(p)->visible = true;
    Scene_Sync();
    Particles_Stop(p);
    CHECK(!Particles_IsPlaying(p));

    // Motion: gravity pulls, speed follows the node's +Y axis (rotated: the node's +Y is world -X)
    d->burst = 1; d->speed = 4; d->speedVar = 0; d->spread = 0; d->gravity = (Vector3){ 0, -10, 0 }; d->drag = 0; d->loop = false; d->duration = 10;
    Scene_Get(p)->rot = (Vector3){ 0, 0, 90 };
    Scene_Get(p)->pos = (Vector3){ 0, 5, 0 };
    Scene_Sync();
    Particles_Clear(p);
    Particles_Play(p);
    Particles_Stop(p);
    Step(0.5f);
    BoundingBox b = Particles_Bounds(p);
    CHECK(Particles_Count(p) == 1 && fabsf(b.min.x + 2) < 0.1f && fabsf(b.min.z) < 0.01f && fabsf(b.min.y - 3.75f) < 0.2f,
          "moved along the node's +Y and fell (%.2f %.2f %.2f)", b.min.x, b.min.y, b.min.z);
    d->localSpace = true; d->gravity = (Vector3){ 0 };      // local space: particles move with the node
    Particles_Clear(p);
    Particles_Play(p);
    Particles_Stop(p);
    Scene_Get(p)->pos = (Vector3){ 10, 5, 0 };
    Scene_Sync();
    Step(0.05f);
    b = Particles_Bounds(p);
    CHECK(b.min.x > 9, "local particles follow the node (%.2f)", b.min.x);
    d->localSpace = false;
    Particles_End();
    CHECK(!Particles_SessionRunning() && Particles_Total() == 0, "the session's particles are gone");

    // A node that is deleted or loses its component loses its emitter
    Step(0.2f);
    CHECK(Particles_Count(p) > 0, "the preview runs again");
    Obj_AddComp(Scene_Get(root), COMP_PARTICLES);
    Step(0.2f);
    CHECK(Particles_Count(root) > 0, "the component on any node");
    CHECK(Obj_RemoveComp(Scene_Get(root), COMP_PARTICLES));
    Step(0.05f);
    CHECK(Particles_Count(root) == 0);
    Scene_Get(p)->alive = false;    // deleted, as the editor and scripts do
    Step(0.05f);
    CHECK(Particles_Total() == 0, "a deleted node's particles go");

    // Save and load keep the settings
    p = Scene_Create(CLS_PARTICLES, root);
    d = PARTICLE_DATA(Scene_Get(p));
    d->rate = 77; d->blend = PARTICLE_BLEND_ALPHA; d->shape = PARTICLE_SHAPE_BOX; d->endColor = (Color){ 1, 2, 3, 255 }; d->localSpace = true;
    snprintf(d->texture, OBJ_NAME, "textures/none.png");
    CHECK(Scene_Save("_particles.scene") && Scene_Load("_particles.scene"), "save and load");
    p = -1;
    for (int i = 0; i < Scene_Capacity(); i++) if (Scene_Get(i) && Scene_Get(i)->cls == CLS_PARTICLES) p = i;
    d = p >= 0 ? PARTICLE_DATA(Scene_Get(p)) : NULL;
    CHECK(d && d->rate == 77 && d->blend == PARTICLE_BLEND_ALPHA && d->shape == PARTICLE_SHAPE_BOX && d->endColor.b == 3 && d->localSpace
          && strcmp(d->texture, "textures/none.png") == 0, "settings survive");
    Scene_Sync();
    Step(0.3f);
    DrawFrame();                    // alpha blending, local space, a missing texture (a soft dot instead)
    CHECK(Particles_Count(p) > 0);

    // Lua: the particles table and the emitter's properties
    SaveFileText(Data_Path("scripts/_particles.lua"), (char *)
        "function on_start(self)\n"
        "  local n = self.node\n"
        "  n.autoplay = false; n.burst = 12; n.rate = 0; n.max_particles = 100; n.lifetime = 50\n"
        "  assert(particles.count(n) == 0 and not particles.is_playing(n))\n"
        "  assert(particles.play(n) and particles.is_playing(n))\n"
        "  assert(particles.count(n) == 12, particles.count(n))\n"
        "  assert(particles.burst(n, 3) == 3 and particles.burst(n) == 12)\n"
        "  particles.stop(n); assert(not particles.is_playing(n))\n"
        "  self.before = particles.count(n)\n"
        "end\n"
        "function on_update(self, dt)\n"
        "  if self.before then assert(self.before == 27, self.before); particles.clear(self.node); self.before = nil end\n"
        "  assert(particles.count(self.node) == 0)\n"
        "end\n");
    ScriptData *sd = (ScriptData *)Obj_AddComp(Scene_Get(p), COMP_SCRIPT);
    snprintf(sd->path, OBJ_NAME, "scripts/_particles.lua");
    d = PARTICLE_DATA(Scene_Get(p));
    d->autoplay = true;             // the script turns it off in on_start, before the first particle update
    Scene_Sync();
    errors = 0;
    Script_Begin();
    for (int f = 0; f < 3; f++) Script_Update(1.0f/60, false);
    CHECK(errors == 0, "the script ran without errors");
    CHECK(Particles_SessionRunning() && Particles_Count(p) == 0);
    Script_End();
    CHECK(!Particles_SessionRunning());

    return Test_Close("particles_test");
}
