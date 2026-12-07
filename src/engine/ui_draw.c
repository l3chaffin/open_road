// UI layouts: named values, {value} text, themes and drawing with raygui (third_party/raygui).
// Placement and the file format are in ui_layout.c; the play session's open layouts in script_api_ui.c.
#include "internal.h"
#include "raygui.h"

// ----------------------------------------------------------------------------
// Named values. Names starting with $ are the engine's (read from / written to the engine).
// ----------------------------------------------------------------------------
enum { VAR_NUM, VAR_BOOL, VAR_TEXT };
typedef struct UiVar { char name[UI_NAME]; int type; double num; char text[UI_TEXT]; } UiVar;
static UiVar vars[UI_MAX_VARS];
static int varCount = 0;
static double uiStartTime = 0;
static int fullscreenWanted = -1;       // $fullscreen written: applied by Ui_ApplyRequests (outside drawing)

static int VarIndex(const char *name)
{
    for (int i = 0; i < varCount; i++) if (strcmp(vars[i].name, name) == 0) return i;
    return -1;
}
static UiVar *VarSlot(const char *name)
{
    if (!name || !name[0]) return NULL;
    int i = VarIndex(name);
    if (i >= 0) return &vars[i];
    if (varCount >= UI_MAX_VARS) return NULL;
    UiVar *v = &vars[varCount++];
    memset(v, 0, sizeof(*v));
    snprintf(v->name, UI_NAME, "%s", name);
    return v;
}
static bool IsFullscreen(void) { return IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) || IsWindowFullscreen(); }

// Engine values: true if name is one ($volume...), with its number in *out
static bool EngineNum(const char *name, double *out)
{
    if (name[0] != '$') return false;
    if (!strcmp(name, "$fps")) { *out = GetFPS(); return true; }
    if (!strcmp(name, "$time")) { *out = GetTime() - uiStartTime; return true; }
    if (!strcmp(name, "$volume")) { *out = IsAudioDeviceReady() ? GetMasterVolume() : 1.0; return true; }
    if (!strcmp(name, "$fullscreen")) { *out = fullscreenWanted >= 0 ? fullscreenWanted : IsFullscreen(); return true; }
    return false;
}
static bool EngineSet(const char *name, double v)
{
    if (name[0] != '$') return false;
    if (!strcmp(name, "$volume")) { if (IsAudioDeviceReady()) SetMasterVolume((float)Clamp((float)v, 0, 1)); return true; }
    if (!strcmp(name, "$fullscreen")) { fullscreenWanted = v != 0; return true; }
    return !strcmp(name, "$fps") || !strcmp(name, "$time") || !strcmp(name, "$scene");     // read-only
}

