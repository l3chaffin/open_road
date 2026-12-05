// Audio test: the AudioSource component, saving it, and playback in a play session. The playback
// checks run only when an audio device opens (they are skipped, not failed, without one).
#include "test.h"

static int errors = 0;
static char lastErr[512];
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) { errors++; snprintf(lastErr, sizeof(lastErr), "%s", t); } }

// A sine tone of the given length as a .wav file in the data folder
static bool WriteTone(const char *rel, float seconds)
{
    int rate = 22050, frames = (int)(rate*seconds);
    short *s = (short *)MemAlloc(frames*sizeof(short));
    for (int i = 0; i < frames; i++) s[i] = (short)(sinf(i*2*PI*440.0f/rate)*8000);
    Wave w = { .frameCount = frames, .sampleRate = rate, .sampleSize = 16, .channels = 1, .data = s };
    MakeDirectory(Data_Path("sounds"));
    bool ok = ExportWave(w, Data_Path(rel));
    MemFree(s);
    return ok;
}

static int AddSource(const char *path, bool autoplay)
{
    int id = Scene_Create(CLS_NODE3D, Scene_Root());
    AudioData *ad = (AudioData *)Obj_AddComp(Scene_Get(id), COMP_AUDIO);
    snprintf(ad->path, OBJ_NAME, "%s", path);
    ad->autoplay = autoplay;
    return id;
}

