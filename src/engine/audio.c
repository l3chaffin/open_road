// Audio: the AudioSource component, sound files loaded once, and the play session's voices
#include "internal.h"

const char *const Audio_Extensions[4] = { ".wav", ".ogg", ".mp3", ".flac" };

// ----------------------------------------------------------------------------
// Sound files (decoded once, shared by every voice through sound aliases)
// ----------------------------------------------------------------------------
#define MAX_SOUND_RES 128
typedef struct SoundRes { char path[OBJ_NAME]; bool ok; Sound sound; } SoundRes;
static SoundRes sounds[MAX_SOUND_RES];
static int soundCount = 0;

static const SoundRes *GetSound(const char *path)
{
    if (!IsAudioDeviceReady() || !path || !path[0]) return NULL;
    for (int i = 0; i < soundCount; i++) if (strcmp(sounds[i].path, path) == 0) return sounds[i].ok ? &sounds[i] : NULL;
    if (soundCount >= MAX_SOUND_RES) { TraceLog(LOG_WARNING, "AUDIO: more than %d sound files", MAX_SOUND_RES); return NULL; }
    SoundRes *r = &sounds[soundCount++];
    *r = (SoundRes){ 0 };
    snprintf(r->path, OBJ_NAME, "%s", path);
    const char *full = Data_Path(path);
    if (Data_FileExists(full))
    {
        r->sound = LoadSound(full);
        r->ok = IsSoundValid(r->sound);
    }
    if (!r->ok) TraceLog(LOG_WARNING, "AUDIO: could not load %s", full);
    return r->ok ? r : NULL;
}

bool Audio_SoundLoaded(const char *path) { return GetSound(path) != NULL; }

// ----------------------------------------------------------------------------
// Voices: one per AudioSource node that played this session, plus one-shots
// ----------------------------------------------------------------------------
#define MAX_VOICES 256
typedef struct Voice {
    bool used;
    int node;                   // -1: a one-shot
    char path[OBJ_NAME];        // the file it was made for
    bool isMusic;
    Sound sound;                // an alias of the shared sound
    Music music;
    unsigned char *musicData;   // a packed file streams from memory: its bytes stay until the voice is freed
    bool wantPlay;              // playing, or should loop again
    bool paused;
    // one-shots
    bool spatial;
    Vector3 at;
    float volume, pitch, range;
    int bus;                    // one-shots: the bus they play on
} Voice;

static Voice voices[MAX_VOICES];
static bool session = false;
static bool autoDone[MAX_OBJECTS];     // node ids whose autoplay already ran this session
static Vector3 listenerPos, listenerFwd = { 0, 0, 1 };
static bool hasListener = false;

static int VoiceIndex(const Voice *v) { return (int)(v - voices); }

static void FreeVoice(Voice *v)
{
    if (!v->used) return;
    AudioMix_Detach(VoiceIndex(v), v->isMusic ? v->music.stream : v->sound.stream);
    if (v->isMusic) { StopMusicStream(v->music); UnloadMusicStream(v->music); if (v->musicData) UnloadFileData(v->musicData); }
    else { StopSound(v->sound); UnloadSoundAlias(v->sound); }
    *v = (Voice){ 0 };
}

static Voice *FindVoice(int node)
{
    if (node < 0) return NULL;
    for (int i = 0; i < MAX_VOICES; i++) if (voices[i].used && voices[i].node == node) return &voices[i];
    return NULL;
}

static Voice *NewVoice(void)
{
    for (int i = 0; i < MAX_VOICES; i++) if (!voices[i].used) return &voices[i];
    for (int i = 0; i < MAX_VOICES; i++)            // full: take a finished one-shot
        if (voices[i].node < 0 && !IsSoundPlaying(voices[i].sound)) { FreeVoice(&voices[i]); return &voices[i]; }
    return NULL;
}

