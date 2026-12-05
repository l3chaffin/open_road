// Input: keys, mouse buttons and gamepads by name, and named actions bound to them
#include "engine.h"

static const struct { const char *name; int key, key2; } keyNames[] = {
    { "space", KEY_SPACE, 0 }, { "enter", KEY_ENTER, KEY_KP_ENTER }, { "tab", KEY_TAB, 0 }, { "backspace", KEY_BACKSPACE, 0 },
    { "escape", KEY_ESCAPE, 0 }, { "shift", KEY_LEFT_SHIFT, KEY_RIGHT_SHIFT }, { "ctrl", KEY_LEFT_CONTROL, KEY_RIGHT_CONTROL },
    { "alt", KEY_LEFT_ALT, KEY_RIGHT_ALT }, { "up", KEY_UP, 0 }, { "down", KEY_DOWN, 0 }, { "left", KEY_LEFT, 0 },
    { "right", KEY_RIGHT, 0 }, { "insert", KEY_INSERT, 0 }, { "delete", KEY_DELETE, 0 }, { "home", KEY_HOME, 0 },
    { "end", KEY_END, 0 }, { "page_up", KEY_PAGE_UP, 0 }, { "page_down", KEY_PAGE_DOWN, 0 }, { "minus", KEY_MINUS, 0 },
    { "equal", KEY_EQUAL, 0 }, { "comma", KEY_COMMA, 0 }, { "period", KEY_PERIOD, 0 }, { "slash", KEY_SLASH, 0 },
    { "semicolon", KEY_SEMICOLON, 0 }, { "apostrophe", KEY_APOSTROPHE, 0 }, { "grave", KEY_GRAVE, 0 },
    { "backslash", KEY_BACKSLASH, 0 }, { "left_bracket", KEY_LEFT_BRACKET, 0 }, { "right_bracket", KEY_RIGHT_BRACKET, 0 },
};

static const struct { const char *name; int button; } mouseNames[] = {
    { "left", MOUSE_BUTTON_LEFT }, { "right", MOUSE_BUTTON_RIGHT }, { "middle", MOUSE_BUTTON_MIDDLE },
    { "back", MOUSE_BUTTON_BACK }, { "forward", MOUSE_BUTTON_FORWARD },
};

static const struct { const char *name; int button; } padNames[] = {
    { "a", GAMEPAD_BUTTON_RIGHT_FACE_DOWN }, { "b", GAMEPAD_BUTTON_RIGHT_FACE_RIGHT }, { "x", GAMEPAD_BUTTON_RIGHT_FACE_LEFT },
    { "y", GAMEPAD_BUTTON_RIGHT_FACE_UP }, { "lb", GAMEPAD_BUTTON_LEFT_TRIGGER_1 }, { "rb", GAMEPAD_BUTTON_RIGHT_TRIGGER_1 },
    { "lt", GAMEPAD_BUTTON_LEFT_TRIGGER_2 }, { "rt", GAMEPAD_BUTTON_RIGHT_TRIGGER_2 }, { "back", GAMEPAD_BUTTON_MIDDLE_LEFT },
    { "start", GAMEPAD_BUTTON_MIDDLE_RIGHT }, { "guide", GAMEPAD_BUTTON_MIDDLE }, { "left_stick", GAMEPAD_BUTTON_LEFT_THUMB },
    { "right_stick", GAMEPAD_BUTTON_RIGHT_THUMB }, { "dpad_up", GAMEPAD_BUTTON_LEFT_FACE_UP },
    { "dpad_down", GAMEPAD_BUTTON_LEFT_FACE_DOWN }, { "dpad_left", GAMEPAD_BUTTON_LEFT_FACE_LEFT },
    { "dpad_right", GAMEPAD_BUTTON_LEFT_FACE_RIGHT },
};

static const struct { const char *name; int axis; } axisNames[] = {
    { "left_x", GAMEPAD_AXIS_LEFT_X }, { "left_y", GAMEPAD_AXIS_LEFT_Y }, { "right_x", GAMEPAD_AXIS_RIGHT_X },
    { "right_y", GAMEPAD_AXIS_RIGHT_Y }, { "lt", GAMEPAD_AXIS_LEFT_TRIGGER }, { "rt", GAMEPAD_AXIS_RIGHT_TRIGGER },
};

#define COUNT(a) (int)(sizeof(a)/sizeof((a)[0]))

int Input_KeyByName(const char *n)
{
    if (!n || !n[0]) return 0;
    if (!n[1])
    {
        char c = n[0];
        if (c >= 'a' && c <= 'z') return KEY_A + (c - 'a');
        if (c >= 'A' && c <= 'Z') return KEY_A + (c - 'A');
        if (c >= '0' && c <= '9') return KEY_ZERO + (c - '0');
    }
    if ((n[0] == 'f' || n[0] == 'F') && n[1] >= '1' && n[1] <= '9' && (!n[2] || (n[2] >= '0' && n[2] <= '9' && !n[3])))
    {
        int k = atoi(n + 1);
        if (k >= 1 && k <= 12) return KEY_F1 + k - 1;
    }
    for (int i = 0; i < COUNT(keyNames); i++) if (strcmp(keyNames[i].name, n) == 0) return keyNames[i].key;
    return 0;
}

