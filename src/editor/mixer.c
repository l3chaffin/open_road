// Editor: the Audio tab, a mixer for the project's audio buses (project.ini [audio]). Changes are
// heard at once (also while playing in the viewport); Save writes them to project.ini.
#include "editor.h"
#include <ctype.h>

#define MX_ROW_LEFT 236.0f       // the bus column
#define MX_CARD_W   196.0f       // one effect
#define MX_ROW_H    27.0f

static char savedText[4096];     // the buses as project.ini has them
static bool savedReady;
static char playText[4096];      // the buses when play started: put back when it stops
static char newName[OBJ_NAME];
static float scroll;
static int pendingRemoveBus = -1, pendingRemoveFx[2] = { -1, -1 };

static void Current(char *buf, int size) { Audio_BusesToText(buf, size); }

static void Snapshot(void)
{
    if (savedReady) return;
    Current(savedText, sizeof(savedText));
    savedReady = true;
}

bool Mixer_Dirty(void)
{
    if (!savedReady) return false;
    char now[4096];
    Current(now, sizeof(now));
    return strcmp(now, savedText) != 0;
}

void Mixer_PlayBegin(void) { Snapshot(); Current(playText, sizeof(playText)); }
void Mixer_PlayEnd(void) { Audio_SetBuses(playText); }

// Removing compacts every bus's effects (and the bus list): rebuilt from the text
static void Rebuild(void)
{
    char now[4096];
    Current(now, sizeof(now));
    Audio_SetBuses(now);
}

// project.ini with its [audio] section's key lines replaced by text (comments in it are kept)
static char *ReplaceSection(const char *ini, const char *text)
{
    size_t cap = strlen(ini) + strlen(text) + 64;
    char *out = (char *)MemAlloc((unsigned)cap);
    if (!out) return NULL;
    size_t n = 0;
    int blanks = 0;             // blank lines in [audio], written after the buses
    bool inAudio = false, sawAudio = false;
    #define PUT(s, len) do { memcpy(out + n, s, len); n += len; } while (0)
    #define ENDLINE() do { if (n > 0 && out[n - 1] != '\n') PUT("\n", 1); } while (0)
    #define FLUSH() do { for (; blanks > 0; blanks--) PUT("\n", 1); } while (0)
    for (const char *s = ini; *s; )
    {
        const char *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) + 1 : strlen(s);
        const char *t = s;
        while (t < s + len && (*t == ' ' || *t == '\t')) t++;
        bool blank = t >= s + len || *t == '\r' || *t == '\n';
        if (!blank && *t == '[')
        {
            if (inAudio) { ENDLINE(); PUT(text, strlen(text)); FLUSH(); }
            inAudio = strncmp(t, "[audio]", 7) == 0;
            sawAudio |= inAudio;
            PUT(s, len);
        }
        else if (inAudio && blank) blanks++;
        else if (inAudio && *t == '#') { FLUSH(); PUT(s, len); }
        else if (!inAudio) PUT(s, len);
        s += len;               // (a bus line of [audio] is dropped: the new ones replace it)
    }
    ENDLINE();
    if (inAudio) { PUT(text, strlen(text)); FLUSH(); }
    else if (!sawAudio) { PUT("\n[audio]\n", 9); PUT(text, strlen(text)); }
    #undef PUT
    #undef ENDLINE
    #undef FLUSH
    out[n] = 0;
    return out;
}

bool Mixer_Save(void)
{
    char now[4096];
    Current(now, sizeof(now));
    const char *path = Data_Path(PROJECT_FILE);
    char *ini = FileExists(path) ? LoadFileText(path) : NULL;
    char *out = ReplaceSection(ini ? ini : "", now);
    if (ini) UnloadFileText(ini);
    bool ok = out && SaveFileText(path, out);
    MemFree(out);
    if (!ok) { Log(LOG_ERR_C, "Could not write %s", PROJECT_FILE); return false; }
    snprintf(savedText, sizeof(savedText), "%s", now);
    savedReady = true;
    Audio_SetBuses(now);         // the definitions match the file (a project reload gives the same)
    Log(LOG_OK_C, "Saved the audio buses to %s [audio].", PROJECT_FILE);
    return true;
}

