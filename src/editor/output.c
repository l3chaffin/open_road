// Editor: the output log and the bottom dock's panels
#include "editor.h"

// ----------------------------------------------------------------------------
// Output log
// ----------------------------------------------------------------------------
#define LOG_N 300
static char logText[LOG_N][400];
static Color logCol[LOG_N];
static int logCount = 0;
static bool logScrollToEnd = true;

void Log(Color c, const char *fmt, ...)
{
    if (logCount == LOG_N) { memmove(logText, logText + 1, sizeof(logText[0])*(LOG_N - 1)); memmove(logCol, logCol + 1, sizeof(Color)*(LOG_N - 1)); logCount--; }
    va_list ap; va_start(ap, fmt);
    vsnprintf(logText[logCount], sizeof(logText[0]), fmt, ap);
    va_end(ap);
    logCol[logCount++] = c;
    logScrollToEnd = true;
}

// Messages from Lua scripts (log(), errors, reloads) go to the Output tab
void ScriptLog(int level, const char *text)
{
    Log(level >= LOG_ERROR ? LOG_ERR_C : level == LOG_WARNING ? LOG_WARN_C : LOG_INFO_C, "%s", text);
    if (level >= LOG_ERROR) TraceLog(LOG_WARNING, "SCRIPT: %s", text);
}

// --- Bottom dock ---
static float logScroll = 0;

void DrawOutput(Rectangle r)
{
    const float lh = 18;
    float content = logCount*lh + 10;
    if (UI_Hover(r)) { float w = GetMouseWheelMove(); if (w != 0) { logScroll -= w*lh*3; logScrollToEnd = false; } }
    if (logScrollToEnd) logScroll = content - r.height;
    logScroll = Clamp(logScroll, 0, fmaxf(0, content - r.height));
    if (logScroll >= content - r.height - 1) logScrollToEnd = true;
    UI_PushClip(r);
    for (int i = 0; i < logCount; i++)
    {
        float y = r.y + 5 + i*lh - logScroll;
        if (y < r.y - lh || y > r.y + r.height) continue;
        UI_Text(logText[i], r.x + 10, y, 15, logCol[i]);
    }
    UI_PopClip();
}

void DrawInfo(Rectangle r)
{
    int counts[MAX_CLASSES] = { 0 }, total = 0;
    for (int i = 0; i < Scene_Capacity(); i++) { Object *o = Scene_Get(i); if (o) { counts[o->cls]++; total++; } }
    float x = r.x + 12, y = r.y + 8;
    UI_Text(TextFormat("Nodes: %d    Batched vertices: %d    Chunk rebuilds: %d    FPS: %d", total, Scene_VertexCount(), Scene_ChunkRebuilds(), GetFPS()), x, y, 15, COL_TEXT);
    y += 22;
    char line[256] = "";
    for (int c = 0; c < Scene_ClassCount(); c++) if (counts[c]) strcat(line, TextFormat("%s: %d   ", Scene_Class(c)->name, counts[c]));
    UI_Text(line, x, y, 13, COL_DIM);
    y += 22;
    int models = Res_ModelCount(), failed = 0, tris = 0;
    for (int i = 0; i < models; i++) { const ModelRes *m = Res_ModelAt(i); if (!m->ok) failed++; else tris += m->triangleCount; }
    UI_Text(TextFormat("Model cache: %d file%s (%d triangles)%s    Colliders: %d", models, models == 1 ? "" : "s", tris,
                       failed ? TextFormat(", %d could not be loaded", failed) : "", Collision_ColliderCount()),
            x, y, 13, failed ? (Color){ 240, 190, 90, 255 } : COL_DIM);
    y += 22;
    UI_Text(TextFormat("Camera pivot (%.1f, %.1f, %.1f)  distance %.1f  fly speed %.0f m/s", ec.pivot.x, ec.pivot.y, ec.pivot.z, ec.dist, ec.flySpeed), x, y, 13, COL_DIM);
}

void DrawShortcuts(Rectangle r)
{
    static const char *lines[] = {
        "Viewport:  RMB hold = freelook (WASD move, Q/E down/up, Shift faster, wheel = speed)   MMB drag = orbit   Shift+MMB = pan   Ctrl+MMB / wheel = zoom",
        "Selection: LMB click = select   F = focus selection   Esc = deselect   Numpad 1 / 3 / 7 = front / right / top view",
        "Gizmo:     Q select   W move   E rotate   R scale   T local/global   Y toggle snap (or hold Ctrl while dragging)   RMB/Esc while dragging = cancel",
        "Editing:   Ctrl+S save   Ctrl+Z undo   Ctrl+Shift+Z / Ctrl+Y redo   Ctrl+D duplicate   Del delete   F2 rename   drag nodes in the Scene dock to re-parent   drop a .glb/.obj file on the viewport to import it",
        "Playing:   F5 play in a new window   F6 play in the viewport   F8 / Esc stop   Tab frees the mouse while playing",
    };
    for (int i = 0; i < 5; i++) UI_Text(lines[i], r.x + 12, r.y + 8 + i*22, 15, i % 2 ? COL_TEXT : COL_TEXT);
}
