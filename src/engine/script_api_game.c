// Scripting: the Lua API of play sessions only: input, physics, audio, time and hud.
#include "script_internal.h"

bool scriptInputOn = false;
double scriptStartTime = 0;

// ----------------------------------------------------------------------------
// Lua API: input (keys, mouse, gamepads and actions; names as in engine.h). Everything reads as
// up / 0 while the host passes input = false to Script_Update (e.g. the editor has the mouse).
// ----------------------------------------------------------------------------
Rectangle scriptHudView;

static int KeyArg(lua_State *S, int *key2)          // *key2: the second key the name stands for, or 0
{
    *key2 = 0;
    const char *n = luaL_checkstring(S, 1);
    int k = Input_KeyByName(n);
    if (!k) return luaL_error(S, "unknown key '%s'", n);
    *key2 = Input_KeyByName2(n);
    return k;
}
static int InputDown(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, scriptInputOn && (IsKeyDown(k) || (k2 && IsKeyDown(k2)))); return 1; }
static int InputPressed(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, scriptInputOn && (IsKeyPressed(k) || (k2 && IsKeyPressed(k2)))); return 1; }
static int InputReleased(lua_State *S) { int k2, k = KeyArg(S, &k2); lua_pushboolean(S, scriptInputOn && (IsKeyReleased(k) || (k2 && IsKeyReleased(k2)))); return 1; }

static int MouseArg(lua_State *S)
{
    const char *n = luaL_optstring(S, 1, "left");
    int b = Input_MouseButtonByName(n);
    if (b < 0) return luaL_error(S, "unknown mouse button '%s'", n);
    return b;
}
static int InputMouseDown(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, scriptInputOn && IsMouseButtonDown(b)); return 1; }
static int InputMousePressed(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, scriptInputOn && IsMouseButtonPressed(b)); return 1; }
static int InputMouseReleased(lua_State *S) { int b = MouseArg(S); lua_pushboolean(S, scriptInputOn && IsMouseButtonReleased(b)); return 1; }
static int InputMousePosition(lua_State *S)       // x, y in pixels from the HUD view's top left
{
    Vector2 m = GetMousePosition();
    lua_pushnumber(S, m.x - scriptHudView.x);
    lua_pushnumber(S, m.y - scriptHudView.y);
    return 2;
}
static int InputMouseDelta(lua_State *S)
{
    Vector2 d = scriptInputOn ? GetMouseDelta() : (Vector2){ 0 };
    lua_pushnumber(S, d.x);
    lua_pushnumber(S, d.y);
    return 2;
}
static int InputWheel(lua_State *S) { lua_pushnumber(S, scriptInputOn ? GetMouseWheelMove() : 0.0f); return 1; }

static int PadIndex(lua_State *S, int idx) { return (int)luaL_optinteger(S, idx, 0); }
static int PadButtonArg(lua_State *S)
{
    const char *n = luaL_checkstring(S, 1);
    int b = Input_PadButtonByName(n);
    if (!b) return luaL_error(S, "unknown gamepad button '%s'", n);
    return b;
}
static bool PadOk(int pad) { return scriptInputOn && IsGamepadAvailable(pad); }
static int InputPadConnected(lua_State *S) { lua_pushboolean(S, IsGamepadAvailable(PadIndex(S, 1))); return 1; }
static int InputPadDown(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonDown(p, b)); return 1; }
static int InputPadPressed(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonPressed(p, b)); return 1; }
static int InputPadReleased(lua_State *S) { int b = PadButtonArg(S), p = PadIndex(S, 2); lua_pushboolean(S, PadOk(p) && IsGamepadButtonReleased(p, b)); return 1; }
static int InputPadAxis(lua_State *S)
{
    const char *n = luaL_checkstring(S, 1);
    int a = Input_PadAxisByName(n), p = PadIndex(S, 2);
    if (a < 0) return luaL_error(S, "unknown gamepad axis '%s'", n);
    lua_pushnumber(S, PadOk(p) ? Input_PadAxis(p, a) : 0.0f);
    return 1;
}

