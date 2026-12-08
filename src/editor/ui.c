// Immediate-mode UI toolkit for the editor (theme colors in ui.h)
#include "ui.h"
#include "raymath.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static Font fonts[3];           // 13, 15, 18 px
static const int fontSizes[3] = { 13, 15, 18 };
static bool fontsLoaded = false;
static float fontScale = 0;     // DPI scale the glyphs were rasterized for

// Interaction state
static int pressId = 0;         // widget holding the mouse
static Vector2 pressPos;
static bool dragging = false;
static float dragStart;
static int editId = 0;          // text field with keyboard focus
static char editBuf[128];
static int editCursor;
static bool editSelectAll;
static int editKind;            // 0 text, 1 float, 2 int
static bool clickConsumed = false;
static bool inPopup = false;
static bool modalOn = false, inModal = false;   // a modal dialog is up / is being drawn

// Clip stack
static Rectangle clips[16];
static int clipDepth = 0;

// Popups
enum { POP_NONE, POP_MENU, POP_ENUM, POP_COLOR };
static int popKind = POP_NONE, popOwner = 0;
static Rectangle popRect;
static const char *const *popItems;
static int popCount;
static int *popEnumTarget;
static Color *popColorTarget;
static float popHue, popSat, popVal;
static int popDragPart = 0;     // 1 = SV square, 2 = hue bar
static int menuResultOwner = 0, menuResult = -1;
static int popOpenedFrame = 0, frameNo = 0;

// ----------------------------------------------------------------------------
static float DpiScale(void) { return fmaxf(GetWindowScaleDPI().x, 1.0f); }

// Rasterize glyphs at the physical pixel size (at least 2x) so text stays sharp on high-DPI displays
static void LoadFonts(float scale)
{
    // the system's UI font: Windows, macOS, then the common Linux ones (raylib's own font if none is found)
    const char *paths[] = {
        "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    };
    float raster = fmaxf(scale, 2.0f);
    for (int p = 0; p < (int)(sizeof(paths)/sizeof(paths[0])) && !fontsLoaded; p++)
    {
        if (!FileExists(paths[p])) continue;
        for (int i = 0; i < 3; i++)
        {
            fonts[i] = LoadFontEx(paths[p], (int)ceilf(fontSizes[i]*raster), NULL, 0);
            SetTextureFilter(fonts[i].texture, TEXTURE_FILTER_BILINEAR);
        }
        fontsLoaded = true;
    }
    if (!fontsLoaded) for (int i = 0; i < 3; i++) fonts[i] = GetFontDefault();
    fontScale = scale;
}

static void UnloadFonts(void)
{
    if (fontsLoaded) for (int i = 0; i < 3; i++) UnloadFont(fonts[i]);
    fontsLoaded = false;
}

void UI_Init(void) { LoadFonts(DpiScale()); }

void UI_Shutdown(void) { UnloadFonts(); }

static Font PickFont(float size)
{
    int best = 0;
    for (int i = 1; i < 3; i++) if (fabsf(fontSizes[i] - size) < fabsf(fontSizes[best] - size)) best = i;
    return fonts[best];
}

void UI_Text(const char *t, float x, float y, float size, Color c)
{
    float s = fontScale > 0 ? fontScale : 1;     // snap to physical pixels
    DrawTextEx(PickFont(size), t, (Vector2){ roundf(x*s)/s, roundf(y*s)/s }, size, 0, c);
}

float UI_TextWidth(const char *t, float size) { return MeasureTextEx(PickFont(size), t, size, 0).x; }

void UI_TextIn(const char *t, Rectangle r, float size, Color c, int align)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", t);
    float w = UI_TextWidth(buf, size);
    if (w > r.width - 4)
    {
        int n = (int)strlen(buf);
        while (n > 1 && UI_TextWidth(buf, size) > r.width - 10) { buf[--n] = 0; }
        if (n > 1) { buf[n - 1] = 0; strcat(buf, "..."); }
        w = UI_TextWidth(buf, size);
    }
    float x = r.x + 4;
    if (align == 1) x = r.x + (r.width - w)*0.5f;
    if (align == 2) x = r.x + r.width - w - 4;
    UI_Text(buf, x, r.y + (r.height - size)*0.5f - 1, size, c);
}

void UI_RoundRect(Rectangle r, float radius, Color c)
{
    float m = fminf(r.width, r.height);
    if (m <= 0) return;
    DrawRectangleRounded(r, fminf(1.0f, 2*radius/m), 6, c);
}