void UiVar_SetNum(const char *name, double v)
{
    if (!name || EngineSet(name, v)) return;
    UiVar *s = VarSlot(name);
    if (s) { s->type = VAR_NUM; s->num = v; s->text[0] = 0; }
}
void UiVar_SetBool(const char *name, bool b)
{
    if (!name || EngineSet(name, b)) return;
    UiVar *s = VarSlot(name);
    if (s) { s->type = VAR_BOOL; s->num = b; s->text[0] = 0; }
}
void UiVar_SetText(const char *name, const char *text)
{
    if (!name || (name[0] == '$' && EngineSet(name, atof(text ? text : "0")))) return;
    UiVar *s = VarSlot(name);
    if (s) { s->type = VAR_TEXT; snprintf(s->text, UI_TEXT, "%s", text ? text : ""); s->num = atof(s->text); }
}
bool UiVar_GetNum(const char *name, double *out)
{
    if (!name || !name[0]) return false;
    if (EngineNum(name, out)) return true;
    int i = VarIndex(name);
    if (i < 0) return false;
    if (vars[i].type == VAR_TEXT)
    {
        char *end;
        double d = strtod(vars[i].text, &end);
        if (end == vars[i].text) return false;
        *out = d;
        return true;
    }
    *out = vars[i].num;
    return true;
}
bool UiVar_Has(const char *name)
{
    double d;
    if (!name || !name[0]) return false;
    if (!strcmp(name, "$scene") || EngineNum(name, &d)) return true;
    return VarIndex(name) >= 0;
}
bool UiVar_True(const char *name)
{
    if (!name || !name[0]) return true;
    bool neg = name[0] == '!';
    if (neg) name++;
    bool t = false;
    double d;
    int i = VarIndex(name);
    if (i >= 0 && vars[i].type == VAR_TEXT) t = vars[i].text[0] && strcmp(vars[i].text, "0") && strcmp(vars[i].text, "false");
    else if (UiVar_GetNum(name, &d)) t = d != 0;
    else if (!strcmp(name, "$scene")) t = Scene_Path()[0] != 0;
    return neg ? !t : t;
}
void UiVar_Text(const char *name, const char *fmt, char *out, int size)
{
    if (size <= 0) return;
    out[0] = 0;
    if (!name || !name[0]) return;
    if (!strcmp(name, "$scene")) { snprintf(out, size, "%s", Scene_Path()); return; }
    int i = VarIndex(name);
    double d;
    if (i >= 0 && vars[i].type == VAR_TEXT) { snprintf(out, size, "%s", vars[i].text); return; }
    if (i >= 0 && vars[i].type == VAR_BOOL && !fmt) { snprintf(out, size, "%s", vars[i].num ? "true" : "false"); return; }
    if (!UiVar_GetNum(name, &d)) return;
    if (fmt && fmt[0])
    {
        // one number conversion only (%d and %i take the number rounded)
        const char *pc = strchr(fmt, '%');
        while (pc && pc[1] == '%') pc = strchr(pc + 2, '%');
        const char *conv = pc ? pc + 1 + strspn(pc + 1, "-+ #0123456789.") : NULL;
        if (conv && (*conv == 'd' || *conv == 'i')) snprintf(out, size, fmt, (int)lround(d));
        else if (conv && strchr("fFeEgGaA", *conv) && *conv) snprintf(out, size, fmt, d);
        else snprintf(out, size, "%g", d);
    }
    else if (d == floor(d) && fabs(d) < 1e15) snprintf(out, size, "%.0f", d);
    else snprintf(out, size, "%g", d);
}
int UiVar_Type(const char *name)
{
    if (!name || !name[0]) return UIVAR_NONE;
    if (!strcmp(name, "$scene")) return UIVAR_TEXT;
    if (!strcmp(name, "$fullscreen")) return UIVAR_BOOL;
    double d;
    if (EngineNum(name, &d)) return UIVAR_NUM;
    int i = VarIndex(name);
    if (i < 0) return UIVAR_NONE;
    return vars[i].type == VAR_TEXT ? UIVAR_TEXT : (vars[i].type == VAR_BOOL ? UIVAR_BOOL : UIVAR_NUM);
}

void UiVar_Remove(const char *name)
{
    int i = VarIndex(name);
    if (i < 0) return;
    vars[i] = vars[--varCount];
}
void UiVar_Clear(void) { varCount = 0; uiStartTime = GetTime(); }

// Requests that must not run while drawing (window changes)
void Ui_ApplyRequests(void)
{
    if (fullscreenWanted < 0) return;
    if ((fullscreenWanted != 0) != IsFullscreen() && IsWindowReady()) ToggleBorderlessWindowed();
    fullscreenWanted = -1;
}

// "{name}" and "{name:%.1f}" replaced by values. editor: a missing value stays as {name}
void Ui_FormatText(const char *text, char *out, int size, bool editor)
{
    int n = 0;
    if (size <= 0) return;
    for (const char *s = text; *s && n < size - 1; )
    {
        const char *close = *s == '{' ? strchr(s, '}') : NULL;
        if (!close || close - s > UI_NAME + 24) { out[n++] = *s++; continue; }
        char inside[UI_NAME + 32], name[UI_NAME], fmt[32] = "";
        int len = (int)(close - s - 1);
        memcpy(inside, s + 1, len); inside[len] = 0;
        char *colon = strchr(inside, ':');
        if (colon) { *colon = 0; snprintf(fmt, sizeof(fmt), "%s", colon + 1); }
        snprintf(name, sizeof(name), "%.*s", UI_NAME - 1, inside);
        char val[UI_TEXT];
        if (UiVar_Has(name)) UiVar_Text(name, fmt[0] ? fmt : NULL, val, sizeof(val));
        else if (editor) snprintf(val, sizeof(val), "{%s}", name);
        else val[0] = 0;
        for (const char *v = val; *v && n < size - 1; v++) out[n++] = *v;
        s = close + 1;
    }
    out[n] = 0;
}

// ----------------------------------------------------------------------------
// Fonts and images used by layouts (loaded once)
// ----------------------------------------------------------------------------
#define UI_MAX_CACHE 32
static struct { char path[OBJ_NAME]; Font font; bool ok; } fonts[UI_MAX_CACHE];
static struct { char path[OBJ_NAME]; Texture2D tex; bool ok; } images[UI_MAX_CACHE];
static int fontCount = 0, imageCount = 0;

