// Editor: the editor camera, viewport input and viewport drawing
#include "editor.h"

// ----------------------------------------------------------------------------
// Camera
// ----------------------------------------------------------------------------
static Vector3 CamForward(void) { return (Vector3){ cosf(ec.pitch)*sinf(ec.yaw), -sinf(ec.pitch), cosf(ec.pitch)*cosf(ec.yaw) }; }

void UpdateCamera3D(void)
{
    Vector3 f = CamForward();
    cam.position = Vector3Subtract(ec.pivot, Vector3Scale(f, ec.dist));
    cam.target = ec.pivot;
    cam.up = (Vector3){ 0, 1, 0 };
    cam.fovy = 70;
    cam.projection = CAMERA_PERSPECTIVE;
}

Ray MouseRay(void)
{
    Vector2 m = GetMousePosition();
    return GetScreenToWorldRayEx((Vector2){ m.x - vpRect.x, m.y - vpRect.y }, cam, (int)vpRect.width, (int)vpRect.height);
}

bool W2S(Vector3 p, Vector2 *out)
{
    Vector3 f = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    if (Vector3DotProduct(Vector3Subtract(p, cam.position), f) < 0.1f) return false;
    Vector2 s = GetWorldToScreenEx(p, cam, (int)vpRect.width, (int)vpRect.height);
    *out = (Vector2){ s.x + vpRect.x, s.y + vpRect.y };
    return true;
}

bool RayTerrain(Ray r, Vector3 *hit)
{
    Vector3 prev = r.position;
    for (float t = 0.5f; t < 2000.0f; t += 0.5f + t*0.01f)
    {
        Vector3 p = Vector3Add(r.position, Vector3Scale(r.direction, t));
        if (fabsf(p.x) > Scene_Extent() || fabsf(p.z) > Scene_Extent()) { prev = p; continue; }
        if (p.y < Scene_GroundHeight(p.x, p.z))
        {
            Vector3 a = prev, b = p;
            for (int i = 0; i < 16; i++)
            {
                Vector3 m = Vector3Lerp(a, b, 0.5f);
                if (m.y < Scene_GroundHeight(m.x, m.z)) b = m; else a = m;
            }
            *hit = b;
            return true;
        }
        prev = p;
    }
    return false;
}

static Vector3 SelectionCenter(int id, float *radius)
{
    BoundingBox b = Scene_SubtreeBounds(id);
    Matrix w = Scene_World(id);
    Vector3 c = Vector3Transform(Vector3Scale(Vector3Add(b.min, b.max), 0.5f), w);
    Vector3 e = Vector3Subtract(Vector3Transform(b.max, w), Vector3Transform(b.min, w));
    if (radius) *radius = fmaxf(Vector3Length(e)*0.5f, 0.5f);
    return c;
}

void FocusSelection(void)
{
    if (!Scene_Get(sel)) return;
    float r;
    ec.pivot = SelectionCenter(sel, &r);
    if (!Scene_Class(Scene_Get(sel)->cls)->hasTransform) return;
    ec.dist = r*2.6f + 2.0f;
}


// ----------------------------------------------------------------------------
// Viewport input
// ----------------------------------------------------------------------------
static Vector2 clickPos;
static bool clickPending = false;