void UI_Chip(Rectangle r, const char *label, Color bg, Color fg)
{
    UI_RoundRect(r, r.height*0.5f, bg);
    UI_TextIn(label, r, 13, fg, 1);
}

// ----------------------------------------------------------------------------
// Clip / hover
// ----------------------------------------------------------------------------
static void ApplyClip(void)
{
    EndScissorMode();
    if (clipDepth > 0)
    {
        Rectangle c = clips[clipDepth - 1];
        BeginScissorMode((int)c.x, (int)c.y, (int)fmaxf(c.width, 0), (int)fmaxf(c.height, 0));
    }
}

void UI_PushClip(Rectangle r)
{
    if (clipDepth > 0) r = GetCollisionRec(r, clips[clipDepth - 1]);
    if (clipDepth < 16) clips[clipDepth++] = r;
    ApplyClip();
}

void UI_PopClip(void)
{
    if (clipDepth > 0) clipDepth--;
    ApplyClip();
}

bool UI_InputBlocked(void)
{
    if (modalOn && !inModal && !inPopup) return true;
    if (inPopup) return false;
    if (clickConsumed) return true;
    return popKind != POP_NONE && CheckCollisionPointRec(GetMousePosition(), popRect);
}

bool UI_Hover(Rectangle r)
{
    Vector2 m = GetMousePosition();
    if (!CheckCollisionPointRec(m, r)) return false;
    if (clipDepth > 0 && !CheckCollisionPointRec(m, clips[clipDepth - 1])) return false;
    return !UI_InputBlocked();
}

bool UI_IsTyping(void) { return editId != 0; }
bool UI_MouseCaptured(void) { return pressId != 0 || popDragPart != 0; }
bool UI_PopupOpen(void) { return popKind != POP_NONE; }
void UI_ClosePopup(void) { popKind = POP_NONE; }
void UI_ClearFocus(void) { editId = 0; pressId = 0; }
void UI_SetModal(bool on) { modalOn = on; }
void UI_ModalBegin(void) { inModal = true; }
void UI_ModalEnd(void) { inModal = false; }

void UI_BeginFrame(void)
{
    frameNo++;
    if (fabsf(DpiScale() - fontScale) > 0.01f) { UnloadFonts(); LoadFonts(DpiScale()); }   // moved to another monitor
    clickConsumed = false;
    if (popKind != POP_NONE && frameNo > popOpenedFrame + 1 &&
        (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) &&
        !CheckCollisionPointRec(GetMousePosition(), popRect))
    {
        popKind = POP_NONE;
        clickConsumed = true;   // the click only closes the popup
    }
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) popDragPart = 0;
}

// ----------------------------------------------------------------------------
// Widgets
// ----------------------------------------------------------------------------
bool UI_Button(int id, Rectangle r, const char *label, bool active)
{
    bool hover = UI_Hover(r);
    bool clicked = false;
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { pressId = id; }
    if (pressId == id && IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) { if (hover) clicked = true; pressId = 0; }
    Color bg = active ? COL_ACCENT_D : (pressId == id ? COL_PRESS : (hover ? COL_HOVER : COL_PANEL2));
    UI_RoundRect(r, 4, bg);
    if (active) UI_RoundRect((Rectangle){ r.x + 6, r.y + r.height - 3, r.width - 12, 2 }, 1, COL_ACCENT);
    if (label && label[0]) UI_TextIn(label, r, 15, COL_TEXT, 1);
    return clicked;
}

bool UI_Checkbox(int id, Rectangle r, bool *v)
{
    bool hover = UI_Hover(r);
    bool changed = false;
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) pressId = id;
    if (pressId == id && IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) { if (hover) { *v = !*v; changed = true; } pressId = 0; }
    Rectangle box = { r.x + 2, r.y + (r.height - 16)/2, 16, 16 };
    UI_RoundRect(box, 4, *v ? COL_ACCENT : (hover ? COL_HOVER : COL_FIELD));
    if (!*v) DrawRectangleRoundedLinesEx(box, 0.5f, 4, 1, COL_PRESS);
    if (*v)
    {
        DrawLineEx((Vector2){ box.x + 3.5f, box.y + 8.5f }, (Vector2){ box.x + 7, box.y + 12 }, 2.2f, COL_ON_ACCENT);
        DrawLineEx((Vector2){ box.x + 7, box.y + 12 }, (Vector2){ box.x + 13, box.y + 4.5f }, 2.2f, COL_ON_ACCENT);
    }
    UI_Text(*v ? "On" : "Off", box.x + 24, r.y + (r.height - 15)/2 - 1, 15, COL_DIM);
    return changed;
}

