// audio_mix.c: audio buses and effects. raylib mixes each sound on its own, so every voice gets a
// stream processor that moves its samples (with its volume and pan) into its bus instead; raylib's
// mixed-output processor then runs the buses, children before parents: each bus's effects, its
// volume, then into its parent, and master into the device's output. The processors run on the
// audio thread inside raylib's lock; the main thread only writes plain numbers they read, and
// changes the bus order through a double buffer. See engine.h (Audio buses).
#include "internal.h"
#include "script_internal.h"
#include "lua.h"
#include "lauxlib.h"
#include <ctype.h>

#define MIX_FRAMES  4096            // the longest device period handled (longer ones mix their first part)
#define MIX_VOICES  256             // = MAX_VOICES in audio.c: voice slot i belongs to voice i
#define MAX_BUS_DEFS AUDIO_MAX_BUSES
#define DELAY_MAX_SECONDS 2.0f
#define NUM_COMBS 8
#define NUM_ALLPASS 4

const char *const Audio_EffectNames[AUDIO_FX_TYPES] = { "none", "lowpass", "highpass", "reverb", "delay", "distortion", "compressor" };

typedef struct FxParam { const char *name; float def, mn, mx; } FxParam;
static const FxParam fxParams[AUDIO_FX_TYPES][AUDIO_EFFECT_PARAMS] = {
    [AUDIO_FX_LOWPASS] = { { "cutoff", 1000, 20, 20000 }, { "q", 0.707f, 0.1f, 10 } },
    [AUDIO_FX_HIGHPASS] = { { "cutoff", 200, 20, 20000 }, { "q", 0.707f, 0.1f, 10 } },
    [AUDIO_FX_REVERB] = { { "room", 0.5f, 0, 1 }, { "damp", 0.5f, 0, 1 }, { "wet", 0.3f, 0, 1 }, { "dry", 1, 0, 1 }, { "width", 1, 0, 1 } },
    [AUDIO_FX_DELAY] = { { "time", 0.3f, 0.01f, DELAY_MAX_SECONDS }, { "feedback", 0.35f, 0, 0.95f }, { "wet", 0.3f, 0, 1 }, { "dry", 1, 0, 1 } },
    [AUDIO_FX_DISTORTION] = { { "drive", 4, 1, 50 }, { "mix", 1, 0, 1 } },
    [AUDIO_FX_COMPRESSOR] = { { "threshold", -12, -60, 0 }, { "ratio", 4, 1, 30 }, { "attack", 0.01f, 0.001f, 1 }, { "release", 0.15f, 0.01f, 3 }, { "makeup", 0, -24, 24 } },
};

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
typedef struct FxState {            // owned by the audio thread once made (buffers are made by the main thread, kept until shutdown)
    int resetSeen;
    // biquad
    float b0, b1, b2, a1, a2, z1[2], z2[2], cut, q;
    int biquadType;
    // reverb (Freeverb)
    float *comb[2][NUM_COMBS], *allpass[2][NUM_ALLPASS], combStore[2][NUM_COMBS];
    int combLen[2][NUM_COMBS], allpassLen[2][NUM_ALLPASS], combPos[2][NUM_COMBS], allpassPos[2][NUM_ALLPASS];
    // delay
    float *line;
    int lineLen, linePos;
    // compressor
    float env;
} FxState;

typedef struct Effect {
    volatile int type;              // AudioEffectType
    volatile int bypass;
    volatile int reset;             // goes up when the type changes: the audio thread clears the state
    volatile float p[AUDIO_EFFECT_PARAMS];
    FxState *st;                    // made before type is set, never freed while the device runs
} Effect;

typedef struct Bus {
    bool used;
    char name[32];
    volatile int parent;
    volatile float volume;          // what the mix ramps to
    volatile int muted;
    float gainNow;                  // audio thread: the gain the last block ended at
    volatile float peak;            // audio thread writes, main thread reads
    float fadeFrom, fadeTo, fadeTime, fadeLength;   // main thread: Audio_SetBusVolume over seconds
    Effect fx[AUDIO_MAX_EFFECTS];
} Bus;

typedef struct VoiceMix { volatile int bus; volatile float gainL, gainR; unsigned cursor; } VoiceMix;

static Bus buses[AUDIO_MAX_BUSES];
static int busCount = 1;
static float busAcc[AUDIO_MAX_BUSES][MIX_FRAMES*2];
static VoiceMix vmix[MIX_VOICES];
static int orders[2][AUDIO_MAX_BUSES], orderCounts[2];
static volatile int orderSel;
static int sampleRate = 48000;
static bool attached;

// Bus definitions from project.ini [audio]
typedef struct BusDef { char name[32]; char spec[256]; } BusDef;
static BusDef defs[MAX_BUS_DEFS];
static int defCount;

static inline void Fence(void) { __asm__ __volatile__("" ::: "memory"); }

// ----------------------------------------------------------------------------
// Effects (audio thread)
// ----------------------------------------------------------------------------
static void SetupBiquad(FxState *s, int type, float cut, float q)
{
    cut = Clamp(cut, 20, sampleRate*0.45f);
    q = fmaxf(q, 0.1f);
    float w = 2*PI*cut/sampleRate, c = cosf(w), alpha = sinf(w)/(2*q), a0 = 1 + alpha;
    if (type == AUDIO_FX_LOWPASS) { s->b0 = (1 - c)/2/a0; s->b1 = (1 - c)/a0; s->b2 = s->b0; }
    else { s->b0 = (1 + c)/2/a0; s->b1 = -(1 + c)/a0; s->b2 = s->b0; }
    s->a1 = -2*c/a0; s->a2 = (1 - alpha)/a0;
    s->cut = cut; s->q = q; s->biquadType = type;
}

