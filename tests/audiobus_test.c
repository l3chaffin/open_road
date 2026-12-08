// Audio bus test: buses from project.ini, routing, volume, mute, fades, every effect, the Lua
// functions, the AudioSource's bus and a sequence sound key's bus. The mixing is run offline
// (Audio_MixVoice / Audio_MixOutput), so no audio device is needed.
#include "test.h"
#include "internal.h"

#define N 256
static int errors = 0;
static char lastErr[512];
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) { errors++; snprintf(lastErr, sizeof(lastErr), "%s", t); } }

static float in[N*2], out[N*2];

// One block: voice 0 plays `in` through bus at the given volume (centre), the mix goes to `out`
static void Block(int bus, float volume)
{
    float tmp[N*2];
    memcpy(tmp, in, sizeof(tmp));
    AudioMix_SetVoice(0, bus, volume, 0);
    Audio_MixVoice(0, tmp, N);
    memset(out, 0, sizeof(out));
    Audio_MixOutput(out, N);
}

static void Fill(float v) { for (int i = 0; i < N*2; i++) in[i] = v; }
static void Sine(float hz, int *phase)
{
    for (int i = 0; i < N; i++, (*phase)++) in[i*2] = in[i*2 + 1] = sinf(2*PI*hz*(float)*phase/(float)Audio_SampleRate());
}
static float Rms(const float *x) { double s = 0; for (int i = 0; i < N*2; i++) s += x[i]*x[i]; return (float)sqrt(s/(N*2)); }
static float Peak(const float *x) { float p = 0; for (int i = 0; i < N*2; i++) p = fmaxf(p, fabsf(x[i])); return p; }

// The RMS of a sine at hz through bus, after the filter settles
static float SineThrough(int bus, float hz)
{
    int phase = 0;
    for (int k = 0; k < 20; k++) { Sine(hz, &phase); Block(bus, 1); }
    return Rms(out);
}