static void StartEdit(int id, const char *text, int kind)
{
    editId = id;
    snprintf(editBuf, sizeof(editBuf), "%s", text);
    editCursor = (int)strlen(editBuf);
    editSelectAll = true;
    editKind = kind;
}

void UI_FocusTextField(int id, const char *text, bool selectAll) { StartEdit(id, text, 0); editSelectAll = selectAll; }

// Returns 1 = committed, -1 = cancelled, 0 = still editing
static int EditKeys(int maxLen)
{
    int len = (int)strlen(editBuf);
    if ((IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) && IsKeyPressed(KEY_A)) editSelectAll = true;
    int ch;
    while ((ch = GetCharPressed()) > 0)
    {
        if (ch < 32 || ch > 126) continue;
        if (editSelectAll) { editBuf[0] = 0; len = 0; editCursor = 0; editSelectAll = false; }
        if (len < maxLen - 1 && len < (int)sizeof(editBuf) - 1)
        {
            memmove(editBuf + editCursor + 1, editBuf + editCursor, len - editCursor + 1);
            editBuf[editCursor++] = (char)ch;
            len++;
        }
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE))
    {
        if (editSelectAll) { editBuf[0] = 0; editCursor = 0; editSelectAll = false; }
        else if (editCursor > 0) { memmove(editBuf + editCursor - 1, editBuf + editCursor, len - editCursor + 1); editCursor--; }
    }
    if (IsKeyPressed(KEY_DELETE) || IsKeyPressedRepeat(KEY_DELETE))
    {
        if (editSelectAll) { editBuf[0] = 0; editCursor = 0; editSelectAll = false; }
        else if (editCursor < len) memmove(editBuf + editCursor, editBuf + editCursor + 1, len - editCursor);
    }
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT)) { editSelectAll = false; if (editCursor > 0) editCursor--; }
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT)) { editSelectAll = false; if (editCursor < (int)strlen(editBuf)) editCursor++; }
    if (IsKeyPressed(KEY_HOME)) { editSelectAll = false; editCursor = 0; }
    if (IsKeyPressed(KEY_END)) { editSelectAll = false; editCursor = (int)strlen(editBuf); }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_TAB)) return 1;
    if (IsKeyPressed(KEY_ESCAPE)) return -1;
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) return 2;   // click elsewhere (caller checks hover)
    return 0;
}

static void DrawEditBox(Rectangle r)
{
    UI_RoundRect(r, 4, COL_FIELD);
    DrawRectangleRoundedLinesEx(r, fminf(1.0f, 8/fminf(r.width, r.height)), 6, 1.5f, COL_ACCENT);
    float tw = UI_TextWidth(editBuf, 15);
    float x = r.x + 5;
    if (editSelectAll && editBuf[0]) DrawRectangle((int)x - 1, (int)r.y + 3, (int)tw + 2, (int)r.height - 6, COL_ACCENT_D);
    UI_Text(editBuf, x, r.y + (r.height - 15)/2 - 1, 15, COL_TEXT);
    char tmp[128]; snprintf(tmp, sizeof(tmp), "%.*s", editCursor, editBuf);
    float cx = x + UI_TextWidth(tmp, 15);
    if (((int)(GetTime()*2.0)) % 2 == 0) DrawRectangle((int)cx, (int)r.y + 4, 1, (int)r.height - 8, COL_TEXT);
}

bool UI_TextField(int id, Rectangle r, char *buf, int size, const char *placeholder)
{
    bool hover = UI_Hover(r);
    if (editId == id)
    {
        int res = EditKeys(size);
        if (res == 2 && hover) res = 0;
        DrawEditBox(r);
        if (res == 1 || res == 2) { snprintf(buf, size, "%s", editBuf); editId = 0; return true; }
        if (res == -1) editId = 0;
        return false;
    }
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) StartEdit(id, buf, 0);
    UI_RoundRect(r, 4, hover ? COL_HOVER : COL_FIELD);
    if (buf[0]) UI_TextIn(buf, r, 15, COL_TEXT, 0);
    else if (placeholder) UI_TextIn(placeholder, r, 15, COL_DIM, 0);
    return false;
}