static Font UiFont(const char *path)
{
    if (!path[0]) return GetFontDefault();
    for (int i = 0; i < fontCount; i++) if (!strcmp(fonts[i].path, path)) return fonts[i].ok ? fonts[i].font : GetFontDefault();
    if (fontCount >= UI_MAX_CACHE) return GetFontDefault();
    int i = fontCount++;
    snprintf(fonts[i].path, OBJ_NAME, "%s", path);
    fonts[i].ok = Data_FileExists(Data_Path(path));
    if (fonts[i].ok)
    {
        fonts[i].font = LoadFontEx(Data_Path(path), 64, NULL, 0);
        fonts[i].ok = fonts[i].font.texture.id > 0;
        if (fonts[i].ok) SetTextureFilter(fonts[i].font.texture, TEXTURE_FILTER_BILINEAR);
        else TraceLog(LOG_WARNING, "UI: cannot load the font %s", path);
    }
    else TraceLog(LOG_WARNING, "UI: font file %s not found", path);
    return fonts[i].ok ? fonts[i].font : GetFontDefault();
}

static const Texture2D *UiImage(const char *path)
{
    if (!path[0]) return NULL;
    for (int i = 0; i < imageCount; i++) if (!strcmp(images[i].path, path)) return images[i].ok ? &images[i].tex : NULL;
    if (imageCount >= UI_MAX_CACHE) return NULL;
    int i = imageCount++;
    snprintf(images[i].path, OBJ_NAME, "%s", path);
    images[i].ok = Data_FileExists(Data_Path(path));
    if (images[i].ok)
    {
        images[i].tex = LoadTexture(Data_Path(path));
        images[i].ok = images[i].tex.id > 0;
        if (images[i].ok) SetTextureFilter(images[i].tex, TEXTURE_FILTER_BILINEAR);
    }
    if (!images[i].ok) TraceLog(LOG_WARNING, "UI: cannot load the image %s", path);
    return images[i].ok ? &images[i].tex : NULL;
}

void Ui_ClearCache(void)
{
    for (int i = 0; i < fontCount; i++) if (fonts[i].ok) UnloadFont(fonts[i].font);
    for (int i = 0; i < imageCount; i++) if (images[i].ok) UnloadTexture(images[i].tex);
    fontCount = imageCount = 0;
}

// ----------------------------------------------------------------------------
// Themes: raygui style colors (0xRRGGBBAA) for border / base / text in each state
// ----------------------------------------------------------------------------
typedef struct Theme { unsigned int c[12], background, line; } Theme;
static const Theme themes[UI_THEME_COUNT] = {
    [UI_THEME_DARK]  = { { 0x878787ff, 0x2c2c2cff, 0xc3c3c3ff,  0xe1e1e1ff, 0x848484ff, 0x181818ff,  0x000000ff, 0xefefefff, 0x202020ff,  0x6a6a6aff, 0x818181ff, 0x606060ff }, 0x212121ff, 0x9d9d9dff },
    [UI_THEME_LIGHT] = { { 0x838383ff, 0xc9c9c9ff, 0x686868ff,  0x5bb2d9ff, 0xc9effeff, 0x6c9bbcff,  0x0492c7ff, 0x97e8ffff, 0x368bafff,  0xb5c1c2ff, 0xe6e9e9ff, 0xaeb7b8ff }, 0xf5f5f5ff, 0x90abb5ff },
    [UI_THEME_AMBER] = { { 0x4a4950ff, 0x2a2a2eff, 0xeae7e1ff,  0xf5b041ff, 0x3a3a3fff, 0xf5b041ff,  0xf5b041ff, 0xf5b041ff, 0x221808ff,  0x333336ff, 0x222224ff, 0x6a6863ff }, 0x1a1a1cff, 0x6a6863ff },
    [UI_THEME_OCEAN] = { { 0x2f7486ff, 0x024658ff, 0x51bfd3ff,  0x82cde0ff, 0x3299b4ff, 0xb6e1eaff,  0xeb7630ff, 0xffbc51ff, 0xd86f36ff,  0x134b5aff, 0x02313dff, 0x17505fff }, 0x0b2b33ff, 0x82cde0ff },
};
static int Ci(unsigned int v) { return (int)v; }
static int CI(Color c) { return ColorToInt(c); }
static Color Theme_Text(const UiLayout *l) { return GetColor(themes[l->theme >= 0 && l->theme < UI_THEME_COUNT ? l->theme : 0].c[2]); }

