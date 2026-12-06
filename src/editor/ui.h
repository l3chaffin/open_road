// Small immediate-mode UI toolkit for the editor
#ifndef UI_H
#define UI_H

#include "raylib.h"
#include <stdbool.h>

// Theme "Open Road": warm graphite panels, an amber road-sign accent, violet for prefabs
#define COL_BG       (Color){ 22, 22, 24, 255 }     // window background and the gutters between docks
#define COL_PANEL    (Color){ 33, 33, 36, 255 }     // dock cards, ribbon
#define COL_PANEL2   (Color){ 44, 44, 48, 255 }     // buttons, section headers
#define COL_FIELD    (Color){ 17, 17, 19, 255 }     // input fields
#define COL_HOVER    (Color){ 58, 57, 61, 255 }
#define COL_PRESS    (Color){ 74, 72, 77, 255 }
#define COL_ACCENT   (Color){ 245, 176, 65, 255 }   // amber: active tool, focus, checkboxes, selection
#define COL_ACCENT_D (Color){ 128, 86, 26, 255 }    // dark amber: pressed/active backgrounds, light text on it
#define COL_ON_ACCENT (Color){ 34, 24, 8, 255 }     // text and marks drawn on COL_ACCENT
#define COL_TEXT     (Color){ 234, 231, 225, 255 }
#define COL_DIM      (Color){ 152, 148, 141, 255 }
#define COL_BORDER   (Color){ 12, 12, 13, 255 }
#define COL_PREFAB      (Color){ 184, 156, 255, 255 }   // prefab instance roots and overridden values
#define COL_PREFAB_PART (Color){ 176, 168, 214, 255 }   // nodes that come from a prefab
#define COL_UI_DOC      (Color){ 96, 172, 240, 255 }    // UI layout tabs and the canvas selection
#define COL_AXIS_X  (Color){ 232, 88, 84, 255 }
#define COL_AXIS_Y   (Color){ 128, 200, 84, 255 }
#define COL_AXIS_Z   (Color){ 78, 150, 240, 255 }
#define UI_RADIUS 6.0f                              // corner radius of dock cards, in pixels
#define UID(a, b) (((a) << 12) ^ (b))

void UI_Init(void);
void UI_Shutdown(void);
void UI_BeginFrame(void);
void UI_EndFrame(void);           // draws popups on top

bool UI_IsTyping(void);           // a text field has keyboard focus
bool UI_MouseCaptured(void);      // a widget is being dragged / pressed
bool UI_PopupOpen(void);
void UI_ClosePopup(void);         // closes an open menu / picker without a result
bool UI_InputBlocked(void);       // mouse is over a popup (or the click was consumed)
void UI_ClearFocus(void);
void UI_FocusTextField(int id, const char *text, bool selectAll);   // gives a text field keyboard focus
// Modal dialogs: while one is up, only widgets drawn between UI_ModalBegin/End take the mouse
void UI_SetModal(bool on);
void UI_ModalBegin(void);
void UI_ModalEnd(void);

// Text
void UI_Text(const char *t, float x, float y, float size, Color c);
float UI_TextWidth(const char *t, float size);
void UI_TextIn(const char *t, Rectangle r, float size, Color c, int align);   // align: 0 left, 1 center, 2 right (clipped with ellipsis)

// Clipping (nested)
void UI_PushClip(Rectangle r);
void UI_PopClip(void);
bool UI_Hover(Rectangle r);

// Widgets
bool UI_Button(int id, Rectangle r, const char *label, bool active);
bool UI_Checkbox(int id, Rectangle r, bool *v);
bool UI_FloatField(int id, Rectangle r, float *v, float step, float mn, float mx, Color tint, const char *prefix);
bool UI_IntField(int id, Rectangle r, int *v, int mn, int mx);
bool UI_TextField(int id, Rectangle r, char *buf, int size, const char *placeholder);  // true when committed
bool UI_ColorField(int id, Rectangle r, Color *c);
bool UI_EnumField(int id, Rectangle r, int *v, const char *const *names, int n);

// Popup menus (results are read back by the owner on a following frame)
void UI_OpenMenu(int ownerId, Vector2 pos, const char *const *items, int count);
int UI_MenuResult(int ownerId);

void UI_DrawPanel(Rectangle r, Color c);
void UI_RoundRect(Rectangle r, float radius, Color c);   // rounded by a radius in pixels, not a fraction
void UI_Chip(Rectangle r, const char *label, Color bg, Color fg);   // a small rounded label

#endif