static void Biquad(Effect *e, FxState *s, float *x, unsigned n)
{
    float cut = e->p[0], q = e->p[1];
    if (cut != s->cut || q != s->q || s->biquadType != e->type) SetupBiquad(s, e->type, cut, q);
    for (unsigned i = 0; i < n; i++)
        for (int ch = 0; ch < 2; ch++)
        {
            float in = x[i*2 + ch], out = s->b0*in + s->z1[ch];
            s->z1[ch] = s->b1*in - s->a1*out + s->z2[ch];
            s->z2[ch] = s->b2*in - s->a2*out;
            x[i*2 + ch] = out;
        }
}

static void Reverb(Effect *e, FxState *s, float *x, unsigned n)
{
    if (!s->comb[0][0]) return;
    float feedback = e->p[0]*0.28f + 0.7f, damp = e->p[1]*0.4f, wet = e->p[2]*3, dry = e->p[3], width = e->p[4];
    float wet1 = wet*(width/2 + 0.5f), wet2 = wet*((1 - width)/2);
    for (unsigned i = 0; i < n; i++)
    {
        float inL = x[i*2], inR = x[i*2 + 1], input = (inL + inR)*0.015f, out[2] = { 0, 0 };
        for (int ch = 0; ch < 2; ch++)
        {
            for (int c = 0; c < NUM_COMBS; c++)
            {
                float *buf = s->comb[ch][c];
                int p = s->combPos[ch][c];
                float y = buf[p];
                s->combStore[ch][c] = y*(1 - damp) + s->combStore[ch][c]*damp;
                buf[p] = input + s->combStore[ch][c]*feedback;
                if (++p >= s->combLen[ch][c]) p = 0;
                s->combPos[ch][c] = p;
                out[ch] += y;
            }
            for (int a = 0; a < NUM_ALLPASS; a++)
            {
                float *buf = s->allpass[ch][a];
                int p = s->allpassPos[ch][a];
                float b = buf[p], y = -out[ch] + b;
                buf[p] = out[ch] + b*0.5f;
                if (++p >= s->allpassLen[ch][a]) p = 0;
                s->allpassPos[ch][a] = p;
                out[ch] = y;
            }
        }
        x[i*2] = out[0]*wet1 + out[1]*wet2 + inL*dry;
        x[i*2 + 1] = out[1]*wet1 + out[0]*wet2 + inR*dry;
    }
}

static void Delay(Effect *e, FxState *s, float *x, unsigned n)
{
    if (!s->line) return;
    int d = (int)(Clamp(e->p[0], 0.01f, DELAY_MAX_SECONDS)*sampleRate);
    if (d >= s->lineLen) d = s->lineLen - 1;
    float fb = Clamp(e->p[1], 0, 0.95f), wet = e->p[2], dry = e->p[3];
    for (unsigned i = 0; i < n; i++)
    {
        int r = s->linePos - d;
        if (r < 0) r += s->lineLen;
        for (int ch = 0; ch < 2; ch++)
        {
            float in = x[i*2 + ch], dl = s->line[r*2 + ch];
            s->line[s->linePos*2 + ch] = in + dl*fb;
            x[i*2 + ch] = in*dry + dl*wet;
        }
        if (++s->linePos >= s->lineLen) s->linePos = 0;
    }
}

static void Distortion(Effect *e, float *x, unsigned n)
{
    float drive = fmaxf(e->p[0], 1), mix = Clamp(e->p[1], 0, 1), norm = 1.0f/tanhf(drive);
    for (unsigned i = 0; i < n*2; i++) x[i] = x[i]*(1 - mix) + tanhf(x[i]*drive)*norm*mix;
}

static void Compressor(Effect *e, FxState *s, float *x, unsigned n)
{
    float thr = e->p[0], ratio = fmaxf(e->p[1], 1), makeup = e->p[4];
    float att = expf(-1.0f/(fmaxf(e->p[2], 0.0005f)*sampleRate)), rel = expf(-1.0f/(fmaxf(e->p[3], 0.005f)*sampleRate));
    for (unsigned i = 0; i < n; i++)
    {
        float level = fmaxf(fabsf(x[i*2]), fabsf(x[i*2 + 1]));
        s->env = level > s->env ? att*s->env + (1 - att)*level : rel*s->env + (1 - rel)*level;
        float over = 20*log10f(fmaxf(s->env, 1e-6f)) - thr;
        float gdb = makeup - (over > 0 ? over*(1 - 1/ratio) : 0);
        float g = powf(10, gdb/20);
        x[i*2] *= g; x[i*2 + 1] *= g;
    }
}

