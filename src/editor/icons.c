// Editor: icons drawn with shapes, and the class icons
#include "editor.h"

// ----------------------------------------------------------------------------
// Icons (drawn with shapes)
// ----------------------------------------------------------------------------

void Arrow(Vector2 a, Vector2 b, float w, Color c)
{
    DrawLineEx(a, b, w, c);
    Vector2 d = Vector2Normalize(Vector2Subtract(b, a)), n = { -d.y, d.x };
    float s = w*2.4f;
    DrawTriangle(Vector2Add(b, Vector2Scale(d, s)), Vector2Add(b, Vector2Scale(n, -s*0.8f)), Vector2Add(b, Vector2Scale(n, s*0.8f)), c);
    DrawTriangle(Vector2Add(b, Vector2Scale(d, s)), Vector2Add(b, Vector2Scale(n, s*0.8f)), Vector2Add(b, Vector2Scale(n, -s*0.8f)), c);
}

void Icon(int k, Vector2 c, float s, Color col)
{
    switch (k)
    {
        case IC_SAVE:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s, 2*s, 2*s }, 0.15f, 4, col);
            DrawRectangle((int)(c.x - s*0.55f), (int)(c.y - s), (int)(s*1.1f), (int)(s*0.7f), COL_PANEL);
            DrawRectangle((int)(c.x + s*0.15f), (int)(c.y - s*0.9f), (int)(s*0.25f), (int)(s*0.5f), col);
            DrawRectangle((int)(c.x - s*0.6f), (int)(c.y + s*0.1f), (int)(s*1.2f), (int)(s*0.75f), COL_PANEL);
            break;
        case IC_RELOAD: case IC_ROTATE:
            DrawRing(c, s*0.62f, s*0.9f, 40, 320, 24, col);
            DrawTriangle((Vector2){ c.x + s*0.35f, c.y - s*1.15f }, (Vector2){ c.x + s*0.35f, c.y - s*0.35f }, (Vector2){ c.x + s*1.05f, c.y - s*0.75f }, col);
            break;
        case IC_NEW:
            DrawCircleLinesV(c, s, col); DrawCircleLinesV(c, s - 1, col);
            DrawEllipseLines((int)c.x, (int)c.y, s*0.45f, s, col);
            DrawLineEx((Vector2){ c.x - s, c.y }, (Vector2){ c.x + s, c.y }, 1.5f, col);
            break;
        case IC_UNDO: case IC_REDO:
        {
            float dir = k == IC_UNDO ? -1 : 1;
            DrawRing((Vector2){ c.x, c.y + s*0.3f }, s*0.6f, s*0.85f, k == IC_UNDO ? 180 : 0, k == IC_UNDO ? 360 : 180, 20, col);
            Vector2 tip = { c.x + dir*s*0.72f, c.y + s*0.3f };
            DrawTriangle((Vector2){ tip.x - s*0.45f, tip.y - 1 }, (Vector2){ tip.x + s*0.45f, tip.y - 1 }, (Vector2){ tip.x, tip.y + s*0.6f }, col);
            DrawTriangle((Vector2){ tip.x + s*0.45f, tip.y - 1 }, (Vector2){ tip.x - s*0.45f, tip.y - 1 }, (Vector2){ tip.x, tip.y + s*0.6f }, col);
        } break;
        case IC_DUP:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s, s*1.3f, s*1.3f }, 2, col);
            DrawRectangleRec((Rectangle){ c.x - s*0.3f, c.y - s*0.3f, s*1.3f, s*1.3f }, col);
            break;
        case IC_DELETE:
            DrawRectangle((int)(c.x - s*0.7f), (int)(c.y - s*0.5f), (int)(s*1.4f), (int)(s*1.5f), col);
            DrawRectangle((int)(c.x - s), (int)(c.y - s*0.85f), (int)(s*2), (int)(s*0.25f), col);
            DrawRectangle((int)(c.x - s*0.3f), (int)(c.y - s*1.1f), (int)(s*0.6f), (int)(s*0.3f), col);
            for (int i = -1; i <= 1; i++) DrawRectangle((int)(c.x + i*s*0.38f - 1), (int)(c.y - s*0.3f), 2, (int)(s*1.1f), COL_PANEL);
            break;
        case IC_SELECT:
        {
            Vector2 p[7] = { { c.x - s*0.6f, c.y - s }, { c.x - s*0.6f, c.y + s*0.6f }, { c.x - s*0.15f, c.y + s*0.2f },
                             { c.x + s*0.2f, c.y + s }, { c.x + s*0.45f, c.y + s*0.85f }, { c.x + s*0.1f, c.y + s*0.05f }, { c.x + s*0.7f, c.y + s*0.05f } };
            DrawTriangle(p[0], p[1], p[2], col); DrawTriangle(p[0], p[2], p[5], col); DrawTriangle(p[0], p[5], p[6], col);
            DrawTriangle(p[2], p[3], p[4], col); DrawTriangle(p[2], p[4], p[5], col);
        } break;
        case IC_MOVE:
            Arrow(c, (Vector2){ c.x + s*0.7f, c.y }, 2, col); Arrow(c, (Vector2){ c.x - s*0.7f, c.y }, 2, col);
            Arrow(c, (Vector2){ c.x, c.y + s*0.7f }, 2, col); Arrow(c, (Vector2){ c.x, c.y - s*0.7f }, 2, col);
            break;
        case IC_SCALE:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s*0.2f, s*1.2f, s*1.2f }, 2, col);
            Arrow((Vector2){ c.x - s*0.2f, c.y + s*0.2f }, (Vector2){ c.x + s*0.6f, c.y - s*0.6f }, 2, col);
            break;
        case IC_LOCAL:
            DrawLineEx(c, (Vector2){ c.x + s, c.y + s*0.4f }, 2.5f, COL_AXIS_X);
            DrawLineEx(c, (Vector2){ c.x, c.y - s }, 2.5f, COL_AXIS_Y);
            DrawLineEx(c, (Vector2){ c.x - s*0.8f, c.y + s*0.6f }, 2.5f, COL_AXIS_Z);
            break;
        case IC_SNAP:
            DrawRing((Vector2){ c.x, c.y - s*0.1f }, s*0.45f, s*0.9f, 0, 180, 20, col);
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*0.9f), (int)(s*0.45f), (int)(s*0.8f), col);
            DrawRectangle((int)(c.x + s*0.45f), (int)(c.y - s*0.9f), (int)(s*0.45f), (int)(s*0.8f), col);
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*1.05f), (int)(s*0.45f), (int)(s*0.25f), WHITE);
            DrawRectangle((int)(c.x + s*0.45f), (int)(c.y - s*1.05f), (int)(s*0.45f), (int)(s*0.25f), WHITE);
            break;
        case IC_FOCUS:
            DrawRing(c, s*0.55f, s*0.75f, 0, 360, 24, col);
            DrawCircleV(c, s*0.2f, col);
            DrawLineEx((Vector2){ c.x - s, c.y }, (Vector2){ c.x - s*0.6f, c.y }, 2, col); DrawLineEx((Vector2){ c.x + s*0.6f, c.y }, (Vector2){ c.x + s, c.y }, 2, col);
            DrawLineEx((Vector2){ c.x, c.y - s }, (Vector2){ c.x, c.y - s*0.6f }, 2, col); DrawLineEx((Vector2){ c.x, c.y + s*0.6f }, (Vector2){ c.x, c.y + s }, 2, col);
            break;
        case IC_TOP:
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s*0.6f, 2*s, s*1.2f }, 2, col);
            Arrow((Vector2){ c.x, c.y - s*1.3f }, (Vector2){ c.x, c.y - s*0.1f }, 2, col);
            break;
        case IC_PLAY:
            DrawTriangle((Vector2){ c.x - s*0.6f, c.y - s }, (Vector2){ c.x - s*0.6f, c.y + s }, (Vector2){ c.x + s, c.y }, col);
            break;
        case IC_PLAYVP:
            DrawRectangleLinesEx((Rectangle){ c.x - s*1.1f, c.y - s*0.85f, s*2.2f, s*1.7f }, 2, col);
            DrawTriangle((Vector2){ c.x - s*0.35f, c.y - s*0.5f }, (Vector2){ c.x - s*0.35f, c.y + s*0.5f }, (Vector2){ c.x + s*0.55f, c.y }, col);
            break;
        case IC_STOP:
            DrawRectangleRounded((Rectangle){ c.x - s*0.8f, c.y - s*0.8f, s*1.6f, s*1.6f }, 0.15f, 4, col);
            break;
        case IC_ADD:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.2f, 2*s, s*0.4f }, 0.5f, 4, col);
            DrawRectangleRounded((Rectangle){ c.x - s*0.2f, c.y - s, s*0.4f, 2*s }, 0.5f, 4, col);
            break;
        case IC_PREFAB:    // a box stamped twice, in the prefab color
        {
            Color pc = col.a < 255 ? col : COL_PREFAB;     // disabled buttons stay faded
            DrawRectangleLinesEx((Rectangle){ c.x - s, c.y - s, s*1.25f, s*1.25f }, 2, pc);
            DrawRectangleRec((Rectangle){ c.x - s*0.25f, c.y - s*0.25f, s*1.25f, s*1.25f }, pc);
        } break;
        case IC_FILE_NEW:  // a page with a plus
            DrawRectangleLinesEx((Rectangle){ c.x - s*0.75f, c.y - s, s*1.5f, s*2 }, 2, col);
            DrawRectangle((int)(c.x - s*0.45f), (int)(c.y - 1), (int)(s*0.9f), 2, col);
            DrawRectangle((int)(c.x - 1), (int)(c.y - s*0.45f), 2, (int)(s*0.9f), col);
            break;
        case IC_OPEN:      // a folder
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.75f, s*0.9f, s*0.5f }, 0.3f, 3, col);
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.45f, s*2, s*1.35f }, 0.15f, 3, col);
            DrawRectangle((int)(c.x - s*0.8f), (int)(c.y - s*0.15f), (int)(s*1.6f), 2, COL_PANEL);
            break;
        case IC_EXPORT:    // a tray with an arrow leaving it
            DrawRectangle((int)(c.x - s), (int)(c.y + s*0.1f), 2, (int)(s*0.9f), col);
            DrawRectangle((int)(c.x + s) - 2, (int)(c.y + s*0.1f), 2, (int)(s*0.9f), col);
            DrawRectangle((int)(c.x - s), (int)(c.y + s) - 2, (int)(s*2), 2, col);
            Arrow((Vector2){ c.x, c.y + s*0.55f }, (Vector2){ c.x, c.y - s*0.45f }, 2, col);
            break;
        case IC_ANIM:      // a walking figure
        {
            Vector2 neck = { c.x + s*0.15f, c.y - s*0.45f }, hip = { c.x - s*0.1f, c.y + s*0.25f };
            DrawCircleV((Vector2){ c.x + s*0.25f, c.y - s*0.8f }, s*0.25f, col);
            DrawLineEx(neck, hip, 2.5f, col);
            DrawLineEx(hip, (Vector2){ c.x - s*0.65f, c.y + s }, 2, col);
            DrawLineEx(hip, (Vector2){ c.x + s*0.45f, c.y + s }, 2, col);
            DrawLineEx((Vector2){ c.x + s*0.08f, c.y - s*0.25f }, (Vector2){ c.x - s*0.6f, c.y }, 2, col);
            DrawLineEx((Vector2){ c.x + s*0.08f, c.y - s*0.25f }, (Vector2){ c.x + s*0.75f, c.y - s*0.05f }, 2, col);
        } break;
        case IC_BONES:     // a chain of joints
        {
            Vector2 p[4] = { { c.x - s*0.8f, c.y + s*0.8f }, { c.x - s*0.2f, c.y + s*0.05f }, { c.x + s*0.55f, c.y + s*0.2f }, { c.x + s*0.75f, c.y - s*0.8f } };
            for (int i = 0; i < 3; i++) DrawLineEx(p[i], p[i + 1], 2, col);
            for (int i = 0; i < 4; i++) DrawCircleV(p[i], s*0.22f, col);
        } break;
    }
}