static int ActionArg(lua_State *S, int idx)
{
    const char *n = luaL_checkstring(S, idx);
    int a = Input_ActionIndex(n);
    if (a < 0) return luaL_error(S, "unknown action '%s' (add it to the [input] section of project.ini, or call input.bind)", n);
    return a;
}
static int InputAction(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, scriptInputOn && Input_ActionDown(a)); return 1; }
static int InputActionPressed(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, scriptInputOn && Input_ActionPressed(a)); return 1; }
static int InputActionReleased(lua_State *S) { int a = ActionArg(S, 1); lua_pushboolean(S, scriptInputOn && Input_ActionReleased(a)); return 1; }
static int InputActionValue(lua_State *S) { int a = ActionArg(S, 1); lua_pushnumber(S, scriptInputOn ? Input_ActionValue(a) : 0.0f); return 1; }
static int InputAxis(lua_State *S)                 // input.axis(negative_action, positive_action): -1..1
{
    int neg = ActionArg(S, 1), pos = ActionArg(S, 2);
    lua_pushnumber(S, scriptInputOn ? Input_ActionValue(pos) - Input_ActionValue(neg) : 0.0f);
    return 1;
}
static int InputBind(lua_State *S)                 // input.bind(action, "key:space, pad:a")
{
    const char *a = luaL_checkstring(S, 1), *b = luaL_checkstring(S, 2);
    if (!Input_Bind(a, b)) return luaL_error(S, "input.bind('%s', '%s'): a binding was not understood (or too many)", a, b);
    return 0;
}