static void Revert(void)
{
    Audio_SetBuses(savedText);
    Log(LOG_INFO_C, "Audio buses put back as %s has them.", PROJECT_FILE);
}

static bool ValidName(const char *n)
{
    if (!n[0]) return false;
    for (const char *c = n; *c; c++) if (!(isalnum((unsigned char)*c) || *c == '_' || *c == '-')) return false;
    return true;
}

static void AddBus(void)
{
    if (!ValidName(newName)) { Log(LOG_WARN_C, "A bus name is letters, digits, _ or - (no spaces)."); return; }
    if (Audio_BusIndex(newName) >= 0) { Log(LOG_WARN_C, "There is a bus named '%s' already.", newName); return; }
    if (Audio_AddBus(newName, 0) < 0) { Log(LOG_WARN_C, "At most %d buses.", AUDIO_MAX_BUSES); return; }
    newName[0] = 0;
}

static void Meter(Rectangle r, float level)
{
    UI_RoundRect(r, 3, COL_FIELD);
    float l = Clamp(level, 0, 1.25f)/1.25f;
    Color c = level >= 1 ? (Color){ 240, 100, 100, 255 } : level >= 0.7f ? COL_ACCENT : (Color){ 130, 210, 120, 255 };
    if (l > 0.002f) UI_RoundRect((Rectangle){ r.x, r.y, r.width*l, r.height }, 3, c);
    DrawRectangle((int)(r.x + r.width/1.25f), (int)r.y - 1, 1, (int)r.height + 2, COL_DIM);   // 1.0: full scale
}

// One effect card; returns its height
static float EffectCard(int b, int slot, float x, float y)
{
    int type = Audio_EffectType(b, slot);
    int np = 0;
    while (np < AUDIO_EFFECT_PARAMS && Audio_EffectParamName(type, np)) np++;
    float h = 30 + np*MX_ROW_H;
    Rectangle card = { x, y, MX_CARD_W - 8, h };
    UI_RoundRect(card, 5, COL_PANEL2);
    bool on = !Audio_EffectBypassed(b, slot);
    UI_Text(Audio_EffectNames[type], x + 10, y + 6, 15, on ? COL_TEXT : COL_DIM);
    Rectangle onBtn = { x + card.width - 66, y + 4, 36, 20 }, xBtn = { x + card.width - 26, y + 4, 20, 20 };
    if (UI_Button(UID(0x7C, 0x100 + b*16 + slot), onBtn, on ? "On" : "Off", on)) Audio_SetEffectBypass(b, slot, on);
    if (UI_Hover(onBtn)) Tooltip(on ? "On: click to bypass (hear the bus without it)" : "Bypassed: click to turn it on", (Vector2){ onBtn.x, onBtn.y + 24 });
    if (UI_Button(UID(0x7C, 0x200 + b*16 + slot), xBtn, "x", false)) { pendingRemoveFx[0] = b; pendingRemoveFx[1] = slot; }
    if (UI_Hover(xBtn)) Tooltip("Remove the effect", (Vector2){ xBtn.x, xBtn.y + 24 });
    for (int p = 0; p < np; p++)
    {
        const char *name = Audio_EffectParamName(type, p);
        float def, mn, mx;
        Audio_EffectParamInfo(type, p, &def, &mn, &mx);
        float v = Audio_EffectParam(b, slot, name), ry = y + 30 + p*MX_ROW_H;
        UI_TextIn(name, (Rectangle){ x + 10, ry, 76, 22 }, 13, fabsf(v - def) > 1e-5f ? COL_TEXT : COL_DIM, 0);
        float step = (mx - mn) > 100 ? 10 : (mx - mn) > 10 ? 0.5f : 0.01f;
        if (UI_FloatField(UID(0x7C, 0x400 + (b*16 + slot)*8 + p), (Rectangle){ x + 88, ry, card.width - 96, 22 }, &v, step, mn, mx, (Color){ 0 }, NULL))
            Audio_SetEffectParam(b, slot, name, v);
    }
    return h;
}