static bool NumberField(int id, Rectangle r, double *v, double step, double mn, double mx, Color tint, const char *prefix, bool isInt)
{
    bool hover = UI_Hover(r);
    bool changed = false;
    if (editId == id)
    {
        int res = EditKeys(32);
        if (res == 2 && hover) res = 0;
        DrawEditBox(r);
        if (res == 1 || res == 2)
        {
            char *end; double nv = strtod(editBuf, &end);
            if (end != editBuf) { nv = Clamp((float)nv, (float)mn, (float)mx); if (isInt) nv = round(nv); if (nv != *v) { *v = nv; changed = true; } }
            editId = 0;
        }
        if (res == -1) editId = 0;
        return changed;
    }
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { pressId = id; pressPos = GetMousePosition(); dragging = false; dragStart = (float)*v; }
    if (pressId == id)
    {
        float dx = GetMousePosition().x - pressPos.x;
        if (!dragging && fabsf(dx) > 3) dragging = true;
        if (dragging)
        {
            double mul = IsKeyDown(KEY_LEFT_SHIFT) ? 0.1 : 1.0;
            double nv = dragStart + (dx > 0 ? dx - 3 : dx + 3)*step*mul;
            if (isInt) nv = round(nv);
            nv = Clamp((float)nv, (float)mn, (float)mx);
            if (nv != *v) { *v = nv; changed = true; }
            SetMouseCursor(MOUSE_CURSOR_RESIZE_EW);
        }
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
        {
            if (!dragging)
            {
                char t[64];
                if (isInt) snprintf(t, sizeof(t), "%d", (int)*v); else snprintf(t, sizeof(t), "%g", *v);
                StartEdit(id, t, isInt ? 2 : 1);
            }
            pressId = 0; dragging = false;
            SetMouseCursor(MOUSE_CURSOR_DEFAULT);
        }
    }
    UI_RoundRect(r, 4, (hover || pressId == id) ? COL_HOVER : COL_FIELD);
    float px = r.x + 5;
    if (prefix)
    {
        UI_Text(prefix, px, r.y + (r.height - 15)/2 - 1, 15, tint);
        px += UI_TextWidth(prefix, 15) + 4;
    }
    else if (tint.a) { UI_RoundRect((Rectangle){ r.x + 3, r.y + 4, 3, r.height - 8 }, 1.5f, tint); px += 5; }
    // show a slider fill when the range is bounded
    if (mx - mn < 1e5 && !prefix && !tint.a)
    {
        float f = (float)((*v - mn)/(mx - mn));
        DrawRectangle((int)r.x + 3, (int)(r.y + r.height - 3), (int)((r.width - 6)*Clamp(f, 0, 1)), 2, COL_ACCENT_D);
    }
    char t[64];
    if (isInt) snprintf(t, sizeof(t), "%d", (int)*v);
    else if (step < 0.001) snprintf(t, sizeof(t), "%.4f", *v);
    else snprintf(t, sizeof(t), "%.3f", *v);
    UI_TextIn(t, (Rectangle){ px - 4, r.y, r.x + r.width - px + 4, r.height }, 15, COL_TEXT, prefix ? 0 : 0);
    return changed;
}

bool UI_FloatField(int id, Rectangle r, float *v, float step, float mn, float mx, Color tint, const char *prefix)
{
    double d = *v;
    bool c = NumberField(id, r, &d, step, mn, mx, tint, prefix, false);
    if (c) *v = (float)d;
    return c;
}

bool UI_IntField(int id, Rectangle r, int *v, int mn, int mx)
{
    double d = *v;
    bool c = NumberField(id, r, &d, 0.25, mn, mx, (Color){ 0 }, NULL, true);
    if (c) *v = (int)d;
    return c;
}

bool UI_ColorField(int id, Rectangle r, Color *c)
{
    bool hover = UI_Hover(r);
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        popKind = POP_COLOR; popOwner = id; popColorTarget = c;
        Vector3 hsv = ColorToHSV(*c);
        popHue = hsv.x; popSat = hsv.y; popVal = hsv.z;
        float px = r.x + r.width - 250, py = r.y + r.height + 2;
        if (px < 4) px = 4;
        if (py + 262 > GetScreenHeight()) py = r.y - 264;
        popRect = (Rectangle){ px, py, 250, 262 };
        popOpenedFrame = frameNo;
    }
    UI_RoundRect(r, 4, hover ? COL_HOVER : COL_FIELD);
    Rectangle sw = { r.x + 3, r.y + 3, r.width - 6, r.height - 6 };
    UI_RoundRect(sw, 3, (Color){ c->r, c->g, c->b, 255 });
    char hex[16]; snprintf(hex, sizeof(hex), "#%02X%02X%02X", c->r, c->g, c->b);
    float lum = 0.299f*c->r + 0.587f*c->g + 0.114f*c->b;
    UI_TextIn(hex, sw, 13, lum > 140 ? BLACK : WHITE, 1);
    return false;
}