static void ClearState(FxState *s)
{
    memset(s->z1, 0, sizeof(s->z1)); memset(s->z2, 0, sizeof(s->z2));
    s->cut = -1; s->env = 0;
    for (int ch = 0; ch < 2; ch++)
    {
        for (int c = 0; c < NUM_COMBS; c++) { if (s->comb[ch][c]) memset(s->comb[ch][c], 0, sizeof(float)*(size_t)s->combLen[ch][c]); s->combStore[ch][c] = 0; s->combPos[ch][c] = 0; }
        for (int a = 0; a < NUM_ALLPASS; a++) { if (s->allpass[ch][a]) memset(s->allpass[ch][a], 0, sizeof(float)*(size_t)s->allpassLen[ch][a]); s->allpassPos[ch][a] = 0; }
    }
    if (s->line) memset(s->line, 0, sizeof(float)*2*(size_t)s->lineLen);
    s->linePos = 0;
}

static void RunEffect(Effect *e, float *x, unsigned n)
{
    int type = e->type;
    FxState *s = e->st;
    if (type == AUDIO_FX_NONE || e->bypass || !s) return;
    if (s->resetSeen != e->reset) { ClearState(s); s->resetSeen = e->reset; }
    switch (type)
    {
        case AUDIO_FX_LOWPASS: case AUDIO_FX_HIGHPASS: Biquad(e, s, x, n); break;
        case AUDIO_FX_REVERB: Reverb(e, s, x, n); break;
        case AUDIO_FX_DELAY: Delay(e, s, x, n); break;
        case AUDIO_FX_DISTORTION: Distortion(e, x, n); break;
        case AUDIO_FX_COMPRESSOR: Compressor(e, s, x, n); break;
        default: break;
    }
}

// ----------------------------------------------------------------------------
// Mixing (audio thread, or a test calling it directly)
// ----------------------------------------------------------------------------
static void MixVoiceSlot(int i, float *buf, unsigned n)
{
    VoiceMix *v = &vmix[i];
    int b = v->bus;
    if (b < 0 || b >= AUDIO_MAX_BUSES || !buses[b].used) b = 0;
    unsigned off = v->cursor, m = off >= MIX_FRAMES ? 0 : (off + n > MIX_FRAMES ? MIX_FRAMES - off : n);
    float gl = v->gainL, gr = v->gainR, *acc = busAcc[b] + off*2;
    for (unsigned k = 0; k < m; k++) { acc[k*2] += buf[k*2]*gl; acc[k*2 + 1] += buf[k*2 + 1]*gr; }
    memset(buf, 0, sizeof(float)*2*n);      // raylib mixes silence: the bus carries the sound
    v->cursor = off + n;
}

static void MixOutput(float *out, unsigned n)
{
    unsigned m = n > MIX_FRAMES ? MIX_FRAMES : n;
    int sel = orderSel, count = orderCounts[sel];
    for (int k = 0; k < count; k++)
    {
        int b = orders[sel][k];
        Bus *bus = &buses[b];
        float *acc = busAcc[b];
        for (int f = 0; f < AUDIO_MAX_EFFECTS; f++) RunEffect(&bus->fx[f], acc, m);
        float target = bus->muted ? 0.0f : Clamp(bus->volume, 0, 4), g0 = bus->gainNow, peak = 0;
        int parent = bus->parent;
        float *dst = b == 0 ? out : busAcc[(parent >= 0 && parent < AUDIO_MAX_BUSES && buses[parent].used && parent != b) ? parent : 0];
        for (unsigned i = 0; i < m; i++)
        {
            float g = m > 1 ? g0 + (target - g0)*(float)i/(float)(m - 1) : target;     // ramps over the block: no clicks
            float l = acc[i*2]*g, r = acc[i*2 + 1]*g;
            dst[i*2] += l; dst[i*2 + 1] += r;
            float a = fmaxf(fabsf(l), fabsf(r));
            if (a > peak) peak = a;
        }
        bus->gainNow = target;
        bus->peak = fmaxf(peak, bus->peak*0.9f);
        memset(acc, 0, sizeof(float)*2*m);
    }
    for (int i = 0; i < MIX_VOICES; i++) vmix[i].cursor = 0;
}

void Audio_MixVoice(int voice, float *frames, int count) { if (voice >= 0 && voice < MIX_VOICES && count > 0) MixVoiceSlot(voice, frames, (unsigned)count); }
void Audio_MixOutput(float *frames, int count) { if (count > 0) MixOutput(frames, (unsigned)count); }

static void MixedProcessor(void *data, unsigned int frames) { MixOutput((float *)data, frames); }

#define VP(h, l) static void VoiceProc_##h##l(void *b, unsigned int n) { MixVoiceSlot(0x##h##l, (float *)b, n); }
#define VP16(h) VP(h,0) VP(h,1) VP(h,2) VP(h,3) VP(h,4) VP(h,5) VP(h,6) VP(h,7) VP(h,8) VP(h,9) VP(h,a) VP(h,b) VP(h,c) VP(h,d) VP(h,e) VP(h,f)
VP16(0) VP16(1) VP16(2) VP16(3) VP16(4) VP16(5) VP16(6) VP16(7) VP16(8) VP16(9) VP16(a) VP16(b) VP16(c) VP16(d) VP16(e) VP16(f)
#define VE(h, l) VoiceProc_##h##l,
#define VE16(h) VE(h,0) VE(h,1) VE(h,2) VE(h,3) VE(h,4) VE(h,5) VE(h,6) VE(h,7) VE(h,8) VE(h,9) VE(h,a) VE(h,b) VE(h,c) VE(h,d) VE(h,e) VE(h,f)
static AudioCallback const voiceProcs[MIX_VOICES] = { VE16(0) VE16(1) VE16(2) VE16(3) VE16(4) VE16(5) VE16(6) VE16(7) VE16(8) VE16(9) VE16(a) VE16(b) VE16(c) VE16(d) VE16(e) VE16(f) };