// A voice holding the file, ready to play (not playing yet)
static Voice *MakeVoice(int node, const char *path, bool stream)
{
    Voice *v = NewVoice();
    if (!v) { TraceLog(LOG_WARNING, "AUDIO: more than %d voices", MAX_VOICES); return NULL; }
    *v = (Voice){ .node = node };
    snprintf(v->path, OBJ_NAME, "%s", path);
    if (stream)
    {
        const char *full = Data_Path(path);
        if (!Data_FileExists(full)) { TraceLog(LOG_WARNING, "AUDIO: %s not found", full); return NULL; }
        if (Pack_Has(full))         // raylib streams files from disk itself: a packed one streams from memory
        {
            int n = 0;
            v->musicData = LoadFileData(full, &n);
            if (v->musicData) v->music = LoadMusicStreamFromMemory(GetFileExtension(full), v->musicData, n);
        }
        else v->music = LoadMusicStream(full);
        if (!IsMusicValid(v->music))
        {
            TraceLog(LOG_WARNING, "AUDIO: could not stream %s", full);
            if (v->musicData) UnloadFileData(v->musicData);
            *v = (Voice){ 0 };
            return NULL;
        }
        v->isMusic = true;
    }
    else
    {
        const SoundRes *r = GetSound(path);
        if (!r) return NULL;
        v->sound = LoadSoundAlias(r->sound);
    }
    v->used = true;
    AudioMix_Attach(VoiceIndex(v), v->isMusic ? v->music.stream : v->sound.stream);
    return v;
}

// Volume and pan for a sound at p (gain 0 beyond range)
static void Spatialize(Vector3 p, float range, float *gain, float *pan)
{
    *gain = 1; *pan = 0;
    if (!hasListener) return;
    Vector3 d = Vector3Subtract(p, listenerPos);
    float dist = Vector3Length(d);
    float g = range > 0 ? Clamp(1.0f - dist/range, 0.0f, 1.0f) : 1.0f;
    *gain = g*g;
    if (dist > 0.01f)
    {
        Vector3 right = Vector3CrossProduct(listenerFwd, (Vector3){ 0, 1, 0 });
        if (Vector3Length(right) > 1e-4f) *pan = Clamp(Vector3DotProduct(Vector3Scale(d, 1.0f/dist), Vector3Normalize(right))*0.8f, -1.0f, 1.0f);
    }
}

// Volume and pan go to the bus mixer (raylib's own stay at 1 and centre); pitch stays with raylib
static void Apply(Voice *v, int bus, float volume, float pitch, float pan)
{
    AudioMix_SetVoice(VoiceIndex(v), bus, volume, pan);
    if (v->isMusic) SetMusicPitch(v->music, pitch);
    else SetSoundPitch(v->sound, pitch);
}

static int BusOf(const char *name)
{
    int b = Audio_BusIndex(name);
    return b < 0 ? 0 : b;
}

// Sets the node voice's volume, pitch and pan from its AudioSource
static void UpdateNodeVoice(Voice *v, const AudioData *ad)
{
    float gain = 1, pan = 0;
    if (ad->spatial) Spatialize(Scene_WorldPos(v->node), ad->range, &gain, &pan);
    Apply(v, BusOf(ad->bus), Clamp(ad->volume, 0.0f, 1.0f)*gain, fmaxf(ad->pitch, 0.01f), pan);
    if (v->isMusic) v->music.looping = ad->loop;
}

// ----------------------------------------------------------------------------
// Device and session
// ----------------------------------------------------------------------------
void Audio_Init(void)
{
    if (IsAudioDeviceReady()) return;
    InitAudioDevice();
    if (!IsAudioDeviceReady()) TraceLog(LOG_WARNING, "AUDIO: no audio device - sounds are off");
    AudioMix_Init();
}

bool Audio_Ready(void) { return IsAudioDeviceReady(); }

void Audio_Shutdown(void)
{
    Audio_End();
    for (int i = 0; i < soundCount; i++) if (sounds[i].ok) UnloadSound(sounds[i].sound);
    soundCount = 0;
    AudioMix_Shutdown();
    if (IsAudioDeviceReady()) CloseAudioDevice();
}

void Audio_SetMasterVolume(float v) { if (IsAudioDeviceReady()) SetMasterVolume(Clamp(v, 0.0f, 1.0f)); }

void Audio_SetListener(Vector3 pos, Vector3 forward)
{
    listenerPos = pos;
    if (Vector3Length(forward) > 1e-4f) listenerFwd = Vector3Normalize(forward);
    hasListener = true;
}

void Audio_Begin(void)
{
    Audio_End();
    session = true;
    memset(autoDone, 0, sizeof(autoDone));
}

void Audio_End(void)
{
    for (int i = 0; i < MAX_VOICES; i++) FreeVoice(&voices[i]);
    session = false;
    hasListener = false;
}