bool UI_EnumField(int id, Rectangle r, int *v, const char *const *names, int n)
{
    bool hover = UI_Hover(r);
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        popKind = POP_ENUM; popOwner = id; popEnumTarget = v; popItems = names; popCount = n;
        popRect = (Rectangle){ r.x, r.y + r.height + 1, r.width, n*24.0f + 6 };
        popOpenedFrame = frameNo;
    }
    UI_RoundRect(r, 4, hover ? COL_HOVER : COL_FIELD);
    UI_TextIn((*v >= 0 && *v < n) ? names[*v] : "?", (Rectangle){ r.x, r.y, r.width - 18, r.height }, 15, COL_TEXT, 0);
    float ax = r.x + r.width - 13, ay = r.y + r.height/2;
    DrawTriangle((Vector2){ ax - 4, ay - 2 }, (Vector2){ ax, ay + 3 }, (Vector2){ ax + 4, ay - 2 }, COL_DIM);
    return false;
}

void UI_OpenMenu(int ownerId, Vector2 pos, const char *const *items, int count)
{
    float w = 120;
    for (int i = 0; i < count; i++) w = fmaxf(w, UI_TextWidth(items[i], 15) + 30);
    if (pos.x + w > GetScreenWidth()) pos.x = GetScreenWidth() - w - 2;
    float h = count*24.0f + 6;
    if (pos.y + h > GetScreenHeight()) pos.y = GetScreenHeight() - h - 2;
    popKind = POP_MENU; popOwner = ownerId; popItems = items; popCount = count;
    popRect = (Rectangle){ pos.x, pos.y, w, h };
    popOpenedFrame = frameNo;
}

int UI_MenuResult(int ownerId)
{
    if (menuResultOwner == ownerId && menuResult >= 0) { int r = menuResult; menuResult = -1; menuResultOwner = 0; return r; }
    return -1;
}