// ----------------------------------------------------------------------------
// Voices (main thread, audio.c)
// ----------------------------------------------------------------------------
void AudioMix_Attach(int voice, AudioStream stream)
{
    if (voice < 0 || voice >= MIX_VOICES) return;
    vmix[voice].gainL = vmix[voice].gainR = 0;
    vmix[voice].bus = 0;
    if (attached) AttachAudioStreamProcessor(stream, voiceProcs[voice]);
}

void AudioMix_Detach(int voice, AudioStream stream)
{
    if (voice < 0 || voice >= MIX_VOICES) return;
    if (attached) DetachAudioStreamProcessor(stream, voiceProcs[voice]);
    vmix[voice].gainL = vmix[voice].gainR = 0;
}

void AudioMix_SetVoice(int voice, int bus, float volume, float pan)
{
    if (voice < 0 || voice >= MIX_VOICES) return;
    float right = (Clamp(pan, -1, 1) + 1)/2, left = 1 - right;      // raylib's pan law, so levels match a plain raylib sound
    vmix[voice].bus = bus >= 0 && bus < AUDIO_MAX_BUSES ? bus : 0;
    vmix[voice].gainL = volume*0.5f*left*(3 - left*left);
    vmix[voice].gainR = volume*0.5f*right*(3 - right*right);
}

void AudioMix_Init(void)
{
    if (attached || !IsAudioDeviceReady()) return;
    // The device's rate: raylib converts every sound to it
    short one = 0;
    Wave w = { .frameCount = 1, .sampleRate = 44100, .sampleSize = 16, .channels = 1, .data = &one };
    Sound probe = LoadSoundFromWave(w);
    if (probe.stream.sampleRate > 0) sampleRate = (int)probe.stream.sampleRate;
    UnloadSound(probe);
    AttachAudioMixedProcessor(MixedProcessor);
    attached = true;
}

void AudioMix_Shutdown(void)
{
    if (attached) DetachAudioMixedProcessor(MixedProcessor);
    attached = false;
    for (int b = 0; b < AUDIO_MAX_BUSES; b++)
        for (int f = 0; f < AUDIO_MAX_EFFECTS; f++)
        {
            FxState *s = buses[b].fx[f].st;
            if (!s) continue;
            for (int ch = 0; ch < 2; ch++)
            {
                for (int c = 0; c < NUM_COMBS; c++) MemFree(s->comb[ch][c]);
                for (int a = 0; a < NUM_ALLPASS; a++) MemFree(s->allpass[ch][a]);
            }
            MemFree(s->line);
            MemFree(s);
            buses[b].fx[f].st = NULL;
            buses[b].fx[f].type = AUDIO_FX_NONE;
        }
}

// ----------------------------------------------------------------------------
// Buses (main thread)
// ----------------------------------------------------------------------------
static bool ValidBus(int b) { return b >= 0 && b < AUDIO_MAX_BUSES && buses[b].used; }

static int Depth(int b)
{
    int d = 0;
    for (int guard = 0; b > 0 && guard < AUDIO_MAX_BUSES; guard++) { b = ValidBus(buses[b].parent) ? buses[b].parent : 0; d++; }
    return d;
}

static void PublishOrder(void)
{
    int next = !orderSel, n = 0;
    for (int d = AUDIO_MAX_BUSES; d >= 0; d--)          // the deepest first, master last
        for (int b = 0; b < AUDIO_MAX_BUSES; b++)
            if (buses[b].used && Depth(b) == d) orders[next][n++] = b;
    orderCounts[next] = n;
    Fence();
    orderSel = next;
}

static void InitBus(Bus *b, const char *name, int parent)
{
    for (int f = 0; f < AUDIO_MAX_EFFECTS; f++) { b->fx[f].type = AUDIO_FX_NONE; b->fx[f].reset++; }
    snprintf(b->name, sizeof(b->name), "%s", name);
    b->parent = parent;
    b->volume = 1;
    b->muted = 0;
    b->fadeLength = 0;
    b->peak = 0;
    b->used = true;
}

int Audio_SampleRate(void) { return sampleRate; }
int Audio_BusCount(void) { return busCount; }
const char *Audio_BusName(int bus) { return ValidBus(bus) ? buses[bus].name : NULL; }
int Audio_BusParent(int bus) { return bus > 0 && ValidBus(bus) ? buses[bus].parent : -1; }

int Audio_BusIndex(const char *name)
{
    if (!name || !name[0]) return 0;
    for (int b = 0; b < busCount; b++) if (buses[b].used && strcmp(buses[b].name, name) == 0) return b;
    return -1;
}

int Audio_AddBus(const char *name, int parent)
{
    if (!name || !name[0]) return -1;
    int have = Audio_BusIndex(name);
    if (have >= 0) return have;
    if (busCount >= AUDIO_MAX_BUSES) { TraceLog(LOG_WARNING, "AUDIO: more than %d buses ('%s' not made)", AUDIO_MAX_BUSES, name); return -1; }
    int b = busCount;
    InitBus(&buses[b], name, ValidBus(parent) ? parent : 0);
    Fence();
    busCount++;
    PublishOrder();
    return b;
}