// ----------------------------------------------------------------------------
// Lua API: physics (physics.c). Functions taking a node do nothing for nodes without a body.
// ----------------------------------------------------------------------------
static const Vector3 *OptPoint(lua_State *S, int idx, Vector3 *buf)
{
    if (lua_isnoneornil(S, idx)) return NULL;
    *buf = Script_ToVec3(S, idx);
    return buf;
}
static int PhysApplyImpulse(lua_State *S) { Vector3 p; Physics_ApplyImpulse(Script_ToNode(S, 1), Script_ToVec3(S, 2), OptPoint(S, 3, &p)); return 0; }
static int PhysApplyForce(lua_State *S) { Vector3 p; Physics_ApplyForce(Script_ToNode(S, 1), Script_ToVec3(S, 2), OptPoint(S, 3, &p)); return 0; }
static int PhysApplyTorque(lua_State *S) { Physics_ApplyTorque(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysApplyAngularImpulse(lua_State *S) { Physics_ApplyAngularImpulse(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysVelocity(lua_State *S) { Script_PushVec3(S, Physics_Velocity(Script_ToNode(S, 1))); return 1; }
static int PhysSetVelocity(lua_State *S) { Physics_SetVelocity(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysAngularVelocity(lua_State *S) { Script_PushVec3(S, Physics_AngularVelocity(Script_ToNode(S, 1))); return 1; }
static int PhysSetAngularVelocity(lua_State *S) { Physics_SetAngularVelocity(Script_ToNode(S, 1), Script_ToVec3(S, 2)); return 0; }
static int PhysMass(lua_State *S) { lua_pushnumber(S, Physics_Mass(Script_ToNode(S, 1))); return 1; }
static int PhysWake(lua_State *S) { Physics_Wake(Script_ToNode(S, 1)); return 0; }
static int PhysIsAwake(lua_State *S) { lua_pushboolean(S, Physics_IsAwake(Script_ToNode(S, 1))); return 1; }
static int PhysHasBody(lua_State *S) { lua_pushboolean(S, Physics_HasBody(Script_ToNode(S, 1))); return 1; }
static int PhysGravity(lua_State *S) { Script_PushVec3(S, Physics_Gravity()); return 1; }
static int PhysSetGravity(lua_State *S) { Physics_SetGravity(Script_ToVec3(S, 1)); return 0; }
static int PhysBodyCount(lua_State *S) { lua_pushinteger(S, Physics_BodyCount()); return 1; }
static int PhysJointValue(lua_State *S)
{
    int id = Script_ToNode(S, 1);
    if (Physics_JointActive(id)) lua_pushnumber(S, Physics_JointValue(id)); else lua_pushnil(S);
    return 1;
}
static int PhysJointForce(lua_State *S) { lua_pushnumber(S, Physics_JointForce(Script_ToNode(S, 1))); return 1; }
static int PhysJointTwist(lua_State *S) { lua_pushnumber(S, Physics_JointTwist(Script_ToNode(S, 1))); return 1; }
static int PhysJointActive(lua_State *S) { lua_pushboolean(S, Physics_JointActive(Script_ToNode(S, 1))); return 1; }
static int PhysBreakJoint(lua_State *S) { Physics_BreakJoint(Script_ToNode(S, 1)); return 0; }
static int PhysExplode(lua_State *S)               // physics.explode(center, radius, impulse)
{
    Physics_Explode(Script_ToVec3(S, 1), Script_CheckPositive(S, 2, "radius"), (float)luaL_checknumber(S, 3));
    return 0;
}
// A hit as { node, point, normal, distance } (no node when the ground is hit)
static void PushHit(lua_State *S, const CollisionHit *h)
{
    lua_createtable(S, 0, 4);
    if (h->id >= 0 && Scene_Get(h->id)) { Script_PushNode(S, h->id); lua_setfield(S, -2, "node"); }
    Script_PushVec3(S, h->point); lua_setfield(S, -2, "point");
    Script_PushVec3(S, h->normal); lua_setfield(S, -2, "normal");
    lua_pushnumber(S, h->distance); lua_setfield(S, -2, "distance");
}

// Options at idx: a layers mask number (the old form), or a table { layers, ignore, rotation }
static void PhysOpts(lua_State *S, int idx, unsigned *layers, int *ignore, Vector3 *rot)
{
    if (lua_type(S, idx) == LUA_TNUMBER) { *layers = (unsigned)lua_tointeger(S, idx); *ignore = -1; if (rot) *rot = (Vector3){ 0 }; return; }
    Script_QueryOpts(S, idx, layers, ignore, rot);
}

// physics.raycast(origin, direction, max_distance [, opts]): nil, or a hit
static int PhysRaycast(lua_State *S)
{
    Ray r = { Script_ToVec3(S, 1), Script_ToVec3(S, 2) };
    float maxDist = Script_CheckPositive(S, 3, "max_distance");
    unsigned layers; int ignore;
    PhysOpts(S, 4, &layers, &ignore, NULL);
    CollisionHit h;
    if (!Physics_RaycastEx(r, maxDist, layers, ignore, &h)) { lua_pushnil(S); return 1; }
    PushHit(S, &h);
    return 1;
}

static int Cast(lua_State *S, QueryShape q, int optIdx)
{
    Vector3 from = Script_ToVec3(S, 1), to = Script_ToVec3(S, 2);
    unsigned layers; int ignore;
    PhysOpts(S, optIdx, &layers, &ignore, &q.rotation);
    CollisionHit h;
    if (!Physics_ShapeCast(&q, from, to, layers, ignore, &h)) { lua_pushnil(S); return 1; }
    PushHit(S, &h);
    return 1;
}
// physics.sphere_cast(from, to, radius [, opts]), physics.capsule_cast(from, to, radius, height [, opts]),
// physics.box_cast(from, to, size [, opts]): the first hit on the way, or nil
static int PhysSphereCast(lua_State *S) { return Cast(S, (QueryShape){ .kind = QSHAPE_SPHERE, .radius = Script_CheckPositive(S, 3, "radius") }, 4); }
static int PhysCapsuleCast(lua_State *S)
{
    return Cast(S, (QueryShape){ .kind = QSHAPE_CAPSULE, .radius = Script_CheckPositive(S, 3, "radius"), .height = Script_CheckPositive(S, 4, "height") }, 5);
}
static int PhysBoxCast(lua_State *S) { return Cast(S, (QueryShape){ .kind = QSHAPE_BOX, .size = Script_ToVec3(S, 3) }, 4); }

static int Overlap(lua_State *S, QueryShape q, int optIdx)
{
    Vector3 c = Script_ToVec3(S, 1);
    unsigned layers; int ignore;
    PhysOpts(S, optIdx, &layers, &ignore, &q.rotation);
    static int ids[MAX_OBJECTS];
    int n = Physics_Overlap(&q, c, layers, ignore, ids, MAX_OBJECTS);
    lua_createtable(S, n, 0);
    int k = 0;
    for (int i = 0; i < n; i++) if (ids[i] >= 0 && Scene_Get(ids[i])) { Script_PushNode(S, ids[i]); lua_rawseti(S, -2, ++k); }
    return 1;
}
// physics.overlap_sphere(center, radius [, opts]), physics.overlap_capsule(center, radius, height [, opts]),
// physics.overlap_box(center, size [, opts]): a list of the nodes whose solid shapes overlap it
static int PhysOverlapSphere(lua_State *S) { return Overlap(S, (QueryShape){ .kind = QSHAPE_SPHERE, .radius = Script_CheckPositive(S, 2, "radius") }, 3); }
static int PhysOverlapCapsule(lua_State *S)
{
    return Overlap(S, (QueryShape){ .kind = QSHAPE_CAPSULE, .radius = Script_CheckPositive(S, 2, "radius"), .height = Script_CheckPositive(S, 3, "height") }, 4);
}
static int PhysOverlapBox(lua_State *S) { return Overlap(S, (QueryShape){ .kind = QSHAPE_BOX, .size = Script_ToVec3(S, 2) }, 3); }

// ----------------------------------------------------------------------------
// Lua API: audio (engine.h: Audio_*)
// ----------------------------------------------------------------------------
static int AudioPlay(lua_State *S) { lua_pushboolean(S, Audio_Play(Script_ToNode(S, 1))); return 1; }
static int AudioStop(lua_State *S) { Audio_Stop(Script_ToNode(S, 1)); return 0; }
static int AudioPause(lua_State *S) { Audio_Pause(Script_ToNode(S, 1)); return 0; }
static int AudioIsPlaying(lua_State *S) { lua_pushboolean(S, Audio_IsPlaying(Script_ToNode(S, 1))); return 1; }
static int AudioBusArg(lua_State *S, int idx)
{
    const char *n = luaL_optstring(S, idx, "master");
    int b = Audio_BusIndex(n);
    if (b < 0) return luaL_error(S, "no audio bus named '%s' (buses come from project.ini [audio], or audio.add_bus)", n);
    return b;
}
static int AudioPlaySound(lua_State *S)            // audio.play_sound(path [, volume [, pitch [, bus]]])
{
    const char *p = luaL_checkstring(S, 1);
    int bus = AudioBusArg(S, 4);
    lua_pushboolean(S, Audio_PlayOneShotOn(p, bus, (float)luaL_optnumber(S, 2, 1), (float)luaL_optnumber(S, 3, 1), NULL, 0));
    return 1;
}
static int AudioPlaySoundAt(lua_State *S)          // audio.play_sound_at(path, pos [, volume [, pitch [, range [, bus]]]])
{
    const char *p = luaL_checkstring(S, 1);
    Vector3 at = Script_ToVec3(S, 2);
    int bus = AudioBusArg(S, 6);
    lua_pushboolean(S, Audio_PlayOneShotOn(p, bus, (float)luaL_optnumber(S, 3, 1), (float)luaL_optnumber(S, 4, 1), &at, (float)luaL_optnumber(S, 5, 30)));
    return 1;
}
static int AudioSetVolume(lua_State *S) { Audio_SetMasterVolume((float)luaL_checknumber(S, 1)); return 0; }
static int AudioReady(lua_State *S) { lua_pushboolean(S, Audio_Ready()); return 1; }
static int TimeNow(lua_State *S) { lua_pushnumber(S, GetTime() - scriptStartTime); return 1; }

// ----------------------------------------------------------------------------
// Lua API: hud (2D drawing, only inside on_hud; coordinates in pixels from the view's top left)
// ----------------------------------------------------------------------------
bool scriptHudOn = false;

static void HudCheck(lua_State *S) { if (!scriptHudOn) luaL_error(S, "hud functions work only inside on_hud"); }
static Color HudColor(lua_State *S, int idx) { return lua_isnoneornil(S, idx) ? WHITE : Script_ToColor(S, idx); }
static float HudX(lua_State *S, int idx) { return scriptHudView.x + (float)luaL_checknumber(S, idx); }
static float HudY(lua_State *S, int idx) { return scriptHudView.y + (float)luaL_checknumber(S, idx); }

static int HudText(lua_State *S)          // hud.text(text, x, y [, size [, color]])
{
    HudCheck(S);
    const char *t = luaL_checkstring(S, 1);
    int size = (int)luaL_optinteger(S, 4, 20);
    DrawText(t, (int)HudX(S, 2), (int)HudY(S, 3), size, HudColor(S, 5));
    return 0;
}
static int HudTextWidth(lua_State *S)     // hud.text_width(text [, size])
{
    lua_pushinteger(S, MeasureText(luaL_checkstring(S, 1), (int)luaL_optinteger(S, 2, 20)));
    return 1;
}
static int HudRect(lua_State *S)          // hud.rect(x, y, w, h [, color])
{
    HudCheck(S);
    DrawRectangleRec((Rectangle){ HudX(S, 1), HudY(S, 2), (float)luaL_checknumber(S, 3), (float)luaL_checknumber(S, 4) }, HudColor(S, 5));
    return 0;
}
static int HudRectLines(lua_State *S)     // hud.rect_lines(x, y, w, h [, color])
{
    HudCheck(S);
    DrawRectangleLinesEx((Rectangle){ HudX(S, 1), HudY(S, 2), (float)luaL_checknumber(S, 3), (float)luaL_checknumber(S, 4) }, 1, HudColor(S, 5));
    return 0;
}
static int HudCircle(lua_State *S)        // hud.circle(x, y, radius [, color])
{
    HudCheck(S);
    DrawCircleV((Vector2){ HudX(S, 1), HudY(S, 2) }, (float)luaL_checknumber(S, 3), HudColor(S, 4));
    return 0;
}
static int HudCircleLines(lua_State *S)   // hud.circle_lines(x, y, radius [, color])
{
    HudCheck(S);
    DrawCircleLinesV((Vector2){ HudX(S, 1), HudY(S, 2) }, (float)luaL_checknumber(S, 3), HudColor(S, 4));
    return 0;
}
static int HudLine(lua_State *S)          // hud.line(x1, y1, x2, y2 [, thickness [, color]])
{
    HudCheck(S);
    DrawLineEx((Vector2){ HudX(S, 1), HudY(S, 2) }, (Vector2){ HudX(S, 3), HudY(S, 4) }, (float)luaL_optnumber(S, 5, 1), HudColor(S, 6));
    return 0;
}


// ----------------------------------------------------------------------------
// Opening the API
// ----------------------------------------------------------------------------
void Script_OpenGameApi(lua_State *S)
{
    static const luaL_Reg inputFns[] = { { "down", InputDown }, { "pressed", InputPressed }, { "released", InputReleased },
        { "mouse_down", InputMouseDown }, { "mouse_pressed", InputMousePressed }, { "mouse_released", InputMouseReleased },
        { "mouse_position", InputMousePosition }, { "mouse_delta", InputMouseDelta }, { "wheel", InputWheel },
        { "pad_connected", InputPadConnected }, { "pad_down", InputPadDown }, { "pad_pressed", InputPadPressed },
        { "pad_released", InputPadReleased }, { "pad_axis", InputPadAxis }, { "action", InputAction },
        { "action_pressed", InputActionPressed }, { "action_released", InputActionReleased }, { "action_value", InputActionValue },
        { "axis", InputAxis }, { "bind", InputBind }, { NULL, NULL } };
    static const luaL_Reg audioFns[] = { { "play", AudioPlay }, { "stop", AudioStop }, { "pause", AudioPause }, { "is_playing", AudioIsPlaying },
        { "play_sound", AudioPlaySound }, { "play_sound_at", AudioPlaySoundAt }, { "set_volume", AudioSetVolume }, { "ready", AudioReady }, { NULL, NULL } };
    static const luaL_Reg timeFns[] = { { "now", TimeNow }, { NULL, NULL } };
    static const luaL_Reg hudFns[] = { { "text", HudText }, { "text_width", HudTextWidth }, { "rect", HudRect }, { "rect_lines", HudRectLines },
        { "circle", HudCircle }, { "circle_lines", HudCircleLines }, { "line", HudLine }, { NULL, NULL } };
    static const luaL_Reg physicsFns[] = { { "apply_impulse", PhysApplyImpulse }, { "apply_force", PhysApplyForce },
        { "apply_torque", PhysApplyTorque }, { "apply_angular_impulse", PhysApplyAngularImpulse }, { "velocity", PhysVelocity },
        { "set_velocity", PhysSetVelocity }, { "angular_velocity", PhysAngularVelocity }, { "set_angular_velocity", PhysSetAngularVelocity },
        { "mass", PhysMass }, { "wake", PhysWake }, { "is_awake", PhysIsAwake }, { "has_body", PhysHasBody }, { "raycast", PhysRaycast },
        { "gravity", PhysGravity }, { "set_gravity", PhysSetGravity }, { "explode", PhysExplode }, { "body_count", PhysBodyCount },
        { "sphere_cast", PhysSphereCast }, { "capsule_cast", PhysCapsuleCast }, { "box_cast", PhysBoxCast },
        { "overlap_sphere", PhysOverlapSphere }, { "overlap_capsule", PhysOverlapCapsule }, { "overlap_box", PhysOverlapBox },
        { "joint_value", PhysJointValue }, { "joint_force", PhysJointForce }, { "joint_twist", PhysJointTwist }, { "joint_active", PhysJointActive }, { "break_joint", PhysBreakJoint }, { NULL, NULL } };
    Script_SetFuncs(S, "physics", physicsFns);
    Script_SetFuncs(S, "hud", hudFns);
    Script_SetFuncs(S, "input", inputFns);
    Script_SetFuncs(S, "audio", audioFns);
    AudioMix_OpenLua(S);
    Script_SetFuncs(S, "time", timeFns);
}