void ViewportInput(float dt)
{
    Vector2 m = GetMousePosition();
    bool overVp = CheckCollisionPointRec(m, vpRect) && !UI_InputBlocked() && !UI_MouseCaptured() && splitDrag == 0 && !quitRequested;
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    Vector2 md = MouseLookDelta();     // camera moves use physical mouse movement

    // Freelook (RMB)
    if (overVp && gd.mode == GZ_NONE && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) { freelook = true; DisableCursor(); }
    if (freelook)
    {
        Vector3 pos = Vector3Subtract(ec.pivot, Vector3Scale(CamForward(), ec.dist));
        ec.yaw -= md.x*0.0032f;
        ec.pitch = Clamp(ec.pitch + md.y*0.0032f, -1.55f, 1.55f);
        Vector3 f = CamForward();
        Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
        Vector3 mv = { 0 };
        if (IsKeyDown(KEY_W)) mv = Vector3Add(mv, f);
        if (IsKeyDown(KEY_S)) mv = Vector3Subtract(mv, f);
        if (IsKeyDown(KEY_D)) mv = Vector3Add(mv, right);
        if (IsKeyDown(KEY_A)) mv = Vector3Subtract(mv, right);
        if (IsKeyDown(KEY_E)) mv.y += 1;
        if (IsKeyDown(KEY_Q)) mv.y -= 1;
        float wheel = GetMouseWheelMove();
        if (wheel != 0) ec.flySpeed = Clamp(ec.flySpeed*powf(1.2f, wheel), 1, 500);
        float sp = ec.flySpeed*(shift ? 3.0f : 1.0f)*(IsKeyDown(KEY_LEFT_ALT) ? 0.25f : 1.0f);
        if (Vector3Length(mv) > 0) pos = Vector3Add(pos, Vector3Scale(Vector3Normalize(mv), sp*dt));
        ec.pivot = Vector3Add(pos, Vector3Scale(f, ec.dist));
        if (!IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) { freelook = false; EnableCursor(); }
        return;
    }

    // Orbit / pan / zoom (MMB)
    if (overVp && IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) orbiting = true;
    if (orbiting)
    {
        if (!IsMouseButtonDown(MOUSE_BUTTON_MIDDLE)) orbiting = false;
        else if (shift)
        {
            Vector3 f = CamForward();
            Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
            Vector3 up = Vector3CrossProduct(right, f);
            float k = ec.dist*0.0016f;
            ec.pivot = Vector3Add(ec.pivot, Vector3Add(Vector3Scale(right, -md.x*k), Vector3Scale(up, md.y*k)));
        }
        else if (ctrl) ec.dist = Clamp(ec.dist*powf(1.006f, md.y), 0.5f, 3000);
        else
        {
            ec.yaw -= md.x*0.006f;
            ec.pitch = Clamp(ec.pitch + md.y*0.006f, -1.55f, 1.55f);
        }
    }
    if (overVp)
    {
        float wheel = GetMouseWheelMove();
        if (wheel != 0) ec.dist = Clamp(ec.dist*powf(0.88f, wheel), 0.5f, 3000);
    }

    // Gizmo + selection (LMB)
    if (gd.mode != GZ_NONE)
    {
        GizmoUpdate();
        if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) || IsKeyPressed(KEY_ESCAPE)) { GizmoCancel(); Log(LOG_INFO_C, "Transform cancelled."); }
        else if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) gd.mode = GZ_NONE;
        return;
    }
    hoverMode = GZ_NONE; hoverAxis = -1;
    if (overVp) GizmoHitTest(m, &hoverMode, &hoverAxis);
    if (overVp && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        if (hoverMode != GZ_NONE) GizmoBegin(hoverMode, hoverAxis);
        else { clickPending = true; clickPos = m; }
    }
    if (clickPending && IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
    {
        clickPending = false;
        if (Vector2Distance(clickPos, m) < 5 && CheckCollisionPointRec(m, vpRect))
        {
            int id; float d;
            if (Scene_RayPick(MouseRay(), &id, &d))
            {
                // A click on a prefab part selects the whole instance; click again to select the part
                int root = Prefab_InstanceRoot(id);
                if (root >= 0 && root != id && Prefab_InstanceRoot(sel) != root) id = root;
                Select(id);
            }
            else Select(-1);
        }
    }
}