bool Audio_SetBusParent(int bus, int parent)
{
    if (bus <= 0 || !ValidBus(bus) || !ValidBus(parent) || parent == bus) return false;
    for (int p = parent, guard = 0; p > 0 && guard < AUDIO_MAX_BUSES; guard++) { if (p == bus) return false; p = buses[p].parent; }   // no loops
    buses[bus].parent = parent;
    PublishOrder();
    return true;
}

void Audio_SetBusVolume(int bus, float volume, float seconds)
{
    if (!ValidBus(bus)) return;
    Bus *b = &buses[bus];
    volume = Clamp(volume, 0, 4);
    if (seconds <= 0) { b->volume = volume; b->fadeLength = 0; return; }
    b->fadeFrom = b->volume; b->fadeTo = volume; b->fadeTime = 0; b->fadeLength = seconds;
}
float Audio_BusVolume(int bus) { return ValidBus(bus) ? (buses[bus].fadeLength > 0 ? buses[bus].fadeTo : buses[bus].volume) : 0; }
void Audio_SetBusMuted(int bus, bool muted) { if (ValidBus(bus)) buses[bus].muted = muted; }
bool Audio_BusMuted(int bus) { return ValidBus(bus) && buses[bus].muted; }
float Audio_BusLevel(int bus) { return ValidBus(bus) ? buses[bus].peak : 0; }

void AudioMix_Update(float dt)
{
    for (int i = 0; i < busCount; i++)
    {
        Bus *b = &buses[i];
        if (!b->used || b->fadeLength <= 0) continue;
        b->fadeTime += dt;
        float t = Clamp(b->fadeTime/b->fadeLength, 0, 1);
        b->volume = b->fadeFrom + (b->fadeTo - b->fadeFrom)*t;
        if (t >= 1) b->fadeLength = 0;
    }
}

// ----------------------------------------------------------------------------
// Effects (main thread)
// ----------------------------------------------------------------------------
static float *Floats(int n) { return (float *)MemAlloc(sizeof(float)*(unsigned)n); }

// Buffers the type needs (made once per effect slot and kept)
static bool PrepareState(Effect *e, int type)
{
    if (!e->st) { e->st = (FxState *)MemAlloc(sizeof(FxState)); if (!e->st) return false; e->st->cut = -1; }
    FxState *s = e->st;
    float k = sampleRate/44100.0f;
    static const int combTune[NUM_COMBS] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 }, allTune[NUM_ALLPASS] = { 556, 441, 341, 225 };
    if (type == AUDIO_FX_REVERB && !s->comb[0][0])
        for (int ch = 0; ch < 2; ch++)
        {
            for (int c = 0; c < NUM_COMBS; c++) { s->combLen[ch][c] = (int)((combTune[c] + ch*23)*k); s->comb[ch][c] = Floats(s->combLen[ch][c]); if (!s->comb[ch][c]) return false; }
            for (int a = 0; a < NUM_ALLPASS; a++) { s->allpassLen[ch][a] = (int)((allTune[a] + ch*23)*k); s->allpass[ch][a] = Floats(s->allpassLen[ch][a]); if (!s->allpass[ch][a]) return false; }
        }
    if (type == AUDIO_FX_DELAY && !s->line)
    {
        int len = (int)(DELAY_MAX_SECONDS*sampleRate) + 1;
        s->line = Floats(len*2);
        if (!s->line) return false;
        s->lineLen = len;
    }
    return true;
}

static Effect *FxAt(int bus, int slot)
{
    if (!ValidBus(bus) || slot < 0 || slot >= AUDIO_MAX_EFFECTS) return NULL;
    return &buses[bus].fx[slot];
}

int Audio_AddEffect(int bus, int type)
{
    if (!ValidBus(bus) || type <= AUDIO_FX_NONE || type >= AUDIO_FX_TYPES) return -1;
    for (int f = 0; f < AUDIO_MAX_EFFECTS; f++)
    {
        Effect *e = &buses[bus].fx[f];
        if (e->type != AUDIO_FX_NONE) continue;
        if (!PrepareState(e, type)) { TraceLog(LOG_WARNING, "AUDIO: out of memory for a %s effect", Audio_EffectNames[type]); return -1; }
        for (int p = 0; p < AUDIO_EFFECT_PARAMS; p++) e->p[p] = fxParams[type][p].def;
        e->bypass = 0;
        e->reset++;
        Fence();
        e->type = type;
        return f;
    }
    TraceLog(LOG_WARNING, "AUDIO: bus '%s' has %d effects already", buses[bus].name, AUDIO_MAX_EFFECTS);
    return -1;
}

void Audio_RemoveEffect(int bus, int slot) { Effect *e = FxAt(bus, slot); if (e) e->type = AUDIO_FX_NONE; }
int Audio_EffectType(int bus, int slot) { Effect *e = FxAt(bus, slot); return e ? e->type : AUDIO_FX_NONE; }
void Audio_SetEffectBypass(int bus, int slot, bool bypass) { Effect *e = FxAt(bus, slot); if (e) e->bypass = bypass; }
bool Audio_EffectBypassed(int bus, int slot) { Effect *e = FxAt(bus, slot); return e && e->bypass; }