// Sets raygui's style for a layout drawn at scale s
static void ApplyStyle(const UiLayout *l, float s)
{
    static bool loaded = false;
    if (!loaded) { GuiLoadStyleDefault(); loaded = true; }
    const Theme *t = &themes[l->theme >= 0 && l->theme < UI_THEME_COUNT ? l->theme : 0];
    for (int k = 0; k < 12; k++) GuiSetStyle(DEFAULT, k, Ci(t->c[k]));     // the 12 color properties come first
    if (l->accent.a)
    {
        int a = CI(l->accent);
        GuiSetStyle(DEFAULT, BORDER_COLOR_FOCUSED, a);
        GuiSetStyle(DEFAULT, TEXT_COLOR_FOCUSED, a);
        GuiSetStyle(DEFAULT, BORDER_COLOR_PRESSED, a);
        GuiSetStyle(DEFAULT, BASE_COLOR_PRESSED, a);
    }
    GuiSetStyle(DEFAULT, BACKGROUND_COLOR, Ci(t->background));
    GuiSetStyle(DEFAULT, LINE_COLOR, Ci(t->line));
    int px = (int)fmaxf(1, roundf(s));
    GuiSetStyle(DEFAULT, BORDER_WIDTH, px);
    GuiSetStyle(DEFAULT, TEXT_PADDING, 0);
    GuiSetStyle(DEFAULT, TEXT_ALIGNMENT, TEXT_ALIGN_CENTER);
    GuiSetFont(UiFont(l->font));
    GuiSetStyle(DEFAULT, TEXT_SIZE, (int)fmaxf(6, roundf((l->textSize > 0 ? l->textSize : 20)*s)));
    GuiSetStyle(DEFAULT, TEXT_SPACING, l->font[0] ? 0 : (int)fmaxf(1, roundf(s)));
    GuiSetStyle(DEFAULT, TEXT_ALIGNMENT_VERTICAL, TEXT_ALIGN_MIDDLE);
    GuiSetStyle(DEFAULT, TEXT_LINE_SPACING, (int)roundf((l->textSize > 0 ? l->textSize : 20)*s*1.2f));
    GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_NONE);
    GuiSetStyle(BUTTON, BORDER_WIDTH, 2*px);
    GuiSetStyle(TEXTBOX, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
    GuiSetStyle(TEXTBOX, TEXT_PADDING, 4*px);
    GuiSetStyle(STATUSBAR, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
    GuiSetStyle(STATUSBAR, TEXT_PADDING, 8*px);
    GuiSetStyle(LABEL, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
    GuiSetStyle(SLIDER, SLIDER_WIDTH, 16*px);
    GuiSetStyle(SLIDER, SLIDER_PADDING, px);
    GuiSetStyle(PROGRESSBAR, PROGRESS_PADDING, px);
    GuiSetStyle(CHECKBOX, CHECK_PADDING, 3*px);
    GuiSetStyle(CHECKBOX, TEXT_PADDING, 8*px);
    GuiSetStyle(COMBOBOX, COMBO_BUTTON_WIDTH, (int)roundf(40*s));
    GuiSetStyle(COMBOBOX, COMBO_BUTTON_SPACING, 2*px);
    GuiSetStyle(TOGGLE, GROUP_PADDING, 2*px);
    GuiSetStyle(DROPDOWNBOX, ARROW_PADDING, (int)roundf(16*s));
    GuiSetStyle(DROPDOWNBOX, DROPDOWN_ITEMS_SPACING, 2*px);
    GuiSetStyle(VALUEBOX, SPINNER_BUTTON_WIDTH, (int)roundf(30*s));
    GuiSetStyle(VALUEBOX, SPINNER_BUTTON_SPACING, 2*px);
    GuiSetStyle(VALUEBOX, TEXT_ALIGNMENT, TEXT_ALIGN_CENTER);
    GuiSetStyle(VALUEBOX, TEXT_PADDING, 0);
    GuiSetIconScale((int)fmaxf(1, roundf(s)));
}

// ----------------------------------------------------------------------------
// Drawing
// ----------------------------------------------------------------------------
void UiDrawState_Init(UiDrawState *st)
{
    memset(st, 0, sizeof(*st));
    st->focus = st->openDropdown = st->editing = -1;
}

static const char *ValueKey(const UiWidget *w) { return w->bind[0] ? w->bind : w->name; }

static float GetValue(const UiWidget *w)
{
    double d;
    return UiVar_GetNum(ValueKey(w), &d) ? (float)d : w->value;
}
static int ItemCount(const char *text)
{
    if (!text[0]) return 0;
    int n = 1;
    for (const char *s = text; *s; s++) if (*s == ';') n++;
    return n;
}
// The highest index of a list widget's items
static int ListMax(const char *text) { int n = ItemCount(text) - 1; return n < 0 ? 0 : n; }
static float TextSizeOfWidget(const UiLayout *l, const UiWidget *w) { return (float)(w->textSize > 0 ? w->textSize : (l->textSize > 0 ? l->textSize : 20)); }

static void SetValue(const UiWidget *w, float v, bool flag)
{
    if (flag) UiVar_SetBool(ValueKey(w), v != 0);
    else UiVar_SetNum(ValueKey(w), v);
}

static bool IsFlag(int type) { return type == UI_CHECKBOX || type == UI_TOGGLE; }

// The bound value starts at the widget's value the first time a running layout draws it
static void InitValue(const UiWidget *w)
{
    if (w->type == UI_TEXTBOX) { if (!UiVar_Has(ValueKey(w))) UiVar_SetText(ValueKey(w), w->text); return; }
    if (!UiType_HasValue(w->type) || UiVar_Has(ValueKey(w))) return;
    SetValue(w, w->value, IsFlag(w->type));
}

static float StepOf(const UiWidget *w)
{
    if (w->step > 0) return w->step;
    if (w->type == UI_SPINNER) return 1;
    return (w->max - w->min)/20.0f;
}

// Changes a focused widget with left/right (dir -1 / +1); true if its value changed
static bool NudgeValue(const UiWidget *w, const char *text, int dir)
{
    float v = GetValue(w), nv = v;
    switch (w->type)
    {
        case UI_SLIDER: nv = Clamp(v + dir*StepOf(w), fminf(w->min, w->max), fmaxf(w->min, w->max)); break;
        case UI_SPINNER: nv = Clamp(roundf(v) + dir*fmaxf(1, roundf(StepOf(w))), w->min, w->max); break;
        case UI_COMBO: case UI_DROPDOWN: case UI_TOGGLE_GROUP:
        {
            int n = ListMax(text) + 1;
            if (n <= 0) return false;
            nv = (float)((((int)v + dir) % n + n) % n);
            break;
        }
        case UI_CHECKBOX: case UI_TOGGLE: nv = v != 0 ? 0 : 1; break;
        default: return false;
    }
    if (nv == v) return false;
    SetValue(w, nv, IsFlag(w->type));
    return true;
}

static void AddEvent(UiEvent *ev, int maxEv, int *n, int widget, bool changed)
{
    if (*n < maxEv) ev[(*n)++] = (UiEvent){ widget, changed };
}

static bool PadPressed(int button)
{
    for (int p = 0; p < 4; p++) if (IsGamepadAvailable(p) && IsGamepadButtonPressed(p, button)) return true;
    return false;
}
static Vector2 PadStick(void)
{
    for (int p = 0; p < 4; p++)
        if (IsGamepadAvailable(p))
        {
            Vector2 v = { GetGamepadAxisMovement(p, GAMEPAD_AXIS_LEFT_X), GetGamepadAxisMovement(p, GAMEPAD_AXIS_LEFT_Y) };
            if (fabsf(v.x) > 0.5f || fabsf(v.y) > 0.5f) return v;
        }
    return (Vector2){ 0 };
}

// Keyboard / gamepad: focus moves, presses and value changes; returns whether `back` was pressed
static bool Navigate(const UiLayout *l, UiDrawState *st, const bool *shown, const bool *enabled, UiEvent *ev, int maxEv, int *nev)
{
    if (st->editing >= 0) return false;
    Vector2 stick = PadStick();
    int sy = stick.y < -0.5f ? -1 : (stick.y > 0.5f ? 1 : 0), sx = stick.x < -0.5f ? -1 : (stick.x > 0.5f ? 1 : 0);
    int psy = st->lastStick.y < -0.5f ? -1 : (st->lastStick.y > 0.5f ? 1 : 0), psx = st->lastStick.x < -0.5f ? -1 : (st->lastStick.x > 0.5f ? 1 : 0);
    st->lastStick = stick;
    int vert = 0, horz = 0;
    if (IsKeyPressed(KEY_UP) || IsKeyPressedRepeat(KEY_UP) || IsKeyPressed(KEY_W) || PadPressed(GAMEPAD_BUTTON_LEFT_FACE_UP) || (sy < 0 && psy >= 0)) vert = -1;
    if (IsKeyPressed(KEY_DOWN) || IsKeyPressedRepeat(KEY_DOWN) || IsKeyPressed(KEY_S) || PadPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) || (sy > 0 && psy <= 0)) vert = 1;
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT) || IsKeyPressed(KEY_A) || PadPressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT) || (sx < 0 && psx >= 0)) horz = -1;
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT) || IsKeyPressed(KEY_D) || PadPressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT) || (sx > 0 && psx <= 0)) horz = 1;
    bool accept = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE) || PadPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
    bool back = IsKeyPressed(KEY_ESCAPE) || PadPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);

    int list[UI_MAX_WIDGETS], n = 0, at = -1;
    for (int i = 0; i < l->widgetCount; i++)
        if (shown[i] && enabled[i] && UiType_Focusable(l->widgets[i].type)) { if (i == st->focus) at = n; list[n++] = i; }
    if (n == 0) { st->focus = -1; return back; }
    if (vert || horz || accept) st->navUsed = true;
    if (vert)
    {
        if (at < 0) at = vert > 0 ? 0 : n - 1;
        else at = (at + vert + n) % n;
        st->focus = list[at];
        st->openDropdown = -1;
        return back;
    }
    if (at < 0) { if (horz || accept) st->focus = list[0]; return back; }
    int f = st->focus;
    const UiWidget *w = &l->widgets[f];
    char text[UI_TEXT];
    Ui_FormatText(w->text, text, sizeof(text), false);
    if (horz && w->type != UI_BUTTON && w->type != UI_LABEL_BUTTON && w->type != UI_TEXTBOX && !IsFlag(w->type))
    {
        if (NudgeValue(w, text, horz)) AddEvent(ev, maxEv, nev, f, true);
    }
    else if (accept)
    {
        if (w->type == UI_BUTTON || w->type == UI_LABEL_BUTTON) AddEvent(ev, maxEv, nev, f, false);
        else if (w->type == UI_TEXTBOX) { st->editing = f; UiVar_Text(ValueKey(w), NULL, st->editBuf, sizeof(st->editBuf)); }
        else if (w->type == UI_SLIDER || w->type == UI_SPINNER) { }
        else if (NudgeValue(w, text, 1)) AddEvent(ev, maxEv, nev, f, true);
    }
    return back;
}