// Class icons: classes name an icon (ClassInfo.icon); these are the shapes the editor knows
enum { CI_NODE, CI_NODE3D, CI_MODEL, CI_SHAPE, CI_LIGHT, CI_PROCEDURAL, CI_SUN, CI_TERRAIN, CI_ROAD, CI_TREE, CI_ROCK, CI_HOUSE, CI_LAMP, CI_FLOWERS, CI_BUSH, CI_PERSON, CI_CAR, CI_SPEAKER, CI_PARTICLES, CI_PROBES, CI_CAMERA, CI_NAV, CI_REFLECTION, CI_JOINT, CI_COUNT };
static const char *const iconNames[CI_COUNT] = { "node", "node3d", "model", "shape", "light", "procedural", "sun", "terrain", "road", "tree", "rock", "house", "lamp", "flowers", "bush", "person", "car", "speaker", "particles", "probes", "camera", "nav", "reflection", "joint" };

static int IconIndex(const char *name)
{
    for (int i = 0; i < CI_COUNT; i++) if (strcmp(iconNames[i], name) == 0) return i;
    return CI_NODE;
}

static void NamedIcon(const char *name, Vector2 c, float s);
void ClassIcon(int cls, Vector2 c, float s) { NamedIcon(Scene_ClassIcon(cls), c, s); }
void NodeIcon(int id, Vector2 c, float s) { NamedIcon(Scene_NodeIcon(id), c, s); }