int Audio_EffectParamIndex(int type, const char *name)
{
    if (type <= AUDIO_FX_NONE || type >= AUDIO_FX_TYPES || !name) return -1;
    for (int p = 0; p < AUDIO_EFFECT_PARAMS && fxParams[type][p].name; p++) if (strcmp(fxParams[type][p].name, name) == 0) return p;
    return -1;
}
const char *Audio_EffectParamName(int type, int p)
{
    if (type <= AUDIO_FX_NONE || type >= AUDIO_FX_TYPES || p < 0 || p >= AUDIO_EFFECT_PARAMS) return NULL;
    return fxParams[type][p].name;
}

bool Audio_EffectParamInfo(int type, int p, float *def, float *mn, float *mx)
{
    if (!Audio_EffectParamName(type, p)) return false;
    if (def) *def = fxParams[type][p].def;
    if (mn) *mn = fxParams[type][p].mn;
    if (mx) *mx = fxParams[type][p].mx;
    return true;
}

bool Audio_SetEffectParam(int bus, int slot, const char *name, float v)
{
    Effect *e = FxAt(bus, slot);
    int p = e ? Audio_EffectParamIndex(e->type, name) : -1;
    if (p < 0) return false;
    e->p[p] = Clamp(v, fxParams[e->type][p].mn, fxParams[e->type][p].mx);
    return true;
}

float Audio_EffectParam(int bus, int slot, const char *name)
{
    Effect *e = FxAt(bus, slot);
    int p = e ? Audio_EffectParamIndex(e->type, name) : -1;
    return p < 0 ? 0 : e->p[p];
}

// ----------------------------------------------------------------------------
// Definitions: project.ini [audio], one bus a line:
//   <bus> = parent <bus>, volume <0..4>, muted, <effect> <param>=<value> ...
// ----------------------------------------------------------------------------
static int EffectByName(const char *n) { for (int t = 1; t < AUDIO_FX_TYPES; t++) if (strcmp(Audio_EffectNames[t], n) == 0) return t; return -1; }

// Applies one item of a spec ("parent sfx", "volume 0.5", "reverb room=0.7") to bus b
static bool ApplyItem(int b, char *item, char *err, int errSize)
{
    char word[32] = { 0 };
    int n = 0;
    while (*item && isspace((unsigned char)*item)) item++;
    while (*item && !isspace((unsigned char)*item) && n < 31) word[n++] = (char)tolower((unsigned char)*item++);
    while (*item && isspace((unsigned char)*item)) item++;
    for (size_t len = strlen(item); len > 0 && isspace((unsigned char)item[len - 1]); len--) item[len - 1] = 0;
    if (!word[0]) return true;
    if (strcmp(word, "parent") == 0)
    {
        int p = Audio_BusIndex(item);
        if (p < 0) { snprintf(err, (size_t)errSize, "no bus named '%.31s'", item); return false; }
        if (b == 0) { snprintf(err, (size_t)errSize, "master has no parent"); return false; }
        if (!Audio_SetBusParent(b, p)) { snprintf(err, (size_t)errSize, "'%.31s' cannot be the parent of '%s' (a loop)", item, buses[b].name); return false; }
        return true;
    }
    if (strcmp(word, "volume") == 0) { Audio_SetBusVolume(b, (float)atof(item), 0); return true; }
    if (strcmp(word, "muted") == 0 || strcmp(word, "mute") == 0) { Audio_SetBusMuted(b, true); return true; }
    int type = EffectByName(word);
    if (type < 0) { snprintf(err, (size_t)errSize, "unknown '%s' (parent, volume, muted, or an effect: lowpass highpass reverb delay distortion compressor)", word); return false; }
    int slot = Audio_AddEffect(b, type);
    if (slot < 0) { snprintf(err, (size_t)errSize, "no room for the %s effect", word); return false; }
    for (char *tok = strtok(item, " \t"); tok; tok = strtok(NULL, " \t"))
    {
        if (strcmp(tok, "bypassed") == 0) { Audio_SetEffectBypass(b, slot, true); continue; }
        char *eq = strchr(tok, '=');
        if (!eq) { snprintf(err, (size_t)errSize, "%s: expected name=value or bypassed, got '%s'", word, tok); return false; }
        *eq = 0;
        if (!Audio_SetEffectParam(b, slot, tok, (float)atof(eq + 1)))
        {
            char names[128] = "";
            for (int p = 0; p < AUDIO_EFFECT_PARAMS && fxParams[type][p].name; p++) { strncat(names, " ", sizeof(names) - strlen(names) - 1); strncat(names, fxParams[type][p].name, sizeof(names) - strlen(names) - 1); }
            snprintf(err, (size_t)errSize, "%.32s has no '%.32s' (it has:%.70s)", word, tok, names);
            return false;
        }
    }
    return true;
}

bool Audio_ApplyBusSpec(int bus, const char *spec, char *err, int errSize)
{
    char buf[256], why[160] = "";
    snprintf(buf, sizeof(buf), "%s", spec ? spec : "");
    bool ok = true;
    char *save = buf;
    for (char *item = buf; save; item = save)
    {
        char *comma = strchr(item, ',');
        save = comma ? comma + 1 : NULL;
        if (comma) *comma = 0;
        if (!ApplyItem(bus, item, why, sizeof(why))) { ok = false; if (err) snprintf(err, (size_t)errSize, "%s", why); }
    }
    return ok;
}