int main(void)
{
    Test_Open("audio_test");
    Script_SetLogFunc(LogCb);

    // ---- the component ----
    CHECK(Comp_ByName("AudioSource") == COMP_AUDIO && Comp_Info(COMP_AUDIO)->addable, "registered");
    Scene_Clear();
    int a = AddSource("sounds/_tone.wav", true);
    AudioData *ad = AUDIO_DATA(Scene_Get(a));
    CHECK(ad && ad->volume == 1 && ad->pitch == 1 && ad->spatial && ad->range == 30 && !ad->loop && !ad->stream, "defaults");
    ad->volume = 0.25f; ad->loop = true; ad->stream = true; ad->range = 12;
    char path[DATA_PATH_MAX];
    snprintf(path, sizeof(path), "%s", Data_Path("_audio_test.scene"));
    CHECK(Scene_Save(path), "save");
    CHECK(Scene_Load(path), "load");
    int found = Scene_FindComp(COMP_AUDIO);
    ad = found >= 0 ? AUDIO_DATA(Scene_Get(found)) : NULL;
    CHECK(ad && strcmp(ad->path, "sounds/_tone.wav") == 0 && ad->volume == 0.25f && ad->loop && ad->stream && ad->range == 12, "saved and loaded");
    remove(path);

    // ---- without a device: nothing plays, nothing fails ----
    CHECK(!Audio_Ready(), "no device before Audio_Init");
    Scene_Clear();
    a = AddSource("sounds/_tone.wav", true);
    SaveFileText(Data_Path("scripts/_audio_t.lua"),
        "function on_update(self)\n"
        "  self.played = audio.play(self.node)\n"
        "  self.playing = audio.is_playing(self.node)\n"
        "  self.shot = audio.play_sound('sounds/_tone.wav', 0.5)\n"
        "  self.shot_at = audio.play_sound_at('sounds/_tone.wav', vec3(5, 0, 0), 1, 1.2, 20)\n"
        "  audio.pause(self.node); audio.set_volume(0.8)\n"
        "  if self.stop then audio.stop(self.node) end\n"
        "  self.node.name = string.format('%s %s %s %s %s', tostring(audio.ready()), tostring(self.played), tostring(audio.is_playing(self.node)), tostring(self.shot), tostring(self.shot_at))\n"
        "end\n");
    int sn = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(sn), COMP_SCRIPT))->path, OBJ_NAME, "scripts/_audio_t.lua");
    // the script plays the scripted node itself: give it the AudioSource too
    snprintf(((AudioData *)Obj_AddComp(Scene_Get(sn), COMP_AUDIO))->path, OBJ_NAME, "sounds/_tone.wav");
    AUDIO_DATA(Scene_Get(sn))->autoplay = false;
    CHECK(WriteTone("sounds/_tone.wav", 0.5f), "write a tone");
    Script_Begin();
    Script_Update(1.0f/60, false);
    CHECK(!Audio_IsPlaying(a) && !Audio_Play(a), "no sound without a device");
    Script_End();
    CHECK(errors == 0 && strcmp(Scene_Get(sn)->name, "false false false false false") == 0, "Lua audio without a device: '%s' %s", Scene_Get(sn)->name, lastErr);

    // ---- with a device ----
    Audio_Init();
    if (!Audio_Ready()) printf("  no audio device: playback checks skipped\n");
    else
    {
        CHECK(Audio_SoundLoaded("sounds/_tone.wav") && !Audio_SoundLoaded("sounds/_missing.wav"), "loading");
        CHECK(!Audio_Play(a), "nothing plays outside a session");
        Script_Begin();
        Script_Update(1.0f/60, false);
        CHECK(Audio_IsPlaying(a), "autoplay");
        CHECK(!Audio_IsPlaying(sn), "the script paused its own sound");
        CHECK(strcmp(Scene_Get(sn)->name, "true true false true true") == 0, "Lua audio: '%s'", Scene_Get(sn)->name);
        Audio_Stop(a);
        CHECK(!Audio_IsPlaying(a), "stopped");
        CHECK(Audio_Play(a) && Audio_IsPlaying(a), "played again");
        int late = AddSource("sounds/_tone.wav", true);    // created while playing
        int quiet = AddSource("sounds/_tone.wav", false);
        Script_Update(1.0f/60, false);
        CHECK(Audio_IsPlaying(late) && !Audio_IsPlaying(quiet), "autoplay of new nodes only");
        Scene_Get(late)->alive = false;                     // deleted while playing
        Script_Update(1.0f/60, false);
        CHECK(!Audio_IsPlaying(late), "the sound of a deleted node ends");

        AUDIO_DATA(Scene_Get(quiet))->stream = true;        // streamed
        CHECK(Audio_Play(quiet), "stream");
        for (int i = 0; i < 5; i++) { Script_Update(1.0f/60, false); WaitTime(0.01); }
        CHECK(Audio_IsPlaying(quiet), "streaming");
        double t0 = GetTime();                               // a 0.5 s sound ends; a looping one goes on
        AUDIO_DATA(Scene_Get(a))->loop = true;
        Audio_Play(a);
        while (GetTime() - t0 < 0.9) { Script_Update(1.0f/60, false); WaitTime(0.02); }
        CHECK(!Audio_IsPlaying(quiet), "a stream that is not looping ends");
        CHECK(Audio_IsPlaying(a), "a looping sound goes on");
        Audio_Pause(a);
        CHECK(!Audio_IsPlaying(a), "paused");
        CHECK(Audio_Play(a) && Audio_IsPlaying(a), "resumed");

        Vector3 at = { 100, 0, 0 };
        Audio_SetListener((Vector3){ 0, 0, 0 }, (Vector3){ 0, 0, 1 });
        CHECK(Audio_PlayOneShot("sounds/_tone.wav", 1, 1, &at, 10), "one-shot (out of range: silent but playing)");
        CHECK(!Audio_PlayOneShot("sounds/_missing.wav", 1, 1, NULL, 0), "one-shot of a missing file");
        Script_End();
        CHECK(!Audio_IsPlaying(a) && !Audio_Play(a), "the session's end stops everything");
        CHECK(errors == 0, "%d script errors (%s)", errors, lastErr);
        Audio_Shutdown();
        CHECK(!Audio_Ready(), "device closed");
    }
    remove(Data_Path("sounds/_tone.wav"));
    remove(Data_Path("scripts/_audio_t.lua"));
    return Test_Close("audio_test");
}