void DrawMixer(Rectangle r)
{
    Snapshot();
    // results of last frame's menus and buttons
    for (int b = 0; b < Audio_BusCount(); b++)
    {
        int m = UI_MenuResult(UID(0x7C, 0x800 + b));
        if (m >= 0 && Audio_AddEffect(b, m + 1) < 0) Log(LOG_WARN_C, "A bus runs at most %d effects.", AUDIO_MAX_EFFECTS);
    }
    if (pendingRemoveFx[0] >= 0) { Audio_RemoveEffect(pendingRemoveFx[0], pendingRemoveFx[1]); pendingRemoveFx[0] = -1; Rebuild(); }
    if (pendingRemoveBus > 0)
    {
        const char *gone = Audio_BusName(pendingRemoveBus);
        char name[32];
        snprintf(name, sizeof(name), "%s", gone ? gone : "");
        for (int b = 1; b < Audio_BusCount(); b++)          // its children move up to its parent
            if (Audio_BusParent(b) == pendingRemoveBus) Audio_SetBusParent(b, Audio_BusParent(pendingRemoveBus) < 0 ? 0 : Audio_BusParent(pendingRemoveBus));
        char now[4096], keep[4096] = "";
        Current(now, sizeof(now));
        size_t nl = strlen(name);
        for (char *s = now; s && *s; )                      // every line but the bus's own
        {
            char *e = strchr(s, '\n');
            if (e) *e = 0;
            if (!(strncmp(s, name, nl) == 0 && s[nl] == ' ')) { strncat(keep, s, sizeof(keep) - strlen(keep) - 2); strcat(keep, "\n"); }
            s = e ? e + 1 : NULL;
        }
        Audio_SetBuses(keep);
        Log(LOG_INFO_C, "Removed the bus '%s' (its sounds now play on master).", name);
        pendingRemoveBus = -1;
    }

    // toolbar
    float x = r.x + 8, y = r.y + 6, h = 26;
    bool dirty = Mixer_Dirty();
    if (UI_TextField(UID(0x7C, 1), (Rectangle){ x, y, 150, h }, newName, sizeof(newName), "new bus name")) AddBus();
    x += 154;
    if (UI_Button(UID(0x7C, 2), (Rectangle){ x, y, 64, h }, "+ Bus", false)) AddBus();
    x += 76;
    if (UI_Button(UID(0x7C, 3), (Rectangle){ x, y, 56, h }, "Save", dirty)) Mixer_Save();
    if (UI_Hover((Rectangle){ x, y, 56, h })) Tooltip("Write the buses to project.ini [audio] (Ctrl+Shift+S saves everything)", (Vector2){ x, y + h + 4 });
    x += 60;
    if (UI_Button(UID(0x7C, 4), (Rectangle){ x, y, 64, h }, "Revert", false) && dirty) Revert();
    if (UI_Hover((Rectangle){ x, y, 64, h })) Tooltip("Put the buses back as project.ini has them", (Vector2){ x, y + h + 4 });
    x += 76;
    const char *note = !Audio_Ready() ? "No audio device: nothing is heard, but buses can still be edited."
                     : playing ? "Playing: changes are heard now and undone when play stops."
                     : dirty ? "Unsaved: changes are heard at once; Save writes them to project.ini."
                     : "Every sound plays through a bus (AudioSource Bus, or the bus argument of audio.play_sound).";
    UI_TextIn(note, (Rectangle){ x, y, r.x + r.width - x - 8, h }, 13, dirty && !playing ? COL_ACCENT : COL_DIM, 0);

    // one row per bus
    Rectangle area = { r.x, y + h + 8, r.width, r.y + r.height - (y + h + 8) };
    if (UI_Hover(area) && !UI_PopupOpen()) scroll -= GetMouseWheelMove()*40;
    UI_PushClip(area);
    float cy = area.y - scroll;
    static const char *busNames[AUDIO_MAX_BUSES];
    int nb = Audio_BusCount();
    for (int b = 0; b < nb; b++) busNames[b] = Audio_BusName(b);
    for (int b = 0; b < nb; b++)
    {
        float x0 = r.x + 10, rowTop = cy;
        // the bus column
        UI_TextIn(busNames[b], (Rectangle){ x0, cy, 90, 24 }, 16, b == 0 ? COL_ACCENT : COL_TEXT, 0);
        if (b > 0)
        {
            Rectangle xBtn = { x0 + MX_ROW_LEFT - 34, cy, 22, 22 };
            if (UI_Button(UID(0x7C, 0x20 + b), xBtn, "x", false)) pendingRemoveBus = b;
            if (UI_Hover(xBtn)) Tooltip("Remove the bus", (Vector2){ xBtn.x, xBtn.y + 26 });
        }
        float ly = cy + 28;
        UI_TextIn("Into", (Rectangle){ x0, ly, 56, 22 }, 13, COL_DIM, 0);
        if (b == 0) UI_TextIn("the speakers", (Rectangle){ x0 + 58, ly, MX_ROW_LEFT - 70, 22 }, 14, COL_DIM, 0);
        else
        {
            int parent = Audio_BusParent(b);
            if (UI_EnumField(UID(0x7C, 0x40 + b), (Rectangle){ x0 + 58, ly, MX_ROW_LEFT - 70, 22 }, &parent, busNames, nb))
                if (!Audio_SetBusParent(b, parent)) Log(LOG_WARN_C, "'%s' cannot feed '%s': that would make a loop.", busNames[b], busNames[parent]);
        }
        ly += MX_ROW_H;
        UI_TextIn("Volume", (Rectangle){ x0, ly, 56, 22 }, 13, COL_DIM, 0);
        float vol = Audio_BusVolume(b);
        if (UI_FloatField(UID(0x7C, 0x60 + b), (Rectangle){ x0 + 58, ly, MX_ROW_LEFT - 132, 22 }, &vol, 0.01f, 0, 4, (Color){ 0 }, NULL)) Audio_SetBusVolume(b, vol, 0);
        bool muted = Audio_BusMuted(b);
        if (UI_Button(UID(0x7C, 0x80 + b), (Rectangle){ x0 + MX_ROW_LEFT - 70, ly, 58, 22 }, "Mute", muted)) Audio_SetBusMuted(b, !muted);
        Rectangle meter = { x0 + 96, cy + 8, MX_ROW_LEFT - 96 - (b > 0 ? 44 : 12), 8 };   // beside the name
        Meter(meter, Audio_BusLevel(b));
        if (UI_Hover((Rectangle){ meter.x, cy, meter.width, 24 })) Tooltip("Level going out of the bus (the line is full scale)", (Vector2){ meter.x, cy + 26 });
        float rowH = ly + 22 - rowTop;
        // its effects, in the order they run
        float fx = x0 + MX_ROW_LEFT + 8;
        int count = 0;
        for (int s = 0; s < AUDIO_MAX_EFFECTS; s++)
        {
            if (Audio_EffectType(b, s) == AUDIO_FX_NONE) continue;
            if (count > 0) DrawTriangle((Vector2){ fx - 7, cy + 10 }, (Vector2){ fx - 7, cy + 20 }, (Vector2){ fx - 2, cy + 15 }, COL_DIM);
            float eh = EffectCard(b, s, fx, cy);
            if (eh > rowH) rowH = eh;
            fx += MX_CARD_W;
            count++;
        }
        if (count < AUDIO_MAX_EFFECTS)
        {
            Rectangle add = { fx, cy, 100, 26 };
            if (UI_Button(UID(0x7C, 0xA0 + b), add, "+ Effect", false))
                UI_OpenMenu(UID(0x7C, 0x800 + b), (Vector2){ add.x, add.y + add.height + 2 }, Audio_EffectNames + 1, AUDIO_FX_TYPES - 1);
            if (count == 0) UI_TextIn("No effects: sounds pass through as they are.", (Rectangle){ fx + 110, cy, 320, 26 }, 13, COL_DIM, 0);
        }
        cy += rowH + 10;
        DrawRectangle((int)r.x + 8, (int)cy - 5, (int)r.width - 16, 1, COL_BORDER);
    }
    UI_PopClip();
    float content = cy + scroll - area.y, maxScroll = fmaxf(0, content - area.height);
    scroll = Clamp(scroll, 0, maxScroll);
}