void Audio_ClearBusDefs(void) { defCount = 0; }

void Audio_DefineBus(const char *name, const char *spec)
{
    if (!name || !name[0]) return;
    for (int i = 0; i < defCount; i++) if (strcmp(defs[i].name, name) == 0) { snprintf(defs[i].spec, sizeof(defs[i].spec), "%s", spec ? spec : ""); return; }
    if (defCount >= MAX_BUS_DEFS) { TraceLog(LOG_WARNING, "AUDIO: more than %d buses in project.ini", MAX_BUS_DEFS); return; }
    snprintf(defs[defCount].name, sizeof(defs[defCount].name), "%s", name);
    snprintf(defs[defCount].spec, sizeof(defs[defCount].spec), "%s", spec ? spec : "");
    defCount++;
}

void Audio_ResetBuses(void)
{
    for (int b = 1; b < AUDIO_MAX_BUSES; b++) { for (int f = 0; f < AUDIO_MAX_EFFECTS; f++) buses[b].fx[f].type = AUDIO_FX_NONE; buses[b].used = false; }
    InitBus(&buses[0], "master", -1);
    busCount = 1;
    for (int i = 0; i < defCount; i++) if (strcmp(defs[i].name, "master") != 0) Audio_AddBus(defs[i].name, 0);   // every name first: parents may come later
    for (int i = 0; i < defCount; i++)
    {
        char err[160];
        int b = Audio_BusIndex(defs[i].name);
        if (b >= 0 && !Audio_ApplyBusSpec(b, defs[i].spec, err, sizeof(err))) TraceLog(LOG_WARNING, "AUDIO: project.ini [audio] %s: %s", defs[i].name, err);
    }
    PublishOrder();
}

// Every bus as project.ini [audio] lines (master only if it differs from a plain master)
int Audio_BusesToText(char *buf, int size)
{
    int n = 0;
    if (size > 0) buf[0] = 0;
    for (int b = 0; b < busCount; b++)
    {
        if (!buses[b].used) continue;
        char spec[512] = "";
        int k = 0;
        #define ADD(...) do { if (k < (int)sizeof(spec)) k += snprintf(spec + k, sizeof(spec) - (size_t)k, __VA_ARGS__); } while (0)
        if (b > 0 && buses[b].parent > 0) ADD("%sparent %s", k ? ", " : "", buses[buses[b].parent].name);
        float vol = Audio_BusVolume(b);
        if (fabsf(vol - 1) > 1e-4f) ADD("%svolume %g", k ? ", " : "", vol);
        if (buses[b].muted) ADD("%smuted", k ? ", " : "");
        for (int f = 0; f < AUDIO_MAX_EFFECTS; f++)
        {
            const Effect *e = &buses[b].fx[f];
            int type = e->type;
            if (type == AUDIO_FX_NONE) continue;
            ADD("%s%s", k ? ", " : "", Audio_EffectNames[type]);
            for (int p = 0; p < AUDIO_EFFECT_PARAMS && fxParams[type][p].name; p++)
                if (fabsf(e->p[p] - fxParams[type][p].def) > 1e-5f) ADD(" %s=%g", fxParams[type][p].name, e->p[p]);
            if (e->bypass) ADD(" bypassed");
        }
        #undef ADD
        if (b == 0 && !spec[0]) continue;
        if (n < size) n += snprintf(buf + n, (size_t)(size - n), "%s = %s\n", buses[b].name, spec);
    }
    return n < size ? n : size - 1;
}

void Audio_SetBuses(const char *text)
{
    Audio_ClearBusDefs();
    for (const char *s = text; s && *s; )
    {
        const char *e = strchr(s, '\n');
        int len = e ? (int)(e - s) : (int)strlen(s);
        char line[320];
        snprintf(line, sizeof(line), "%.*s", len < 319 ? len : 319, s);
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *eq = strchr(line, '=');
        if (eq)
        {
            *eq = 0;
            char *name = line, *spec = eq + 1;
            while (isspace((unsigned char)*name)) name++;
            for (size_t l = strlen(name); l > 0 && isspace((unsigned char)name[l - 1]); l--) name[l - 1] = 0;
            while (isspace((unsigned char)*spec)) spec++;
            for (size_t l = strlen(spec); l > 0 && isspace((unsigned char)spec[l - 1]); l--) spec[l - 1] = 0;
            if (name[0]) Audio_DefineBus(name, spec);
        }
        s = e ? e + 1 : NULL;
    }
    Audio_ResetBuses();
}

// ----------------------------------------------------------------------------
// Lua API (added to the audio table)
// ----------------------------------------------------------------------------
static int BusArg(lua_State *S, int idx)
{
    const char *n = luaL_optstring(S, idx, "master");
    int b = Audio_BusIndex(n);
    if (b < 0) luaL_error(S, "no audio bus named '%s' (buses come from project.ini [audio], or audio.add_bus)", n);
    return b;
}
static int SlotArg(lua_State *S, int bus, int idx)
{
    int slot = (int)luaL_checkinteger(S, idx) - 1;
    if (Audio_EffectType(bus, slot) == AUDIO_FX_NONE) luaL_error(S, "bus '%s' has no effect %d", Audio_BusName(bus), slot + 1);
    return slot;
}
static void SetParams(lua_State *S, int bus, int slot, int idx)
{
    lua_pushnil(S);
    while (lua_next(S, idx))
    {
        const char *k = lua_tostring(S, -2);
        if (!k || !Audio_SetEffectParam(bus, slot, k, (float)luaL_checknumber(S, -1)))
            luaL_error(S, "the %s effect has no parameter '%s'", Audio_EffectNames[Audio_EffectType(bus, slot)], k ? k : "?");
        lua_pop(S, 1);
    }
}