// ----------------------------------------------------------------------------
// Viewport drawing
// ----------------------------------------------------------------------------
static void DrawAxisIndicator(void)
{
    Vector2 c = { vpRect.x + vpRect.width - 50, vpRect.y + 50 };
    UI_RoundRect((Rectangle){ c.x - 40, c.y - 40, 80, 80 }, 10, Fade(COL_BG, 0.55f));
    Vector3 f = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(f, (Vector3){ 0, 1, 0 }));
    Vector3 up = Vector3CrossProduct(right, f);
    const char *names[3] = { "X", "Y", "Z" };
    Vector3 axes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    // draw back-to-front
    int order[3] = { 0, 1, 2 };
    for (int i = 0; i < 3; i++) for (int j = i + 1; j < 3; j++)
        if (Vector3DotProduct(axes[order[i]], f) < Vector3DotProduct(axes[order[j]], f)) { int t = order[i]; order[i] = order[j]; order[j] = t; }
    for (int k = 0; k < 3; k++)
    {
        int i = order[k];
        Vector2 d = { Vector3DotProduct(axes[i], right)*24, -Vector3DotProduct(axes[i], up)*24 };
        Vector2 p = Vector2Add(c, d);
        DrawLineEx(c, Vector2Subtract(c, Vector2Scale(d, 0.6f)), 1.5f, Fade(axisCol[i], 0.35f));      // the negative half
        DrawLineEx(c, p, 3, axisCol[i]);
        Vector2 l = Vector2Add(c, Vector2Scale(d, 1.38f));                                             // the letter past the tip
        UI_Text(names[i], l.x - 4, l.y - 8, 15, axisCol[i]);
    }
}

// Paints the four corners of r outside a rounded outline (radius rad) in color c, so a view drawn
// edge to edge looks like the rounded dock cards around it
static void RoundCorners(Rectangle r, float rad, Color c)
{
    Vector2 corner[4] = { { r.x, r.y }, { r.x + r.width, r.y }, { r.x + r.width, r.y + r.height }, { r.x, r.y + r.height } };
    Vector2 center[4] = { { r.x + rad, r.y + rad }, { r.x + r.width - rad, r.y + rad }, { r.x + r.width - rad, r.y + r.height - rad }, { r.x + rad, r.y + r.height - rad } };
    for (int k = 0; k < 4; k++)
    {
        float a0 = PI + k*PI/2;
        for (int i = 0; i < 6; i++)
        {
            float a = a0 + i*(PI/2)/6, b = a0 + (i + 1)*(PI/2)/6;
            Vector2 p = { center[k].x + cosf(a)*rad, center[k].y + sinf(a)*rad }, q = { center[k].x + cosf(b)*rad, center[k].y + sinf(b)*rad };
            DrawTriangle(corner[k], p, q, c);
            DrawTriangle(corner[k], q, p, c);
        }
    }
}