static bool StartVoice(Voice *v)
{
    if (v->isMusic)
    {
        if (v->paused) ResumeMusicStream(v->music);
        else { StopMusicStream(v->music); PlayMusicStream(v->music); }
    }
    else if (v->paused) ResumeSound(v->sound);
    else PlaySound(v->sound);
    v->paused = false;
    v->wantPlay = true;
    return true;
}

bool Audio_Play(int id)
{
    const Object *o = Scene_Get(id);
    const AudioData *ad = o ? AUDIO_DATA(o) : NULL;
    if (!session || !ad || !ad->path[0] || !IsAudioDeviceReady()) return false;
    Voice *v = FindVoice(id);
    if (v && (strcmp(v->path, ad->path) != 0 || v->isMusic != ad->stream)) { FreeVoice(v); v = NULL; }
    if (!v) v = MakeVoice(id, ad->path, ad->stream);
    if (!v) return false;
    UpdateNodeVoice(v, ad);
    return StartVoice(v);
}

void Audio_Stop(int id)
{
    Voice *v = FindVoice(id);
    if (!v) return;
    if (v->isMusic) StopMusicStream(v->music); else StopSound(v->sound);
    v->wantPlay = false;
    v->paused = false;
}

void Audio_Pause(int id)
{
    Voice *v = FindVoice(id);
    if (!v || !v->wantPlay || v->paused) return;
    if (v->isMusic) PauseMusicStream(v->music); else PauseSound(v->sound);
    v->paused = true;
}

bool Audio_IsPlaying(int id)
{
    Voice *v = FindVoice(id);
    if (!v || v->paused) return false;
    return v->isMusic ? IsMusicStreamPlaying(v->music) : (IsSoundPlaying(v->sound) || v->wantPlay);
}

bool Audio_PlayOneShot(const char *path, float volume, float pitch, const Vector3 *at, float range)
{
    return Audio_PlayOneShotOn(path, 0, volume, pitch, at, range);
}

bool Audio_PlayOneShotOn(const char *path, int bus, float volume, float pitch, const Vector3 *at, float range)
{
    if (!session || !IsAudioDeviceReady()) return false;
    Voice *v = MakeVoice(-1, path, false);
    if (!v) return false;
    v->volume = Clamp(volume, 0.0f, 1.0f);
    v->pitch = fmaxf(pitch, 0.01f);
    v->spatial = at != NULL;
    if (at) v->at = *at;
    v->range = range;
    v->bus = bus >= 0 && bus < Audio_BusCount() ? bus : 0;
    float gain = 1, pan = 0;
    if (v->spatial) Spatialize(v->at, v->range, &gain, &pan);
    Apply(v, v->bus, v->volume*gain, v->pitch, pan);
    PlaySound(v->sound);
    return true;
}

// The node and every node above it are visible (read directly: Scene_EffectiveVisible is only up to
// date after Scene_Sync, and scripts may have just created the node)
static bool VisibleNow(int id)
{
    for (int depth = 0; id >= 0 && depth < MAX_OBJECTS; depth++)
    {
        const Object *o = Scene_Get(id);
        if (!o || !o->visible) return false;
        id = o->parent;
    }
    return true;
}

void Audio_Update(void)
{
    AudioMix_Update(GetFrameTime());
    if (!session || !IsAudioDeviceReady()) return;
    // Voices: drop those of deleted nodes or changed files, follow nodes, loop, end one-shots
    for (int i = 0; i < MAX_VOICES; i++)
    {
        Voice *v = &voices[i];
        if (!v->used) continue;
        if (v->node < 0)
        {
            if (!IsSoundPlaying(v->sound)) { FreeVoice(v); continue; }
            float gain = 1, pan = 0;
            if (v->spatial) { Spatialize(v->at, v->range, &gain, &pan); Apply(v, v->bus, v->volume*gain, v->pitch, pan); }
            continue;
        }
        const Object *o = Scene_Get(v->node);
        const AudioData *ad = o ? AUDIO_DATA(o) : NULL;
        if (!ad || strcmp(ad->path, v->path) != 0 || ad->stream != v->isMusic) { FreeVoice(v); continue; }
        UpdateNodeVoice(v, ad);
        if (v->isMusic)
        {
            UpdateMusicStream(v->music);
            if (v->wantPlay && !v->paused && !IsMusicStreamPlaying(v->music)) v->wantPlay = false;   // reached the end
        }
        else if (v->wantPlay && !v->paused && !IsSoundPlaying(v->sound))
        {
            if (ad->loop) PlaySound(v->sound); else v->wantPlay = false;
        }
    }
    // Autoplay: once per node per session, including nodes created while playing
    int cap = Scene_Capacity();
    for (int id = 0; id < cap && id < MAX_OBJECTS; id++)
    {
        if (autoDone[id]) continue;
        const Object *o = Scene_Get(id);
        const AudioData *ad = o ? AUDIO_DATA(o) : NULL;
        if (!ad) continue;
        autoDone[id] = true;
        if (ad->autoplay && ad->path[0] && VisibleNow(id)) Audio_Play(id);
    }
}