static int LBuses(lua_State *S)
{
    lua_newtable(S);
    for (int b = 0; b < busCount; b++) { lua_pushstring(S, buses[b].name); lua_rawseti(S, -2, b + 1); }
    return 1;
}
static int LAddBus(lua_State *S)
{
    const char *n = luaL_checkstring(S, 1);
    int b = Audio_AddBus(n, BusArg(S, 2));
    if (b < 0) return luaL_error(S, "audio.add_bus: no room for '%s' (at most %d buses)", n, AUDIO_MAX_BUSES);
    if (!lua_isnoneornil(S, 2) && b > 0) Audio_SetBusParent(b, BusArg(S, 2));
    return 0;
}
static int LBusVolume(lua_State *S) { lua_pushnumber(S, Audio_BusVolume(BusArg(S, 1))); return 1; }
static int LSetBusVolume(lua_State *S) { Audio_SetBusVolume(BusArg(S, 1), (float)luaL_checknumber(S, 2), (float)luaL_optnumber(S, 3, 0)); return 0; }
static int LBusMuted(lua_State *S) { lua_pushboolean(S, Audio_BusMuted(BusArg(S, 1))); return 1; }
static int LSetBusMuted(lua_State *S) { Audio_SetBusMuted(BusArg(S, 1), lua_toboolean(S, 2)); return 0; }
static int LBusLevel(lua_State *S) { lua_pushnumber(S, Audio_BusLevel(BusArg(S, 1))); return 1; }
static int LAddEffect(lua_State *S)          // audio.add_effect(bus, type [, { param = value }]) -> index
{
    int b = BusArg(S, 1);
    const char *t = luaL_checkstring(S, 2);
    int type = EffectByName(t);
    if (type < 0) return luaL_error(S, "audio.add_effect: unknown effect '%s' (lowpass, highpass, reverb, delay, distortion, compressor)", t);
    int slot = Audio_AddEffect(b, type);
    if (slot < 0) return luaL_error(S, "audio.add_effect: bus '%s' has %d effects already", Audio_BusName(b), AUDIO_MAX_EFFECTS);
    if (lua_istable(S, 3)) SetParams(S, b, slot, 3);
    lua_pushinteger(S, slot + 1);
    return 1;
}
static int LRemoveEffect(lua_State *S) { int b = BusArg(S, 1); Audio_RemoveEffect(b, SlotArg(S, b, 2)); return 0; }
static int LSetEffect(lua_State *S)          // audio.set_effect(bus, index, { param = value }) or (bus, index, param, value)
{
    int b = BusArg(S, 1), slot = SlotArg(S, b, 2);
    if (lua_istable(S, 3)) SetParams(S, b, slot, 3);
    else
    {
        const char *k = luaL_checkstring(S, 3);
        if (!Audio_SetEffectParam(b, slot, k, (float)luaL_checknumber(S, 4))) return luaL_error(S, "the %s effect has no parameter '%s'", Audio_EffectNames[Audio_EffectType(b, slot)], k);
    }
    return 0;
}
static int LEffect(lua_State *S)             // audio.effect(bus, index [, param]) -> value, or type and a table of every param
{
    int b = BusArg(S, 1), slot = SlotArg(S, b, 2), type = Audio_EffectType(b, slot);
    if (!lua_isnoneornil(S, 3))
    {
        const char *k = luaL_checkstring(S, 3);
        if (Audio_EffectParamIndex(type, k) < 0) return luaL_error(S, "the %s effect has no parameter '%s'", Audio_EffectNames[type], k);
        lua_pushnumber(S, Audio_EffectParam(b, slot, k));
        return 1;
    }
    lua_pushstring(S, Audio_EffectNames[type]);
    lua_newtable(S);
    for (int p = 0; p < AUDIO_EFFECT_PARAMS && fxParams[type][p].name; p++) { lua_pushnumber(S, buses[b].fx[slot].p[p]); lua_setfield(S, -2, fxParams[type][p].name); }
    return 2;
}
static int LBypassEffect(lua_State *S) { int b = BusArg(S, 1); Audio_SetEffectBypass(b, SlotArg(S, b, 2), lua_isnoneornil(S, 3) ? true : lua_toboolean(S, 3)); return 0; }

void AudioMix_OpenLua(lua_State *S)
{
    static const luaL_Reg fns[] = { { "buses", LBuses }, { "add_bus", LAddBus }, { "bus_volume", LBusVolume }, { "set_bus_volume", LSetBusVolume },
        { "bus_muted", LBusMuted }, { "set_bus_muted", LSetBusMuted }, { "bus_level", LBusLevel }, { "add_effect", LAddEffect },
        { "remove_effect", LRemoveEffect }, { "set_effect", LSetEffect }, { "effect", LEffect }, { "bypass_effect", LBypassEffect }, { NULL, NULL } };
    Script_SetFuncs(S, "audio", fns);
}