int Input_KeyByName2(const char *n)
{
    for (int i = 0; i < COUNT(keyNames); i++) if (strcmp(keyNames[i].name, n) == 0) return keyNames[i].key2;
    return 0;
}

int Input_MouseButtonByName(const char *n)
{
    for (int i = 0; i < COUNT(mouseNames); i++) if (strcmp(mouseNames[i].name, n) == 0) return mouseNames[i].button;
    return -1;
}

int Input_PadButtonByName(const char *n)
{
    for (int i = 0; i < COUNT(padNames); i++) if (strcmp(padNames[i].name, n) == 0) return padNames[i].button;
    return 0;
}

int Input_PadAxisByName(const char *n)
{
    for (int i = 0; i < COUNT(axisNames); i++) if (strcmp(axisNames[i].name, n) == 0) return axisNames[i].axis;
    return -1;
}

float Input_PadAxis(int pad, int axis)
{
    if (!IsGamepadAvailable(pad)) return 0;
    float v = GetGamepadAxisMovement(pad, axis);
    if (axis == GAMEPAD_AXIS_LEFT_TRIGGER || axis == GAMEPAD_AXIS_RIGHT_TRIGGER)
        return Clamp((v + 1.0f)*0.5f, 0.0f, 1.0f);            // raylib: -1 released .. 1 fully pressed
    if (fabsf(v) < PAD_DEADZONE) return 0;
    return Clamp((v - (v > 0 ? PAD_DEADZONE : -PAD_DEADZONE))/(1.0f - PAD_DEADZONE), -1.0f, 1.0f);
}

// ----------------------------------------------------------------------------
// Actions
// ----------------------------------------------------------------------------
enum { BIND_KEY, BIND_MOUSE, BIND_PAD_BUTTON, BIND_PAD_AXIS };
typedef struct Binding { int kind, code, code2; float sign; } Binding;   // sign: axis direction (+1 / -1)
typedef struct Action {
    char name[ACTION_NAME];
    Binding binds[MAX_ACTION_BINDINGS];
    int bindCount;
    float value, prev;          // at the last Input_Update and the one before
} Action;

static Action actions[MAX_ACTIONS];
static int actionCount = 0;
#define MAX_PADS 4

void Input_ClearActions(void) { actionCount = 0; }
int Input_ActionCount(void) { return actionCount; }
const char *Input_ActionName(int i) { return i >= 0 && i < actionCount ? actions[i].name : ""; }

int Input_ActionIndex(const char *n)
{
    for (int i = 0; i < actionCount; i++) if (strcmp(actions[i].name, n) == 0) return i;
    return -1;
}

static bool ParseBinding(const char *text, Binding *b)
{
    char kind[16], name[32];
    const char *colon = strchr(text, ':');
    if (!colon || colon - text >= (int)sizeof(kind)) return false;
    snprintf(kind, sizeof(kind), "%.*s", (int)(colon - text), text);
    snprintf(name, sizeof(name), "%s", colon + 1);
    *b = (Binding){ 0 };
    if (strcmp(kind, "key") == 0)
    {
        b->kind = BIND_KEY;
        b->code = Input_KeyByName(name);
        b->code2 = Input_KeyByName2(name);
        return b->code != 0;
    }
    if (strcmp(kind, "mouse") == 0)
    {
        b->kind = BIND_MOUSE;
        b->code = Input_MouseButtonByName(name);
        return b->code >= 0;
    }
    if (strcmp(kind, "pad") != 0) return false;
    int n = (int)strlen(name);
    char last = n > 0 ? name[n - 1] : 0;
    if (last == '+' || last == '-')               // one direction of an axis
    {
        name[n - 1] = 0;
        b->kind = BIND_PAD_AXIS;
        b->code = Input_PadAxisByName(name);
        b->sign = last == '+' ? 1.0f : -1.0f;
        return b->code >= 0;
    }
    b->kind = BIND_PAD_BUTTON;
    b->code = Input_PadButtonByName(name);
    if (b->code) return true;
    b->kind = BIND_PAD_AXIS;                      // a trigger by name, read as an axis 0..1
    b->code = Input_PadAxisByName(name);
    b->sign = 1.0f;
    return b->code == GAMEPAD_AXIS_LEFT_TRIGGER || b->code == GAMEPAD_AXIS_RIGHT_TRIGGER;
}

static bool SameBinding(Binding a, Binding b) { return a.kind == b.kind && a.code == b.code && a.sign == b.sign; }