// ----------------------------------------------------------------------------
// The AudioSource component
// ----------------------------------------------------------------------------
static const PropDesc propsAudio[] = {
    { "sound", "Sound File", PT_FILE, PROP_OFFSET(AudioData, path), 0, 0, 0, Audio_Extensions, 4, 0 },
    { "volume", "Volume", PT_FLOAT, PROP_OFFSET(AudioData, volume), 0, 1, 0.01f, NULL, 0, 0 },
    { "pitch", "Pitch", PT_FLOAT, PROP_OFFSET(AudioData, pitch), 0.1f, 4, 0.01f, NULL, 0, 0 },
    { "loop", "Loop", PT_BOOL, PROP_OFFSET(AudioData, loop), 0, 0, 0, NULL, 0, 0 },
    { "autoplay", "Play On Start", PT_BOOL, PROP_OFFSET(AudioData, autoplay), 0, 0, 0, NULL, 0, 0 },
    { "spatial", "Spatial (3D)", PT_BOOL, PROP_OFFSET(AudioData, spatial), 0, 0, 0, NULL, 0, 0 },
    { "range", "Range", PT_FLOAT, PROP_OFFSET(AudioData, range), 1, 1000, 0.5f, NULL, 0, 0 },
    { "stream", "Stream (music)", PT_BOOL, PROP_OFFSET(AudioData, stream), 0, 0, 0, NULL, 0, 0 },
    { "bus", "Bus", PT_STRING, PROP_OFFSET(AudioData, bus), 0, 0, 0, NULL, 0, 0 },
};

static void AudioDefaults(void *d)
{
    *(AudioData *)d = (AudioData){ .volume = 1, .pitch = 1, .autoplay = true, .spatial = true, .range = 30 };
}

static void AudioDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)o;
    const AudioData *ad = (const AudioData *)data;
    if (!ad->path[0]) snprintf(buf, size, "No sound chosen.\nDrop a .wav, .ogg, .mp3 or .flac file on the\nviewport, or click ... to pick one.");
    else if (!Data_FileExists(Data_Path(ad->path))) snprintf(buf, size, "File not found:\n%s", ad->path);
    else if (!IsAudioDeviceReady()) snprintf(buf, size, "No audio device: sounds are off.");
    else if (ad->bus[0] && Audio_BusIndex(ad->bus) < 0) snprintf(buf, size, "No audio bus named '%s'.\nBuses are listed in project.ini [audio];\nthis sound plays on master.", ad->bus);
    else snprintf(buf, size, "%s%s.", ad->autoplay ? "Plays when play starts" : "Plays when a script calls audio.play(node)",
                  ad->spatial ? ", louder near the camera" : "");
}

static int AudioChoices(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max)
{
    (void)o; (void)data;
    if (strcmp(key, "bus") != 0) return 0;
    int n = 0;
    for (int b = 0; b < Audio_BusCount() && n < max; b++) snprintf(out[n++], OBJ_NAME, "%s", Audio_BusName(b));
    return n;
}

const ComponentInfo Engine_AudioComponent = {
    .name = "AudioSource", .desc = "Plays a sound file while the game runs: on start, or when a script calls audio.play(node). Spatial sounds fade with distance from the camera.",
    .size = sizeof(AudioData), .props = propsAudio, .propCount = sizeof(propsAudio)/sizeof(propsAudio[0]), .addable = true,
    .defaults = AudioDefaults, .describe = AudioDescribe, .choices = AudioChoices, .icon = "speaker",
    .usePickBox = true, .pickBox = { { -0.25f, -0.25f, -0.25f }, { 0.25f, 0.25f, 0.25f } },
};