// ----------------------------------------------------------------------------
// Popups (drawn last, on top)
// ----------------------------------------------------------------------------
void UI_EndFrame(void)
{
    while (clipDepth > 0) UI_PopClip();
    if (popKind == POP_NONE) return;
    inPopup = true;
    Rectangle r = popRect;
    UI_RoundRect((Rectangle){ r.x + 2, r.y + 4, r.width, r.height }, UI_RADIUS, Fade(BLACK, 0.45f));
    UI_RoundRect(r, UI_RADIUS, COL_PANEL2);
    DrawRectangleRoundedLinesEx(r, fminf(1.0f, 2*UI_RADIUS/fminf(r.width, r.height)), 6, 1, COL_HOVER);
    Vector2 m = GetMousePosition();
    bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && frameNo > popOpenedFrame;

    if (popKind == POP_MENU || popKind == POP_ENUM)
    {
        for (int i = 0; i < popCount; i++)
        {
            Rectangle row = { r.x + 3, r.y + 3 + i*24.0f, r.width - 6, 24 };
            bool h = CheckCollisionPointRec(m, row);
            bool sel = popKind == POP_ENUM && popEnumTarget && *popEnumTarget == i;
            if (h) { UI_RoundRect(row, 4, COL_HOVER); DrawRectangle((int)row.x + 1, (int)row.y + 5, 2, (int)row.height - 10, COL_ACCENT); }
            else if (sel) UI_RoundRect(row, 4, COL_ACCENT_D);
            bool sep = popItems[i][0] == '-';
            if (sep) DrawRectangle((int)row.x + 4, (int)(row.y + 12), (int)row.width - 8, 1, COL_DIM);
            else UI_TextIn(popItems[i], (Rectangle){ row.x + 6, row.y, row.width - 6, row.height }, 15, COL_TEXT, 0);
            if (h && click && !sep)
            {
                if (popKind == POP_ENUM && popEnumTarget) *popEnumTarget = i;
                else { menuResultOwner = popOwner; menuResult = i; }
                popKind = POP_NONE;
            }
        }
    }
    else if (popKind == POP_COLOR && popColorTarget)
    {
        Rectangle sv = { r.x + 8, r.y + 8, 200, 160 };
        Rectangle hue = { r.x + 216, r.y + 8, 24, 160 };
        // SV square: white->hue horizontally, then black overlay vertically
        Color pure = ColorFromHSV(popHue, 1, 1);
        DrawRectangleGradientH((int)sv.x, (int)sv.y, (int)sv.width, (int)sv.height, WHITE, pure);
        DrawRectangleGradientV((int)sv.x, (int)sv.y, (int)sv.width, (int)sv.height, Fade(BLACK, 0), BLACK);
        for (int i = 0; i < 6; i++)
        {
            Color a = ColorFromHSV(i*60.0f, 1, 1), b = ColorFromHSV((i + 1)*60.0f, 1, 1);
            DrawRectangleGradientV((int)hue.x, (int)(hue.y + hue.height*i/6), (int)hue.width, (int)(hue.height/6 + 1), a, b);
        }
        if (click && CheckCollisionPointRec(m, sv)) popDragPart = 1;
        if (click && CheckCollisionPointRec(m, hue)) popDragPart = 2;
        if (popDragPart == 1 && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        {
            popSat = Clamp((m.x - sv.x)/sv.width, 0, 1);
            popVal = 1.0f - Clamp((m.y - sv.y)/sv.height, 0, 1);
            Color c = ColorFromHSV(popHue, popSat, popVal); c.a = popColorTarget->a; *popColorTarget = c;
        }
        if (popDragPart == 2 && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        {
            popHue = Clamp((m.y - hue.y)/hue.height, 0, 0.999f)*360.0f;
            Color c = ColorFromHSV(popHue, popSat, popVal); c.a = popColorTarget->a; *popColorTarget = c;
        }
        DrawCircleLines((int)(sv.x + popSat*sv.width), (int)(sv.y + (1 - popVal)*sv.height), 5, WHITE);
        DrawRectangleLines((int)hue.x - 2, (int)(hue.y + popHue/360.0f*hue.height) - 2, (int)hue.width + 4, 4, WHITE);

        // RGB fields + preview
        float y = r.y + 178;
        int rgb[3] = { popColorTarget->r, popColorTarget->g, popColorTarget->b };
        const char *lbl[3] = { "R", "G", "B" };
        Color tints[3] = { COL_AXIS_X, COL_AXIS_Y, COL_AXIS_Z };
        bool changed = false;
        for (int i = 0; i < 3; i++)
        {
            double d = rgb[i];
            if (NumberField(UID(0x7C01, i), (Rectangle){ r.x + 8 + i*78, y, 74, 24 }, &d, 0.5, 0, 255, tints[i], lbl[i], true)) { rgb[i] = (int)d; changed = true; }
        }
        if (changed)
        {
            popColorTarget->r = (unsigned char)rgb[0]; popColorTarget->g = (unsigned char)rgb[1]; popColorTarget->b = (unsigned char)rgb[2];
            Vector3 hsv = ColorToHSV(*popColorTarget);
            if (hsv.y > 0.01f) popHue = hsv.x;
            popSat = hsv.y; popVal = hsv.z;
        }
        char hex[16]; snprintf(hex, sizeof(hex), "%02X%02X%02X", popColorTarget->r, popColorTarget->g, popColorTarget->b);
        if (UI_TextField(0x7C10, (Rectangle){ r.x + 8, y + 32, 120, 24 }, hex, sizeof(hex), NULL))
        {
            unsigned int v = (unsigned int)strtoul(hex[0] == '#' ? hex + 1 : hex, NULL, 16);
            popColorTarget->r = (v >> 16) & 255; popColorTarget->g = (v >> 8) & 255; popColorTarget->b = v & 255;
            Vector3 hsv = ColorToHSV(*popColorTarget);
            popHue = hsv.x; popSat = hsv.y; popVal = hsv.z;
        }
        DrawRectangle((int)(r.x + 136), (int)(y + 32), (int)(r.width - 144), 24, (Color){ popColorTarget->r, popColorTarget->g, popColorTarget->b, 255 });
        DrawRectangleLines((int)(r.x + 136), (int)(y + 32), (int)(r.width - 144), 24, COL_BORDER);
    }
    inPopup = false;
}