int main(void)
{
    Test_Open("audiobus_test");
    Script_SetLogFunc(LogCb);
    const float centre = 0.5f*0.5f*(3 - 0.25f);     // raylib's pan law at the centre

    // ---- master alone ----
    Audio_ClearBusDefs();
    Audio_ResetBuses();
    CHECK(Audio_BusCount() == 1 && strcmp(Audio_BusName(0), "master") == 0 && Audio_BusParent(0) == -1, "master alone");
    CHECK(Audio_BusIndex("") == 0 && Audio_BusIndex("master") == 0 && Audio_BusIndex(NULL) == 0 && Audio_BusIndex("nope") == -1, "lookup");
    Fill(1);
    Block(0, 1); Block(0, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f && fabsf(out[N*2 - 1] - centre) < 1e-4f, "a voice at the centre: %f", out[0]);
    Block(0, 0.5f);
    CHECK(fabsf(out[0] - centre*0.5f) < 1e-4f, "voice volume");
    AudioMix_SetVoice(0, 0, 1, 1);           // hard right
    float tmp[N*2];
    Fill(1); memcpy(tmp, in, sizeof(tmp));
    Audio_MixVoice(0, tmp, N);
    CHECK(tmp[0] == 0 && tmp[1] == 0, "the voice's own samples are zeroed (raylib mixes silence)");
    memset(out, 0, sizeof(out)); Audio_MixOutput(out, N);
    CHECK(fabsf(out[0]) < 1e-4f && fabsf(out[1] - 1) < 1e-4f, "pan right: %f %f", out[0], out[1]);

    // ---- buses from definitions (a child before its parent, unknown items) ----
    Audio_DefineBus("ambience", "parent sfx , lowpass cutoff=500, reverb room=0.7 wet=0.25");
    Audio_DefineBus("sfx", "volume 0.5");
    Audio_DefineBus("music", "muted");
    Audio_DefineBus("master", "compressor threshold=-6");
    Audio_ResetBuses();
    int sfx = Audio_BusIndex("sfx"), amb = Audio_BusIndex("ambience"), music = Audio_BusIndex("music");
    CHECK(Audio_BusCount() == 4 && sfx > 0 && amb > 0 && music > 0, "%d buses", Audio_BusCount());
    CHECK(Audio_BusParent(amb) == sfx && Audio_BusParent(sfx) == 0 && Audio_BusParent(music) == 0, "parents");
    CHECK(Audio_BusVolume(sfx) == 0.5f && Audio_BusMuted(music) && !Audio_BusMuted(sfx), "volume and mute");
    CHECK(Audio_EffectType(amb, 0) == AUDIO_FX_LOWPASS && Audio_EffectType(amb, 1) == AUDIO_FX_REVERB && Audio_EffectType(amb, 2) == AUDIO_FX_NONE, "effects in order");
    CHECK(Audio_EffectParam(amb, 0, "cutoff") == 500 && Audio_EffectParam(amb, 1, "room") == 0.7f && Audio_EffectParam(amb, 1, "damp") == 0.5f, "parameters and defaults");
    CHECK(Audio_EffectType(0, 0) == AUDIO_FX_COMPRESSOR && Audio_EffectParam(0, 0, "threshold") == -6, "master's effect");
    CHECK(!Audio_SetBusParent(sfx, amb) && !Audio_SetBusParent(0, sfx) && !Audio_SetBusParent(sfx, sfx), "no loops, master has no parent");
    char err[160] = "";
    CHECK(!Audio_ApplyBusSpec(music, "reverb rooom=1", err, sizeof(err)) && strstr(err, "rooom") && strstr(err, "room"), "a wrong parameter: %s", err);
    CHECK(!Audio_ApplyBusSpec(music, "echo", err, sizeof(err)) && strstr(err, "echo"), "an unknown item: %s", err);
    CHECK(!Audio_ApplyBusSpec(music, "parent nowhere", err, sizeof(err)) && strstr(err, "nowhere"), "an unknown parent: %s", err);
    CHECK(Audio_AddBus("sfx", 0) == sfx, "adding an existing bus gives it back");

    // ---- routing, volume, mute ----
    Audio_RemoveEffect(0, 0);
    Audio_RemoveEffect(music, 0);            // the failed reverb line still added one
    Fill(1);
    Block(sfx, 1); Block(sfx, 1);
    CHECK(fabsf(out[0] - centre*0.5f) < 1e-4f, "through sfx at 0.5: %f", out[0]);
    CHECK(Audio_BusLevel(sfx) > 0.3f, "sfx level %f", Audio_BusLevel(sfx));
    Block(music, 1); Block(music, 1);
    CHECK(Peak(out) == 0, "a muted bus is silent");
    Audio_SetBusMuted(music, false);
    Block(music, 1); Block(music, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f, "unmuted");
    Block(music, 1);
    Audio_SetBusVolume(music, 0, 0);
    Block(music, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f && fabsf(out[N*2 - 1]) < 1e-4f, "a volume change ramps over one block: %f .. %f", out[0], out[N*2 - 1]);
    Audio_SetBusVolume(music, 1, 1);
    CHECK(Audio_BusVolume(music) == 1, "bus_volume gives where a fade goes");
    AudioMix_Update(0.5f);
    Block(music, 1); Block(music, 1);
    CHECK(fabsf(out[0] - centre*0.5f) < 1e-3f, "halfway through a fade: %f", out[0]);
    AudioMix_Update(0.6f);
    Block(music, 1); Block(music, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f, "the fade ends");
    // a child goes through its parent: ambience (effects bypassed) -> sfx 0.5 -> master
    Audio_SetEffectBypass(amb, 0, true); Audio_SetEffectBypass(amb, 1, true);
    CHECK(Audio_EffectBypassed(amb, 1), "bypassed");
    Block(amb, 1); Block(amb, 1);
    CHECK(fabsf(out[0] - centre*0.5f) < 1e-4f, "child through parent: %f", out[0]);
    Audio_SetBusVolume(amb, 2, 0);
    Block(amb, 1); Block(amb, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f, "volumes multiply down the chain: %f", out[0]);
    Audio_SetBusVolume(amb, 1, 0);
    Audio_SetEffectBypass(amb, 0, false);

    // ---- effects (each on a bus of its own at volume 1) ----
    int fx = Audio_AddBus("fx", 0);
    CHECK(fx > 0 && Audio_AddEffect(fx, AUDIO_FX_LOWPASS) == 0, "fx bus");
    Audio_SetEffectParam(fx, 0, "cutoff", 300);
    float low = SineThrough(fx, 60), high = SineThrough(fx, 6000);
    CHECK(low > 0.4f && high < 0.02f, "lowpass: 60 Hz %f, 6 kHz %f", low, high);
    CHECK(!Audio_SetEffectParam(fx, 0, "room", 1) && Audio_SetEffectParam(fx, 0, "cutoff", 99999) && Audio_EffectParam(fx, 0, "cutoff") == 20000, "unknown parameters refused, values clamped");
    Audio_RemoveEffect(fx, 0);
    CHECK(Audio_AddEffect(fx, AUDIO_FX_HIGHPASS) == 0, "the empty slot is used again");
    Audio_SetEffectParam(fx, 0, "cutoff", 2000);
    low = SineThrough(fx, 60); high = SineThrough(fx, 8000);
    CHECK(low < 0.01f && high > 0.4f, "highpass: 60 Hz %f, 8 kHz %f", low, high);
    Audio_RemoveEffect(fx, 0);

    Audio_AddEffect(fx, AUDIO_FX_DISTORTION);
    Audio_SetEffectParam(fx, 0, "drive", 20);
    Fill(0.2f);
    Block(fx, 1); Block(fx, 1);
    CHECK(out[0] > 0.9f*centre, "distortion drives a quiet sound to full: %f", out[0]);
    Audio_RemoveEffect(fx, 0);

    Audio_AddEffect(fx, AUDIO_FX_COMPRESSOR);
    Audio_SetEffectParam(fx, 0, "threshold", -30);
    Audio_SetEffectParam(fx, 0, "ratio", 20);
    Fill(1);
    for (int k = 0; k < 100; k++) Block(fx, 1);
    CHECK(out[0] < 0.1f && out[0] > 0.01f, "compressor: %f", out[0]);
    Audio_SetEffectBypass(fx, 0, true);
    Block(fx, 1); Block(fx, 1);
    CHECK(fabsf(out[0] - centre) < 1e-4f, "a bypassed effect does nothing");
    Audio_RemoveEffect(fx, 0);

    int d = Audio_AddEffect(fx, AUDIO_FX_DELAY);
    Audio_SetEffectParam(fx, d, "time", 0.01f);
    Audio_SetEffectParam(fx, d, "dry", 0);
    Audio_SetEffectParam(fx, d, "wet", 1);
    Audio_SetEffectParam(fx, d, "feedback", 0);
    int lag = (int)(0.01f*Audio_SampleRate()), at = -1;
    Fill(0); in[0] = in[1] = 1;
    Block(fx, 1);
    Fill(0);
    for (int k = 1; k < 10 && at < 0; k++)
    {
        Block(fx, 1);
        for (int i = 0; i < N && at < 0; i++) if (out[i*2] > 0.5f*centre) at = k*N + i;
    }
    CHECK(at == lag, "delay: the echo at frame %d, wanted %d", at, lag);
    Audio_RemoveEffect(fx, d);

    Audio_AddEffect(fx, AUDIO_FX_REVERB);
    Fill(0); in[0] = in[1] = 1;
    Block(fx, 1);
    Fill(0);
    float tail = 0;
    for (int k = 0; k < 40; k++) { Block(fx, 1); if (k > 20) tail = fmaxf(tail, Peak(out)); }
    CHECK(tail > 1e-4f, "reverb tail %f", tail);
    for (int k = 1; k < AUDIO_MAX_EFFECTS; k++) Audio_AddEffect(fx, AUDIO_FX_LOWPASS);
    CHECK(Audio_AddEffect(fx, AUDIO_FX_LOWPASS) == -1, "at most %d effects", AUDIO_MAX_EFFECTS);
    errors = 0;

    // ---- Lua ----
    SaveFileText(Data_Path("scripts/_bus_t.lua"),
        "function on_start(self)\n"
        "  audio.add_bus('ui', 'sfx')\n"
        "  local i = audio.add_effect('ui', 'delay', { time = 0.5, wet = 0.4 })\n"
        "  audio.set_effect('ui', i, 'feedback', 0.6)\n"
        "  audio.set_effect('ui', i, { dry = 0.5 })\n"
        "  local kind, p = audio.effect('ui', i)\n"
        "  audio.set_bus_volume('ui', 0.25)\n"
        "  audio.set_bus_muted('music', true)\n"
        "  audio.bypass_effect('ui', i)\n"
        "  local bad = pcall(audio.set_bus_volume, 'nowhere', 1)\n"
        "  local badfx = pcall(audio.add_effect, 'ui', 'echo')\n"
        "  local badp = pcall(audio.set_effect, 'ui', i, 'rooom', 1)\n"
        "  local function b(x) return x and 'T' or 'F' end\n"
        "  self.node.name = string.format('%d%s %.1f %.1f %.1f %.2f %s%s%s%s %s%d', i, kind, p.time, p.feedback, p.dry, audio.bus_volume('ui'),\n"
        "    b(audio.bus_muted('music')), b(bad), b(badfx), b(badp), audio.buses()[1], #audio.buses())\n"
        "end\n");
    int sn = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(sn), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_bus_t.lua");
    Script_Begin();
    Script_Update(1.0f/60, false);
    Script_End();
    int ui = Audio_BusIndex("ui");
    CHECK(errors == 0 && strcmp(Scene_Get(sn)->name, "1delay 0.5 0.6 0.5 0.25 TFFF master6") == 0, "Lua: '%s' %s", Scene_Get(sn)->name, lastErr);
    CHECK(ui > 0 && Audio_BusParent(ui) == sfx && Audio_EffectBypassed(ui, 0), "Lua made the bus");
    remove(Data_Path("scripts/_bus_t.lua"));

    // ---- the AudioSource's bus: saved, offered as choices ----
    Scene_Clear();
    int a = Scene_Create(CLS_NODE3D, Scene_Root());
    AudioData *ad = (AudioData *)Obj_AddComp(Scene_Get(a), COMP_AUDIO);
    CHECK(ad->bus[0] == 0, "plays on master by default");
    snprintf(ad->bus, OBJ_NAME, "music");
    char path[DATA_PATH_MAX];
    snprintf(path, sizeof(path), "%s", Data_Path("_bus_test.scene"));
    CHECK(Scene_Save(path) && Scene_Load(path), "save and load");
    int found = Scene_FindComp(COMP_AUDIO);
    ad = found >= 0 ? AUDIO_DATA(Scene_Get(found)) : NULL;
    CHECK(ad && strcmp(ad->bus, "music") == 0, "the bus is saved");
    remove(path);
    char names[32][OBJ_NAME];
    int nc = Comp_Info(COMP_AUDIO)->choices(Scene_Get(found), ad, "bus", names, 32);
    CHECK(nc == Audio_BusCount() && strcmp(names[0], "master") == 0 && strcmp(names[music], "music") == 0, "bus choices: %d", nc);

    // ---- a sequence sound key's bus ----
    Sequence *s = Seq_New();
    int ti = Seq_AddTrack(s, SEQ_SOUND, "");
    SeqKey k = { .time = 1, .volume = 1 };
    snprintf(k.text, OBJ_NAME, "sounds/x.wav");
    snprintf(k.arg, OBJ_NAME, "music");
    Seq_AddKey(&s->tracks[ti], &k);
    char *text = Seq_ToText(s);
    Sequence *back = Seq_Parse(text, err, sizeof(err));
    CHECK(text && strstr(text, "bus=\"music\"") && back && strcmp(back->tracks[0].keys[0].arg, "music") == 0, "sound key bus saved: %s", text ? text : err);
    MemFree(text);
    Seq_Free(s);
    if (back) Seq_Free(back);

    // ---- project.ini [audio] ----
    char dir[DATA_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", Data_Path("_busproj"));
    MakeDirectory(dir);
    SaveFileText(TextFormat("%s/project.ini", dir), "name = buses\n[audio]\nmusic = volume 0.7  # quieter\nvoice = parent music, highpass cutoff=150\n");
    Project_Load(dir);
    int v = Audio_BusIndex("voice");
    CHECK(Audio_BusCount() == 3 && v > 0 && Audio_BusParent(v) == Audio_BusIndex("music") && Audio_BusVolume(Audio_BusIndex("music")) == 0.7f
          && Audio_EffectParam(v, 0, "cutoff") == 150, "project.ini [audio]: %d buses", Audio_BusCount());
    remove(TextFormat("%s/project.ini", dir));
    Project_Load(DEFAULT_PROJECT_DIR);
    CHECK(Audio_BusIndex("voice") < 0, "loading another project resets the buses");
    return Test_Close("audiobus_test");
}