bool Input_Bind(const char *action, const char *bindings)
{
    if (!action || !action[0] || strlen(action) >= ACTION_NAME || !bindings) return false;
    int a = Input_ActionIndex(action);
    if (a < 0)
    {
        if (actionCount >= MAX_ACTIONS) return false;
        a = actionCount++;
        actions[a] = (Action){ 0 };
        snprintf(actions[a].name, ACTION_NAME, "%s", action);
    }
    bool ok = true;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", bindings);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ","))
    {
        while (*tok == ' ' || *tok == '\t') tok++;
        char *e = tok + strlen(tok);
        while (e > tok && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!tok[0]) continue;
        Binding b;
        if (!ParseBinding(tok, &b)) { ok = false; continue; }
        Action *ac = &actions[a];
        bool dup = false;
        for (int i = 0; i < ac->bindCount; i++) if (SameBinding(ac->binds[i], b)) dup = true;
        if (dup) continue;
        if (ac->bindCount >= MAX_ACTION_BINDINGS) { ok = false; continue; }
        ac->binds[ac->bindCount++] = b;
    }
    return ok;
}

static const char *KindName(int kind) { return kind == BIND_KEY ? "key" : kind == BIND_MOUSE ? "mouse" : "pad"; }
static const char *CodeName(const Binding *b)
{
    switch (b->kind)
    {
        case BIND_KEY:
            if (b->code >= KEY_A && b->code <= KEY_Z) return TextFormat("%c", 'a' + b->code - KEY_A);
            if (b->code >= KEY_ZERO && b->code <= KEY_NINE) return TextFormat("%c", '0' + b->code - KEY_ZERO);
            if (b->code >= KEY_F1 && b->code <= KEY_F12) return TextFormat("f%d", b->code - KEY_F1 + 1);
            for (int i = 0; i < COUNT(keyNames); i++) if (keyNames[i].key == b->code) return keyNames[i].name;
            break;
        case BIND_MOUSE: for (int i = 0; i < COUNT(mouseNames); i++) if (mouseNames[i].button == b->code) return mouseNames[i].name; break;
        case BIND_PAD_BUTTON: for (int i = 0; i < COUNT(padNames); i++) if (padNames[i].button == b->code) return padNames[i].name; break;
        case BIND_PAD_AXIS:
            for (int i = 0; i < COUNT(axisNames); i++)
                if (axisNames[i].axis == b->code)
                {
                    bool trigger = b->code == GAMEPAD_AXIS_LEFT_TRIGGER || b->code == GAMEPAD_AXIS_RIGHT_TRIGGER;
                    return trigger ? axisNames[i].name : TextFormat("%s%c", axisNames[i].name, b->sign > 0 ? '+' : '-');
                }
            break;
    }
    return "?";
}

const char *Input_ActionBindings(int i)
{
    static char buf[256];
    buf[0] = 0;
    if (i < 0 || i >= actionCount) return buf;
    for (int k = 0; k < actions[i].bindCount; k++)
    {
        const Binding *b = &actions[i].binds[k];
        size_t n = strlen(buf);
        snprintf(buf + n, sizeof(buf) - n, "%s%s:%s", k ? ", " : "", KindName(b->kind), CodeName(b));
    }
    return buf;
}

// The current value of one binding, 0..1
static float BindingValue(const Binding *b)
{
    switch (b->kind)
    {
        case BIND_KEY: return (IsKeyDown(b->code) || (b->code2 && IsKeyDown(b->code2))) ? 1.0f : 0.0f;
        case BIND_MOUSE: return IsMouseButtonDown(b->code) ? 1.0f : 0.0f;
        case BIND_PAD_BUTTON:
            for (int p = 0; p < MAX_PADS; p++) if (IsGamepadAvailable(p) && IsGamepadButtonDown(p, b->code)) return 1.0f;
            return 0.0f;
        case BIND_PAD_AXIS:
        {
            float best = 0;
            for (int p = 0; p < MAX_PADS; p++) best = fmaxf(best, Input_PadAxis(p, b->code)*b->sign);
            return Clamp(best, 0.0f, 1.0f);
        }
    }
    return 0;
}

static float CurrentValue(const Action *a)
{
    float v = 0;
    for (int i = 0; i < a->bindCount; i++) v = fmaxf(v, BindingValue(&a->binds[i]));
    return v;
}

void Input_Update(void)
{
    for (int i = 0; i < actionCount; i++) { actions[i].prev = actions[i].value; actions[i].value = CurrentValue(&actions[i]); }
}

#define DOWN_AT 0.5f    // an analog action counts as down from half way
static bool Valid(int a) { return a >= 0 && a < actionCount; }
float Input_ActionValue(int a) { return Valid(a) ? CurrentValue(&actions[a]) : 0.0f; }
bool Input_ActionDown(int a) { return Input_ActionValue(a) >= DOWN_AT; }
bool Input_ActionPressed(int a) { return Valid(a) && actions[a].value >= DOWN_AT && actions[a].prev < DOWN_AT; }
bool Input_ActionReleased(int a) { return Valid(a) && actions[a].value < DOWN_AT && actions[a].prev >= DOWN_AT; }