// The text of a widget split at the first ';' (slider and progress bar: left and right labels)
static void SplitText(const char *t, char *a, char *b, int size)
{
    const char *semi = strchr(t, ';');
    if (!semi) { snprintf(a, size, "%s", t); b[0] = 0; return; }
    int n = (int)(semi - t);
    if (n > size - 1) n = size - 1;
    memcpy(a, t, n); a[n] = 0;
    snprintf(b, size, "%s", semi + 1);
}

static void DrawMeter(const UiWidget *w, Rectangle r, float s, const char *text, const UiLayout *l, int textSize)
{
    float v = GetValue(w), range = w->max - w->min;
    float k = range != 0 ? Clamp((v - w->min)/range, 0, 1) : 0;
    float rad = fminf(w->radius*s, fminf(r.width, r.height)*0.5f);
    float rr = rad > 0 ? rad/(fminf(r.width, r.height)*0.5f) : 0;
    if (w->color2.a) DrawRectangleRounded(r, rr, 6, w->color2);
    Rectangle f = r;
    if (r.height > r.width) { f.height = r.height*k; f.y = r.y + r.height - f.height; }
    else f.width = r.width*k;
    if (k > 0 && w->color.a) DrawRectangleRounded(f, rr*fminf(1, fminf(r.width, r.height)/fmaxf(1, fminf(f.width, f.height))), 6, w->color);
    if (text[0])
    {
        GuiSetStyle(DEFAULT, TEXT_SIZE, textSize);
        int old = GuiGetStyle(LABEL, TEXT_ALIGNMENT);
        GuiSetStyle(LABEL, TEXT_ALIGNMENT, w->align);
        GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, CI(Theme_Text(l)));
        GuiLabel((Rectangle){ r.x + 4*s, r.y, r.width - 8*s, r.height }, text);
        GuiSetStyle(LABEL, TEXT_ALIGNMENT, old);
    }
}