void DrawViewport(float dt)
{
    if (playing)
    {
        bool inputOk = !UI_InputBlocked() && !quitRequested;
        if (!gm->playCursorLocked() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), vpRect) && inputOk)
        { gm->playSetCursorLocked(true); DisableCursor(); }
        gm->playUpdate(dt, gm->playCursorLocked() && inputOk);
        if (UiRun_QuitRequested()) { StopPlaying(); Log(LOG_INFO_C, "The game quit (a UI quit action)."); return; }
        if (!playLoadWarned && Scene_Generation() != playSnapGeneration)
        {
            playLoadWarned = true;
            Log(LOG_INFO_C, dirty ? "The game loaded a scene file; unsaved edits are not in it. Stopping puts your scene back."
                                  : "The game loaded a scene file. Stopping puts your scene back.");
        }
        gm->playRender(vpRect);
        const char *msg = gm->playCursorLocked() ? "PLAYING  -  Esc / F8 stop  -  Tab frees the mouse" : "PLAYING (paused input)  -  click the viewport to control the game";
        float w = UI_TextWidth(msg, 15) + 20;
        Rectangle b = { vpRect.x + (vpRect.width - w)/2, vpRect.y + vpRect.height - 34, w, 26 };
        DrawRectangleRounded(b, 0.3f, 4, Fade((Color){ 30, 90, 40, 255 }, 0.85f));
        UI_TextIn(msg, b, 15, WHITE, 1);
        DrawRectangleLinesEx(vpRect, 2, (Color){ 90, 200, 110, 255 });
        RoundCorners(vpRect, UI_RADIUS, COL_BG);
        return;
    }

    RagdollTool_Update();
    if (previewFollow && gm->defaultPreviewHour) previewHour = gm->defaultPreviewHour();
    gm->renderEditorView(cam, vpRect, previewHour);
    RoundCorners(vpRect, UI_RADIUS, COL_BG);

    UI_PushClip(vpRect);
    if (sel >= 0 && Scene_Get(sel)) DrawColliders(sel);
    if (sel >= 0 && Scene_Get(sel)) DrawProbeVolume(sel);
    if (sel >= 0 && Scene_Get(sel)) DrawReflectionProbe(sel);
    if (sel >= 0 && Scene_Get(sel)) DrawCharacterCapsule(sel);
    if (sel >= 0 && Scene_Get(sel) && RagdollOf(sel) >= 0) DrawRagdoll(sel);
    else if (sel >= 0 && Scene_Get(sel)) DrawJoint(sel);
    if (sel >= 0 && Scene_Get(sel)) DrawNavVolume(sel);
    DrawCameraRigs(sel);
    if (sel >= 0 && Scene_Get(sel) && showBones) DrawSkeletons(sel);
    if (sel >= 0 && Scene_Get(sel) && Scene_Class(Scene_Get(sel)->cls)->hasTransform) DrawSelectionBox(sel, COL_ACCENT);
    DrawGizmo();
    DrawAxisIndicator();
    // status chips: the tool (amber), the gizmo space and snapping
    const char *toolName[] = { "Select", "Move", "Rotate", "Scale" };
    const char *chips[3] = { toolName[tool], localSpace ? "Local" : "Global", snapOn ? "Snap on" : "Snap off" };
    float chx = vpRect.x + 10;
    for (int k = 0; k < 3; k++)
    {
        float cw = UI_TextWidth(chips[k], 13) + 20;
        bool lit = k == 0 || (k == 2 && snapOn);
        UI_Chip((Rectangle){ chx, vpRect.y + 10, cw, 22 }, chips[k], lit ? COL_ACCENT : Fade(COL_BG, 0.7f), lit ? COL_ON_ACCENT : COL_TEXT);
        chx += cw + 6;
    }
    if (IsPrefabDoc())      // editing a prefab file: the root's position and rotation are not saved
    {
        const char *pt = TextFormat("Prefab %s  -  Ctrl+S updates every instance", docs[curDoc].rel);
        float cw = UI_TextWidth(pt, 13) + 20;
        UI_Chip((Rectangle){ chx + 6, vpRect.y + 10, cw, 22 }, pt, Fade(COL_PREFAB, 0.85f), COL_ON_ACCENT);
    }
    if (freelook)
        UI_Text(TextFormat("Freelook  -  speed %.0f m/s (wheel to change)", ec.flySpeed), vpRect.x + 16, vpRect.y + vpRect.height - 28, 15, WHITE);
    else
        UI_Text("RMB look/fly  -  MMB orbit  -  Shift+MMB pan  -  Wheel zoom  -  F focus", vpRect.x + 16, vpRect.y + vpRect.height - 28, 13, Fade(WHITE, 0.75f));
    if (gd.mode != GZ_NONE && Scene_Get(sel))
    {
        Object *o = Scene_Get(sel);
        const char *t = gd.mode == GZ_ROTATE ? TextFormat("Rotation: %.1f, %.1f, %.1f", o->rot.x, o->rot.y, o->rot.z)
                      : (gd.mode == GZ_SCALE_AXIS || gd.mode == GZ_SCALE_UNIFORM) ? TextFormat("Scale: %.2f, %.2f, %.2f", o->scale.x, o->scale.y, o->scale.z)
                      : TextFormat("Position: %.2f, %.2f, %.2f", o->pos.x, o->pos.y, o->pos.z);
        Vector2 mp = GetMousePosition();
        DrawRectangle((int)mp.x + 16, (int)mp.y + 16, (int)UI_TextWidth(t, 15) + 12, 22, Fade(BLACK, 0.6f));
        UI_Text(t, mp.x + 22, mp.y + 19, 15, WHITE);
    }
    UI_PopClip();
}