static void NamedIcon(const char *name, Vector2 c, float s)
{
    switch (IconIndex(name))
    {
        case CI_SHAPE:     // a sphere in front of a box
            DrawRectangleRec((Rectangle){ c.x - s*0.95f, c.y - s*0.95f, s*1.2f, s*1.2f }, (Color){ 120, 170, 230, 255 });
            DrawCircleV((Vector2){ c.x + s*0.3f, c.y + s*0.3f }, s*0.62f, (Color){ 190, 215, 250, 255 });
            break;
        case CI_LIGHT:     // a bulb with rays
            for (int i = 0; i < 6; i++) { float a = -PI/2 + (i - 2.5f)*0.45f; DrawLineEx((Vector2){ c.x + cosf(a)*s*0.7f, c.y - s*0.15f + sinf(a)*s*0.7f }, (Vector2){ c.x + cosf(a)*s, c.y - s*0.15f + sinf(a)*s }, 1.5f, (Color){ 255, 220, 120, 255 }); }
            DrawCircleV((Vector2){ c.x, c.y - s*0.15f }, s*0.5f, (Color){ 255, 220, 120, 255 });
            DrawRectangle((int)(c.x - s*0.25f), (int)(c.y + s*0.35f), (int)(s*0.5f), (int)(s*0.45f), (Color){ 170, 175, 190, 255 });
            break;
        case CI_PROCEDURAL:     // a faceted gem: light and dark facets
        {
            Vector2 t = { c.x, c.y - s }, l = { c.x - s*0.9f, c.y - s*0.15f }, r = { c.x + s*0.9f, c.y - s*0.15f }, b = { c.x, c.y + s }, m = { c.x + s*0.15f, c.y - s*0.05f };
            DrawTriangle(t, l, m, (Color){ 150, 225, 160, 255 });
            DrawTriangle(t, m, r, (Color){ 110, 200, 130, 255 });
            DrawTriangle(l, b, m, (Color){ 80, 170, 105, 255 });
            DrawTriangle(m, b, r, (Color){ 60, 140, 90, 255 });
        } break;
        case CI_NODE:      // a hollow diamond: a plain node, no transform
        {
            Vector2 p[4] = { { c.x, c.y - s*0.9f }, { c.x + s*0.9f, c.y }, { c.x, c.y + s*0.9f }, { c.x - s*0.9f, c.y } };
            for (int i = 0; i < 4; i++) DrawLineEx(p[i], p[(i + 1) % 4], 1.8f, (Color){ 196, 190, 182, 255 });
        } break;
        case CI_NODE3D:    // an axis tripod: a node with a 3D transform (a group)
            DrawLineEx(c, (Vector2){ c.x + s*0.95f, c.y + s*0.5f }, 2.2f, COL_AXIS_X);
            DrawLineEx(c, (Vector2){ c.x - s*0.95f, c.y + s*0.5f }, 2.2f, COL_AXIS_Z);
            DrawLineEx(c, (Vector2){ c.x, c.y - s*1.0f }, 2.2f, COL_AXIS_Y);
            DrawCircleV(c, s*0.28f, (Color){ 236, 232, 224, 255 });
            break;
        case CI_MODEL:     // shaded cube seen from above
        {
            Vector2 top = { c.x, c.y - s }, l = { c.x - s*0.87f, c.y - s*0.5f }, r = { c.x + s*0.87f, c.y - s*0.5f }, mid = c;
            Vector2 lb = { l.x, l.y + s }, rb = { r.x, r.y + s }, bot = { c.x, c.y + s };
            DrawTriangle(top, l, mid, (Color){ 250, 170, 110, 255 }); DrawTriangle(top, mid, r, (Color){ 250, 170, 110, 255 });
            DrawTriangle(l, lb, bot, (Color){ 220, 120, 70, 255 }); DrawTriangle(l, bot, mid, (Color){ 220, 120, 70, 255 });
            DrawTriangle(mid, bot, rb, (Color){ 180, 90, 55, 255 }); DrawTriangle(mid, rb, r, (Color){ 180, 90, 55, 255 });
        } break;
        case CI_SUN:
            for (int i = 0; i < 8; i++) { float a = i*PI/4; DrawLineEx((Vector2){ c.x + cosf(a)*s*0.55f, c.y + sinf(a)*s*0.55f }, (Vector2){ c.x + cosf(a)*s, c.y + sinf(a)*s }, 1.5f, (Color){ 250, 200, 80, 255 }); }
            DrawCircleV(c, s*0.42f, (Color){ 250, 200, 80, 255 });
            break;
        case CI_TERRAIN:
            DrawTriangle((Vector2){ c.x - s, c.y + s*0.7f }, (Vector2){ c.x + s*0.3f, c.y + s*0.7f }, (Vector2){ c.x - s*0.35f, c.y - s*0.5f }, (Color){ 120, 190, 90, 255 });
            DrawTriangle((Vector2){ c.x - s*0.2f, c.y + s*0.7f }, (Vector2){ c.x + s, c.y + s*0.7f }, (Vector2){ c.x + s*0.4f, c.y - s*0.9f }, (Color){ 150, 210, 110, 255 });
            break;
        case CI_ROAD:
            DrawTriangle((Vector2){ c.x - s*0.3f, c.y - s }, (Vector2){ c.x - s, c.y + s }, (Vector2){ c.x + s, c.y + s }, (Color){ 140, 145, 160, 255 });
            DrawTriangle((Vector2){ c.x - s*0.3f, c.y - s }, (Vector2){ c.x + s, c.y + s }, (Vector2){ c.x + s*0.3f, c.y - s }, (Color){ 140, 145, 160, 255 });
            DrawLineEx((Vector2){ c.x, c.y - s*0.8f }, (Vector2){ c.x, c.y - s*0.3f }, 2, (Color){ 250, 210, 60, 255 });
            DrawLineEx((Vector2){ c.x, c.y + s*0.1f }, (Vector2){ c.x, c.y + s*0.7f }, 2, (Color){ 250, 210, 60, 255 });
            break;
        case CI_TREE:
            DrawRectangle((int)(c.x - s*0.15f), (int)(c.y + s*0.3f), (int)(s*0.3f), (int)(s*0.7f), (Color){ 150, 105, 70, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.2f }, s*0.7f, (Color){ 110, 200, 90, 255 });
            break;
        case CI_ROCK:
        {
            Vector2 p[6] = { { c.x - s, c.y + s*0.6f }, { c.x - s*0.7f, c.y - s*0.2f }, { c.x - s*0.1f, c.y - s*0.7f }, { c.x + s*0.7f, c.y - s*0.3f }, { c.x + s, c.y + s*0.6f } };
            for (int i = 1; i < 4; i++) DrawTriangle(p[0], p[i + 1], p[i], (Color){ 170, 160, 150, 255 });
        } break;
        case CI_HOUSE:
            DrawRectangle((int)(c.x - s*0.7f), (int)(c.y - s*0.1f), (int)(s*1.4f), (int)(s*0.95f), (Color){ 250, 210, 100, 255 });
            DrawTriangle((Vector2){ c.x - s, c.y }, (Vector2){ c.x + s, c.y }, (Vector2){ c.x, c.y - s }, (Color){ 230, 90, 70, 255 });
            break;
        case CI_LAMP:
            DrawRectangle((int)(c.x - s*0.5f), (int)(c.y - s*0.8f), 2, (int)(s*1.8f), (Color){ 170, 175, 190, 255 });
            DrawRectangle((int)(c.x - s*0.5f), (int)(c.y - s*0.8f), (int)(s*1.2f), 2, (Color){ 170, 175, 190, 255 });
            DrawCircleV((Vector2){ c.x + s*0.6f, c.y - s*0.5f }, s*0.3f, (Color){ 255, 220, 120, 255 });
            break;
        case CI_FLOWERS:
            DrawCircleV((Vector2){ c.x - s*0.45f, c.y + s*0.2f }, s*0.35f, (Color){ 250, 110, 170, 255 });
            DrawCircleV((Vector2){ c.x + s*0.45f, c.y + s*0.3f }, s*0.35f, (Color){ 250, 210, 70, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.4f }, s*0.35f, (Color){ 170, 120, 240, 255 });
            break;
        case CI_BUSH:
            DrawCircleV((Vector2){ c.x - s*0.4f, c.y + s*0.2f }, s*0.5f, (Color){ 80, 170, 80, 255 });
            DrawCircleV((Vector2){ c.x + s*0.4f, c.y + s*0.2f }, s*0.5f, (Color){ 100, 190, 90, 255 });
            DrawCircleV((Vector2){ c.x, c.y - s*0.25f }, s*0.5f, (Color){ 120, 205, 100, 255 });
            break;
        case CI_PERSON:
            DrawCircleV((Vector2){ c.x, c.y - s*0.55f }, s*0.38f, (Color){ 120, 180, 250, 255 });
            DrawRectangleRounded((Rectangle){ c.x - s*0.6f, c.y - s*0.05f, s*1.2f, s*1.0f }, 0.5f, 4, (Color){ 120, 180, 250, 255 });
            break;
        case CI_SPEAKER:   // a speaker cone with sound waves
        {
            Color sc = { 150, 200, 240, 255 };
            DrawRectangle((int)(c.x - s*0.9f), (int)(c.y - s*0.3f), (int)(s*0.45f), (int)(s*0.6f), sc);
            DrawTriangle((Vector2){ c.x - s*0.45f, c.y - s*0.3f }, (Vector2){ c.x - s*0.45f, c.y + s*0.3f }, (Vector2){ c.x + s*0.1f, c.y + s*0.75f }, sc);
            DrawTriangle((Vector2){ c.x - s*0.45f, c.y - s*0.3f }, (Vector2){ c.x + s*0.1f, c.y + s*0.75f }, (Vector2){ c.x + s*0.1f, c.y - s*0.75f }, sc);
            DrawRing((Vector2){ c.x + s*0.1f, c.y }, s*0.4f, s*0.4f + 1.6f, -50, 50, 8, sc);
            DrawRing((Vector2){ c.x + s*0.1f, c.y }, s*0.8f, s*0.8f + 1.6f, -50, 50, 8, sc);
        } break;
        case CI_PARTICLES:     // sparks flying up from a point
        {
            Color warm = { 255, 190, 90, 255 }, hot = { 255, 120, 60, 255 };
            DrawCircleV((Vector2){ c.x, c.y + s*0.7f }, s*0.28f, hot);
            DrawCircleV((Vector2){ c.x - s*0.55f, c.y + s*0.05f }, s*0.22f, warm);
            DrawCircleV((Vector2){ c.x + s*0.5f, c.y - s*0.1f }, s*0.25f, warm);
            DrawCircleV((Vector2){ c.x - s*0.15f, c.y - s*0.55f }, s*0.18f, (Color){ 255, 225, 150, 255 });
            DrawCircleV((Vector2){ c.x + s*0.7f, c.y - s*0.75f }, s*0.13f, (Color){ 255, 225, 150, 255 });
            DrawCircleV((Vector2){ c.x - s*0.8f, c.y - s*0.7f }, s*0.11f, (Color){ 255, 225, 150, 255 });
        } break;
        case CI_PROBES:        // a dashed box with glowing probe dots (a light probe volume)
        {
            Color edge = { 200, 190, 250, 255 }, dot = { 255, 230, 150, 255 };
            DrawRectangleLinesEx((Rectangle){ c.x - s*0.95f, c.y - s*0.95f, s*1.9f, s*1.9f }, 1.5f, edge);
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++)
                    DrawCircleV((Vector2){ c.x + (i - 1)*s*0.55f, c.y + (j - 1)*s*0.55f }, s*(i == 1 && j == 1 ? 0.24f : 0.16f), dot);
        } break;
        case CI_REFLECTION:    // a mirror ball: a pale sphere with a darker lower half and a bright highlight
        {
            Color light = { 215, 235, 250, 255 }, dark = { 110, 150, 190, 255 };
            DrawCircleV(c, s*0.95f, dark);
            DrawCircleSector(c, s*0.95f, 180.0f, 360.0f, 16, light);
            DrawRectangleV((Vector2){ c.x - s*0.95f, c.y - s*0.06f }, (Vector2){ s*1.9f, s*0.12f }, (Color){ 80, 110, 150, 255 });
            DrawCircleV((Vector2){ c.x - s*0.35f, c.y - s*0.45f }, s*0.2f, WHITE);
        } break;
        case CI_CAMERA:        // a movie camera: a body with a lens and two reels
        {
            Color body = { 150, 200, 240, 255 }, dark = { 70, 100, 140, 255 };
            DrawRectangleRounded((Rectangle){ c.x - s*0.95f, c.y - s*0.2f, s*1.3f, s*0.85f }, 0.25f, 4, body);
            DrawTriangle((Vector2){ c.x + s*0.35f, c.y + s*0.22f }, (Vector2){ c.x + s, c.y + s*0.6f }, (Vector2){ c.x + s, c.y - s*0.16f }, body);
            DrawCircleV((Vector2){ c.x - s*0.6f, c.y - s*0.5f }, s*0.32f, dark);
            DrawCircleV((Vector2){ c.x + s*0.05f, c.y - s*0.5f }, s*0.32f, dark);
        } break;
        case CI_NAV:           // a green floor tile with a path of dots around a block (a navigation volume)
        {
            Color floor = { 90, 190, 120, 255 }, block = { 70, 90, 80, 255 }, dot = { 240, 250, 220, 255 };
            DrawRectangleRounded((Rectangle){ c.x - s*0.95f, c.y - s*0.95f, s*1.9f, s*1.9f }, 0.2f, 4, floor);
            DrawRectangleV((Vector2){ c.x - s*0.2f, c.y - s*0.95f }, (Vector2){ s*0.4f, s*1.2f }, block);
            static const float px[5] = { -0.6f, -0.55f, 0.0f, 0.55f, 0.6f }, pz[5] = { -0.55f, 0.15f, 0.6f, 0.15f, -0.55f };
            for (int i = 0; i < 5; i++) DrawCircleV((Vector2){ c.x + px[i]*s, c.y + pz[i]*s }, s*0.14f, dot);
        } break;
        case CI_JOINT:         // two chain links hooked together (a physics joint)
        {
            Color a = { 190, 200, 215, 255 }, b = { 240, 180, 90, 255 };
            DrawRing((Vector2){ c.x - s*0.38f, c.y + s*0.38f }, s*0.36f, s*0.58f, 0, 360, 20, a);
            DrawRing((Vector2){ c.x + s*0.38f, c.y - s*0.38f }, s*0.36f, s*0.58f, 0, 360, 20, b);
            DrawRing((Vector2){ c.x - s*0.38f, c.y + s*0.38f }, s*0.36f, s*0.58f, -90, 0, 6, a);   // the first link passes over the second
        } break;
        case CI_CAR:
            DrawRectangleRounded((Rectangle){ c.x - s, c.y - s*0.2f, s*2, s*0.7f }, 0.4f, 4, (Color){ 240, 90, 90, 255 });
            DrawRectangleRounded((Rectangle){ c.x - s*0.5f, c.y - s*0.65f, s*1.0f, s*0.6f }, 0.4f, 4, (Color){ 240, 90, 90, 255 });
            DrawCircleV((Vector2){ c.x - s*0.55f, c.y + s*0.55f }, s*0.25f, (Color){ 40, 40, 40, 255 });
            DrawCircleV((Vector2){ c.x + s*0.55f, c.y + s*0.55f }, s*0.25f, (Color){ 40, 40, 40, 255 });
            break;
    }
}