int UiLayout_Draw(const UiLayout *l, Rectangle view, UiDrawState *st, int flags, UiEvent *ev, int maxEv, bool *backOut)
{
    static Rectangle rects[UI_MAX_WIDGETS];
    static bool shown[UI_MAX_WIDGETS], enabled[UI_MAX_WIDGETS];
    bool editor = (flags & UI_DRAW_EDITOR) != 0, locked = (flags & UI_DRAW_LOCKED) != 0;
    int nev = 0;
    if (backOut) *backOut = false;
    UiLayout_Rects(l, view, !editor, rects, shown);
    float s = UiLayout_Scale(l, view.width, view.height);
    if (st->focus >= l->widgetCount) st->focus = -1;
    if (st->openDropdown >= l->widgetCount) st->openDropdown = -1;
    if (st->editing >= l->widgetCount) st->editing = -1;
    for (int i = 0; i < l->widgetCount; i++)
    {
        const UiWidget *w = &l->widgets[i];
        int p = w->parent;
        enabled[i] = !w->disabled && (editor || !w->enabledIf[0] || UiVar_True(w->enabledIf)) && (p < 0 || enabled[p]);
        if (!editor && shown[i]) InitValue(w);
    }
    if (st->focus >= 0 && (!shown[st->focus] || !enabled[st->focus])) st->focus = -1;
    Vector2 mouse = GetMousePosition();
    if (Vector2Distance(mouse, st->lastMouse) > 2) st->navUsed = false;
    st->lastMouse = mouse;
    if (!locked && (flags & UI_DRAW_NAV))
    {
        bool back = Navigate(l, st, shown, enabled, ev, maxEv, &nev);
        if (backOut) *backOut = back;
    }

    if (l->backdrop.a) DrawRectangleRec(view, l->backdrop);
    ApplyStyle(l, s);
    if (locked) GuiLock(); else GuiUnlock();
    int defaultSize = GuiGetStyle(DEFAULT, TEXT_SIZE);
    int drawDropdown = -1;
    for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < l->widgetCount; i++)
    {
        if (!shown[i]) continue;
        if (pass == 0 && i == st->openDropdown) { drawDropdown = i; continue; }     // drawn last, over the rest
        if (pass == 1 && i != drawDropdown) continue;
        const UiWidget *w = &l->widgets[i];
        Rectangle r = rects[i];
        char text[UI_TEXT];
        Ui_FormatText(w->text, text, sizeof(text), editor);
        int ts = w->textSize > 0 ? (int)fmaxf(6, roundf(w->textSize*s)) : defaultSize;
        GuiSetStyle(DEFAULT, TEXT_SIZE, ts);
        bool focusDrawn = st->navUsed && st->focus == i && !locked;
        GuiSetState(!enabled[i] ? STATE_DISABLED : (focusDrawn ? STATE_FOCUSED : STATE_NORMAL));
        int align = w->align < 0 || w->align > 2 ? 1 : w->align;
        switch (w->type)
        {
            case UI_BOX: break;
            case UI_PANEL:
                if (w->text[0])
                {
                    float bar = roundf((TextSizeOfWidget(l, w) + 12)*s);
                    GuiPanel((Rectangle){ r.x, r.y + bar - 1, r.width, r.height - bar + 1 }, NULL);
                    GuiStatusBar((Rectangle){ r.x, r.y, r.width, bar }, text);
                }
                else GuiPanel(r, NULL);
                break;
            case UI_GROUP: GuiGroupBox(r, text); break;
            case UI_LABEL:
            {
                int oldC = GuiGetStyle(LABEL, TEXT_COLOR_NORMAL);
                GuiSetStyle(LABEL, TEXT_ALIGNMENT, align);
                if (w->color.a) GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, CI(w->color));
                GuiLabel(r, text);
                GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, oldC);
                GuiSetStyle(LABEL, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
                break;
            }
            case UI_BUTTON:
                GuiSetStyle(BUTTON, TEXT_ALIGNMENT, align);
                if (GuiButton(r, text)) AddEvent(ev, maxEv, &nev, i, false);
                break;
            case UI_LABEL_BUTTON:
            {
                int oldC = GuiGetStyle(LABEL, TEXT_COLOR_NORMAL);
                GuiSetStyle(LABEL, TEXT_ALIGNMENT, align);
                if (w->color.a) GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, CI(w->color));
                if (GuiLabelButton(r, text)) AddEvent(ev, maxEv, &nev, i, false);
                GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, oldC);
                GuiSetStyle(LABEL, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
                break;
            }
            case UI_TOGGLE: case UI_CHECKBOX:
            {
                bool v = GetValue(w) != 0, before = v;
                if (w->type == UI_TOGGLE) GuiToggle(r, text, &v);
                else GuiCheckBox((Rectangle){ r.x, r.y, r.height, r.height }, text, &v);
                if (v != before && !locked) { SetValue(w, v, true); AddEvent(ev, maxEv, &nev, i, true); }
                break;
            }
            case UI_TOGGLE_GROUP:
            {
                int n = ItemCount(text);
                if (n <= 0) break;
                float pad = (float)GuiGetStyle(TOGGLE, GROUP_PADDING);
                Rectangle one = { r.x, r.y, (r.width - pad*(n - 1))/n, r.height };
                int v = (int)GetValue(w), before = v;
                GuiToggleGroup(one, text, &v);
                if (v != before && !locked) { SetValue(w, (float)v, false); AddEvent(ev, maxEv, &nev, i, true); }
                break;
            }
            case UI_SLIDER: case UI_PROGRESS:
            {
                char left[UI_TEXT], right[UI_TEXT];
                SplitText(text, left, right, sizeof(left));
                float v = GetValue(w), before = v;
                if (w->type == UI_SLIDER) GuiSliderBar(r, left[0] ? left : NULL, right[0] ? right : NULL, &v, w->min, w->max);
                else GuiProgressBar(r, left[0] ? left : NULL, right[0] ? right : NULL, &v, w->min, w->max);
                if (w->type == UI_SLIDER && v != before && !locked) { SetValue(w, v, false); AddEvent(ev, maxEv, &nev, i, true); }
                break;
            }
            case UI_COMBO:
            {
                int v = (int)GetValue(w), before = v;
                GuiComboBox(r, text, &v);
                if (v != before && !locked) { SetValue(w, (float)v, false); AddEvent(ev, maxEv, &nev, i, true); }
                break;
            }
            case UI_DROPDOWN:
            {
                int v = (int)GetValue(w), before = v;
                bool open = st->openDropdown == i;
                if (GuiDropdownBox(r, text, &v, open) && !locked)
                {
                    st->openDropdown = open ? -1 : i;
                    if (open && v != before) { SetValue(w, (float)v, false); AddEvent(ev, maxEv, &nev, i, true); }
                }
                break;
            }
            case UI_SPINNER:
            {
                int v = (int)roundf(GetValue(w)), before = v;
                GuiSpinner(r, NULL, &v, (int)w->min, (int)w->max, false);
                if (v != before && !locked) { SetValue(w, (float)v, false); AddEvent(ev, maxEv, &nev, i, true); }
                if (text[0])        // a label to the left, as raygui draws the slider's
                {
                    float tw = (float)MeasureTextEx(GuiGetFont(), text, (float)ts, (float)GuiGetStyle(DEFAULT, TEXT_SPACING)).x;
                    GuiLabel((Rectangle){ r.x - tw - 8*s, r.y, tw + 4, r.height }, text);
                }
                break;
            }
            case UI_TEXTBOX:
            {
                bool edit = st->editing == i && !locked;
                char shownText[UI_TEXT];
                if (edit) { if (GuiTextBox(r, st->editBuf, sizeof(st->editBuf), true)) { UiVar_SetText(ValueKey(w), st->editBuf); st->editing = -1; AddEvent(ev, maxEv, &nev, i, true); } break; }
                if (editor || !UiVar_Has(ValueKey(w))) snprintf(shownText, sizeof(shownText), "%s", text);
                else UiVar_Text(ValueKey(w), NULL, shownText, sizeof(shownText));
                if (GuiTextBox(r, shownText, sizeof(shownText), false) && !locked)
                {
                    st->editing = i;
                    snprintf(st->editBuf, sizeof(st->editBuf), "%s", shownText);
                }
                break;
            }
            case UI_LINE: GuiLine(r, text[0] ? text : NULL); break;
            case UI_STATUS: GuiStatusBar(r, text); break;
            case UI_RECT:
            {
                float rad = fminf(w->radius*s, fminf(r.width, r.height)*0.5f);
                float rr = rad > 0 ? rad/(fminf(r.width, r.height)*0.5f) : 0;
                if (w->color.a) DrawRectangleRounded(r, rr, 6, w->color);
                if (w->color2.a) DrawRectangleRoundedLinesEx(r, rr, 6, fmaxf(1, roundf(s)), w->color2);
                if (text[0])
                {
                    GuiSetStyle(LABEL, TEXT_ALIGNMENT, align);
                    GuiLabel((Rectangle){ r.x + 6*s, r.y, r.width - 12*s, r.height }, text);
                    GuiSetStyle(LABEL, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
                }
                break;
            }
            case UI_METER:
            {
                int oldC = GuiGetStyle(LABEL, TEXT_COLOR_NORMAL);
                DrawMeter(w, r, s, text, l, ts);
                GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, oldC);
                break;
            }
            case UI_IMAGE:
            {
                const Texture2D *t = UiImage(w->image);
                if (t) DrawTexturePro(*t, (Rectangle){ 0, 0, (float)t->width, (float)t->height }, r, (Vector2){ 0 }, 0, w->color.a ? w->color : WHITE);
                else if (editor)
                {
                    DrawRectangleLinesEx(r, 1, Fade(Theme_Text(l), 0.6f));
                    DrawLineV((Vector2){ r.x, r.y }, (Vector2){ r.x + r.width, r.y + r.height }, Fade(Theme_Text(l), 0.4f));
                    DrawLineV((Vector2){ r.x + r.width, r.y }, (Vector2){ r.x, r.y + r.height }, Fade(Theme_Text(l), 0.4f));
                }
                break;
            }
            default: break;
        }
        GuiSetState(STATE_NORMAL);
    }
    GuiSetStyle(DEFAULT, TEXT_SIZE, defaultSize);
    GuiUnlock();
    // a click outside an open dropdown closes it
    if (st->openDropdown >= 0 && !locked && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !CheckCollisionPointRec(mouse, rects[st->openDropdown]))
    {
        int n = ItemCount(l->widgets[st->openDropdown].text);
        Rectangle all = rects[st->openDropdown];
        all.height *= (float)(n + 1);
        if (!CheckCollisionPointRec(mouse, all)) st->openDropdown = -1;
    }
    return nev;
}
